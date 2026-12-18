#ifndef DPS_RAW_CAPTURE_H
#define DPS_RAW_CAPTURE_H

#include <Dps3xx.h>

#include "SensorData.hpp"

#if defined(OBIKE_SIMULATOR)

class DpsRawCapture : public Dps3xx {
public:
    int16_t getContResultsWithRaw(float* tempBuffer, uint8_t& tempCount,
                                  float* pressureBuffer, uint8_t& pressureCount,
                                  dps_raw_sample*, uint8_t& rawCount) {
        rawCount = 0;
        return getContResults(tempBuffer, tempCount,
                              pressureBuffer, pressureCount);
    }
};

#else

class DpsRawCapture : public Dps3xx {
public:
    int16_t getContResultsWithRaw(float* tempBuffer, uint8_t& tempCount,
                                  float* pressureBuffer, uint8_t& pressureCount,
                                  dps_raw_sample* rawSamples, uint8_t& rawCount) {
        if (m_initFail) return DPS__FAIL_INIT_FAILED;
        if (!(m_opMode & 0x04)) return DPS__FAIL_TOOBUSY;
        if (!tempBuffer || !pressureBuffer || !rawSamples)
            return DPS__FAIL_UNKNOWN;

        tempCount = 0;
        pressureCount = 0;
        rawCount = 0;

        while (true) {
            const int16_t fifoEmpty =
                readByteBitfield(dps3xx::registers[dps3xx::FIFO_EMPTY]);
            if (fifoEmpty < 0) return DPS__FAIL_UNKNOWN;
            if (fifoEmpty != 0) break;

            int32_t rawValue = 0;
            const int16_t type = getFIFOvalue(&rawValue);
            if (type < 0) return DPS__FAIL_UNKNOWN;

            if (type == 0 && tempCount < DPS__FIFO_SIZE) {
                _lastTemperatureRaw = rawValue;
                _lastTemperatureC = calcTemp(rawValue);
                _hasRawTemperature = true;
                tempBuffer[tempCount++] = _lastTemperatureC;
            } else if (type == 1 && pressureCount < DPS__FIFO_SIZE) {
                const float pressurePa = calcPressure(rawValue);
                pressureBuffer[pressureCount++] = pressurePa;

                if (rawCount < DPS__FIFO_SIZE) {
                    dps_raw_sample& sample = rawSamples[rawCount++];
                    sample.rawPressure = rawValue;
                    sample.rawTemperature = _lastTemperatureRaw;
                    sample.pressurePa = pressurePa;
                    sample.temperatureC = _lastTemperatureC;
                    sample.temperatureRawValid = _hasRawTemperature;
                }
            }
        }

        return DPS__SUCCEEDED;
    }

private:
    int32_t _lastTemperatureRaw = 0;
    float _lastTemperatureC = 0.0f;
    bool _hasRawTemperature = false;
};

#endif

#endif
