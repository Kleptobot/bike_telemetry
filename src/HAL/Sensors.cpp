#include "Sensors.hpp"
#include <cmath>
#include <DebugConfig.hpp>
#include <Wire.h>

namespace {
    static constexpr uint8_t DPS_I2C_ADDRESS = 0x77;
    static constexpr uint8_t DPS_TMP_CFG_REG = 0x07;
    static constexpr uint8_t DPS_MEAS_CFG_REG = 0x08;
    static constexpr uint8_t DPS_CFG_REG = 0x09;
    static constexpr uint8_t DPS_COEF_BASE_REG = 0x10;
    static constexpr uint8_t DPS_COEF_SOURCE_REG = 0x28;
    static constexpr uint8_t DPS_COEF_LENGTH = 18;

    // DPS3xx specified operating range: 300 to 1200 hPa.
    static constexpr float DPS_MIN_PRESSURE_PA = 30000.0f;
    static constexpr float DPS_MAX_PRESSURE_PA = 120000.0f;

    bool readDpsRegisters(uint8_t startRegister, uint8_t* buffer,
                          uint8_t length) {
        Wire.beginTransmission(DPS_I2C_ADDRESS);
        if (Wire.write(startRegister) != 1) {
            Wire.endTransmission();
            return false;
        }
        if (Wire.endTransmission(false) != 0) {
            return false;
        }

        if (Wire.requestFrom(DPS_I2C_ADDRESS, static_cast<size_t>(length)) !=
            length) {
            while (Wire.available()) Wire.read();
            return false;
        }

        for (uint8_t i = 0; i < length; ++i) {
            const int value = Wire.read();
            if (value < 0) return false;
            buffer[i] = static_cast<uint8_t>(value);
        }
        return true;
    }

    void logDpsRegister(uint8_t address, const char* name) {
        uint8_t value = 0;
        if (!readDpsRegisters(address, &value, 1)) {
            Serial.printf("[DPS] read failed: %s (0x%02X)\n", name, address);
            return;
        }
        Serial.printf("[DPS] %s[0x%02X]=0x%02X\n", name, address, value);
    }

    void logDpsConfiguration() {
        logDpsRegister(DPS_TMP_CFG_REG, "TMP_CFG");
        logDpsRegister(DPS_COEF_SOURCE_REG, "COEF_SRCE");
        logDpsRegister(DPS_CFG_REG, "CFG_REG");
        logDpsRegister(DPS_MEAS_CFG_REG, "MEAS_CFG");

        uint8_t coefficients[DPS_COEF_LENGTH] = {};
        if (!readDpsRegisters(DPS_COEF_BASE_REG, coefficients,
                              DPS_COEF_LENGTH)) {
            Serial.println("[DPS] coefficient register read failed");
            return;
        }

        Serial.print("[DPS] coefficients 0x10-0x21:");
        for (uint8_t i = 0; i < DPS_COEF_LENGTH; ++i)
            Serial.printf(" %02X", coefficients[i]);
        Serial.println();
    }

    // Observed interval between consecutive accepted samples, clamped into
    // uint16 milliseconds. A 0 result means "not yet known" (first sample,
    // or a clock that has not advanced since the previous one).
    inline uint16_t observedDt(uint32_t nowMs, uint32_t prevMs) {
        if (prevMs == 0 || nowMs <= prevMs) return 0;
        const uint32_t dt = nowMs - prevMs;
        return dt > 65000 ? 65000u : (uint16_t)dt;
    }
}

void SensorSystem::init_low() {
    _rtc.begin();
    _rtc.bit_op8(0x00, ~0x01, 0x01);

    Serial.println("RTC initialised");
    
    pinMode(VBAT_ENABLE, OUTPUT);
    pinMode(BAT_CHARGE_STATE, INPUT);
    pinMode(BAT_HIGH_CHARGE, OUTPUT);   // charge-current select: LOW = 100 mA, HIGH = 50mA

    digitalWrite(BAT_HIGH_CHARGE, LOW); // charge with 100mA
}

void SensorSystem::init() {
    if (_myIMU->begin() != 0) {
        Serial.println("IMU init error");
    } else {
        Serial.println("IMU initialised");
    }
    
    _dps.begin(Wire);
    Serial.printf("[DPS] product=0x%02X revision=0x%02X\n",
                  _dps.getProductId(), _dps.getRevisionId());

    const int16_t startStatus = _dps.startMeasureBothCont(2, 2, 2, 2);
    _dpsReady = startStatus == DPS__SUCCEEDED;
    Serial.printf("[DPS] startMeasureBothCont status=%d ready=%d\n",
                  startStatus, _dpsReady ? 1 : 0);
    logDpsConfiguration();
    lastBATTime = millis() - BAT_Read_Period;
}

