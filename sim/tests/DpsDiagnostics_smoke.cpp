// Standalone smoke test for the bounded DPS raw trace logger. Build and run
// from sim/:
//   g++ -std=gnu++17 -I stubs -I ..\src tests\DpsDiagnostics_smoke.cpp ..\src\HAL\DpsDiagnostics.cpp stubs\Arduino.cpp stubs\SdFat.cpp -o build\DpsDiagnostics_smoke.exe
//   build\DpsDiagnostics_smoke.exe

#include "HAL/DpsDiagnostics.hpp"
#include "DebugConfig.hpp"
#include "SdFat.h"

#include <cstdio>
#include <fstream>
#include <string>

const bool ENABLE_DPS_TRACE = true;

namespace {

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

} // namespace

int main() {
    constexpr const char* SD_ROOT = "build/dps_trace_smoke_card";
    constexpr const char* HOST_TRACE_PATH =
        "build/dps_trace_smoke_card/dps_trace.csv";

    simSetSdRoot(SD_ROOT);
    SdFat32 card;
    if (!card.begin()) {
        std::printf("FAIL: could not create test SD root\n");
        return 1;
    }
    if (card.exists("/dps_trace.csv") && !card.remove("/dps_trace.csv")) {
        std::printf("FAIL: could not clear prior test trace\n");
        return 1;
    }

    HostStorage storage;
    DpsDiagnostics logger;
    logger.init(&storage);

    dps_raw_sample sample{};
    sample.rawPressure = -123456;
    sample.rawTemperature = 654321;
    sample.pressurePa = 101234.5f;
    sample.temperatureC = 28.125f;
    sample.temperatureRawValid = true;
    logger.recordFromSensor(sample, 1200, 7, 0, 1);
    sample.temperatureRawValid = false;
    logger.recordFromSensor(sample, 1450, 7, 1, 2);
    logger.update(1500);
    logger.close();

    std::ifstream trace(HOST_TRACE_PATH);
    if (!trace) {
        std::printf("FAIL: logger did not create its trace file\n");
        return 1;
    }

    std::string line;
    if (!std::getline(trace, line) ||
        line != "uptime_ms,batch_seq,batch_index,batch_count,"
                "raw_pressure,raw_temperature,temp_raw_valid,"
                "library_pressure_pa,library_temperature_c") {
        std::printf("FAIL: trace header is missing or malformed\n");
        return 1;
    }

    if (!std::getline(trace, line) ||
        line != "1200,7,0,1,-123456,654321,1,101234.500000,28.125000") {
        std::printf("FAIL: raw and compensated values were not serialized\n");
        return 1;
    }

    if (!std::getline(trace, line) ||
        line != "1450,7,1,2,-123456,,0,101234.500000,28.125000") {
        std::printf("FAIL: missing raw temperature was not marked clearly\n");
        return 1;
    }

    if (std::getline(trace, line)) {
        std::printf("FAIL: trace contains unexpected extra rows\n");
        return 1;
    }

    std::printf("PASS: DPS trace wrote raw and compensated samples\n");
    return 0;
}
