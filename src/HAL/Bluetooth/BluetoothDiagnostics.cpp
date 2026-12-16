#include "BluetoothDiagnostics.hpp"

#include <atomic>

#include <Arduino.h>
#include <DebugConfig.hpp>

#include "HAL/BluetoothInterface.hpp"
#include "SpscRing.hpp"

namespace {
constexpr const char* DIAG_PATH = "/bt_diag.csv";
constexpr const char* DIAG_OLD_PATH = "/bt_diag.old.csv";
constexpr uint32_t DIAG_MAX_BYTES = 64u * 1024u;
constexpr uint32_t OPEN_RETRY_MS = 10000;
constexpr uint32_t CONNECT_TIMEOUT_MS = 10000;
constexpr uint8_t DIAG_QUEUE_CAPACITY = 32;

struct Event {
    uint32_t uptimeMs = 0;
    BluetoothDiagCode code = BluetoothDiagCode::Mode;
    MacAddress mac;
    uint16_t connHandle = 0xFFFF;
    uint8_t deviceType = 0xFF;
    uint32_t value0 = 0;
    uint32_t value1 = 0;
    uint32_t value2 = 0;
};

SpscRing<Event, DIAG_QUEUE_CAPACITY> eventQueue;
std::atomic<uint32_t> droppedEvents{0};
IStorage* storage = nullptr;
File32 diagFile;
uint32_t nextOpenAttemptMs = 0;
bool hasOpenAttempt = false;
bool fileDirty = false;
bool startEventWritten = false;
std::atomic<bool> paused{false};
bool connectPending = false;
MacAddress pendingConnectMac;
uint8_t pendingConnectType = 0xFF;
uint16_t pendingConnectHandle = 0xFFFF;
uint32_t pendingConnectSinceMs = 0;

const char* eventName(BluetoothDiagCode code) {
    switch (code) {
        case BluetoothDiagCode::Started: return "STARTED";
        case BluetoothDiagCode::Mode: return "MODE";
        case BluetoothDiagCode::ScanStart: return "SCAN_START";
        case BluetoothDiagCode::ScanStop: return "SCAN_STOP";
        case BluetoothDiagCode::Advertisement: return "ADVERTISEMENT";
        case BluetoothDiagCode::ConnectAttempt: return "CONNECT_ATTEMPT";
        case BluetoothDiagCode::ConnectTimeout: return "CONNECT_TIMEOUT";
        case BluetoothDiagCode::Connected: return "CONNECTED";
        case BluetoothDiagCode::Disconnected: return "DISCONNECTED";
        case BluetoothDiagCode::CscService: return "CSC_SERVICE";
        case BluetoothDiagCode::CscMeasurement: return "CSC_MEASUREMENT";
        case BluetoothDiagCode::CscFeature: return "CSC_FEATURE";
        case BluetoothDiagCode::CscNotifyEnable: return "CSC_NOTIFY_ENABLE";
        case BluetoothDiagCode::CscNotification: return "CSC_NOTIFICATION";
        case BluetoothDiagCode::CscMalformed: return "CSC_MALFORMED";
        case BluetoothDiagCode::SetupReady: return "SETUP_READY";
        case BluetoothDiagCode::RetryScheduled: return "RETRY_SCHEDULED";
        case BluetoothDiagCode::SystemState: return "SYSTEM_STATE";
        case BluetoothDiagCode::DeviceState: return "DEVICE_STATE";
        case BluetoothDiagCode::CrankState: return "CRANK_STATE";
        case BluetoothDiagCode::QueueDrops: return "QUEUE_DROPS";
    }
    return "UNKNOWN";
}

const char* deviceTypeName(uint8_t deviceType) {
    switch (deviceType) {
        case bt_csc: return "CSC";
        case bt_hrm: return "HRM";
        case bt_cps: return "CPS";
        default: return "";
    }
}

bool openFile(uint32_t nowMs) {
    if (!storage ||
        (hasOpenAttempt &&
         static_cast<int32_t>(nowMs - nextOpenAttemptMs) < 0)) {
        return false;
    }
    hasOpenAttempt = true;
    nextOpenAttemptMs = nowMs + OPEN_RETRY_MS;

    diagFile = storage->openFile(DIAG_PATH, O_WRITE | O_CREAT | O_APPEND);
    if (!diagFile) {
        Serial.println("[BluetoothDiagnostics] could not open /bt_diag.csv");
        return false;
    }

    if (diagFile.fileSize() >= DIAG_MAX_BYTES) {
        if (!diagFile.close()) {
            Serial.println("[BluetoothDiagnostics] failed to close full log");
            return false;
        }
        if (storage->exists(DIAG_OLD_PATH) &&
            !storage->remove(DIAG_OLD_PATH)) {
            Serial.println("[BluetoothDiagnostics] failed to remove old log");
            return false;
        }
        if (!storage->rename(DIAG_PATH, DIAG_OLD_PATH)) {
            Serial.println("[BluetoothDiagnostics] failed to rotate log");
            return false;
        }
        diagFile = storage->openFile(DIAG_PATH, O_WRITE | O_CREAT | O_TRUNC);
        if (!diagFile) {
            Serial.println("[BluetoothDiagnostics] failed to create rotated log");
            return false;
        }
        startEventWritten = false;
    }

    if (diagFile.fileSize() == 0) {
        diagFile.println("uptime_ms,event,device,address_suffix,conn_handle,value0,value1,value2");
        if (diagFile.getWriteError() || !diagFile.sync()) {
            Serial.println("[BluetoothDiagnostics] failed to write log header");
            diagFile.close();
            return false;
        }
    }
    return true;
}

bool writeEvent(const Event& event) {
    if (!diagFile) return false;

    diagFile.print(static_cast<unsigned long>(event.uptimeMs));
    diagFile.print(',');
    diagFile.print(eventName(event.code));
    diagFile.print(',');
    diagFile.print(deviceTypeName(event.deviceType));
    diagFile.print(',');
    if (event.mac.isNull()) {
        diagFile.print(',');
    } else {
        if (event.mac[3] < 16) diagFile.print('0');
        diagFile.print(event.mac[3], HEX);
        diagFile.print(':');
        if (event.mac[4] < 16) diagFile.print('0');
        diagFile.print(event.mac[4], HEX);
        diagFile.print(':');
        if (event.mac[5] < 16) diagFile.print('0');
        diagFile.print(event.mac[5], HEX);
        diagFile.print(',');
    }
    diagFile.print(event.connHandle == 0xFFFF ? 0xFFFFu : event.connHandle);
    diagFile.print(',');
    if (event.code == BluetoothDiagCode::Advertisement) {
        diagFile.print(static_cast<int>(
            static_cast<int8_t>(event.value0 & 0xFFu)));
    } else {
        diagFile.print(static_cast<unsigned long>(event.value0));
    }
    diagFile.print(',');
    diagFile.print(static_cast<unsigned long>(event.value1));
    diagFile.print(',');
    diagFile.println(static_cast<unsigned long>(event.value2));
    fileDirty = !diagFile.getWriteError();
    return fileDirty;
}

void reportWriteFailure() {
    Serial.println("[BluetoothDiagnostics] SD write failed");
    fileDirty = false;
    diagFile.close();
}

Event makeEvent(BluetoothDiagCode code, const MacAddress& mac,
                uint8_t deviceType, uint16_t connHandle,
                uint32_t value0, uint32_t value1, uint32_t value2) {
    Event event;
    event.uptimeMs = millis();
    event.code = code;
    event.mac = mac;
    event.connHandle = connHandle;
    event.deviceType = deviceType;
    event.value0 = value0;
    event.value1 = value1;
    event.value2 = value2;
    return event;
}

void writeStartEventIfNeeded() {
    if (startEventWritten || !diagFile) return;
    const Event event = makeEvent(BluetoothDiagCode::Started, MacAddress(),
                                  0xFF, 0xFFFF, 1, 0, 0);
    if (writeEvent(event)) {
        startEventWritten = true;
    } else {
        reportWriteFailure();
    }
}
}

