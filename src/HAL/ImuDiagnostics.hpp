#ifndef IMU_DIAGNOSTICS_H
#define IMU_DIAGNOSTICS_H

#include <stdint.h>

#include "HAL/Bluetooth/SpscRing.hpp"
#include "HAL/StorageInterface.hpp"
#include "HAL/SensorData.hpp"

class ImuDiagnostics {
public:
    void init(IStorage* storage);
    void recordFromSensor(const imu_data& sample, uint32_t uptimeMs,
                          uint64_t utcMs, uint16_t seq, uint16_t dtMs);
    void update(uint32_t nowMs);
    void pause();
    void resume();
    void close();

private:
    struct Record {
        imu_data sample{};
        uint32_t uptimeMs = 0;
        uint64_t utcMs = 0;
        uint16_t seq = 0;
        uint16_t dtMs = 0;
    };

    static constexpr uint8_t QUEUE_CAPACITY = 64;
    static constexpr uint32_t OPEN_RETRY_MS = 10000;
    static constexpr uint32_t BATCH_INTERVAL_MS = 500;
    static constexpr uint32_t SYNC_INTERVAL_MS = 1000;

    bool openFile(uint32_t nowMs);
    bool writeRecord(const Record& record);
    void reportWriteFailure();

    SpscRing<Record, QUEUE_CAPACITY> _queue;
    IStorage* _storage = nullptr;
    File32 _file;
    uint32_t _nextOpenAttemptMs = 0;
    uint32_t _lastBatchMs = 0;
    uint32_t _lastSyncMs = 0;
    uint32_t _droppedRecords = 0;
    uint32_t _reportedDroppedRecords = 0;
    uint32_t _lastDropWarningMs = 0;
    bool _hasOpenAttempt = false;
    bool _paused = false;
    bool _fileDirty = false;
};

#endif
