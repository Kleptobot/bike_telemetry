#include "Fusion/FitnessFusion.hpp"
#include <math.h>

// ---------------------------------------------------------------------------
// Zone classification ------------------------------------------------------
// ---------------------------------------------------------------------------

uint8_t FitnessFusion::hrZoneFor(float bpm, const FitnessProfile& p) const {
    if (bpm <= 0.0f) return 0;
    if (bpm >= p.zoneStartsBpm[4]) return 5;
    if (bpm >= p.zoneStartsBpm[3]) return 4;
    if (bpm >= p.zoneStartsBpm[2]) return 3;
    if (bpm >= p.zoneStartsBpm[1]) return 2;
    if (bpm >= p.zoneStartsBpm[0]) return 1;
    return 0;
}

uint8_t FitnessFusion::powerZoneFor(float watts, const FitnessProfile& p) const {
    // Standard seven-zone-by-power collapses to five unless FTP is set.
    if (watts <= 0.0f || p.ftpWatts == 0) return 0;
    const float frac = watts / (float)p.ftpWatts;
    if (frac >= 1.05f) return 5;   // > 105 % FTP: VO2 / anaerobic
    if (frac >= 0.90f) return 4;   // 90-105 %: threshold
    if (frac >= 0.75f) return 3;   // 75-90 %: tempo
    if (frac >= 0.55f) return 2;   // 55-75 %: endurance
    return 1;                      // < 55 %: recovery
}

// ---------------------------------------------------------------------------
// Calorie rate ----------------------------------------------------------------
// ---------------------------------------------------------------------------

float FitnessFusion::hrCaloriePerSec(float bpm, const FitnessProfile& p) const {
    // Key et al. (1989) male/female estimates, expressed as kcal per second.
    // The constants (including the sign of the mass term) are taken verbatim
    // from TCXLogger::writeLapHeader so the live tile integrates to exactly
    // the same total the TCX lap header reports. "Other" averages the two,
    // mirroring the logger's midpoint behaviour.
    const float age  = p.ageYears;
    const float mass = p.riderMassKg;

    const float f = (age * 0.074f - mass * 0.1265672342f + bpm * 0.4472f - 20.4022f) / 251.1f;
    const float m = (age * 0.2017f + mass * 0.1992094632f + bpm * 0.6309f - 55.0969f) / 251.1f;

    switch (p.caloricProfile) {
        case CaloricProfile::Female: return f;
        case CaloricProfile::Male:   return m;
        case CaloricProfile::Other:
        default:                     return (m + f) * 0.5f;
    }
}

// ---------------------------------------------------------------------------
// NP rolling window -----------------------------------------------------------
// ---------------------------------------------------------------------------

void FitnessFusion::samplePower(float npWatts, float p3Watts, time_t sec) {
    // Gate to one sample per RTC second so the 30-slot ring really is 30 s
    // no matter how fast the main loop spins or how busy the I2C bus got.
    if (_hasNpSec && sec == _lastNpSec) return;
    _lastNpSec = sec;
    _hasNpSec  = true;
    _npRideSeconds++;

    if (_npPowerCount >= NP_WINDOW) {
        _npPowerSum -= _npPowerRing[_npPowerIdx];
    } else {
        _npPowerCount++;
    }
    _npPowerRing[_npPowerIdx] = npWatts;
    _npPowerSum += npWatts;
    _npPowerIdx = (_npPowerIdx + 1) % NP_WINDOW;

    if (_npPowerCount >= NP_WINDOW) {
        const float avg30 = _npPowerSum / (float)NP_WINDOW;
        const double avg30sq = (double)avg30 * (double)avg30;
        _npRideSum4 += avg30sq * avg30sq;
        _npRideCount++;
    }

    _p3Sum += p3Watts - _p3Ring[_p3Idx];
    _p3Ring[_p3Idx] = p3Watts;
    _p3Idx = (_p3Idx + 1) % P3_WINDOW;
    if (_p3Count < P3_WINDOW) _p3Count++;
}

