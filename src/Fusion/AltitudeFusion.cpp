#include "AltitudeFusion.hpp"
#include <cmath>

void AltitudeFusion::updateAltitudeAndVario(float dpsAlt, float dtSeconds,
                                            float rawVario) {
    float corrected_baro = dpsAlt - baro_bias_z;

    if (!altitudeValidLast) {
        est_alt = corrected_baro;
        altitudeValidLast = true;
    } else {
        float error = corrected_baro - est_alt;
        est_alt += error * k_baro;
    }

    if (!imuAltitudeValid) {
        imuPredictedAltM = est_alt;
        imuAltitudeValid = true;
    } else if (dtSeconds > 0.0f && dtSeconds <= 5.0f) {
        const float altitudeCorrectionAlpha =
            dtSeconds / (IMU_ALTITUDE_CORRECTION_TAU_S + dtSeconds);
        imuPredictedAltM +=
            (est_alt - imuPredictedAltM) * altitudeCorrectionAlpha;
    }

    // Keep pressure as the absolute/slow vertical-rate reference. The IMU
    // state is updated independently between these barometer samples.
    if (hasLastBaroAltitude && dtSeconds > 0.0f && dtSeconds <= 5.0f &&
        std::isfinite(rawVario)) {
        rawVario = constrain(rawVario, -8.0f, 8.0f);
        const float alpha = dtSeconds / (2.0f + dtSeconds);
        est_vel_z += alpha * (rawVario - est_vel_z);
    } else {
        est_vel_z = 0.0f;
    }

    lastBaroAltitudeM = dpsAlt;
    hasLastBaroAltitude = true;
    if (P0_calibrated &&
        dtSeconds > 0.0f &&
        dtSeconds <= 5.0f &&
        std::isfinite(dpsAlt) &&
        baroVarioUsableSampleCount < 255) {
        baroVarioUsableSampleCount++;
    }
}

void AltitudeFusion::altitudeDPSUpdate(float dpsAlt, float dtSeconds) {
    float rawVario = 0.0f;
    if (hasLastBaroAltitude && dtSeconds > 0.0f && dtSeconds <= 5.0f) {
        rawVario = (dpsAlt - lastBaroAltitudeM) / dtSeconds;
    } else {
        rawVario = 0.0f;
    }
    updateAltitudeAndVario(dpsAlt, dtSeconds, rawVario);
}

void AltitudeFusion::altitudeDPSUpdate(float dpsAlt, float dtSeconds,
                                       float pressurePa, float tempC) {
    float rawVario = 0.0f;
    if (hasLastBaroAltitude &&
        std::isfinite(lastBaroPressurePa) &&
        std::isfinite(lastBaroTempC) &&
        std::isfinite(pressurePa) &&
        pressurePa > 0.0f &&
        std::isfinite(tempC) &&
        dtSeconds > 0.0f &&
        dtSeconds <= 5.0f) {
        // Compute both samples with the same current P0. Differencing two
        // P0-derived absolute altitudes would otherwise add a full P0 offset
        // jump to the first vario sample after calibration or re-anchoring.
        const float previousRelativeAlt =
            computeAltitudeFromPressure(lastBaroPressurePa, lastBaroTempC);
        const float currentRelativeAlt =
            computeAltitudeFromPressure(pressurePa, tempC);
        rawVario = (currentRelativeAlt - previousRelativeAlt) / dtSeconds;
    } else if (hasLastBaroAltitude &&
               dtSeconds > 0.0f &&
               dtSeconds <= 5.0f) {
        rawVario = (dpsAlt - lastBaroAltitudeM) / dtSeconds;
    }

    updateAltitudeAndVario(dpsAlt, dtSeconds, rawVario);
    lastBaroPressurePa = pressurePa;
    lastBaroTempC = tempC;
}

