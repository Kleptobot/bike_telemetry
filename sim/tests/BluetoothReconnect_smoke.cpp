// Standalone smoke test for CSC setup retries and reconnect backoff. Build and
// run from sim/:
//   g++ -std=gnu++17 -I stubs -I ..\src -I ..\.pio\libdeps\seeed-xiao-afruitnrf52-nrf52840-sense\ArduinoJson\src tests\BluetoothReconnect_smoke.cpp ..\src\HAL\Bluetooth\BluetoothSystem.cpp ..\src\HAL\Bluetooth\BluetoothDiagnostics.cpp ..\src\HAL\Bluetooth\BT_Device.cpp ..\src\HAL\Bluetooth\csc.cpp ..\src\HAL\Bluetooth\cps.cpp ..\src\HAL\Bluetooth\hrm.cpp stubs\Arduino.cpp stubs\SdFat.cpp stubs\bluefruit.cpp -o build\BluetoothReconnect_smoke.exe
//   build\BluetoothReconnect_smoke.exe

#include "HAL/Bluetooth/BluetoothSystem.hpp"
#include "SdFat.h"

#include <cstdio>
#include <cstring>
#include <fstream>

extern const bool ENABLE_BLUETOOTH_DEBUG = false;
extern const bool ENABLE_BT_DIAG = false;

namespace {
constexpr uint16_t CSC_SERVICE_UUID = 0x1816;
constexpr uint16_t CSC_MEASUREMENT_UUID = 0x2A5B;

bool expect(bool condition, const char* message) {
    if (condition) return true;
    std::printf("FAIL: %s\n", message);
    return false;
}

void advertise(const uint8_t* mac) {
    ble_gap_evt_adv_report_t report = {};
    std::memcpy(report.peer_addr.addr, mac, sizeof(report.peer_addr.addr));
    report.uuids[0] = CSC_SERVICE_UUID;
    report.uuidCount = 1;
    Bluefruit.Scanner.simAdvertise(&report);
}

class HostStorage : public IStorage {
public:
    File32 openFile(const char* path, oflag_t mode) override {
        File32 file;
        file.open(path, mode);
        return file;
    }

    bool exists(const char* path) override {
        return SdFat32().exists(path);
    }

    bool remove(const char* path) override {
        return SdFat32().remove(path);
    }

    bool rename(const char* oldPath, const char* newPath) override {
        return SdFat32().rename(oldPath, newPath);
    }

    bool listFiles(const char*, StorageEntry*, uint8_t,
                   uint8_t& outCount) override {
        outCount = 0;
        return true;
    }
};
}

int main() {
    simSetMillis(1000);
    const uint8_t mac[6] = {1, 2, 3, 4, 5, 6};
    simSetSdRoot("build");
    {
        std::ofstream devices("build\\devices.txt", std::ios::trunc);
        devices << "{\"devices\":[{\"name\":\"CSC test\",\"type\":0,"
                   "\"MAC\":[1,2,3,4,5,6]}]}";
        if (!devices.good()) {
            std::printf("FAIL: could not write paired-device fixture\n");
            return 1;
        }
    }
    HostStorage storage;
    BluetoothSystem::init(&storage);
    BluetoothSystem::loadDevices();
    if (!expect(BluetoothSystem::devices().size() == 1,
                "paired CSC device was not loaded")) {
        return 1;
    }
    const BluetoothDevice paired = BluetoothSystem::devices()[0];
    const auto device = BT_Device::getDeviceWithMAC(paired.MAC);
    if (!expect(device != nullptr, "paired CSC device was not created")) return 1;

    BluetoothSystem::setMode(E_Type_BT_Mode::connect);
    BluetoothSystem::update();
    simSetGattDiscoveryAllowed(CSC_SERVICE_UUID, false);
    advertise(mac);
    BluetoothSystem::update();
    if (!expect(!device->ready() && device->retryCount() == 1,
                "missing CSC service did not schedule its first retry")) {
        return 1;
    }

    simAdvanceMillis(999);
    advertise(mac);
    if (!expect(Bluefruit.Central.connectCalls == 1,
                "connection retried before the initial backoff expired")) {
        return 1;
    }

    simAdvanceMillis(1);
    simSetGattDiscoveryAllowed(CSC_SERVICE_UUID, true);
    simSetGattDiscoveryAllowed(CSC_MEASUREMENT_UUID, false);
    advertise(mac);
    BluetoothSystem::update();
    if (!expect(!device->ready() && device->retryCount() == 2,
                "missing measurement characteristic did not retry")) {
        return 1;
    }

    simAdvanceMillis(1999);
    advertise(mac);
    if (!expect(Bluefruit.Central.connectCalls == 2,
                "second connection retried before its backoff expired")) {
        return 1;
    }

    simAdvanceMillis(1);
    simSetGattDiscoveryAllowed(CSC_MEASUREMENT_UUID, true);
    simSetGattNotifyAllowed(CSC_MEASUREMENT_UUID, false);
    advertise(mac);
    BluetoothSystem::update();
    if (!expect(!device->ready() && device->retryCount() == 3,
                "failed notification setup did not retry")) {
        return 1;
    }

    simAdvanceMillis(3999);
    advertise(mac);
    if (!expect(Bluefruit.Central.connectCalls == 3,
                "third connection retried before its backoff expired")) {
        return 1;
    }

    simAdvanceMillis(1);
    simSetGattNotifyAllowed(CSC_MEASUREMENT_UUID, true);
    advertise(mac);
    if (!expect(device->ready() && device->getConnHandle() !=
                    BLE_CONN_HANDLE_INVALID,
                "CSC device did not become ready after successful setup")) {
        return 1;
    }

    simAdvanceMillis(30000);
    device->updateConnectionHealth(millis());
    if (!expect(device->retryCount() == 0,
                "stable connection did not reset the retry backoff")) {
        return 1;
    }

    Bluefruit.disconnect(device->getConnHandle());
    BluetoothSystem::update();
    if (!expect(!device->ready() &&
                    device->getConnHandle() == BLE_CONN_HANDLE_INVALID &&
                    Bluefruit.Scanner.isRunning(),
                "disconnect did not clear readiness and restart scanning")) {
        return 1;
    }

    simAdvanceMillis(999);
    advertise(mac);
    if (!expect(Bluefruit.Central.connectCalls == 4,
                "reconnect was attempted before the backoff expired")) {
        return 1;
    }
    simAdvanceMillis(1);
    advertise(mac);
    if (!expect(device->ready() && Bluefruit.Central.connectCalls == 5,
                "device did not reconnect after the backoff")) {
        return 1;
    }

    Bluefruit.disconnect(device->getConnHandle());
    BluetoothSystem::update();
    simAdvanceMillis(2000);
    Bluefruit.Central.invokeConnectCallback = false;
    advertise(mac);
    if (!expect(device->connectionAttemptInProgress() &&
                    !Bluefruit.Scanner.isRunning(),
                "accepted connection request did not enter pending state")) {
        return 1;
    }
    simAdvanceMillis(10000);
    BluetoothSystem::update();
    if (!expect(!device->connectionAttemptInProgress() &&
                    Bluefruit.Scanner.isRunning(),
                "stalled connection attempt did not expire and resume scanning")) {
        return 1;
    }

    std::remove("build\\devices.txt");
    std::printf("PASS: CSC setup failures back off, then reconnect cleanly\n");
    return 0;
}