void BluetoothDiagnostics::init(IStorage* newStorage) {
    if (!ENABLE_BT_DIAG) return;
    if (diagFile) diagFile.close();
    storage = newStorage;
    nextOpenAttemptMs = 0;
    hasOpenAttempt = false;
    fileDirty = false;
    startEventWritten = false;
    paused.store(false, std::memory_order_relaxed);
    connectPending = false;
    Event staleEvent;
    while (eventQueue.pop(staleEvent)) {}
    droppedEvents.store(0, std::memory_order_relaxed);
}

void BluetoothDiagnostics::recordFromBle(BluetoothDiagCode code,
                                          const MacAddress& mac,
                                          uint8_t deviceType,
                                          uint16_t connHandle,
                                          uint32_t value0,
                                          uint32_t value1,
                                          uint32_t value2) {
    if (!ENABLE_BT_DIAG || paused.load(std::memory_order_relaxed)) return;
    const Event event = makeEvent(code, mac, deviceType, connHandle,
                                  value0, value1, value2);
    if (!eventQueue.push(event)) {
        droppedEvents.fetch_add(1, std::memory_order_relaxed);
    }
}

void BluetoothDiagnostics::recordFromMain(BluetoothDiagCode code,
                                           const MacAddress& mac,
                                           uint8_t deviceType,
                                           uint16_t connHandle,
                                           uint32_t value0,
                                           uint32_t value1,
                                           uint32_t value2) {
    if (!ENABLE_BT_DIAG || paused.load(std::memory_order_relaxed)) return;
    if (!diagFile && !openFile(millis())) return;
    writeStartEventIfNeeded();
    if (!diagFile) return;

    const Event event = makeEvent(code, mac, deviceType, connHandle,
                                  value0, value1, value2);
    if (!writeEvent(event)) reportWriteFailure();
}