void AltitudeFusion::altitudeIMUUpdate(float accelXG, float accelYG,
                                       float accelZG, float dtSeconds) {
    if (dtSeconds <= 0.0f || dtSeconds > 1.0f) return;

    const float accelMagnitude = sqrtf(accelXG * accelXG +
                                       accelYG * accelYG +
                                       accelZG * accelZG);
    if (!std::isfinite(accelMagnitude) || accelMagnitude < 0.5f ||
        accelMagnitude > 1.5f) {
        return;
    }

    if (!imuGravityValid) {
        gravityX = accelXG;
        gravityY = accelYG;
        gravityZ = accelZG;
        imuGravityValid = true;
        imuVerticalAccelMs2 = 0.0f;
        imuVerticalVelMs = 0.0f;
        imuPredictedAltM = altitudeValidLast ? est_alt : 0.0f;
        imuAltitudeValid = altitudeValidLast;
        return;
    }

    const float gravityTau =
        1.0f / (2.0f * 3.14159265358979323846f * IMU_GRAVITY_CUTOFF_HZ);
    const float gravityAlpha = dtSeconds / (gravityTau + dtSeconds);
    gravityX += (accelXG - gravityX) * gravityAlpha;
    gravityY += (accelYG - gravityY) * gravityAlpha;
    gravityZ += (accelZG - gravityZ) * gravityAlpha;

    const float gravityMagnitude = sqrtf(gravityX * gravityX +
                                         gravityY * gravityY +
                                         gravityZ * gravityZ);
    if (gravityMagnitude < 0.5f) return;

    const float gravityUnitX = gravityX / gravityMagnitude;
    const float gravityUnitY = gravityY / gravityMagnitude;
    const float gravityUnitZ = gravityZ / gravityMagnitude;

    // The resting specific-force vector points along physical up. Project the
    // residual onto it to get vertical acceleration, independent of sensor
    // mounting orientation.
    const float residualX = accelXG - gravityX;
    const float residualY = accelYG - gravityY;
    const float residualZ = accelZG - gravityZ;
    const float rawVerticalAccelMs2 =
        (residualX * gravityUnitX +
         residualY * gravityUnitY +
         residualZ * gravityUnitZ) * STANDARD_GRAVITY;

    const float accelTau =
        1.0f / (2.0f * 3.14159265358979323846f * IMU_ACCEL_CUTOFF_HZ);
    const float accelAlpha = dtSeconds / (accelTau + dtSeconds);
    imuVerticalAccelMs2 +=
        (rawVerticalAccelMs2 - imuVerticalAccelMs2) * accelAlpha;

    if (fabsf(imuVerticalAccelMs2) < 0.03f) imuVerticalAccelMs2 = 0.0f;

    imuVerticalVelMs += imuVerticalAccelMs2 * dtSeconds;

    // Integrators drift. Correct IMU velocity toward the independent
    // barometric vario estimate with a multi-second time constant.
    const float velocityCorrectionAlpha =
        dtSeconds / (IMU_VEL_CORRECTION_TAU_S + dtSeconds);
    imuVerticalVelMs +=
        (est_vel_z - imuVerticalVelMs) * velocityCorrectionAlpha;

    imuVerticalVelMs = constrain(imuVerticalVelMs, -8.0f, 8.0f);

    if (imuAltitudeValid) {
        imuPredictedAltM += imuVerticalVelMs * dtSeconds;
    } else if (altitudeValidLast) {
        imuPredictedAltM = est_alt;
        imuAltitudeValid = true;
    }
}

bool AltitudeFusion::gpsQualityIsUsable(float gpsAlt, float hdop,
                                        uint8_t sats) const {
    return std::isfinite(gpsAlt) && std::isfinite(hdop) &&
           hdop >= 0.0f && hdop <= GPS_MAX_HDOP &&
           sats >= GPS_MIN_SATS;
}

bool AltitudeFusion::gpsInnovationIsUsable(float gpsAlt) const {
    if (!altitudeValidLast || !std::isfinite(est_alt)) return false;
    const float innovation = gpsAlt - est_alt;
    return std::isfinite(innovation) &&
           fabsf(innovation) <= GPS_INNOVATION_MAX_M;
}

bool AltitudeFusion::altitudeGPSCorrect(float gpsAlt, float hdop, uint8_t sats) {
    if (!gpsQualityIsUsable(gpsAlt, hdop, sats) ||
        !P0_calibrated ||
        !gpsInnovationIsUsable(gpsAlt)) {
        return false;
    }

    const float gpsError = gpsAlt - est_alt;
    baro_bias_z -= gpsError * k_gps;
    return true;
}

float AltitudeFusion::computeAltitudeFromPressure(float pressurePa, float tempC) const {
    float Tb = 273.15f + tempC;
    float P_Pb = pow(pressurePa / P0_local, -BARO_EXPONENT);
    return (Tb * P_Pb - Tb) / (BARO_LAPSE_RATE * P_Pb);
}

float AltitudeFusion::computeSeaLevelPressure(float pressurePa, float tempC, float knownAltM) const {
    float Tb = 273.15f + tempC;
    float exponent = 1.0f / BARO_EXPONENT;
    float base = 1.0f - (BARO_LAPSE_RATE * knownAltM) / Tb;
    return pressurePa / powf(base, exponent);
}

