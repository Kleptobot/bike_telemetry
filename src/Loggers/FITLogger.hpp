#ifndef FITLOGGER_H
#define FITLOGGER_H

#include "ILogger.hpp"
#include "FITWriter.hpp"
 
// ---------------------------------------------------------------------------
// FitLogger : public ILogger
//
// FIT-format counterpart to TCXLogger -- both implement ILogger, so call
// sites elsewhere in the firmware can hold an ILogger* and not care which
// concrete logger is active.
//
// Notes on the real Lap struct (from ILogger.hpp):
//   - totalDistance / totalHRM / totalCadence are treated as PER-LAP
//     accumulators (i.e. reset at each newLap(), not cumulative-for-activity
//     like Trackpoint::distance is). totalHRM/totalCadence are running sums
//     intended for averaging (sum / parts), matching `parts` as sample count.
//   - If your TCXLogger actually treats any of these differently (e.g.
//     totalDistance as activity-cumulative), say so and I'll adjust --
//     the two loggers should agree on what these fields mean since they
//     share the one Lap struct.
// ---------------------------------------------------------------------------
 
class FITLogger : public ILogger {
public:
    // storage must outlive the FitLogger.
    explicit FITLogger(IStorage* storage) : _writer(storage) {}
 
    bool startLogging(const timeData& currentTime) override;
    bool addTrackpoint(const Trackpoint& tp, const timeData& currentTime) override;
    bool newLap(const timeData& currentTime) override;
 
    const timeDuration elapsed_Total() const override { return _currentTime - _startTime; }
    // laps.back() on an empty vector is undefined behaviour. It is empty
    // whenever startLogging bailed out (e.g. the file would not open), and
    // App::update calls this every iteration while in AppState::LOGGING.
    const timeDuration elapsed_Lap() const override {
        if (laps.empty()) return timeDuration(0);
        return _currentTime - laps.back().startTime;
    }
 
private:
    FitWriter _writer;   // _startTime/_currentTime inherited from ILogger
    bool doFinaliseLogging() override;
 
    double _lastDistanceM = 0;   // most recent cumulative distance seen (from Trackpoint::distance)
    double _lapStartDistanceM = 0; // cumulative distance at the start of the current lap,
                                    // used to derive this lap's totalDistance on rollover
 
    double _lastCalories = 0;        // most recent cumulative calories (from Trackpoint::calories)
    double _lapStartCalories = 0;    // cumulative calories at the start of the current lap

    bool _definitionsWritten = false;
    bool _open = false;   // did the .fit file actually open?
    void writeDefinitionsOnce();
 
    // local message type IDs (0-15 max per FIT spec; we use a handful)
    static constexpr uint8_t LOCAL_FILE_ID  = 0;
    static constexpr uint8_t LOCAL_RECORD   = 1;
    static constexpr uint8_t LOCAL_LAP      = 2;
    static constexpr uint8_t LOCAL_SESSION  = 3;
    static constexpr uint8_t LOCAL_ACTIVITY = 4;
 
    void writeLapMessage(const Lap& lap, uint32_t startTimeFit, uint32_t endTimeFit);
    void writeSessionMessage(uint32_t endTimeFit);
    void writeActivityMessage(uint32_t endTimeFit);
};

#endif  /* FITLOGGER_H */