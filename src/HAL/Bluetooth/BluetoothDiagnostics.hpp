#ifndef BLUETOOTH_DIAGNOSTICS_H
#define BLUETOOTH_DIAGNOSTICS_H

#include <stdint.h>

#include "MAC.hpp"
#include "HAL/StorageInterface.hpp"

enum class BluetoothDiagCode : uint8_t {
    Started,
    Mode,
    ScanStart,
    ScanStop,
    Advertisement,
    ConnectAttempt,
    ConnectTimeout,
    Connected,
    Disconnected,
    CscService,
    CscMeasurement,
    CscFeature,
    CscNotifyEnable,
    CscNotification,
    CscMalformed,
    SetupReady,
    RetryScheduled,
    SystemState,
    DeviceState,
    CrankState,
    QueueDrops
};

class BluetoothDiagnostics {
public:
    static void init(IStorage* storage);
    static void recordFromBle(BluetoothDiagCode code, const MacAddress& mac,
                              uint8_t deviceType, uint16_t connHandle,
                              uint32_t value0 = 0, uint32_t value1 = 0,
                              uint32_t value2 = 0);
    static void recordFromMain(BluetoothDiagCode code, const MacAddress& mac,
                               uint8_t deviceType, uint16_t connHandle,
                               uint32_t value0 = 0, uint32_t value1 = 0,
                               uint32_t value2 = 0);
    static void update(uint32_t nowMs);
    static void pause();
    static void resume();
    static void close();
};

#endif /* BLUETOOTH_DIAGNOSTICS_H */
