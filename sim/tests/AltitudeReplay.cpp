// Offline replay of a ride CSV through the production FusionEngine.
// Build from sim/ with:
//   g++ -std=gnu++17 -I stubs -I ..\src tests\AltitudeReplay.cpp ..\src\Fusion\Fusion.cpp ..\src\Fusion\AltitudeFusion.cpp ..\src\Fusion\FitnessFusion.cpp stubs\Arduino.cpp -o build\AltitudeReplay.exe
// Run with:
//   build\AltitudeReplay.exe D:\path\ride.csv build\altitude-replay.csv [D:\path\imu_trace.csv]
//
// The ride CSV is sampled at about 1 Hz. A paired IMU trace supplies the
// original 10 Hz samples; without one, this replays barometer/GPS only.

#include "Fusion/Fusion.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

struct CsvTable {
    std::unordered_map<std::string, size_t> columns;
    std::vector<std::vector<std::string>> rows;
};

struct RideRow {
    uint64_t utcMs = 0;
    bool gpsFix = false;
    double gpsAltM = 0.0;
    double gpsSpeedKmh = 0.0;
    double gpsCourseDeg = 0.0;
    uint8_t gpsSats = 0;
    double gpsHdop = 0.0;
    bool locationValid = false;
    double latitude = 0.0;
    double longitude = 0.0;
    bool pressureValid = false;
    float pressurePa = 0.0f;
    bool temperatureValid = false;
    float temperatureC = 0.0f;
    float loggedAltitudeM = 0.0f;
    float loggedVarioMs = 0.0f;
    float loggedP0Pa = 0.0f;
    float loggedBaroAltitudeM = 0.0f;
};

struct ImuRow {
    uint64_t utcMs = 0;
    uint32_t uptimeMs = 0;
    uint16_t seq = 0;
    uint16_t dtMs = 0;
    imu_data sample{};
};

uint64_t daysFromCivil(int year, unsigned month, unsigned day) {
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yearOfEra = static_cast<unsigned>(year - era * 400);
    const unsigned adjustedMonth = static_cast<unsigned>(
        static_cast<int>(month) + (month > 2 ? -3 : 9));
    const unsigned dayOfYear = (153 * adjustedMonth + 2) / 5 + day - 1;
    const unsigned dayOfEra =
        yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
    return static_cast<uint64_t>(era * 146097 + static_cast<int>(dayOfEra) - 719468);
}

uint64_t parseUtcMs(const std::string& value) {
    if (value.size() < 19)
        throw std::runtime_error("invalid ISO timestamp: " + value);

    int year, month, day, hour, minute, second;
    if (std::sscanf(value.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d",
                    &year, &month, &day, &hour, &minute, &second) != 6) {
        throw std::runtime_error("invalid ISO timestamp: " + value);
    }

    // CSVLogger serializes timeData's UTC clock fields and then appends the
    // configured local offset. The suffix is therefore metadata here, not an
    // offset to apply; IMU trace timestamps use the same RTC UTC clock.
    if (value.size() > 19 && value[19] != 'Z') {
        const char sign = value[19];
        int offsetHour, offsetMinute;
        if ((sign != '+' && sign != '-') ||
            std::sscanf(value.c_str() + 20, "%2d:%2d",
                        &offsetHour, &offsetMinute) != 2) {
            throw std::runtime_error("invalid ISO timezone: " + value);
        }
        if (offsetHour > 13 || offsetMinute > 59)
            throw std::runtime_error("out-of-range ISO timezone: " + value);
    }

    const uint64_t localSeconds =
        daysFromCivil(year, static_cast<unsigned>(month), static_cast<unsigned>(day))
            * 86400u
        + static_cast<uint64_t>(hour * 3600 + minute * 60 + second);
    return localSeconds * 1000u;
}

std::vector<std::string> splitCsv(const std::string& line) {
    std::vector<std::string> fields;
    size_t begin = 0;
    while (true) {
        const size_t comma = line.find(',', begin);
        fields.push_back(line.substr(begin, comma == std::string::npos
                                                ? std::string::npos
                                                : comma - begin));
        if (comma == std::string::npos) break;
        begin = comma + 1;
    }
    return fields;
}

CsvTable readCsv(const std::string& path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open input: " + path);

    CsvTable table;
    std::string line;
    if (!std::getline(input, line))
        throw std::runtime_error("empty CSV: " + path);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const std::vector<std::string> header = splitCsv(line);
    for (size_t i = 0; i < header.size(); ++i)
        table.columns.emplace(header[i], i);

    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        table.rows.push_back(splitCsv(line));
    }
    if (input.bad()) throw std::runtime_error("failed reading CSV: " + path);
    return table;
}

