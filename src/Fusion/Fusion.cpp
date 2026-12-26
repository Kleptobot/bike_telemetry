#include "Fusion.hpp"
#include <cmath>

float FusionEngine::updateEventRate(const EventCount& event,
                                    EventRateState& state,
                                    uint32_t nowMs,
                                    uint32_t staleTimeoutMs,
                                    float filterAlpha,
                                    uint32_t decayMarginMs,
                                    uint32_t decayDurationMs,
                                    bool& valid) {
    valid = false;
    if (!event.valid || event.sourceId == 0) {
        state = EventRateState{};
        return 0.0f;
    }
    if (staleTimeoutMs > EventRateState::MAX_STALE_TIMEOUT_MS)
        staleTimeoutMs = EventRateState::MAX_STALE_TIMEOUT_MS;

    if (!state.hasBaseline || state.sourceId != event.sourceId) {
        state = EventRateState{};
        state.sourceId       = event.sourceId;
        state.histCounter[0] = event.counter;
        state.histTime[0]    = 0;                   // arbitrary origin
        state.lastRawTime    = event.evtTime1024;
        state.histCount      = 1;
        state.lastEventMs    = event.tsMs;
        state.hasBaseline    = true;
    } else {
        const bool counterMoved = event.counter     != state.histCounter[0];
        const bool timeMoved    = event.evtTime1024 != state.lastRawTime;

        if (counterMoved && timeMoved) {
            // Unwrap: a single interval is < 64 s (guaranteed by the stale
            // clamp above), so the 16-bit difference is exact; accumulate
            // it into 32 bits so window subtraction can never wrap.
            const uint16_t stepTicks =
                (uint16_t)(event.evtTime1024 - state.lastRawTime);
            const uint32_t unwrapped = state.histTime[0] + stepTicks;
            state.lastRawTime = event.evtTime1024;

            for (int i = EventRateState::HIST - 1; i > 0; --i) {
                state.histCounter[i] = state.histCounter[i - 1];
                state.histTime[i]    = state.histTime[i - 1];
            }
            state.histCounter[0] = event.counter;
            state.histTime[0]    = unwrapped;
            if (state.histCount < EventRateState::HIST) state.histCount++;
            state.lastEventMs = event.tsMs;

            // Cap the window's span; keep at least two events so a rate
            // always exists. At low cadence this naturally shrinks to a
            // single interval instead of averaging across many seconds.
            while (state.histCount > 2 &&
                   state.histTime[0] - state.histTime[state.histCount - 1] >
                       EventRateState::MAX_WINDOW_TICKS) {
                state.histCount--;
            }

            if (state.histCount >= 2) {
                const uint32_t lastTicks = state.histTime[0] - state.histTime[1];
                state.lastIntervalMs = (uint32_t)(lastTicks * (1000.0f / 1024.0f));

                const uint8_t  oldest = state.histCount - 1;
                const uint32_t revs   = state.histCounter[0] - state.histCounter[oldest];
                const uint32_t ticks  = state.histTime[0]    - state.histTime[oldest];

                if (revs > 0 && ticks > 0) {
                    const float raw = 61440.0f * (float)revs / (float)ticks;
                    state.filteredRpm = state.hasRate
                        ? state.filteredRpm + filterAlpha * (raw - state.filteredRpm)
                        : raw;
                    state.hasRate = true;
                }
            }
        }
    }

    // --- Staleness / decay: unchanged from the previous version -----------
    int32_t ageMs = (int32_t)(nowMs - state.lastEventMs);
    if (ageMs < 0) ageMs = 0;

    if ((uint32_t)ageMs > staleTimeoutMs) {
        state.fresh       = false;
        state.filteredRpm = 0.0f;
        state.hasRate     = false;
        state.histCount   = 0;
        return 0.0f;
    }

    valid = true;
    state.fresh = false;
    if (!state.hasRate) return 0.0f;

    // Decay begins once the gap exceeds the last interval plus a margin for
    // notification-arrival jitter, then ramps to zero over decayDurationMs.
    const uint32_t decayStartMs =
        state.lastIntervalMs + state.lastIntervalMs / 2 + decayMarginMs;
    if ((uint32_t)ageMs > decayStartMs) {
        const uint32_t into = (uint32_t)ageMs - decayStartMs;
        if (into >= decayDurationMs) {
            // Fully decayed: drop the filter and window so the first event
            // after the stop is only a baseline, not a rate over the whole gap.
            state.filteredRpm = 0.0f;
            state.hasRate     = false;
            state.histCount   = 0;
            return 0.0f;
        }
        const float scale = 1.0f - (float)into / (float)decayDurationMs;
        return state.filteredRpm * scale;
    }
    state.fresh = true;
    return state.filteredRpm;
}