void FitnessFusion::updateNp() {
    if (_npRideCount == 0) {
        _out.normalizedPowerW = 0.0f;
        return;
    }
    // NP = (mean of completed 30 s power-average fourth powers)^(1/4).
    const double mean4 = _npRideSum4 / (double)_npRideCount;
    _out.normalizedPowerW = (mean4 > 0.0)
        ? (float)pow(mean4, 0.25)
        : 0.0f;
}

void FitnessFusion::updateP3() {
    _out.avg3sPowerW = (_p3Count == 0) ? 0.0f : _p3Sum / (float)_p3Count;
}

// ---------------------------------------------------------------------------
// Update / reset ----------------------------------------------------------------
// ---------------------------------------------------------------------------

void FitnessFusion::update(const MeasurementFrame& f, const FitnessProfile& profile,
                           float dtSec, float powerWatts, float estPowerWatts) {
    // No usable tick interval this round (first tick, RTC stall, or a
    // > 5 s gap): nothing can be integrated or classified meaningfully.
    if (!(dtSec > 0.0f && dtSec < 5.0f)) return;

    const float bpm = f.heartRateBpm.live ? f.heartRateBpm.value : 0.0f;
    const bool powerMeterLive = f.powerWatts.live;

    // --- HR zone and time in zone ------------------------------------------
    _out.hrZone = hrZoneFor(bpm, profile);
    if (_out.hrZone >= 1 && _out.hrZone <= HR_ZONES) {
        _out.timeInZoneSec[_out.hrZone - 1] += dtSec;
    }

    // --- Calories: power meter > physics estimate > HR -----------------------
    // Mechanical kJ -> dietary kcal at ~24 % gross efficiency:
    //   kcal = kJ / (EFFICIENCY * kJ_per_kcal)   (180 W for an hour ~ 645 kcal)
    float kcal = 0.0f;
    if (powerMeterLive) {
        kcal = powerWatts * dtSec / 1000.0f / (EFFICIENCY * KJ_TO_KCAL);
    } else if (!powerMeterLive && estPowerWatts > 0.0f) {
        kcal = estPowerWatts * dtSec / 1000.0f / (EFFICIENCY * KJ_TO_KCAL);
    } else if (!powerMeterLive && bpm > 0.0f) {
        kcal = hrCaloriePerSec(bpm, profile) * dtSec;
    }
    if (kcal > 0.0f) {
        _out.caloriesKcal += kcal;
    }

    // --- Normalized Power + power zone (power meter only) --------------------
    // The 3 s display ring takes the best available source each second: the
    // power meter when live, otherwise the physics estimate (0 when neither).
    const float displayPower = powerMeterLive
        ? powerWatts
        : (estPowerWatts > 0.0f ? estPowerWatts : 0.0f);
    samplePower(powerMeterLive ? powerWatts : 0.0f, displayPower, f.rtcNow.value);
    updateNp();
    updateP3();
    _out.powerZone = powerZoneFor(powerWatts, profile);

    // --- Intensity Factor and TSS ---------------------------------------------
    if (profile.ftpWatts > 0 && _out.normalizedPowerW > 0.0f) {
        _out.intensityFactor = _out.normalizedPowerW / (float)profile.ftpWatts;
        // TSS = n * NP * IF / (FTP * 3600) * 100.
        if (_npRideSeconds > 0) {
            _out.tss = (float)_npRideSeconds
                * _out.normalizedPowerW
                * _out.intensityFactor
                / ((float)profile.ftpWatts * 3600.0f)
                * 100.0f;
        }
    } else {
        _out.intensityFactor = 0.0f;
        _out.tss = 0.0f;
    }
}

void FitnessFusion::reset() {
    _out = FitnessOutput{};
    _npPowerCount = 0;
    _npPowerIdx   = 0;
    _npPowerSum   = 0.0f;
    _npRideSum4   = 0.0;
    _npRideCount  = 0;
    _npRideSeconds = 0;
    for (uint8_t i = 0; i < NP_WINDOW; i++) _npPowerRing[i] = 0.0f;
    _hasNpSec = false;
    _lastNpSec = -1;
    _p3Count = 0;
    _p3Idx   = 0;
    _p3Sum   = 0.0f;
    for (uint8_t i = 0; i < P3_WINDOW; i++) _p3Ring[i] = 0.0f;
}