bool AltitudeFusion::gpsHistoryValuesAreStable() const {
    if (gps_hist_count < 5) return false;
    float residual[5];
    for (uint8_t i = 0; i < 5; i++) {
        const float relativeBaro =
            computeAltitudeFromPressure(gps_pressure_history[i],
                                        gps_temp_history[i]);
        residual[i] = gps_alt_history[i] - relativeBaro;
        if (!std::isfinite(residual[i])) return false;
    }
    float minV = residual[0], maxV = residual[0];
    for (uint8_t i = 1; i < 5; i++) {
        minV = min(minV, residual[i]);
        maxV = max(maxV, residual[i]);
    }
    return (maxV - minV) <= GPS_STABILITY_THRESHOLD_M;
}

bool AltitudeFusion::gpsHistoryIsStable() const {
    if (!gpsHistoryValuesAreStable()) return false;
    // Require a sufficiently long, but not stale, observation window. Calls
    // with duplicate fixes or a stationary millis() clock do not satisfy this.
    const uint32_t windowMs =
        gps_hist_time_ms[4] - gps_hist_time_ms[0];
    return windowMs >= GPS_CALIBRATION_MIN_WINDOW_MS &&
           windowMs <= GPS_CALIBRATION_MAX_WINDOW_MS;
}

float AltitudeFusion::gpsHistoryMean() const {
    float sum = 0.0f;
    for (uint8_t i = 0; i < 5; i++) sum += gps_alt_history[i];
    return sum / 5.0f;
}

float AltitudeFusion::gpsHistoryMeanSeaLevelPressure() const {
    float sum = 0.0f;
    for (uint8_t i = 0; i < 5; i++) {
        const float impliedP0 = computeSeaLevelPressure(
            gps_pressure_history[i], gps_temp_history[i],
            gps_alt_history[i]);
        if (!std::isfinite(impliedP0)) return 0.0f;
        sum += impliedP0;
    }
    return sum / 5.0f;
}

bool AltitudeFusion::gpsHistoryDriftIsSlow() const {
    if (gps_hist_count < 5) return false;
    float residual[5];
    for (uint8_t i = 0; i < 5; i++) {
        residual[i] = gps_alt_history[i] -
                      computeAltitudeFromPressure(gps_pressure_history[i],
                                                  gps_temp_history[i]);
    }
    const uint32_t spanMs = gps_hist_time_ms[4] - gps_hist_time_ms[0];
    if (spanMs == 0) return false;
    const float residualSlope =
        (residual[4] - residual[0]) / ((float)spanMs / 1000.0f);
    return std::isfinite(residualSlope) && fabsf(residualSlope) <= 0.05f;
}

void AltitudeFusion::establishGpsAnchor(float gpsAltMean, bool confirmed) {
    const float meanP0 = gpsHistoryMeanSeaLevelPressure();
    if (!std::isfinite(meanP0) || meanP0 <= 0.0f) return;

    P0_local = meanP0;
    P0_provisional = true;
    P0_calibrated = confirmed;
    provisional_altitude_m = gpsAltMean;
    baro_bias_z = 0.0f;
    est_alt = gpsAltMean;
    altitudeValidLast = true;
    imuPredictedAltM = est_alt;
    imuAltitudeValid = true;
    est_vel_z = 0.0f;
    hasLastBaroAltitude = false;
    lastBaroAltitudeM = 0.0f;
    lastBaroPressurePa = 0.0f;
    lastBaroTempC = 0.0f;
    baroVarioUsableSampleCount = 0;
    resetRecoveryHistory();
}

void AltitudeFusion::resetRecoveryHistory() {
    recovery_count = 0;
    for (uint8_t i = 0; i < 5; i++) {
        recovery_alt_history[i] = 0.0f;
        recovery_pressure_history[i] = 0.0f;
        recovery_temp_history[i] = 0.0f;
        recovery_time_ms[i] = 0;
    }
}

void AltitudeFusion::recordRecoveryFix(float gpsAlt, float pressurePa,
                                       float tempC) {
    for (uint8_t i = 0; i < 4; i++) {
        recovery_alt_history[i] = recovery_alt_history[i + 1];
        recovery_pressure_history[i] = recovery_pressure_history[i + 1];
        recovery_temp_history[i] = recovery_temp_history[i + 1];
        recovery_time_ms[i] = recovery_time_ms[i + 1];
    }
    recovery_alt_history[4] = gpsAlt;
    recovery_pressure_history[4] = pressurePa;
    recovery_temp_history[4] = tempC;
    recovery_time_ms[4] = millis();
    if (recovery_count < 5) recovery_count++;
}