void FusionEngine::update(const MeasurementFrame& f, uint16_t wheelCircumferenceMm,
                          const FitnessProfile& profile) {
    const bool firstTick = !_hasPrev;

    // Observed RTC interval for this tick, sanity-clamped exactly as each
    // consumer used to do inline: 0 when there is no usable interval.
    float dtSec = 0.0f;
    if (_hasPrev) {
        const float raw = (float)(f.rtcNow.tsMs - _prev.rtcNow.tsMs) / 1000.0f;
        if (raw > 0.0f && raw < 5.0f) dtSec = raw;
    }

    // --- Stage 1: barometer -> fused altitude --------------------------------
    // Was HAL's onDPS callback. Gated on the baro sample's sequence number,
    // which SensorSystem increments only on successful fetches, so a failed
    // bus transaction no longer re-feeds a stale pressure into the filter
    // the way the every-attempt callback did.
    if (firstTick || f.baroPressurePa.seq != _prev.baroPressurePa.seq) {
        if (f.baroPressurePa.valid) {
            const float baroAlt = _alt.computeAltitudeFromPressure(
                f.baroPressurePa.value, f.baroTempC.value);
            // Surface the un-filtered baro altitude for diagnostics. Compare
            // it with GPS and fused altitude to inspect P0_local, baro_bias_z,
            // and the altitude correction lag independently.
            // Before P0 is GPS-calibrated this is standard-atmosphere.
            _out.baroAltitudeM = baroAlt;
            _out.baroAltitudeValid =
                _alt.seaLevelPressureCalibrated() ||
                _alt.seaLevelPressureProvisional();
            if (_alt.seaLevelPressureCalibrated() ||
                _alt.seaLevelPressureProvisional()) {
                _alt.altitudeDPSUpdate(
                    baroAlt, (float)f.baroPressurePa.dtMs / 1000.0f,
                    f.baroPressurePa.value, f.baroTempC.value);
            }
        } else {
            _out.baroAltitudeValid = false;
        }
    }

    // --- Stage 2: GPS correction on each new altitude commit ------------------
    // Was HAL's age-shrink detection; a sequence-number change is the same
    // event (AgeSeqTracker notes a commit exactly when age() shrinks).
    // The validity gate is load-bearing: before the first fix the frame
    // carries altitude 0.0 with seq unchanged, and the original trigger
    // (age() < previous age) could never fire in that state. Feeding 0.0
    // here anyway would bootstrap est_alt to 0 AND set altitudeValidLast,
    // so the first real fix would take the bias-trim branch instead of the
    // bootstrap branch -- altitude would sit near zero for thousands of
    // seconds while k_gps trimmed the bias.
    if (f.gpsAltM.valid &&
        (firstTick || f.gpsAltM.seq != _prev.gpsAltM.seq)) {
        if (f.gpsHdop.valid && f.gpsSatsUsed.valid) {
            _alt.altitudeGPSCorrect((float)f.gpsAltM.value,
                                    (float)f.gpsHdop.value,
                                    f.gpsSatsUsed.value);
        }
    }

    // --- Stage 2b: short-term IMU vertical-motion update -----------------------
    // Runs on each accepted, timestamped IMU sample. The altitude and vario
    // estimators use measured dt rather than nominal polling period because
    // I2C arbitration can delay successful reads.
    if (f.imu.valid &&
        (firstTick || f.imu.seq != _prev.imu.seq) &&
        f.imu.dtMs > 0) {
        const imu_data& imu = f.imu.value;
        _alt.altitudeIMUUpdate(imu.f32_acc_x, imu.f32_acc_y,
                               imu.f32_acc_z,
                               (float)f.imu.dtMs / 1000.0f);
    }

    // --- Stage 3: baro calibration from GPS (was HAL's 1 Hz HDOP block) -------
    // Runs on each new altitude commit instead of on a 1 Hz poll; the
    // calibrator's own 30 s cooldown and 5-sample stability history make the
    // cadence equivalent, with distinct fixes rather than repeated identical
    // reads filling the history. The baro-validity guard is new: the original
    // fed whatever pressure sat in dps_data -- 0 Pa before the first
    // successful fetch -- which could bootstrap P0 from garbage during the
    // first seconds after boot.
    if (firstTick || f.gpsAltM.seq != _prev.gpsAltM.seq) {
        if (f.baroPressurePa.valid && f.gpsAltM.valid &&
            f.gpsHdop.valid && f.gpsSatsUsed.valid) {
            _alt.baroCalibrateFromGPS((float)f.gpsAltM.value,
                                      f.baroPressurePa.value,
                                      f.baroTempC.value,
                                      (float)f.gpsHdop.value,
                                      f.gpsSatsUsed.value);
        }
    }

    // --- Stage 4: altitude / vario outputs ------------------------------------
    _out.baroSeaLevelPressurePa = _alt.seaLevelPressure();
    _out.baroPressureCalibrated = _alt.seaLevelPressureCalibrated();
    _out.varioMs    = _alt.rise();
    _out.varioValid = f.baroPressurePa.valid && _alt.varioValid();
    _out.imuVerticalAccelerationMs2 = _alt.imuVerticalAcceleration();
    _out.imuVerticalVelocityMs = _alt.imuVerticalVelocity();
    if (f.baroPressurePa.valid &&
        (_alt.seaLevelPressureCalibrated() ||
         _alt.seaLevelPressureProvisional())) {
        _out.altitudeM     = _alt.altitude();
        _out.altitudeValid = true;
    } else if (!f.baroPressurePa.valid &&
               f.gpsAltM.valid &&
               _alt.seaLevelPressureCalibrated()) {
        _out.altitudeM     = (float)f.gpsAltM.value;
        _out.altitudeValid = true;
    } else {
        _out.altitudeM = 0.0f;
        _out.altitudeValid = false;
    }

    // --- Stage 5b: temperature source selection --------------------------------
    // Was HAL's f32_temp fold: baro sensor when valid, RTC otherwise. An
    // interpretation (which source to trust), not an acquisition, so it lives
    // here, not in HAL.
    if (f.baroTempC.valid) {
        _out.temperatureC = f.baroTempC.value;
    } else if (f.rtcTempC.valid) {
        _out.temperatureC = (float)f.rtcTempC.value;
    } else {
        _out.temperatureC = 0.0f;
    }

    // --- Stage 6: wheel and best-available speed -------------------------------
    _out.speedKmh = 0.0f;
    _out.wheelRpm = updateEventRate(f.wheelRevs, _wheelRate, f.tickStartMs,
                                CSC_WHEEL_STALE_TIMEOUT_MS,
                                0.4f,
                                300,    // margin ms
                                400,    // decay duration ms
                                _out.wheelRevsValid);
    _out.wheelRpmValid = _out.wheelRevsValid;
    _out.wheelSpeedKmh = 0.0f;
    // Treat a zero circumference as "no wheel data" rather than computing a
    // speed of zero from it. Without this, an unconfigured circumference
    // silently suppressed the GPS fallback.
    if (_out.wheelRpmValid && wheelCircumferenceMm > 0) {
        _out.wheelSpeedKmh = _out.wheelRpm * wheelCircumferenceMm * 0.00006f;
        _out.speedKmh = _out.wheelSpeedKmh;
    } else if (f.gpsSpeedKmh.valid) {
        _out.speedKmh = (float)f.gpsSpeedKmh.value;
    }

    // --- Stage 7: grade --------------------------------------------------------
    // The raw grade is vario (m/s -> km/h) / speed (km/h) * 100 for percent.
    // Pressure-rate noise can still make grade jump, so apply a first-order
    // low-pass filter without disturbing the altitude fusion state.
    //
    // Minimum speed for meaningful grade calculation (km/h). Below this,
    // raw grade is forced to 0 -- dividing by near-zero speed would produce
    // absurd values (e.g. -500% at 0.1 km/h). The filter then decays toward 0.
    static constexpr float GRADE_MIN_SPEED_KMH = 5.0f;

    float rawGradePct = 0.0f;
    if (_out.speedKmh >= GRADE_MIN_SPEED_KMH && _out.varioValid) {
        rawGradePct = _out.varioMs * 3.6f * 100.0f / _out.speedKmh;
    }

    if (!_hasGradeSample) {
        // Initialize the filter with the first sample to avoid a long ramp.
        _filteredGradePct = rawGradePct;
        _hasGradeSample = true;
    } else {
        // Exponential moving average: y[n] = y[n-1] + alpha * (x[n] - y[n-1])
        _filteredGradePct += GRADE_FILTER_ALPHA * (rawGradePct - _filteredGradePct);
    }

    _out.gradePct = _filteredGradePct;

    // --- Stage 8: cadence ------------------------------------------------------
    // Derive cadence from the crank counter and its native 1/1024 s event clock.
    _out.cadenceRpm = updateEventRate(f.crankRevs, _crankRate, f.tickStartMs,
                                  CSC_CRANK_STALE_TIMEOUT_MS,
                                  0.4f,
                                  1000,   // margin ms
                                  500,    // decay duration ms
                                  _out.crankRevsValid);
    _out.cadenceValid = _out.crankRevsValid;

    // --- Stage 9: gear ratio ---------------------------------------------------
    // Gear ratio = wheel RPM / crank RPM. Both must be live and cadence must
    // be above minimum (avoid division by near-zero when coasting/stopped).
    _out.gearRatioValid = false;
    _out.gearRatio = 0.0f;
    if (_out.wheelRpmValid && _out.cadenceValid &&
        _wheelRate.fresh && _crankRate.fresh &&
        _out.cadenceRpm >= GEAR_RATIO_MIN_CADENCE_RPM) {
        _out.gearRatio = _out.wheelRpm / _out.cadenceRpm;
        _out.gearRatioValid = true;
    }

    // --- Stage 10: energy (integral of power) ----------------------------------
    // Accumulate energy from power meter data. dt from the RTC tick cadence.
    // E(kJ) = P(W) * dt(s) / 1000
    if (f.powerWatts.live && dtSec > 0.0f) {
        _energyKj += f.powerWatts.value * dtSec / 1000.0f;
    }
    _out.energyKj = _energyKj;

    // --- Stage 11: acceleration (derivative of speed) --------------------------
    // a = dv/dt. Use the selected speed and RTC interval.
    _out.accelMs2 = 0.0f;
    if (_hasPrevSpeed && dtSec > 0.0f) {
        float speedMs = _out.speedKmh / 3.6f;
        _out.accelMs2 = (speedMs - _prevSpeedMs) / dtSec;
    }
    _prevSpeedMs = _out.speedKmh / 3.6f;
    _hasPrevSpeed = true;

    // --- Stage 12: estimated power (physics model) -----------------------------
    // Estimate power from speed, grade, and total (rider + bike) mass when no
    // power meter is connected.
    // P = (F_roll + F_gravity + F_air + F_accel) * v / efficiency
    const float totalMassKg = profile.totalMassKg();
    _out.estPowerValid = false;
    _out.estPowerWatts = 0.0f;
    if (_out.speedKmh >= GRADE_MIN_SPEED_KMH && _out.varioValid) {
        float v = _out.speedKmh / 3.6f;  // speed in m/s
        float gradeFrac = _out.gradePct / 100.0f;  // grade as fraction

        // Rolling resistance: F_rr = CRR * m * g * cos(theta) ≈ CRR * m * g (small angles)
        float f_roll = EST_POWER_CRR * totalMassKg * STANDARD_GRAVITY;

        // Gravity: F_g = m * g * sin(theta) ≈ m * g * grade (small angles)
        float f_gravity = totalMassKg * STANDARD_GRAVITY * gradeFrac;

        // Aerodynamic drag: F_ad = 0.5 * rho * CdA * v^2
        float f_air = 0.5f * EST_POWER_AIR_DENSITY * EST_POWER_CDA * v * v;

        // Acceleration: F_a = m * a
        float f_accel = totalMassKg * _out.accelMs2;

        // Total force * velocity = power, with drivetrain loss
        float power = (f_roll + f_gravity + f_air + f_accel) * v * EST_POWER_DRIVETRAIN_LOSS;

        // Only positive power is meaningful (can't estimate regenerative braking)
        _out.estPowerWatts = max(0.0f, power);
        _out.estPowerValid = true;
    }

    // --- Stage 13: total ascent / descent --------------------------------------
    // Accumulate from vario (vertical velocity) when valid.
    if (_out.varioValid && dtSec > 0.0f) {
        float deltaAlt = _out.varioMs * dtSec;  // metres changed this tick
        if (deltaAlt > 0.0f) {
            _totalAscentM += deltaAlt;
        } else {
            _totalDescentM += -deltaAlt;  // store as positive value
        }
    }
    _out.totalAscentM = _totalAscentM;
    _out.totalDescentM = _totalDescentM;

    // --- Stage 14: coasting detection ------------------------------------------
    // A live power meter provides the direct coasting indication. Without
    // one, a crank sensor is safer than treating every moving sample as coast.
    if (_out.speedKmh >= COASTING_MIN_SPEED_KMH) {
        if (f.powerWatts.live) {
            _out.coasting = f.powerWatts.value <= COASTING_MAX_POWER_W;
        } else {
            _out.coasting = !_out.cadenceValid || _out.cadenceRpm < 10.0f;
        }
    } else {
        _out.coasting = false;
    }

    // --- Stage 14b: fitness channels (calories, zones, NP/IF/TSS) --------------
    // Runs after the power stages so it can pick between the power meter and
    // the physics estimate. dtSec is shared with stages 10-13 above.
    {
        const float powerWatts = f.powerWatts.live ? f.powerWatts.value : 0.0f;
        _fitness.update(f, profile, dtSec, powerWatts, _out.estPowerWatts);
        const FitnessOutput& fit = _fitness.out();
        _out.caloriesKcal     = fit.caloriesKcal;
        _out.hrZone           = fit.hrZone;
        _out.powerZone        = fit.powerZone;
        _out.normalizedPowerW = fit.normalizedPowerW;
        _out.avg3sPowerW      = fit.avg3sPowerW;
        _out.intensityFactor  = fit.intensityFactor;
        _out.tss              = fit.tss;
        for (int i = 0; i < 5; i++) _out.timeInZoneSec[i] = fit.timeInZoneSec[i];
    }

    // --- Stage 14c: watts per kg -------------------------------------------------
    // Best available power over rider mass; 0 when neither source is live.
    {
        const float power = f.powerWatts.live ? f.powerWatts.value : _out.estPowerWatts;
        const float riderMass = profile.riderMassKg;
        _out.wattsPerKg = (power > 0.0f && riderMass > 0.0f) ? power / riderMass : 0.0f;
    }

    // --- Stage 14d: VAM (vertical ascent rate) ------------------------------------
    // vario in m/s -> m/h. Gated on speed so stoplight vario noise doesn't
    // read as climbing.
    _out.vamMph = (_out.varioValid && _out.speedKmh > GRADE_MIN_SPEED_KMH)
                  ? _out.varioMs * 3600.0f : 0.0f;

    // --- Stage 14e: GNSS quality ---------------------------------------------------
    // Asymmetric hysteresis: demoting needs several consecutive degraded
    // samples, promotion is immediate (fail loud, recover fast).
    {
        uint8_t rawQ = 0;   // Good
        if (!f.gpsPos.valid ||
            (f.gpsHdop.valid && f.gpsHdop.value > GPS_POOR_HDOP) ||
            (f.gpsSatsUsed.valid && f.gpsSatsUsed.value < GPS_POOR_SATS)) {
            rawQ = 2;       // Poor
        } else if ((f.gpsHdop.valid && f.gpsHdop.value > GPS_FAIR_HDOP) ||
                   (f.gpsSatsUsed.valid && f.gpsSatsUsed.value < GPS_FAIR_SATS)) {
            rawQ = 1;       // Fair
        }

        if (rawQ > _gpsQuality) {
            if (++_gpsDegradeTicks >= GPS_DEGRADE_TICKS) {
                _gpsQuality = rawQ;
                _gpsDegradeTicks = 0;
            }
        } else {
            _gpsQuality = rawQ;
            _gpsDegradeTicks = 0;
        }
        _out.gpsQuality = _gpsQuality;
    }

    // --- Stage 14f: gear-shift detection -------------------------------------------
    // A confirmed shift is a sustained gear-ratio step away from the tracked
    // stable value (see GEAR_SHIFT_* constants). Tracks the stable ratio so
    // each cassette/chainring position is a new reference, not a drift.
    {
        bool shifted = false;
        const uint32_t now = f.tickStartMs;

        // A different sensor means the old ratio isn't comparable: re-anchor silently.
        if (_wheelRate.sourceId != _gearWheelSrc ||
            _crankRate.sourceId != _gearCrankSrc) {
            _gearWheelSrc = _wheelRate.sourceId;
            _gearCrankSrc = _crankRate.sourceId;
            _hasStableGear    = false;
            _hasGearCandidate = false;
        }

        // Sample only when the crank is really driving the wheel. Coasting,
        // soft-pedalling (power meter) and decaying estimates are excluded.
        const bool driven =
            !_out.coasting &&
            !(f.powerWatts.live && f.powerWatts.value < GEAR_SHIFT_MIN_POWER_W);
        const bool sampleOk =
            _out.gearRatioValid && driven &&
            _out.cadenceRpm >= GEAR_SHIFT_MIN_CADENCE_RPM &&
            _out.wheelRpm   >= GEAR_SHIFT_MIN_WHEEL_RPM;

        if (!sampleOk) {
            // Hold time must be continuous: a gap restarts the candidate.
            // _stableGear is kept, so a shift made while coasting is still
            // detected once pedalling resumes.
            _hasGearCandidate = false;
        } else {
            const float r = _out.gearRatio;
            if (!_hasStableGear) {
                _stableGear = r;
                _hasStableGear = true;
                _hasGearCandidate = false;
            } else {
                const float dev = fabsf(r - _stableGear) / _stableGear;
                if (dev < GEAR_SHIFT_REL_BAND) {
                    // Inside the held gear's band: trim the reference very
                    // slowly (time-based) and drop any candidate.
                    if (dtSec > 0.0f)
                        _stableGear += (dtSec / GEAR_FOLLOW_TAU_S) * (r - _stableGear);
                    _hasGearCandidate = false;
                } else if (!_hasGearCandidate ||
                           fabsf(r - _gearCandidate) / _gearCandidate > GEAR_CANDIDATE_BAND) {
                    // Outside the band but not yet settled: (re)start the timer here.
                    _gearCandidate = r;
                    _gearCandidateSinceMs = now;
                    _hasGearCandidate = true;
                } else if (now - _gearCandidateSinceMs >= GEAR_SHIFT_HOLD_MS &&
                           (_shiftCount == 0 ||
                            now - _lastShiftMs >= GEAR_SHIFT_MIN_INTERVAL_MS)) {
                    _stableGear = r;
                    _hasGearCandidate = false;
                    _lastShiftMs = now;
                    _shiftCount++;
                    shifted = true;
                }
            }
        }
        _out.gearShifted = shifted;
        _out.shiftCount  = _shiftCount;
    }

    // --- Stage 15: independent GPS and wheel distance estimates ---------------
    updateDistance(f, wheelCircumferenceMm);

    _prev = f;
    _hasPrev = true;
}