size_t column(const CsvTable& table, const char* name) {
    const auto found = table.columns.find(name);
    if (found == table.columns.end())
        throw std::runtime_error(std::string("missing CSV column: ") + name);
    return found->second;
}

const std::string& cell(const CsvTable& table,
                        const std::vector<std::string>& row,
                        const char* name) {
    const size_t index = column(table, name);
    if (index >= row.size())
        throw std::runtime_error(std::string("short CSV row at column: ") + name);
    return row[index];
}

double number(const CsvTable& table, const std::vector<std::string>& row,
              const char* name) {
    const std::string& text = cell(table, row, name);
    if (text.empty())
        throw std::runtime_error(std::string("empty numeric value in ") + name);
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || *end != '\0' || !std::isfinite(value))
        throw std::runtime_error(std::string("invalid numeric value in ") + name
                                 + ": " + text);
    return value;
}

bool flag(const CsvTable& table, const std::vector<std::string>& row,
          const char* name) {
    return number(table, row, name) != 0.0;
}

template <typename T>
T checkedInteger(double value, const char* name) {
    if (value < 0.0 || value > static_cast<double>(std::numeric_limits<T>::max()) ||
        std::floor(value) != value)
        throw std::runtime_error(std::string("out-of-range value in ") + name);
    return static_cast<T>(value);
}

std::vector<RideRow> readRideRows(const std::string& path) {
    const CsvTable table = readCsv(path);
    const char* required[] = {
        "time", "gpsvalid", "gpsaltitude", "gpsspeed", "gpscourse",
        "gpssats", "gpshdop", "locationvalid", "latitude", "longitude",
        "baropressurepa", "baropressurevalid", "barotemperaturec",
        "barotemperaturevalid", "altitude", "vario", "barop0pa", "baroalt"
    };
    for (const char* name : required) (void)column(table, name);

    std::vector<RideRow> rows;
    rows.reserve(table.rows.size());
    uint64_t previousUtcMs = 0;
    for (const auto& source : table.rows) {
        RideRow row;
        row.utcMs = parseUtcMs(cell(table, source, "time"));
        if (!rows.empty() && row.utcMs < previousUtcMs)
            throw std::runtime_error("ride CSV timestamps are not ordered");
        previousUtcMs = row.utcMs;
        row.gpsFix = flag(table, source, "gpsvalid");
        row.gpsAltM = number(table, source, "gpsaltitude");
        row.gpsSpeedKmh = number(table, source, "gpsspeed");
        row.gpsCourseDeg = number(table, source, "gpscourse");
        row.gpsSats = checkedInteger<uint8_t>(number(table, source, "gpssats"), "gpssats");
        row.gpsHdop = number(table, source, "gpshdop");
        row.locationValid = flag(table, source, "locationvalid");
        row.latitude = number(table, source, "latitude");
        row.longitude = number(table, source, "longitude");
        row.pressureValid = flag(table, source, "baropressurevalid");
        row.pressurePa = static_cast<float>(number(table, source, "baropressurepa"));
        row.temperatureValid = flag(table, source, "barotemperaturevalid");
        row.temperatureC = static_cast<float>(number(table, source, "barotemperaturec"));
        row.loggedAltitudeM = static_cast<float>(number(table, source, "altitude"));
        row.loggedVarioMs = static_cast<float>(number(table, source, "vario"));
        row.loggedP0Pa = static_cast<float>(number(table, source, "barop0pa"));
        row.loggedBaroAltitudeM = static_cast<float>(number(table, source, "baroalt"));
        rows.push_back(row);
    }
    if (rows.empty()) throw std::runtime_error("ride CSV contains no trackpoints");
    return rows;
}

