#ifndef CSVLogger_H
#define CSVLogger_H

#include <Arduino.h>
#include "DataModel/DataBus.hpp"
#include "ILogger.hpp"
#include "HAL/StorageInterface.hpp"
#include "SdFat.h"

class CSVLogger : public ILogger {
public:
    CSVLogger(IStorage* storage, const DataBus& bus)
        : _storage(storage), _bus(bus) {}

    bool startLogging(const timeData& currentTime) override;
    bool addTrackpoint(const Trackpoint& tp, const timeData& currentTime) override;
    bool newLap(const timeData& currentTime) override;

    const timeDuration elapsed_Total() const {return activeTotal();};
    const timeDuration elapsed_Lap() const { return activeLap(); };

private:
    IStorage* _storage;
    const DataBus& _bus;
    File32 file;
    char _filename[64];  // _startTime/_currentTime inherited from ILogger
    float _lastDistanceM = 0;

    bool doFinaliseLogging() override;
    bool writeHeader();
};

#endif /* CSVLogger_H */