bool AltitudeFusion::recoveryHistoryIsStable() const {
    if (recovery_count < 5) return false;
    float residual[5];
    float minV = 0.0f, maxV = 0.0f;
    for (uint8_t i = 0; i < 5; i++) {
        residual[i] = recovery_alt_history[i] -
                      computeAltitudeFromPressure(
                          recovery_pressure_history[i],
                          recovery_temp_history[i]);
        if (!std::isfinite(residual[i])) return false;
        if (i == 0) {
            minV = residual[i];
            maxV = residual[i];
        } else {
            minV = min(minV, residual[i]);
            maxV = max(maxV, residual[i]);
        }
    }
    const uint32_t spanMs = recovery_time_ms[4] - recovery_time_ms[0];
    return (maxV - minV) <= GPS_STABILITY_THRESHOLD_M &&
           spanMs >= GPS_RECOVERY_MIN_WINDOW_MS &&
           spanMs <= GPS_RECOVERY_MAX_WINDOW_MS;
}

bool AltitudeFusion::recoveryShouldReanchor() const {
    if (!recoveryHistoryIsStable()) return false;
    float meanGps = 0.0f;
    float meanBaroAlt = 0.0f;
    for (uint8_t i = 0; i < 5; i++) {
        meanGps += recovery_alt_history[i];
        meanBaroAlt += computeAltitudeFromPressure(
            recovery_pressure_history[i],
            recovery_temp_history[i]);
    }
    meanGps /= 5.0f;
    meanBaroAlt /= 5.0f;
    const float innovation = meanGps - meanBaroAlt;
    return std::isfinite(innovation) &&
           fabsf(innovation) > GPS_INNOVATION_MAX_M;
}

void AltitudeFusion::reanchorFromRecoveryHistory() {
    float sumGps = 0.0f;
    float sumP0 = 0.0f;
    for (uint8_t i = 0; i < 5; i++) {
        sumGps += recovery_alt_history[i];
        const float impliedP0 = computeSeaLevelPressure(
            recovery_pressure_history[i], recovery_temp_history[i],
            recovery_alt_history[i]);
        if (std::isfinite(impliedP0) && impliedP0 > 0.0f)
            sumP0 += impliedP0;
        else
            return;
    }
    P0_local = sumP0 / 5.0f;
    P0_provisional = true;
    P0_calibrated = true;
    provisional_altitude_m = sumGps / 5.0f;
    baro_bias_z = 0.0f;
    est_alt = provisional_altitude_m;
    altitudeValidLast = true;
    imuPredictedAltM = est_alt;
    imuAltitudeValid = true;
    est_vel_z = 0.0f;
    hasLastBaroAltitude = false;
    lastBaroAltitudeM = 0.0f;
    lastBaroPressurePa = 0.0f;
    lastBaroTempC = 0.0f;
    baroVarioUsableSampleCount = 0;
    resetRecoveryHistory();
}

bool AltitudeFusion::baroCalibrateFromGPS(float gpsAlt, float pressurePa,
                                          float tempC, float hdop,
                                          uint8_t sats) {
    if (!gpsQualityIsUsable(gpsAlt, hdop, sats) ||
        !std::isfinite(pressurePa) || pressurePa <= 0.0f ||
        !std::isfinite(tempC)) {
        return false;
    }

    if (!P0_calibrated) {
        for (uint8_t i = 0; i < 4; i++) {
            gps_alt_history[i] = gps_alt_history[i + 1];
            gps_pressure_history[i] = gps_pressure_history[i + 1];
            gps_temp_history[i] = gps_temp_history[i + 1];
            gps_hist_time_ms[i] = gps_hist_time_ms[i + 1];
        }
        gps_alt_history[4] = gpsAlt;
        gps_pressure_history[4] = pressurePa;
        gps_temp_history[4] = tempC;
        gps_hist_time_ms[4] = millis();
        if (gps_hist_count < 5) gps_hist_count++;

        if (!gpsHistoryValuesAreStable()) return false;

        const uint32_t windowMs =
            gps_hist_time_ms[4] - gps_hist_time_ms[0];
        if (!P0_provisional &&
            windowMs >= GPS_PROVISIONAL_MIN_WINDOW_MS &&
            gpsHistoryDriftIsSlow()) {
            establishGpsAnchor(gpsHistoryMean(), false);
        }

        if (P0_provisional &&
            windowMs >= GPS_CALIBRATION_MIN_WINDOW_MS &&
            windowMs <= GPS_CALIBRATION_MAX_WINDOW_MS &&
            gpsHistoryDriftIsSlow()) {
            P0_calibrated = true;
            return true;
        }
        return P0_provisional;
    }

    recordRecoveryFix(gpsAlt, pressurePa, tempC);
    if (recoveryShouldReanchor()) {
        reanchorFromRecoveryHistory();
        return true;
    }
    return false;
}