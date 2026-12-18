#include "DpsDiagnostics.hpp"

#include <DebugConfig.hpp>

namespace {
constexpr const char* TRACE_PATH = "/dps_trace.csv";
}

void DpsDiagnostics::init(IStorage* storage) {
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

void DpsDiagnostics::recordFromSensor(const dps_raw_sample& sample,
                                      uint32_t uptimeMs, uint16_t batchSeq,
                                      uint8_t batchIndex, uint8_t batchCount) {
    if (!ENABLE_DPS_TRACE || _paused) return;

    Record record;
    record.sample = sample;
    record.uptimeMs = uptimeMs;
    record.batchSeq = batchSeq;
    record.batchIndex = batchIndex;
    record.batchCount = batchCount;
    if (!_queue.push(record)) ++_droppedRecords;
}

bool DpsDiagnostics::openFile(uint32_t nowMs) {
    if (!_storage ||
        (_hasOpenAttempt &&
         static_cast<int32_t>(nowMs - _nextOpenAttemptMs) < 0)) {
        return false;
    }

    _hasOpenAttempt = true;
    _nextOpenAttemptMs = nowMs + OPEN_RETRY_MS;
    _file = _storage->openFile(TRACE_PATH, O_WRITE | O_CREAT | O_APPEND);
    if (!_file) {
        Serial.println("[DpsDiagnostics] could not open /dps_trace.csv");
        return false;
    }

    if (_file.fileSize() == 0) {
        _file.println("uptime_ms,batch_seq,batch_index,batch_count,"
                      "raw_pressure,raw_temperature,temp_raw_valid,"
                      "library_pressure_pa,library_temperature_c");
        if (_file.getWriteError() || !_file.sync()) {
            Serial.println("[DpsDiagnostics] failed to write trace header");
            _file.close();
            return false;
        }
    }
    _lastBatchMs = nowMs;
    _lastSyncMs = nowMs;
    return true;
}

bool DpsDiagnostics::writeRecord(const Record& record) {
    if (!_file) return false;

    _file.print(static_cast<unsigned long>(record.uptimeMs));
    _file.print(',');
    _file.print(static_cast<unsigned int>(record.batchSeq));
    _file.print(',');
    _file.print(static_cast<unsigned int>(record.batchIndex));
    _file.print(',');
    _file.print(static_cast<unsigned int>(record.batchCount));
    _file.print(',');
    _file.print(static_cast<long>(record.sample.rawPressure));
    _file.print(',');
    if (record.sample.temperatureRawValid)
        _file.print(static_cast<long>(record.sample.rawTemperature));
    _file.print(',');
    _file.print(record.sample.temperatureRawValid ? 1 : 0);
    _file.print(',');
    _file.print(record.sample.pressurePa, 6);
    _file.print(',');
    _file.println(record.sample.temperatureC, 6);
    _fileDirty = !_file.getWriteError();
    return _fileDirty;
}

void DpsDiagnostics::reportWriteFailure() {
    Serial.println("[DpsDiagnostics] SD write failed");
    _fileDirty = false;
    _file.close();
    _hasOpenAttempt = false;
}

void DpsDiagnostics::update(uint32_t nowMs) {
    if (!ENABLE_DPS_TRACE || _paused) return;

    if (_droppedRecords != _reportedDroppedRecords &&
        static_cast<uint32_t>(nowMs - _lastDropWarningMs) >= SYNC_INTERVAL_MS) {
        Serial.printf("[DpsDiagnostics] dropped %lu samples (total)\n",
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

void DpsDiagnostics::pause() {
    if (!ENABLE_DPS_TRACE || _paused) return;
    const uint32_t nowMs = millis();
    if (!_file && !_queue.empty()) openFile(nowMs);
    _lastBatchMs = nowMs - BATCH_INTERVAL_MS;
    update(nowMs);
    if (!_queue.empty())
        Serial.println("[DpsDiagnostics] trace samples remain queued and were not flushed");
    if (_file) {
        if (_fileDirty && !_file.sync())
            Serial.println("[DpsDiagnostics] failed to flush trace");
        _fileDirty = false;
        if (!_file.close())
            Serial.println("[DpsDiagnostics] failed to close trace");
    }
    _paused = true;
}

void DpsDiagnostics::resume() {
    if (!ENABLE_DPS_TRACE) return;
    _paused = false;
    _hasOpenAttempt = false;
}

void DpsDiagnostics::close() {
    pause();
}
