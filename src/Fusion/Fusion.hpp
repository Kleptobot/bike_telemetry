#ifndef FUSION_H
#define FUSION_H

#include "AltitudeFusion.hpp"
#include "FitnessFusion.hpp"
#include "HAL/Measurements.hpp"

// =============================================================================
// FusionEngine -- the App layer's interpretation stage.
//
// Consumes the HAL's MeasurementFrame (raw, timestamped facts) and produces
// the derived channels: fused altitude/barometric vario, selected speed, grade, and
// per-gate distance. This is where "what the world did" becomes "what it
// means": nothing here belongs in HAL, and nothing acquired belongs here.
//
// Every stage runs once per App tick, gated on per-channel sequence numbers or
// native event counters, so estimators use the source's actual sampling interval
// regardless of how fast the main loop spins or how busy the I2C bus got.
// =============================================================================

struct DerivedChannels {
    // Altitude: fused while the barometer reports, otherwise the last GPS
    // altitude -- exactly the fallback getAltitude() used to perform.
    float altitudeM     = 0.0f;
    bool  altitudeValid = false;
    // Raw baro altitude computed from pressure and P0_local, BEFORE the
    // filter's bias trim. Diagnostic: compare against GpsAltitude to tell a
    // GPS-anchor error (both off together) from a filter-state error
    // (Altitude off alone).
    float baroAltitudeM      = 0.0f;
    bool  baroAltitudeValid  = false;
    float baroSeaLevelPressurePa = 0.0f;
    bool  baroPressureCalibrated = false;
    // Smoothed vertical rate derived from pressure-altitude changes.
    float varioMs       = 0.0f;
    bool  varioValid    = false;
    // IMU-derived diagnostics and complementary vertical-motion estimate.
    float imuVerticalAccelerationMs2 = 0.0f;
    float imuVerticalVelocityMs = 0.0f;
    // Best available speed: wheel-derived speed when configured, otherwise GPS.
    float speedKmh      = 0.0f;
    // Speed calculated from wheel RPM and configured circumference; 0 when
    // wheel data or circumference is unavailable.
    float wheelSpeedKmh = 0.0f;
    // Grade: vario converted to km/h over speed, as a percentage.
    float gradePct      = 0.0f;
    // Preferred per-tick ride distance: wheel odometry when live and
    // configured, otherwise GPS displacement.
    float distanceDeltaM = 0.0f;
    // Preferred accumulated ride distance, reset at the start of a ride.
    float totalDistanceM = 0.0f;
    // Independent GPS and wheel odometry distance streams, in metres.
    float gpsDistanceDeltaM = 0.0f;
    float gpsTotalDistanceM = 0.0f;
    float wheelDistanceDeltaM = 0.0f;
    float wheelTotalDistanceM = 0.0f;
    // Ambient temperature: barometer's own sensor when valid, otherwise the
    // RTC's. This fold used to live in HAL::update() -- it is an interpretation
    // (which source to trust), not an acquisition, so it belongs here.
    float temperatureC   = 0.0f;

    // --- New derived signals ---
    // Cadence in RPM (from crank sensor). 0 when no crank data available.
    float cadenceRpm    = 0.0f;
    bool  cadenceValid  = false;
    // Filtered wheel speed in revolutions per minute. 0 when unavailable.
    float wheelRpm      = 0.0f;
    bool  wheelRpmValid = false;
    bool  wheelRevsValid = false;
    bool  crankRevsValid = false;
    // Gear ratio: wheel RPM / crank RPM. Dimensionless, 0 when not computable.
    // Higher = harder gear. Guarded: requires both sensors live and cadence > min.
    float gearRatio     = 0.0f;
    bool  gearRatioValid = false;
    // Accumulated energy in kilojoules (integral of power over time).
    float energyKj      = 0.0f;
    // Acceleration in m/s^2 (derivative of speed). Positive = accelerating.
    float accelMs2      = 0.0f;
    // Estimated power in watts (physics-based from speed, grade, mass).
    // Used when no power meter is connected.
    float estPowerWatts = 0.0f;
    bool  estPowerValid = false;
    // Total accumulated ascent in metres (from positive vario).
    float totalAscentM  = 0.0f;
    // Total accumulated descent in metres (from negative vario, stored positive).
    float totalDescentM = 0.0f;
    // Coasting detection: true when speed is significant but power is negligible.
    bool  coasting      = false;
    // Fitness channels -- accumulated by FitnessFusion over the current ride
    // (reset exactly when distance resets, i.e. logging start).
    float caloriesKcal       = 0.0f;
    uint8_t hrZone           = 0;      // 0 = no HR / below zone 1; else 1..5
    uint8_t powerZone        = 0;      // 0 = no power / FTP unset; else 1..5
    float normalizedPowerW   = 0.0f;   // 30 s rolling NP (power meter)
    float intensityFactor    = 0.0f;   // NP / FTP
    float tss                = 0.0f;   // accumulated TSS
    // Seconds accumulated in each HR zone: index 0..4 == zone1..zone5.
    float timeInZoneSec[5]   = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
    // 3 s rolling display power (meter when live, else physics estimate).
    float avg3sPowerW        = 0.0f;
    // Current power (meter or estimate) per kg of rider mass; 0 when neither
    // source is available or the rider mass is unset.
    float wattsPerKg         = 0.0f;
    // Vertical ascent rate (vario) in metres per hour; 0 when stationary.
    float vamMph             = 0.0f;
    // GNSS fix quality: 0 = Good, 1 = Fair, 2 = Poor (see GpsQuality thresholds).
    uint8_t gpsQuality       = 0;
    // Gear-shift detection (from gearRatio step changes; see FusionEngine).
    uint32_t shiftCount      = 0;      // detected shifts this ride (reset with distance)
    bool     gearShifted     = false;  // true on the tick a shift was confirmed
};

