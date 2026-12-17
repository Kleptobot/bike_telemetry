#include "ImuDiagnostics.hpp"

#include <DebugConfig.hpp>

namespace {
constexpr const char* TRACE_PATH = "/imu_trace.csv";
}

void ImuDiagnostics::init(IStorage* storage) {
    if (_file) _file.close();
    _storage = storage;
    _nextOpenAttemptMs = 0;
    _lastBatchMs = 0;
    _lastSyncMs = 0;
    _droppedRecords = 0;
    _reportedDroppedRecords = 0;
    _lastDropWarningMs = 0;
    _hasOpenAttempt = false;
    _paused = false;
    _fileDirty = false;
}

void ImuDiagnostics::recordFromSensor(const imu_data& sample,
                                      uint32_t uptimeMs, uint64_t utcMs,
                                      uint16_t seq, uint16_t dtMs) {
    if (!ENABLE_IMU_TRACE || _paused) return;

    Record record;
    record.sample = sample;
    record.uptimeMs = uptimeMs;
    record.utcMs = utcMs;
    record.seq = seq;
    record.dtMs = dtMs;
    if (!_queue.push(record)) ++_droppedRecords;
}

bool ImuDiagnostics::openFile(uint32_t nowMs) {
    if (!_storage ||
        (_hasOpenAttempt &&
         static_cast<int32_t>(nowMs - _nextOpenAttemptMs) < 0)) {
        return false;
    }

    _hasOpenAttempt = true;
    _nextOpenAttemptMs = nowMs + OPEN_RETRY_MS;
    _file = _storage->openFile(TRACE_PATH, O_WRITE | O_CREAT | O_APPEND);
    if (!_file) {
        Serial.println("[ImuDiagnostics] could not open /imu_trace.csv");
        return false;
    }

    if (_file.fileSize() == 0) {
        _file.println("uptime_ms,utc_seconds,utc_millis,seq,dt_ms,"
                      "accel_x_g,accel_y_g,accel_z_g,"
                      "gyro_x_dps,gyro_y_dps,gyro_z_dps");
        if (_file.getWriteError() || !_file.sync()) {
            Serial.println("[ImuDiagnostics] failed to write trace header");
            _file.close();
            return false;
        }
    }
    _lastBatchMs = nowMs;
    _lastSyncMs = nowMs;
    return true;
}

bool ImuDiagnostics::writeRecord(const Record& record) {
    if (!_file) return false;

    _file.print(static_cast<unsigned long>(record.uptimeMs));
    _file.print(',');
    _file.print(static_cast<unsigned long>(record.utcMs / 1000));
    _file.print(',');
    _file.print(static_cast<unsigned int>(record.utcMs % 1000));
    _file.print(',');
    _file.print(static_cast<unsigned int>(record.seq));
    _file.print(',');
    _file.print(static_cast<unsigned int>(record.dtMs));
    _file.print(',');
    _file.print(record.sample.f32_acc_x, 6);
    _file.print(',');
    _file.print(record.sample.f32_acc_y, 6);
    _file.print(',');
    _file.print(record.sample.f32_acc_z, 6);
    _file.print(',');
    _file.print(record.sample.f32_gyro_x, 6);
    _file.print(',');
    _file.print(record.sample.f32_gyro_y, 6);
    _file.print(',');
    _file.println(record.sample.f32_gyro_z, 6);
    _fileDirty = !_file.getWriteError();
    return _fileDirty;
}

void ImuDiagnostics::reportWriteFailure() {
    Serial.println("[ImuDiagnostics] SD write failed");
    _fileDirty = false;
    _file.close();
    _hasOpenAttempt = false;
}

void ImuDiagnostics::update(uint32_t nowMs) {
    if (!ENABLE_IMU_TRACE || _paused) return;

    if (_droppedRecords != _reportedDroppedRecords &&
        static_cast<uint32_t>(nowMs - _lastDropWarningMs) >= SYNC_INTERVAL_MS) {
        Serial.printf("[ImuDiagnostics] dropped %lu samples (total)\n",
                      static_cast<unsigned long>(_droppedRecords));
        _reportedDroppedRecords = _droppedRecords;
        _lastDropWarningMs = nowMs;
    }

    Record record;
    if (!_file && !_queue.empty() && !openFile(nowMs)) return;

    if (_file && !_queue.empty() &&
        static_cast<uint32_t>(nowMs - _lastBatchMs) < BATCH_INTERVAL_MS) {
        return;
    }

    while (_file && _queue.pop(record)) {
        if (!writeRecord(record)) {
            reportWriteFailure();
            return;
        }
    }
    _lastBatchMs = nowMs;

    if (_file && _fileDirty &&
        static_cast<uint32_t>(nowMs - _lastSyncMs) >= SYNC_INTERVAL_MS) {
        if (!_file.sync()) {
            reportWriteFailure();
        } else {
            _fileDirty = false;
            _lastSyncMs = nowMs;
        }
    }
}

void ImuDiagnostics::pause() {
    if (!ENABLE_IMU_TRACE || _paused) return;
    const uint32_t nowMs = millis();
    if (!_file && !_queue.empty()) openFile(nowMs);
    _lastBatchMs = nowMs - BATCH_INTERVAL_MS;
    update(nowMs);
    if (!_queue.empty())
        Serial.println("[ImuDiagnostics] trace samples remain queued and were not flushed");
    if (_file) {
        if (_fileDirty && !_file.sync())
            Serial.println("[ImuDiagnostics] failed to flush trace");
        _fileDirty = false;
        if (!_file.close())
            Serial.println("[ImuDiagnostics] failed to close trace");
    }
    _paused = true;
}

void ImuDiagnostics::resume() {
    if (!ENABLE_IMU_TRACE) return;
    _paused = false;
    _hasOpenAttempt = false;
}

void ImuDiagnostics::close() {
    pause();
}