void FusionEngine::updateDistance(const MeasurementFrame& f,
                                  uint16_t wheelCircumferenceMm) {
    _out.distanceDeltaM = 0.0f;
    _out.gpsDistanceDeltaM = 0.0f;
    _out.wheelDistanceDeltaM = 0.0f;

    // Count each committed GPS position once, even though the same fix is
    // carried through multiple HAL frames.
    if (!_hasPrev || f.gpsPos.seq != _prev.gpsPos.seq) {
        if (f.gpsPos.valid && _hasLastPos) {
            double deg2rad = M_PI/180.0;
            double theta1 = _lastLat*deg2rad;
            double theta2 = f.gpsPos.lat*deg2rad;
            double phi1   = _lastLng*deg2rad;
            double phi2   = f.gpsPos.lng*deg2rad;

            double s1 = sin((theta2 - theta1)/2.0);
            s1 = s1*s1;
            double c1 = cos(theta1) * cos(theta2);
            double s2 = sin((phi2-phi1)/2.0);
            s2 = s2*s2;

            _out.gpsDistanceDeltaM =
                2.0*6371000.0*asin(sqrt(s1+c1*s2));
        }
        _lastLat = f.gpsPos.lat;
        _lastLng = f.gpsPos.lng;
        _hasLastPos = f.gpsPos.valid;
    }
    if (!f.gpsPos.valid) _hasLastPos = false;
    _gpsTotalDistanceM += _out.gpsDistanceDeltaM;
    _out.gpsTotalDistanceM = _gpsTotalDistanceM;

    // CSC counters are cumulative and may wrap; unsigned subtraction gives
    // the revolution delta while the source identity remains unchanged.
    if (!f.wheelRevs.valid || f.wheelRevs.sourceId == 0) {
        _hasLastWheelCounter = false;
    } else if (!_hasLastWheelCounter ||
               f.wheelRevs.sourceId != _lastWheelSourceId) {
        _lastWheelCounter = f.wheelRevs.counter;
        _lastWheelSourceId = f.wheelRevs.sourceId;
        _hasLastWheelCounter = true;
    } else {
        const uint32_t revolutions = f.wheelRevs.counter - _lastWheelCounter;
        _lastWheelCounter = f.wheelRevs.counter;
        if (_out.wheelRevsValid && wheelCircumferenceMm > 0) {
            _out.wheelDistanceDeltaM =
                (float)revolutions * (float)wheelCircumferenceMm * 0.001f;
        }
    }
    _wheelTotalDistanceM += _out.wheelDistanceDeltaM;
    _out.wheelTotalDistanceM = _wheelTotalDistanceM;

    // Keep the existing ride-distance topics as a preferred total: wheel
    // odometry avoids GPS jitter, and GPS remains the fallback.
    const bool wheelDistanceAvailable =
        _out.wheelRevsValid && wheelCircumferenceMm > 0;
    _out.distanceDeltaM = wheelDistanceAvailable
        ? _out.wheelDistanceDeltaM : _out.gpsDistanceDeltaM;
    _totalDistanceM += _out.distanceDeltaM;
    _out.totalDistanceM = _totalDistanceM;
}