class FusionEngine {
public:
    // One call per App tick. wheelCircumferenceMm comes from the bike stats
    // model and profile is the per-tick snapshot of the rider's bio/bike
    // settings (mass, age, FTP, zone starts), so the estimators need no
    // knowledge of where they are stored.
    void update(const MeasurementFrame& f, uint16_t wheelCircumferenceMm,
                const FitnessProfile& profile);

    // Zero the accumulated ride distance. Called by App when logging starts
    // or the SD card state changes (previously TelemetryDataProvider::resetDistance).
    // Ride-scoped energy and FitnessFusion accumulators reset here too.
    void resetDistance() {
        _totalDistanceM = 0.0f;
        _gpsTotalDistanceM = 0.0f;
        _wheelTotalDistanceM = 0.0f;
        _energyKj = 0.0f;
        _fitness.reset();
        _shiftCount = 0;
        _hasStableGear = false;
        _hasGearCandidate = false;
        _lastShiftMs = 0;
        _totalAscentM = 0.0f;
        _totalDescentM = 0.0f;
    }

    const DerivedChannels& out() const { return _out; }

private:
    struct EventRateState {
        static constexpr uint8_t  HIST = 4;
        // Longest sensor-time span the window may cover (1/1024 s units, ~5 s).
        // Oldest events are dropped beyond this, but never below 2 entries.
        static constexpr uint32_t MAX_WINDOW_TICKS = 5120;
        // Staleness must always fire well before a single interval can alias
        // against the 16-bit sensor clock (64 s).
        static constexpr uint32_t MAX_STALE_TIMEOUT_MS = 60000;

        uint32_t sourceId = 0;
        uint32_t histCounter[HIST] = {};
        uint32_t histTime[HIST]    = {};   // UNWRAPPED sensor time, 1/1024 s, arbitrary origin
        uint16_t lastRawTime       = 0;    // last raw 16-bit sensor timestamp, for unwrapping
        uint8_t  histCount = 0;

        uint32_t lastEventMs    = 0;
        uint32_t lastIntervalMs = 0;
        float    filteredRpm    = 0.0f;
        bool     hasBaseline    = false;
        bool     hasRate        = false;
        bool     fresh          = false;   // estimate is current (not decaying/stale)
    };

    AltitudeFusion _alt;
    FitnessFusion _fitness;

    // Previous frame, for per-channel sequence-number gating.
    MeasurementFrame _prev{};
    bool _hasPrev = false;
    EventRateState _wheelRate{};
    EventRateState _crankRate{};

    // Independent GPS and wheel distance source baselines.
    double _lastLat = 0.0, _lastLng = 0.0;
    bool   _hasLastPos = false;
    uint32_t _lastWheelCounter = 0;
    uint32_t _lastWheelSourceId = 0;
    bool _hasLastWheelCounter = false;

    // Low-pass filter state for grade smoothing.
    // The raw grade inherits pressure-rate noise. A first-order EMA smooths
    // the output without disturbing the altitude fusion state.
    float _filteredGradePct = 0.0f;
    bool  _hasGradeSample = false;

    // Grade filter alpha: lower = smoother but more lag, higher = more responsive.
    // 0.1 gives ~10-sample time constant, good for steady-state grade readings.
    static constexpr float GRADE_FILTER_ALPHA = 0.1f;