std::vector<ImuRow> readImuRows(const std::string& path) {
    const CsvTable table = readCsv(path);
    const char* required[] = {
        "uptime_ms", "utc_seconds", "utc_millis", "seq", "dt_ms",
        "accel_x_g", "accel_y_g", "accel_z_g",
        "gyro_x_dps", "gyro_y_dps", "gyro_z_dps"
    };
    for (const char* name : required) (void)column(table, name);

    std::vector<ImuRow> rows;
    rows.reserve(table.rows.size());
    size_t unanchoredRows = 0;
    for (const auto& source : table.rows) {
        ImuRow row;
        const uint32_t seconds =
            checkedInteger<uint32_t>(number(table, source, "utc_seconds"),
                                     "utc_seconds");
        const uint16_t millis =
            checkedInteger<uint16_t>(number(table, source, "utc_millis"),
                                     "utc_millis");
        if (seconds == 0) {
            ++unanchoredRows;
            continue;
        }
        if (millis > 999)
            throw std::runtime_error("IMU trace has an invalid UTC timestamp");
        row.utcMs = seconds * 1000u + millis;
        row.uptimeMs = checkedInteger<uint32_t>(number(table, source, "uptime_ms"),
                                                "uptime_ms");
        row.seq = checkedInteger<uint16_t>(number(table, source, "seq"), "seq");
        row.dtMs = checkedInteger<uint16_t>(number(table, source, "dt_ms"), "dt_ms");
        row.sample.f32_acc_x = static_cast<float>(number(table, source, "accel_x_g"));
        row.sample.f32_acc_y = static_cast<float>(number(table, source, "accel_y_g"));
        row.sample.f32_acc_z = static_cast<float>(number(table, source, "accel_z_g"));
        row.sample.f32_gyro_x = static_cast<float>(number(table, source, "gyro_x_dps"));
        row.sample.f32_gyro_y = static_cast<float>(number(table, source, "gyro_y_dps"));
        row.sample.f32_gyro_z = static_cast<float>(number(table, source, "gyro_z_dps"));
        rows.push_back(row);
    }
    if (rows.empty()) throw std::runtime_error("IMU trace contains no samples");
    if (unanchoredRows > 0) {
        std::cerr << "warning: skipped " << unanchoredRows
                  << " IMU samples without a valid UTC anchor\n";
    }
    std::stable_sort(rows.begin(), rows.end(),
                     [](const ImuRow& lhs, const ImuRow& rhs) {
                         return lhs.utcMs < rhs.utcMs;
                     });
    return rows;
}

uint16_t observedInterval(uint32_t nowMs, uint32_t previousMs, bool hasPrevious) {
    if (!hasPrevious || nowMs <= previousMs) return 0;
    return static_cast<uint16_t>(
        std::min<uint32_t>(nowMs - previousMs, 65000u));
}

void applyRideRow(MeasurementFrame& frame, const RideRow& row,
                  uint32_t relativeMs, uint32_t rtcDtMs,
                  uint16_t& pressureSeq, uint16_t& gpsAltSeq,
                  uint16_t& gpsPosSeq, uint16_t& gpsSpeedSeq,
                  uint16_t& gpsCourseSeq, uint16_t& gpsHdopSeq,
                  uint16_t& gpsSatsSeq, uint32_t& lastPressureMs,
                  bool& hasPressure, uint32_t& lastGpsMs, bool& hasGps) {
    frame.tickStartMs = relativeMs;
    fillSample(frame.rtcNow, static_cast<time_t>(row.utcMs / 1000u), true,
               relativeMs, static_cast<uint16_t>(frame.rtcNow.seq + 1), rtcDtMs);

    const uint16_t pressureDt =
        observedInterval(relativeMs, lastPressureMs, hasPressure);
    if (row.pressureValid) {
        ++pressureSeq;
        lastPressureMs = relativeMs;
        hasPressure = true;
    }
    fillSample(frame.baroPressurePa, row.pressurePa, row.pressureValid,
               relativeMs, pressureSeq, pressureDt);
    fillSample(frame.baroTempC, row.temperatureC, row.temperatureValid,
               relativeMs, pressureSeq, pressureDt);

    const uint16_t gpsDt = observedInterval(relativeMs, lastGpsMs, hasGps);
    if (row.gpsFix) {
        ++gpsAltSeq;
        ++gpsSpeedSeq;
        ++gpsCourseSeq;
        ++gpsHdopSeq;
        ++gpsSatsSeq;
        lastGpsMs = relativeMs;
        hasGps = true;
    }
    fillSample(frame.gpsAltM, row.gpsAltM, row.gpsFix, relativeMs,
               gpsAltSeq, gpsDt);
    fillSample(frame.gpsSpeedKmh, row.gpsSpeedKmh, row.gpsFix, relativeMs,
               gpsSpeedSeq, gpsDt);
    fillSample(frame.gpsCourseDeg, row.gpsCourseDeg, row.gpsFix, relativeMs,
               gpsCourseSeq, gpsDt);
    fillSample(frame.gpsHdop, row.gpsHdop, row.gpsFix, relativeMs,
               gpsHdopSeq, gpsDt);
    fillSample(frame.gpsSatsUsed, row.gpsSats, row.gpsFix, relativeMs,
               gpsSatsSeq, gpsDt);

    frame.gpsPos.lat = row.latitude;
    frame.gpsPos.lng = row.longitude;
    frame.gpsPos.valid = row.locationValid;
    frame.gpsPos.tsMs = relativeMs;
    frame.gpsPos.seq = row.locationValid ? ++gpsPosSeq : gpsPosSeq;
    frame.gpsPos.dtMs = gpsDt;
}

