// Standalone smoke test for AltitudeFusion. Build and run from sim/:
//   g++ -std=gnu++17 -I . -I stubs -I ..\src tests\AltitudeFusion_smoke.cpp ..\src\Fusion\AltitudeFusion.cpp stubs\Arduino.cpp -o build\AltitudeFusion_smoke.exe
//
// Covers stationary vario, barometric-rate response, output deadband,
// relative-GPS calibration, lock-in recovery, stable P0 calibration, P0 freeze
// after calibration (item 8), and the slow hours-scale baro_bias_z trim.

#include "Fusion/AltitudeFusion.hpp"
#include <cmath>
#include <cstdio>

static bool near(float actual, float expected, float tolerance) {
    return fabsf(actual - expected) <= tolerance;
}

static void calibrateAt(AltitudeFusion& fusion, float altitudeM,
                        float pressurePa) {
    simSetMillis(0);
    for (int i = 0; i < 5; i++) {
        fusion.baroCalibrateFromGPS(altitudeM, pressurePa, 20.0f, 1.0f, 10);
        simAdvanceMillis(i == 4 ? 0 : 8000);
    }
}

int main() {
    int failures = 0;

    {
        AltitudeFusion fusion;
        fusion.altitudeDPSUpdate(100.0f, 1.0f);
        fusion.altitudeDPSUpdate(100.5f, 1.0f);
        if (fusion.varioValid()) {
            std::printf("FAIL: vario became valid before P0 calibration\n");
            failures++;
        }

        calibrateAt(fusion, 100.0f, 100000.0f);
        fusion.altitudeDPSUpdate(100.0f, 1.0f);
        if (fusion.varioValid()) {
            std::printf("FAIL: vario became valid after only one calibrated baro sample\n");
            failures++;
        }
        fusion.altitudeDPSUpdate(100.5f, 1.0f);
        if (!fusion.varioValid()) {
            std::printf("FAIL: vario remained invalid after calibration and two baro samples\n");
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        calibrateAt(fusion, 100.0f, 100000.0f);
        fusion.altitudeDPSUpdate(100.0f, 1.0f);

        for (int i = 0; i < 30; i++)
            fusion.altitudeIMUUpdate(0.26f, -0.05f, -0.92f, 0.1f);

        if (fabsf(fusion.imuVerticalAcceleration()) > 0.05f ||
            fabsf(fusion.imuVerticalVelocity()) > 0.05f ||
            fabsf(fusion.altitude() - 100.0f) > 0.05f) {
            std::printf("FAIL: stationary IMU moved vertical estimate: "
                        "acc=%.3f vel=%.3f alt=%.3f\n",
                        fusion.imuVerticalAcceleration(),
                        fusion.imuVerticalVelocity(),
                        fusion.altitude());
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        calibrateAt(fusion, 100.0f, 100000.0f);
        fusion.altitudeDPSUpdate(100.0f, 1.0f);
        fusion.altitudeIMUUpdate(0.0f, 0.0f, -1.0f, 0.1f);
        for (int i = 0; i < 4; i++)
            fusion.altitudeIMUUpdate(0.0f, 0.0f, -1.4f, 0.1f);

        if (fusion.altitude() <= 100.0f) {
            std::printf("FAIL: upward IMU motion did not advance altitude: %.3f\n",
                        fusion.altitude());
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        calibrateAt(fusion, 100.0f, 100000.0f);
        fusion.altitudeDPSUpdate(100.0f, 1.0f);

        for (int i = 0; i < 300; i++) {
            const float accelZ = (i % 2 == 0) ? -0.8f : -1.2f;
            fusion.altitudeIMUUpdate(0.0f, 0.0f, accelZ, 0.1f);
            if (i % 10 == 9) fusion.altitudeDPSUpdate(100.0f, 1.0f);
        }

        if (!near(fusion.altitude(), 100.0f, 0.05f) ||
            fabsf(fusion.rise()) > 0.05f) {
            std::printf("FAIL: IMU motion displaced barometric altitude/vario: "
                        "alt=%.3f vario=%.3f\n",
                        fusion.altitude(), fusion.rise());
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        calibrateAt(fusion, 100.0f, 100000.0f);
        fusion.altitudeDPSUpdate(100.0f, 1.0f);
        fusion.altitudeIMUUpdate(0.0f, 0.0f, -1.0f, 0.1f);
        fusion.altitudeIMUUpdate(0.0f, 0.0f, -1.1f, 0.1f);

        if (fusion.imuVerticalAcceleration() <= 0.0f) {
            std::printf("FAIL: positive upward acceleration had the wrong sign: %.3f m/s2\n",
                        fusion.imuVerticalAcceleration());
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        calibrateAt(fusion, 100.0f, 100000.0f);
        for (int i = 0; i < 30; i++)
            fusion.altitudeDPSUpdate(100.0f - 0.02f * i, 1.0f);

        if (fabsf(fusion.rise()) != 0.0f) {
            std::printf("FAIL: stationary vario drifted to %.3f m/s\n",
                        fusion.rise());
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        calibrateAt(fusion, 100.0f, 100000.0f);
        fusion.altitudeDPSUpdate(100.0f, 1.0f);
        for (int i = 1; i <= 20; i++)
            fusion.altitudeDPSUpdate(100.0f + i, 1.0f);

        if (!near(fusion.rise(), 1.0f, 0.05f)) {
            std::printf("FAIL: steady 1 m/s barometric trend gave %.3f m/s\n",
                        fusion.rise());
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        calibrateAt(fusion, 100.0f, 100000.0f);
        fusion.altitudeDPSUpdate(100.0f, 1.0f);
        for (int i = 0; i < 5; i++)
            fusion.altitudeDPSUpdate(106.3f, 1.0f);

        const float remaining =
            106.3f - fusion.barometricAltitude();
        if (remaining > 0.63f) {
            std::printf("FAIL: 6.3 m elevator step was not 90%% followed "
                        "within 5 samples: remaining %.3f m\n",
                        remaining);
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        calibrateAt(fusion, 100.0f, 100000.0f);
        fusion.altitudeDPSUpdate(100.0f, 1.0f);
        fusion.altitudeDPSUpdate(101.0f, 2.0f);

        if (!near(fusion.rise(), 0.25f, 0.01f)) {
            std::printf("FAIL: 2-second sample interval gave %.3f m/s\n",
                        fusion.rise());
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        calibrateAt(fusion, 100.0f, 100000.0f);
        fusion.altitudeDPSUpdate(
            fusion.computeAltitudeFromPressure(100000.0f, 20.0f),
            1.0f, 100000.0f, 20.0f);

        simSetMillis(millis());
        for (int i = 0; i < 5; i++) {
            fusion.baroCalibrateFromGPS(
                115.0f, 100000.0f, 20.0f, 1.0f, 10);
            simAdvanceMillis(15000);
        }

        fusion.altitudeDPSUpdate(
            fusion.computeAltitudeFromPressure(100000.0f, 20.0f),
            1.0f, 100000.0f, 20.0f);
        for (int i = 1; i <= 20; i++) {
            const float pressurePa = 100000.0f - i * 11.8f;
            fusion.altitudeDPSUpdate(
                fusion.computeAltitudeFromPressure(pressurePa, 20.0f),
                1.0f, pressurePa, 20.0f);
        }

        if (!near(fusion.rise(), 1.0f, 0.15f)) {
            std::printf("FAIL: GPS disagreement dragged P0 / vario: %.3f m/s\n",
                        fusion.rise());
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        const float unstableAltitudes[] = {100.0f, 106.0f, 100.0f, 106.0f, 100.0f};
        for (float altitudeM : unstableAltitudes)
            fusion.baroCalibrateFromGPS(altitudeM, 100000.0f, 20.0f, 1.0f, 10);
        if (fusion.seaLevelPressureCalibrated()) {
            std::printf("FAIL: P0 calibrated from unstable GPS history\n");
            failures++;
        }

        calibrateAt(fusion, 100.0f, 100000.0f);
        if (!fusion.seaLevelPressureCalibrated()) {
            std::printf("FAIL: P0 did not calibrate after stable GPS history\n");
            failures++;
        } else {
            const float initialP0 = fusion.seaLevelPressure();
            for (int i = 0; i < 20; i++)
                fusion.baroCalibrateFromGPS(100.0f, 100100.0f, 20.0f,
                                            1.0f, 10);

            if (fabsf(fusion.seaLevelPressure() - initialP0) > 1.0f) {
                std::printf("FAIL: calibrated P0 moved under stable GPS: %.2f -> %.2f Pa\n",
                            initialP0, fusion.seaLevelPressure());
                failures++;
            }
        }

        {
            AltitudeFusion fusion;
            simSetMillis(0);
            for (int i = 0; i < 5; i++) {
                if (i == 4 && fusion.seaLevelPressureCalibrated()) {
                    std::printf("FAIL: P0 calibrated before stable 30-second window\n");
                    failures++;
                }
                fusion.baroCalibrateFromGPS(100.0f, 100000.0f, 20.0f, 1.0f, 10);
                simAdvanceMillis(7500);
            }
            if (!fusion.seaLevelPressureCalibrated()) {
                std::printf("FAIL: P0 did not calibrate after 30-second stable GPS window\n");
                failures++;
            } else if (!near(fusion.altitude(), 100.0f, 0.05f)) {
                std::printf("FAIL: initial P0 calibration did not seed altitude coherently: %.3f\n",
                            fusion.altitude());
                failures++;
            }
        }
    }

    {
        AltitudeFusion fusion;
        calibrateAt(fusion, 100.0f, 100000.0f);
        fusion.altitudeDPSUpdate(100.0f, 1.0f);

        if (fusion.altitudeGPSCorrect(100.0f, 2.5f, 10)) {
            std::printf("FAIL: GPS correction accepted bad HDOP\n");
            failures++;
        }
        if (fusion.altitudeGPSCorrect(100.0f, 1.0f, 7)) {
            std::printf("FAIL: GPS correction accepted insufficient satellites\n");
            failures++;
        }
        if (fusion.altitudeGPSCorrect(111.0f, 1.0f, 10)) {
            std::printf("FAIL: GPS correction accepted a 11 m innovation\n");
            failures++;
        }
        if (!fusion.altitudeGPSCorrect(105.0f, 1.0f, 10)) {
            std::printf("FAIL: GPS correction rejected a qualified 5 m innovation\n");
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        simSetMillis(0);
        for (int i = 0; i < 5; i++) {
            const float gpsAlt = 100.0f + i * 2.0f;
            const float pressure = 100000.0f - i * 23.8f;
            fusion.baroCalibrateFromGPS(gpsAlt, pressure, 20.0f, 1.0f, 10);
            simAdvanceMillis(8000);
        }
        if (!fusion.seaLevelPressureProvisional()) {
            std::printf("FAIL: relative-GPS calibration did not publish a provisional anchor on a hill\n");
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        simSetMillis(0);
        for (int i = 0; i < 5; i++) {
            fusion.baroCalibrateFromGPS(100.0f, 100000.0f, 20.0f, 1.0f, 10);
            simAdvanceMillis(8000);
        }
        if (!fusion.seaLevelPressureCalibrated()) {
            std::printf("FAIL: 30-second stable anchor was not confirmed\n");
            failures++;
        }

        // P0 is frozen after calibration: persistent 15 m GPS disagreement must
        // neither re-anchor P0 nor move the relative altitude profile.
        simSetMillis(millis());
        const float initialP0 = fusion.seaLevelPressure();
        for (int i = 0; i < 5; i++) {
            fusion.baroCalibrateFromGPS(115.0f, 100000.0f, 20.0f, 1.0f, 10);
            simAdvanceMillis(15000);
        }
        // P0 frozen: GPS disagreement must not re-anchor the profile.
        if (fabsf(fusion.seaLevelPressure() - initialP0) > 1.0f ||
            fabsf(fusion.altitude() - 100.0f) > 1.0f) {
            std::printf("FAIL: GPS disagreement moved frozen P0: P0 %.2f->%.2f alt %.3f\n",
                        initialP0, fusion.seaLevelPressure(), fusion.altitude());
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        calibrateAt(fusion, 100.0f, 100000.0f);
        fusion.altitudeDPSUpdate(100.0f, 1.0f);

        // Persistent 10 m GPS innovation: the slow bias trim must not drag the
        // relative altitude profile to the GPS value. k_gps is hours-scale, so
        // 100 corrections move the profile only a small fraction of the error.
        for (int i = 0; i < 100; i++)
            fusion.altitudeGPSCorrect(110.0f, 1.0f, 10);

        if (fabsf(fusion.altitude() - 100.0f) > 0.5f ||
            fabsf(fusion.barometricAltitude() - 100.0f) > 0.5f) {
            std::printf("FAIL: GPS dragged the altitude profile: alt=%.3f baro=%.3f\n",
                        fusion.altitude(), fusion.barometricAltitude());
            failures++;
        }
    }

    {
        AltitudeFusion fusion;
        for (int i = 0; i < 5; i++) {
            if (fusion.baroCalibrateFromGPS(100.0f, 100000.0f, 20.0f,
                                            2.5f, 10)) {
                std::printf("FAIL: P0 calibration accepted bad HDOP\n");
                failures++;
                break;
            }
        }
        if (fusion.seaLevelPressureCalibrated()) {
            std::printf("FAIL: P0 calibrated despite bad HDOP\n");
            failures++;
        }

        for (int i = 0; i < 5; i++) {
            if (fusion.baroCalibrateFromGPS(100.0f, 100000.0f, 20.0f,
                                            1.0f, 7)) {
                std::printf("FAIL: P0 calibration accepted insufficient satellites\n");
                failures++;
                break;
            }
        }
        if (fusion.seaLevelPressureCalibrated()) {
            std::printf("FAIL: P0 calibrated despite insufficient satellites\n");
            failures++;
        }
    }

    std::printf(failures == 0 ? "ALTITUDE FUSION SMOKE PASS\n"
                              : "ALTITUDE FUSION SMOKE FAIL (%d)\n",
                failures);
    return failures == 0 ? 0 : 1;
}