void BluetoothDiagnostics::update(uint32_t nowMs) {
    if (!ENABLE_BT_DIAG) return;
    if (paused.load(std::memory_order_relaxed)) {
        Event staleEvent;
        while (eventQueue.pop(staleEvent)) {}
        return;
    }
    if (!diagFile && !openFile(nowMs)) return;
    writeStartEventIfNeeded();
    if (!diagFile) return;

    Event event;
    while (eventQueue.pop(event)) {
        if (event.code == BluetoothDiagCode::ConnectAttempt) {
            if (event.value0 != 0) {
                connectPending = true;
                pendingConnectMac = event.mac;
                pendingConnectType = event.deviceType;
                pendingConnectHandle = event.connHandle;
                pendingConnectSinceMs = event.uptimeMs;
            } else {
                connectPending = false;
            }
        } else if (event.code == BluetoothDiagCode::Connected ||
                   event.code == BluetoothDiagCode::Disconnected) {
            if (connectPending && event.mac == pendingConnectMac) {
                connectPending = false;
            }
        }

        if (!writeEvent(event)) {
            reportWriteFailure();
            return;
        }
    }

    if (connectPending &&
        nowMs - pendingConnectSinceMs >= CONNECT_TIMEOUT_MS) {
        const Event timeoutEvent = makeEvent(
            BluetoothDiagCode::ConnectTimeout, pendingConnectMac,
            pendingConnectType, pendingConnectHandle,
            CONNECT_TIMEOUT_MS, 0, 0);
        connectPending = false;
        if (!writeEvent(timeoutEvent)) {
            reportWriteFailure();
            return;
        }
    }

    const uint32_t dropped = droppedEvents.exchange(0, std::memory_order_relaxed);
    if (dropped > 0) {
        Event droppedEvent = makeEvent(BluetoothDiagCode::QueueDrops,
                                       MacAddress(), 0xFF, 0xFFFF,
                                       dropped, 0, 0);
        if (!writeEvent(droppedEvent)) {
            reportWriteFailure();
            return;
        }
    }

    if (fileDirty) {
        if (!diagFile.sync()) {
            reportWriteFailure();
        } else {
            fileDirty = false;
        }
    }
}

void BluetoothDiagnostics::pause() {
    if (!ENABLE_BT_DIAG) return;
    update(millis());
    if (diagFile) {
        if (fileDirty && !diagFile.sync()) {
            Serial.println("[BluetoothDiagnostics] failed to flush log");
        }
        fileDirty = false;
        if (!diagFile.close()) {
            Serial.println("[BluetoothDiagnostics] failed to close log");
        }
    }
    paused.store(true, std::memory_order_relaxed);
    connectPending = false;
}

void BluetoothDiagnostics::resume() {
    if (!ENABLE_BT_DIAG) return;
    paused.store(false, std::memory_order_relaxed);
    hasOpenAttempt = false;
}

void BluetoothDiagnostics::close() {
    pause();
}