bool SensorSystem::update(bool i2cBusy) {
    
    int16_t ret;
    // getContResults() drains the ENTIRE DPS FIFO and treats the count
    // parameters as OUTPUTS only: the write bound is DPS__FIFO_SIZE (32),
    // never the arrays passed in. Buffers smaller than that are a stack
    // overflow waiting for a busy FIFO -- the previous 20-element buffers
    // were already latent (32 > 20), and shrinking them to 5 caused
    // hard-fault resets on every DPS pass. Size to what the library can
    // actually write.
    //
    // The bus-time lever is the poll period, not the buffer: results
    // accumulate at the DPS output rate, so a DPS_Read_Period of 5000 ms
    // drains ~10 results (~20 transactions) per pass, and polling faster
    // shrinks each pass further.
    uint8_t pressureCount = DPS__FIFO_SIZE;
    float pressure[pressureCount];
    uint8_t temperatureCount = DPS__FIFO_SIZE;
    float temperature[temperatureCount];
    dps_raw_sample rawSamples[DPS__FIFO_SIZE];
    uint8_t rawSampleCount = DPS__FIFO_SIZE;
    bool update = false;

    if ((millis() - lastRTCTime > RTC_Read_Period) && !i2cBusy) {
        if (_setTime) {
            _setTime = false;
            _rtc.set(&_newDate);
        }
        #if DS3231
            _f32_RTC_Temp = _rtc.getTemperature();
        #endif
        dps_dat.f32_RTC_Temp = _f32_RTC_Temp;
        _now = _rtc.time(NULL);

        const uint32_t nowMs = millis();
        _rtcDtMs = observedDt(nowMs, lastRTCTime);
        lastRTCTime = nowMs;
        ++_rtcSeq;
        update = true;
    }
    if ((millis() - lastDSPTime > DPS_Read_Period) && !i2cBusy) {

        if (_dpsReady && ENABLE_DPS_TRACE) {
            ret = _dps.getContResultsWithRaw(
                temperature, temperatureCount, pressure, pressureCount,
                rawSamples, rawSampleCount);
        } else if (_dpsReady) {
            ret = _dps.getContResults(temperature, temperatureCount,
                                      pressure, pressureCount);
            rawSampleCount = 0;
        } else {
            ret = DPS__FAIL_INIT_FAILED;
            temperatureCount = 0;
            pressureCount = 0;
            rawSampleCount = 0;
        }
        //_dps.measureTempOnce(f32_DSP_Temp, 7);
        //_dps.measurePressureOnce(f32_DSP_Pa, 7);
        if (ret != 0 || temperatureCount == 0 || pressureCount == 0) {
            // Serial.print("FAIL! ret = ");
            _dpsValid = false;
        } else {
            float temperatureSum = 0.0f;
            for (uint8_t i = 0; i < temperatureCount; ++i) {
                temperatureSum += temperature[i];
            }

            float pressureSum = 0.0f;
            bool pressureValuesValid = true;
            for (uint8_t i = 0; i < pressureCount; ++i) {
                const float sample = pressure[i];
                if (!std::isfinite(sample) || sample < DPS_MIN_PRESSURE_PA ||
                    sample > DPS_MAX_PRESSURE_PA) {
                    pressureValuesValid = false;
                    break;
                }
                pressureSum += sample;
            }

            const float averageTemperature =
                temperatureSum / static_cast<float>(temperatureCount);
            const float averagePressure =
                pressureSum / static_cast<float>(pressureCount);
            if (!pressureValuesValid || !std::isfinite(averageTemperature) ||
                !std::isfinite(averagePressure)) {
                _dpsValid = false;
            } else {
                dps_dat.f32_DSP_Temp = averageTemperature;
                dps_dat.f32_DSP_Pa = averagePressure;
                _dpsValid = true;

                // Frame stamping: only successful fetches count as samples,
                // so the interval is success-to-success, not attempt-to-attempt.
                const uint32_t nowMs = millis();
                _dpsDtMs = observedDt(nowMs, _dpsOkTime);
                _dpsOkTime = nowMs;
                ++_dpsSeq;
                for (uint8_t i = 0; i < rawSampleCount; ++i) {
                    if (dpsTraceCallback) {
                        dpsTraceCallback(rawSamples[i], nowMs, _dpsSeq, i,
                                         rawSampleCount);
                    }
                }
            }
        }
        dps_dat.dpsValid = _dpsValid;
        if (dpsCallback) {
            dpsCallback({dps_dat});
        }
        update = true;
        lastDSPTime = millis();    
    }
    if ((millis() - lastIMUTime > IMU_Read_Period) && !i2cBusy) {
        // One 12-byte burst over the contiguous output registers
        // (OUTX_L_G 0x22 .. OUTZ_H_XL 0x2D) replaces six separate per-axis
        // reads: 2 bus transactions instead of 12, and all six axes carry a
        // single sample instant, which is what the fusion engine wants.
        // calc*() applies exactly the scaling readFloat*() used.
        uint8_t raw[12];
        if (_myIMU->readRegisterRegion(raw, LSM6DS3_ACC_GYRO_OUTX_L_G, sizeof(raw)) != IMU_SUCCESS) {
            // Failed read: skip the sample entirely -- no stamping, no
            // callback -- mirroring how a failed DPS fetch is handled.
        } else {
            // LSB-first 16-bit pairs: gyro block first, then accel block
            // (the same layout readRawGyro*/readRawAccel* decode).
            _imu.f32_gyro_x = _myIMU->calcGyro((int16_t)(raw[0]  | (raw[1]  << 8)));
            _imu.f32_gyro_y = _myIMU->calcGyro((int16_t)(raw[2]  | (raw[3]  << 8)));
            _imu.f32_gyro_z = _myIMU->calcGyro((int16_t)(raw[4]  | (raw[5]  << 8)));
            _imu.f32_acc_x  = _myIMU->calcAccel((int16_t)(raw[6]  | (raw[7]  << 8)));
            _imu.f32_acc_y  = _myIMU->calcAccel((int16_t)(raw[8]  | (raw[9]  << 8)));
            _imu.f32_acc_z  = _myIMU->calcAccel((int16_t)(raw[10] | (raw[11] << 8)));
            const uint32_t nowMs = millis();
            _imuDtMs = observedDt(nowMs, lastIMUTime);
            lastIMUTime = nowMs;
            ++_imuSeq;
            _imuValid = true;
            update = true;
            if (imuCallback) {
                imuCallback({_imu.f32_acc_z,true});
            }
            if (imuTraceCallback) {
                uint64_t utcMs = 0;
                if (_now > 0 && lastRTCTime != 0) {
                    utcMs = static_cast<uint64_t>(_now) * 1000u
                          + static_cast<uint32_t>(nowMs - lastRTCTime);
                }
                imuTraceCallback(_imu, nowMs, utcMs, _imuSeq, _imuDtMs);
            }
        }
    }
    if (millis() - lastBATTime > BAT_Read_Period) {
        //get BAT data
        digitalWrite(VBAT_ENABLE, LOW);

        uint32_t adcCount = analogRead(PIN_VBAT);
        float adcVoltage = adcCount * VBAT_MV_PER_LBS;
        float vBat = adcVoltage * (1510.0 / 510.0);

        digitalWrite(VBAT_ENABLE, HIGH);

        // Map the cell's usable range, not 0 V to 3.6 V.
        //
        // The previous formula was `vBat / 0.036f`, a linear ramp from zero
        // volts reaching 100% at 3.6 V. For the LiPo this board actually uses
        // that reads 100% all the way from 4.2 V down to 3.6 V -- roughly a
        // quarter of the remaining charge -- and still reports 83% at 3.0 V,
        // by which point the cell is empty. The gauge never left the top of
        // its range, so it carried no information.
        //
        // A straight line over 3.30 V - 4.20 V is still an approximation of a
        // LiPo discharge curve, which is flat in the middle and steep at both
        // ends, but it is monotonic across the range that matters and reaches
        // 0% at a sensible cutoff.
        _nBattPercentage = (int)constrain((vBat - BAT_EMPTY_V) * 100.0f
                                              / (BAT_FULL_V - BAT_EMPTY_V),
                                          0.0f, 100.0f);

        // Measurement-frame stamping: the voltage is the actual measurement
        // (the percentage above is derived from it), and the charge-state
        // input is read alongside. BAT_CHARGE_STATE is LOW while charging.
        _vBatVolts = vBat;
        _charging  = (digitalRead(BAT_CHARGE_STATE) == LOW);
        const uint32_t nowMs = millis();
        _batDtMs = observedDt(nowMs, lastBATTime);
        lastBATTime = nowMs;
        ++_batSeq;
    }
    return update; 
}

void SensorSystem::setTime(struct tm date) {
    _setTime = true;
    _newDate = date;
}