    // --- State for new derived signals ---
    // Energy accumulator state (integral of power over time).
    float _energyKj = 0.0f;
    // Previous speed for acceleration calculation.
    float _prevSpeedMs = 0.0f;
    bool  _hasPrevSpeed = false;
    // Total ascent/descent accumulators.
    float _totalAscentM = 0.0f;
    float _totalDescentM = 0.0f;
    // Accumulated ride distance (metres); zeroed by resetDistance().
    float _totalDistanceM = 0.0f;
    float _gpsTotalDistanceM = 0.0f;
    float _wheelTotalDistanceM = 0.0f;

    // --- Gear-shift detection state ---
    float    _stableGear           = 0.0f;   // ratio of the currently held gear
    bool     _hasStableGear        = false;
    float    _gearCandidate        = 0.0f;   // where the ratio settled after leaving the band
    uint32_t _gearCandidateSinceMs = 0;
    bool     _hasGearCandidate     = false;
    uint32_t _lastShiftMs          = 0;
    uint32_t _shiftCount           = 0;
    uint32_t _gearWheelSrc         = 0;      // re-anchor silently if a sensor changes
    uint32_t _gearCrankSrc         = 0;

    // --- GNSS quality state ---
    uint8_t _gpsQuality     = 0;      // 0 Good, 1 Fair, 2 Poor
    uint8_t _gpsDegradeTicks = 0;     // consecutive samples worse than current

    // --- Constants for derived calculations ---
    // Estimated power physics model parameters.
    // Total mass (rider + bike) in kg comes from FitnessProfile::totalMassKg(),
    // so the physics estimate tracks the rider/bike settings on the SD card.
    // Rolling resistance coefficient (asphalt, typical tyres).
    static constexpr float EST_POWER_CRR = 0.005f;
    // Aerodynamic drag coefficient * frontal area (CdA), m^2.
    static constexpr float EST_POWER_CDA = 0.4f;
    // Air density at sea level, kg/m^3.
    static constexpr float EST_POWER_AIR_DENSITY = 1.225f;
    // Drivetrain efficiency loss factor (multiply result by this).
    static constexpr float EST_POWER_DRIVETRAIN_LOSS = 1.03f;
    // Minimum cadence for valid gear ratio calculation (RPM).
    static constexpr float GEAR_RATIO_MIN_CADENCE_RPM = 20.0f;
    // Coasting detection thresholds.
    static constexpr float COASTING_MIN_SPEED_KMH = 10.0f;
    static constexpr float COASTING_MAX_POWER_W = 10.0f;

    // Gear-shift detection: a shift is confirmed when the gear ratio moves
    // away from the tracked stable value by at least GEAR_SHIFT_DELTA for
    // GEAR_SHIFT_CONFIRM_TICKS consecutive valid samples (rejects momentary
    // cadence/speed noise), with cadence above the gear-ratio minimum.
    // A shift = ratio leaves a band around the held gear AND then stays put
    // (within CANDIDATE_BAND) for HOLD_MS of continuous driven samples.
    static constexpr float    GEAR_SHIFT_REL_BAND       = 0.055f;  // 5.5% (smallest cassette step ~6%)
    static constexpr float    GEAR_CANDIDATE_BAND       = 0.03f;   // new position must be stable to 3%
    static constexpr uint32_t GEAR_SHIFT_HOLD_MS        = 1000;
    static constexpr uint32_t GEAR_SHIFT_MIN_INTERVAL_MS = 1500;   // lockout after a confirmed shift
    static constexpr float    GEAR_FOLLOW_TAU_S         = 8.0f;    // slow reference trim, time-based
    // Only sample the ratio while the drivetrain is actually driving the wheel.
    static constexpr float    GEAR_SHIFT_MIN_CADENCE_RPM = 30.0f;
    static constexpr float    GEAR_SHIFT_MIN_WHEEL_RPM   = 20.0f;
    static constexpr float    GEAR_SHIFT_MIN_POWER_W     = 20.0f;  // when a power meter is live

    // GNSS quality: Poor when there is no fix, HDOP is very high or too few
    // satellites; Fair one band up. A demotion needs GPS_DEGRADE_TICKS
    // consecutive worse samples (hysteresis); promotion is immediate.
    static constexpr float   GPS_POOR_HDOP   = 2.5f;
    static constexpr float   GPS_FAIR_HDOP   = 1.5f;
    static constexpr uint8_t GPS_POOR_SATS   = 4;
    static constexpr uint8_t GPS_FAIR_SATS   = 6;
    static constexpr uint8_t GPS_DEGRADE_TICKS = 3;

    DerivedChannels _out{};

    float updateEventRate(const EventCount& event, EventRateState& state,
                          uint32_t nowMs, uint32_t staleTimeoutMs,
                          float filterAlpha,
                          uint32_t decayMarginMs, uint32_t decayDurationMs,
                          bool& valid);
    void updateDistance(const MeasurementFrame& f, uint16_t wheelCircumferenceMm);
};

#endif /* FUSION_H */