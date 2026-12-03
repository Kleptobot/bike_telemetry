// Standalone smoke test for queued Bluetooth diagnostic events. Build and run
// from sim/:
//   g++ -std=gnu++17 -I stubs -I ..\src tests\BluetoothDiagnostics_smoke.cpp ..\src\HAL\Bluetooth\BluetoothDiagnostics.cpp stubs\Arduino.cpp stubs\SdFat.cpp -o build\BluetoothDiagnostics_smoke.exe
//   build\BluetoothDiagnostics_smoke.exe

#include "HAL/Bluetooth/BluetoothDiagnostics.hpp"
#include "SdFat.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

extern const bool ENABLE_BT_DIAG = true;
void simSetMillis(uint32_t ms);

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

int main() {
    simSetSdRoot("build");
    std::remove("build\\bt_diag.csv");
    std::remove("build\\bt_diag.old.csv");

    HostStorage storage;
    BluetoothDiagnostics::init(&storage);
    const MacAddress sensor(1, 2, 3, 4, 5, 6);
    BluetoothDiagnostics::recordFromBle(
        BluetoothDiagCode::ConnectAttempt, sensor, 0, 7, 1, 1, 0);
    BluetoothDiagnostics::update(millis());
    simSetMillis(millis() + 10000);
    BluetoothDiagnostics::update(millis());

    for (uint8_t i = 0; i < 40; ++i) {
        BluetoothDiagnostics::recordFromBle(
            BluetoothDiagCode::Advertisement, sensor, 0, 7,
            static_cast<uint8_t>(-80), i, 0);
    }
    BluetoothDiagnostics::update(millis());
    BluetoothDiagnostics::recordFromMain(
        BluetoothDiagCode::SystemState, MacAddress(), 0xFF, 0xFFFF,
        2, 1, 0);
    BluetoothDiagnostics::update(millis());
    BluetoothDiagnostics::pause();
    BluetoothDiagnostics::recordFromMain(
        BluetoothDiagCode::Mode, MacAddress(), 0xFF, 0xFFFF, 3, 0, 0);
    BluetoothDiagnostics::recordFromBle(
        BluetoothDiagCode::CscMalformed, sensor, 0, 7, 0, 0, 1);
    BluetoothDiagnostics::update(millis());
    BluetoothDiagnostics::resume();
    BluetoothDiagnostics::recordFromMain(
        BluetoothDiagCode::SystemState, MacAddress(), 0xFF, 0xFFFF,
        4, 1, 0);
    BluetoothDiagnostics::recordFromBle(
        BluetoothDiagCode::RetryScheduled, sensor, 0, 7, 2, 4000, 0);
    BluetoothDiagnostics::recordFromBle(
        BluetoothDiagCode::SetupReady, sensor, 0, 7);
    BluetoothDiagnostics::update(millis());
    BluetoothDiagnostics::close();

    std::ifstream file("build\\bt_diag.csv");
    const std::string output((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
    if (output.find("uptime_ms,event,device,address_suffix,conn_handle") ==
            std::string::npos ||
        output.find("ADVERTISEMENT,CSC,04:05:06,7,-80,0,0") ==
            std::string::npos ||
        output.find("CONNECT_TIMEOUT,CSC,04:05:06,7,10000,0,0") ==
            std::string::npos ||
        output.find("QUEUE_DROPS,,,65535,9,0,0") == std::string::npos ||
        output.find("SYSTEM_STATE,,,65535,2,1,0") == std::string::npos ||
        output.find("SYSTEM_STATE,,,65535,4,1,0") == std::string::npos ||
        output.find("RETRY_SCHEDULED,CSC,04:05:06,7,2,4000,0") ==
            std::string::npos ||
        output.find("SETUP_READY,CSC,04:05:06,7,0,0,0") ==
            std::string::npos ||
        output.find("MODE,,,65535,3,0,0") != std::string::npos ||
        output.find("CSC_MALFORMED,CSC,04:05:06,7,0,0,1") !=
            std::string::npos) {
        std::printf("FAIL: diagnostic events or overflow summary were not written\n");
        std::remove("build\\bt_diag.csv");
        return 1;
    }

    std::remove("build\\bt_diag.csv");
    std::printf("PASS: BLE events, main-loop events, and queue drops reach the SD log\n");
    return 0;
}
