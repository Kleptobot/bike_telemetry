// Standalone smoke test for failure-safe paired-device saving. Build and run
// from sim/:
//   g++ -std=gnu++17 -I stubs -I ..\src -I ..\.pio\libdeps\seeed-xiao-afruitnrf52-nrf52840-sense\ArduinoJson\src tests\BluetoothDeviceSave_smoke.cpp ..\src\HAL\Bluetooth\BluetoothSystem.cpp ..\src\HAL\Bluetooth\BluetoothDiagnostics.cpp ..\src\HAL\Bluetooth\BT_Device.cpp ..\src\HAL\Bluetooth\csc.cpp ..\src\HAL\Bluetooth\cps.cpp ..\src\HAL\Bluetooth\hrm.cpp stubs\Arduino.cpp stubs\SdFat.cpp stubs\bluefruit.cpp -o build\BluetoothDeviceSave_smoke.exe
//   build\BluetoothDeviceSave_smoke.exe

#include "HAL/Bluetooth/BluetoothSystem.hpp"
#include "SdFat.h"

#include <cstdio>
#include <fstream>
#include <string>

extern const bool ENABLE_BLUETOOTH_DEBUG = false;
extern const bool ENABLE_BT_DIAG = false;

class HostStorage : public IStorage {
public:
    bool failInstall = false;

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
        if (failInstall && std::string(oldPath) == "/devices.txt.tmp" &&
            std::string(newPath) == "/devices.txt") {
            return false;
        }
        return SdFat32().rename(oldPath, newPath);
    }

    bool listFiles(const char*, StorageEntry*, uint8_t,
                   uint8_t& outCount) override {
        outCount = 0;
        return true;
    }
};

static std::string readFile(HostStorage& storage, const char* path) {
    File32 file = storage.openFile(path, FILE_READ);
    if (!file) return {};

    std::string contents;
    while (file.available() > 0) {
        const int c = file.read();
        if (c < 0) break;
        contents.push_back(static_cast<char>(c));
    }
    file.close();
    return contents;
}

static constexpr size_t DEVICE_COUNT = 48;

static bool writeFixture(const char* path) {
    std::ofstream file(simSdHostPath(path), std::ios::trunc);
    file << "{\"devices\":[";
    for (size_t i = 0; i < DEVICE_COUNT; ++i) {
        if (i > 0) file << ",";
        file << "{\"name\":\"Cadence " << i
             << "\",\"type\":0,\"MAC\":[" << (i & 0xFF)
             << "," << ((i >> 8) & 0xFF) << ",3,4,5,6]}";
    }
    file << "]}";
    return file.good();
}

int main() {
    simSetSdRoot("build");
    HostStorage storage;
    const char* path = "/devices.txt";
    const char* tempPath = "/devices.txt.tmp";
    const char* backupPath = "/devices.txt.bak";
    if (storage.exists(path)) storage.remove(path);
    if (storage.exists(tempPath)) storage.remove(tempPath);
    if (storage.exists(backupPath)) storage.remove(backupPath);

    if (!writeFixture(path)) {
        std::printf("FAIL: could not write initial devices fixture\n");
        return 1;
    }

    BluetoothSystem::init(&storage);
    BluetoothSystem::loadDevices();
    const std::string original = readFile(storage, path);
    if (original.empty() || BluetoothSystem::devices().size() != DEVICE_COUNT) {
        std::printf("FAIL: initial paired-device file did not load\n");
        return 1;
    }

    simSetFileWriteFailure(true);
    BluetoothSystem::saveDevices();
    simSetFileWriteFailure(false);
    if (readFile(storage, path) != original) {
        std::printf("FAIL: failed device write changed the previous file\n");
        return 1;
    }

    BluetoothSystem::saveDevices();
    const std::string saved = readFile(storage, path);
    JsonDocument document;
    if (saved.empty() || deserializeJson(document, saved.c_str()) ||
        document["devices"].size() != DEVICE_COUNT ||
        document["devices"][0]["name"] != "Cadence 0" ||
        document["devices"][DEVICE_COUNT - 1]["name"] != "Cadence 47" ||
        storage.exists(tempPath) || storage.exists(backupPath)) {
        std::printf("FAIL: successful save did not install a complete devices file\n");
        return 1;
    }

    storage.failInstall = true;
    BluetoothSystem::saveDevices();
    storage.failInstall = false;
    if (readFile(storage, path) != saved || storage.exists(tempPath) ||
        storage.exists(backupPath)) {
        std::printf("FAIL: failed replacement did not restore the previous devices file\n");
        return 1;
    }

    if (!storage.rename(path, backupPath)) {
        std::printf("FAIL: could not prepare interrupted-save recovery fixture\n");
        return 1;
    }
    BluetoothSystem::loadDevices();
    if (!storage.exists(path) || storage.exists(backupPath) ||
        readFile(storage, path) != saved) {
        std::printf("FAIL: load did not recover the previous file from backup\n");
        return 1;
    }

    storage.remove(path);
    if (storage.exists(tempPath)) storage.remove(tempPath);
    if (storage.exists(backupPath)) storage.remove(backupPath);
    std::printf("PASS: failed writes preserve paired devices and interrupted saves recover\n");
    return 0;
}
