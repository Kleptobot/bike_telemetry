#ifndef ALTITUDEFUSION_H
#define ALTITUDEFUSION_H

#include <Arduino.h>
static constexpr float STANDARD_GRAVITY = 9.80665f;
static constexpr float STANDARD_SEA_LEVEL_PA = 101325.0f;
static constexpr float BARO_LAPSE_RATE = 0.0065f;
static constexpr float BARO_EXPONENT = 0.1902663539f;

class AltitudeFusion {
    private:

    bool altitudeValidLast = false;

    float est_alt = 0.0f;
    float est_vel_z = 0.0f;
    float baro_bias_z = 0.0f;       // Slow bias GPS learns against baro's absolute output
    // Follow healthy 1 Hz barometer samples promptly without making the
    // output a raw pressure follower. A 0.40 correction reaches 90% of a
    // step in about five samples.
    const float k_baro = 0.40f;
    const float k_gps  = 0.02f;     // raised now that it only trims a slow bias term
    float lastBaroAltitudeM = 0.0f;
    bool hasLastBaroAltitude = false;
    float lastBaroPressurePa = 0.0f;
    float lastBaroTempC = 0.0f;
    uint8_t baroVarioUsableSampleCount = 0;

    // IMU vertical-motion state. Accelerometer values are specific force in
    // sensor frame, in g. A low-pass estimate of the resting specific force
    // supplies the vertical direction; barometer/GPS remain the absolute
    // altitude reference.
    float gravityX = 0.0f, gravityY = 0.0f, gravityZ = 0.0f;
    bool imuGravityValid = false;
    float imuVerticalAccelMs2 = 0.0f;
    float imuVerticalVelMs = 0.0f;
    float imuPredictedAltM = 0.0f;
    bool imuAltitudeValid = false;
    static constexpr float IMU_GRAVITY_CUTOFF_HZ = 2.0f;
    static constexpr float IMU_ACCEL_CUTOFF_HZ = 2.0f;
    static constexpr float IMU_VEL_CORRECTION_TAU_S = 2.0f;
    static constexpr float IMU_ALTITUDE_CORRECTION_TAU_S = 2.0f;
    static constexpr float VARIO_OUTPUT_DEADBAND_MPS = 0.05f;

    // -- P0 calibration state --
    float P0_local = STANDARD_SEA_LEVEL_PA;
    bool P0_calibrated = false;
    bool P0_provisional = false;
    float provisional_altitude_m = 0.0f;
    float gps_alt_history[5] = {0};
    float gps_pressure_history[5] = {0};
    float gps_temp_history[5] = {0};
    uint32_t gps_hist_time_ms[5] = {0};
    uint8_t gps_hist_count = 0;
    float recovery_alt_history[5] = {0};
    float recovery_pressure_history[5] = {0};
    float recovery_temp_history[5] = {0};
    uint32_t recovery_time_ms[5] = {0};
    uint8_t recovery_count = 0;
    static constexpr float GPS_STABILITY_THRESHOLD_M = 3.0f; // max spread of GPS minus relative baro altitude
    static constexpr uint32_t GPS_PROVISIONAL_MIN_WINDOW_MS = 10000;
    static constexpr uint32_t GPS_CALIBRATION_MIN_WINDOW_MS = 30000;
    static constexpr uint32_t GPS_CALIBRATION_MAX_WINDOW_MS = 120000;
    static constexpr uint32_t GPS_RECOVERY_MIN_WINDOW_MS = 60000;
    static constexpr uint32_t GPS_RECOVERY_MAX_WINDOW_MS = 180000;
    static constexpr float GPS_MAX_HDOP = 2.0f;
    static constexpr uint8_t GPS_MIN_SATS = 8;
    static constexpr float GPS_INNOVATION_MAX_M = 10.0f;

    float computeSeaLevelPressure(float pressurePa, float tempC, float knownAltM) const;
    bool gpsHistoryValuesAreStable() const;
    bool gpsHistoryIsStable() const;
    float gpsHistoryMean() const;
    float gpsHistoryMeanSeaLevelPressure() const;
    bool gpsHistoryDriftIsSlow() const;
    void establishGpsAnchor(float gpsAltMean, bool confirmed);
    void resetRecoveryHistory();
    void recordRecoveryFix(float gpsAlt, float pressurePa, float tempC);
    bool recoveryHistoryIsStable() const;
    bool recoveryShouldReanchor() const;
    void reanchorFromRecoveryHistory();
    bool gpsQualityIsUsable(float gpsAlt, float hdop, uint8_t sats) const;
    bool gpsInnovationIsUsable(float gpsAlt) const;
    void updateAltitudeAndVario(float dpsAlt, float dtSeconds,
                                float rawVario);

    public:

    void altitudeDPSUpdate(float dpsAlt, float dtSeconds);
    void altitudeDPSUpdate(float dpsAlt, float dtSeconds,
                           float pressurePa, float tempC);
    bool altitudeGPSCorrect(float gpsAlt, float hdop, uint8_t sats);
    void altitudeIMUUpdate(float accelXG, float accelYG, float accelZG,
                           float dtSeconds);

    // Call alongside altitudeGPSCorrect() with the raw pressure/temp
    // used to compute dpsAlt, so P0_local can be calibrated and slowly tracked.
    bool baroCalibrateFromGPS(float gpsAlt, float pressurePa, float tempC,
                              float hdop, uint8_t sats);

    float computeAltitudeFromPressure(float pressurePa, float tempC) const;

    float altitude() const { return imuAltitudeValid ? imuPredictedAltM : est_alt; };
    float barometricAltitude() const { return est_alt; };
    float rise() const {
        return fabsf(est_vel_z) < VARIO_OUTPUT_DEADBAND_MPS ? 0.0f : est_vel_z;
    };
    float imuVerticalAcceleration() const { return imuVerticalAccelMs2; };
    float imuVerticalVelocity() const {
        return fabsf(imuVerticalVelMs) < VARIO_OUTPUT_DEADBAND_MPS
               ? 0.0f : imuVerticalVelMs;
    };
    bool varioValid() const {
        return P0_calibrated &&
               baroVarioUsableSampleCount >= 2;
    };
    const float& seaLevelPressure() const { return P0_local; };
    const bool& seaLevelPressureCalibrated() const { return P0_calibrated; };
    const bool& seaLevelPressureProvisional() const { return P0_provisional; };

};

#endif /* ALTITUDEFUSION_H */