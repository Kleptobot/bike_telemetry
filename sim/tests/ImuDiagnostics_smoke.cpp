// Standalone smoke test for the bounded IMU trace logger. Build and run from
// sim/:
//   g++ -std=gnu++17 -I stubs -I ..\src tests\ImuDiagnostics_smoke.cpp ..\src\HAL\ImuDiagnostics.cpp stubs\Arduino.cpp stubs\SdFat.cpp -o build\ImuDiagnostics_smoke.exe
//   build\ImuDiagnostics_smoke.exe

#include "HAL/ImuDiagnostics.hpp"
#include "DebugConfig.hpp"
#include "SdFat.h"

#include <cstdio>
#include <fstream>
#include <string>

const bool ENABLE_IMU_TRACE = true;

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
    constexpr const char* SD_ROOT = "build/imu_trace_smoke_card";
    constexpr const char* TRACE_PATH = "/imu_trace.csv";
    constexpr const char* HOST_TRACE_PATH =
        "build/imu_trace_smoke_card/imu_trace.csv";

    simSetSdRoot(SD_ROOT);
    SdFat32 card;
    if (!card.begin()) {
        std::printf("FAIL: could not create test SD root\n");
        return 1;
    }
    if (card.exists(TRACE_PATH) && !card.remove(TRACE_PATH)) {
        std::printf("FAIL: could not clear prior test trace\n");
        return 1;
    }

    HostStorage storage;
    ImuDiagnostics logger;
    logger.init(&storage);

    imu_data sample{};
    sample.f32_acc_x = 0.125f;
    sample.f32_acc_y = -0.25f;
    sample.f32_acc_z = 0.98f;
    sample.f32_gyro_x = 1.5f;
    sample.f32_gyro_y = -2.5f;
    sample.f32_gyro_z = 3.5f;
    logger.recordFromSensor(sample, 100, 1797356774100ull, 1, 0);
    logger.recordFromSensor(sample, 200, 1797356774200ull, 2, 100);
    logger.recordFromSensor(sample, 300, 1797356774300ull, 3, 100);
    logger.update(300);
    logger.close();

    std::ifstream trace(HOST_TRACE_PATH);
    if (!trace) {
        std::printf("FAIL: logger did not create its trace file\n");
        return 1;
    }

    std::string line;
    if (!std::getline(trace, line) ||
        line != "uptime_ms,utc_seconds,utc_millis,seq,dt_ms,"
                "accel_x_g,accel_y_g,accel_z_g,"
                "gyro_x_dps,gyro_y_dps,gyro_z_dps") {
        std::printf("FAIL: trace header is missing or malformed\n");
        return 1;
    }

    if (!std::getline(trace, line) ||
        line.find("100,1797356774,100,1,0,0.125000,-0.250000,0.980000,"
                  "1.500000,-2.500000,3.500000") != 0) {
        std::printf("FAIL: trace sample fields were not serialized correctly\n");
        return 1;
    }

    unsigned rows = 1;
    while (std::getline(trace, line)) ++rows;
    if (rows != 3) {
        std::printf("FAIL: expected 3 trace rows, got %u\n", rows);
        return 1;
    }

    std::printf("PASS: IMU trace logger wrote the header and 3 samples\n");
    return 0;
}
