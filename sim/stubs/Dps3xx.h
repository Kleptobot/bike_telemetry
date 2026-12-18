#ifndef DPS3XX_H_STUB
#define DPS3XX_H_STUB
#include "Arduino.h"
#include "Wire.h"

// Mirrors the real library's util/dps_config.h -- Sensors.cpp sizes its
// buffers with it, matching what getContResults() may legally write.
#define DPS__FIFO_SIZE 32
#define DPS__SUCCEEDED 0
#define DPS__FAIL_INIT_FAILED -2

class Dps3xx {
public:
    void begin(TwoWire&) {}
    uint8_t getProductId() { return 0x10; }
    uint8_t getRevisionId() { return 0x01; }
    int16_t startMeasureBothCont(int16_t, int16_t, int16_t, int16_t) { return 0; }
    int16_t getContResults(float* temp, uint8_t& tempCount, float* prs, uint8_t& prsCount);
};

void simSetDpsResultCounts(uint8_t temperatureCount, uint8_t pressureCount,
                           int16_t resultCode);
void simSetPressurePa(float pa);
void simSetBaroTempC(float c);
#endif