void applyImuRow(MeasurementFrame& frame, const ImuRow& row,
                 uint64_t rideStartUtcMs) {
    const uint32_t relativeMs = row.utcMs >= rideStartUtcMs
        ? static_cast<uint32_t>(row.utcMs - rideStartUtcMs) : 0;
    fillSample(frame.imu, row.sample, true, relativeMs, row.seq, row.dtMs);
}

void writeOutputHeader(std::ofstream& output) {
    output << "time,logged_altitude,logged_vario,logged_barop0pa,logged_baroalt,"
              "replay_altitude,replay_vario,replay_barop0pa,replay_baroalt,"
              "replay_altitude_valid,replay_vario_valid,imu_trace_present\n";
}

void writeOutputRow(std::ofstream& output, const RideRow& row,
                    const DerivedChannels& derived, bool hasImuTrace) {
    output << std::fixed << std::setprecision(3)
           << row.utcMs << ','
           << row.loggedAltitudeM << ','
           << row.loggedVarioMs << ','
           << row.loggedP0Pa << ','
           << row.loggedBaroAltitudeM << ','
           << derived.altitudeM << ','
           << derived.varioMs << ','
           << derived.baroSeaLevelPressurePa << ','
           << derived.baroAltitudeM << ','
           << (derived.altitudeValid ? 1 : 0) << ','
           << (derived.varioValid ? 1 : 0) << ','
           << (hasImuTrace ? 1 : 0) << '\n';
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3 && argc != 4) {
        std::cerr << "usage: AltitudeReplay <ride.csv> <output.csv> [imu_trace.csv]\n";
        return 2;
    }

    try {
        const std::vector<RideRow> ride = readRideRows(argv[1]);
        const bool hasImuTrace = argc == 4;
        const std::vector<ImuRow> imu =
            hasImuTrace ? readImuRows(argv[3]) : std::vector<ImuRow>{};

        std::ofstream output(argv[2], std::ios::trunc);
        if (!output) throw std::runtime_error(std::string("cannot open output: ") + argv[2]);
        writeOutputHeader(output);

        FusionEngine fusion;
        MeasurementFrame frame{};
        const FitnessProfile profile{};
        const uint64_t rideStartUtcMs = ride.front().utcMs;
        size_t rideIndex = 0;
        size_t imuIndex = 0;
        uint16_t pressureSeq = 0, gpsAltSeq = 0, gpsPosSeq = 0;
        uint16_t gpsSpeedSeq = 0, gpsCourseSeq = 0, gpsHdopSeq = 0, gpsSatsSeq = 0;
        uint32_t lastPressureMs = 0, lastGpsMs = 0;
        bool hasPressure = false, hasGps = false;
        uint64_t previousRideUtcMs = rideStartUtcMs;

        while (rideIndex < ride.size() || imuIndex < imu.size()) {
            const bool processImu =
                imuIndex < imu.size() &&
                (rideIndex >= ride.size() ||
                 imu[imuIndex].utcMs <= ride[rideIndex].utcMs);

            if (processImu) {
                if (imu[imuIndex].utcMs >= rideStartUtcMs) {
                    applyImuRow(frame, imu[imuIndex], rideStartUtcMs);
                    fusion.update(frame, 0, profile);
                }
                ++imuIndex;
                continue;
            }

            const RideRow& row = ride[rideIndex];
            const uint64_t elapsed = row.utcMs - rideStartUtcMs;
            const uint32_t relativeMs = static_cast<uint32_t>(elapsed);
            const uint64_t delta = row.utcMs - previousRideUtcMs;
            const uint32_t rtcDtMs = static_cast<uint32_t>(
                std::min<uint64_t>(delta, 65000u));
            applyRideRow(frame, row, relativeMs, rtcDtMs, pressureSeq,
                         gpsAltSeq, gpsPosSeq, gpsSpeedSeq, gpsCourseSeq,
                         gpsHdopSeq, gpsSatsSeq, lastPressureMs, hasPressure,
                         lastGpsMs, hasGps);
            fusion.update(frame, 0, profile);
            writeOutputRow(output, row, fusion.out(), hasImuTrace);
            previousRideUtcMs = row.utcMs;
            ++rideIndex;
        }

        output.flush();
        if (!output) throw std::runtime_error("failed writing replay output");
        std::cout << "replayed " << ride.size() << " ride rows";
        if (hasImuTrace) std::cout << " and " << imu.size() << " IMU samples";
        else std::cout << " without a paired 10 Hz IMU trace";
        std::cout << " to " << argv[2] << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "AltitudeReplay: " << error.what() << '\n';
        return 1;
    }
}
