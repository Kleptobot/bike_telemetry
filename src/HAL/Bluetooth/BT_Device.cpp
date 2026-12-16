#include <memory>
#include "BT_Device.hpp"
#include "BluetoothDiagnostics.hpp"

namespace {
constexpr uint32_t CONNECT_ATTEMPT_TIMEOUT_MS = 10000;
constexpr uint32_t RETRY_BASE_MS = 1000;
constexpr uint32_t RETRY_MAX_MS = 30000;
constexpr uint32_t READY_STABLE_MS = 30000;
constexpr uint8_t MAX_RETRY_EXPONENT = 5;
}

std::vector<std::shared_ptr<BT_Device>> BT_Device::btDevices;
BT_Device::DeviceDisconnectedCallback BT_Device::_onUnexpectedDisconnect;

std::shared_ptr<BT_Device> BT_Device::getDeviceWithMAC(MacAddress MAC) {
    BluetoothRegistryGuard guard;
    for (auto it = btDevices.begin(); it != btDevices.end(); it++) {
        if((*it)->getMac()==MAC)
            return *it;
    }
    return nullptr;
}

std::shared_ptr<BT_Device> BT_Device::getDeviceWithConnectionHandle(uint16_t connHandle) {
    BluetoothRegistryGuard guard;
    for (const auto& device : btDevices) {
        if (device->getConnHandle() == connHandle) return device;
    }
    return nullptr;
}

bool BT_Device::deviceWithMacDiscovered(MacAddress MAC) {
    const auto device = getDeviceWithMAC(MAC);
    return device && device->ready();
}

bool BT_Device::canStartConnection(uint32_t nowMs) const {
    if (_connectionPhase.load(std::memory_order_relaxed) !=
        ConnectionPhase::Disconnected) {
        return false;
    }
    if (!_retryScheduled.load(std::memory_order_relaxed)) return true;
    return static_cast<int32_t>(
        nowMs - _retryAtMs.load(std::memory_order_relaxed)) >= 0;
}

bool BT_Device::startConnectionAttempt(uint32_t nowMs) {
    if (!canStartConnection(nowMs)) return false;
    ConnectionPhase expected = ConnectionPhase::Disconnected;
    if (!_connectionPhase.compare_exchange_strong(
            expected, ConnectionPhase::Connecting,
            std::memory_order_relaxed)) {
        return false;
    }
    _retryScheduled.store(false, std::memory_order_relaxed);
    _connectAttemptAtMs.store(nowMs, std::memory_order_relaxed);
    return true;
}

bool BT_Device::acceptConnection(uint16_t connHandle) {
    ConnectionPhase expected = ConnectionPhase::Connecting;
    if (!_connectionPhase.compare_exchange_strong(
            expected, ConnectionPhase::Discovering,
            std::memory_order_relaxed)) {
        return false;
    }
    _conn_handle = connHandle;
    _disconnected = false;
    return true;
}

uint32_t BT_Device::scheduleReconnect(uint32_t nowMs) {
    if (_retryScheduled.exchange(true, std::memory_order_relaxed)) return 0;

    uint8_t retry = _retryCount.load(std::memory_order_relaxed);
    if (retry < MAX_RETRY_EXPONENT + 1) ++retry;
    _retryCount.store(retry, std::memory_order_relaxed);

    const uint8_t exponent = retry > 0
        ? static_cast<uint8_t>(retry - 1) : 0;
    const uint32_t delayMs = exponent >= MAX_RETRY_EXPONENT
        ? RETRY_MAX_MS : RETRY_BASE_MS << exponent;
    _retryAtMs.store(nowMs + delayMs, std::memory_order_relaxed);
    return delayMs;
}

uint32_t BT_Device::connectionRequestFailed(uint32_t nowMs) {
    _connectionPhase.store(ConnectionPhase::Disconnected,
                           std::memory_order_relaxed);
    return scheduleReconnect(nowMs);
}

bool BT_Device::connectionAttemptInProgress() const {
    const ConnectionPhase phase =
        _connectionPhase.load(std::memory_order_relaxed);
    return phase == ConnectionPhase::Connecting ||
           phase == ConnectionPhase::Discovering;
}

uint32_t BT_Device::connectionSetupFailed(uint32_t nowMs) {
    return scheduleReconnect(nowMs);
}

uint32_t BT_Device::expireConnectionAttempt(uint32_t nowMs) {
    if (_connectionPhase.load(std::memory_order_relaxed) !=
        ConnectionPhase::Connecting ||
        nowMs - _connectAttemptAtMs.load(std::memory_order_relaxed) <
            CONNECT_ATTEMPT_TIMEOUT_MS) {
        return 0;
    }
    _connectionPhase.store(ConnectionPhase::Disconnected,
                           std::memory_order_relaxed);
    return scheduleReconnect(nowMs);
}

void BT_Device::markReady(uint32_t nowMs) {
    _readyAtMs.store(nowMs, std::memory_order_relaxed);
    _connectionPhase.store(ConnectionPhase::Ready,
                           std::memory_order_relaxed);
}

void BT_Device::updateConnectionHealth(uint32_t nowMs) {
    if (_connectionPhase.load(std::memory_order_relaxed) ==
            ConnectionPhase::Ready &&
        nowMs - _readyAtMs.load(std::memory_order_relaxed) >=
            READY_STABLE_MS) {
        _retryCount.store(0, std::memory_order_relaxed);
    }
}

void BT_Device::removeDeviceWithMAC(MacAddress MAC) {
    std::shared_ptr<BT_Device> removed;
    size_t remaining = 0;
    {
        BluetoothRegistryGuard guard;
        for (auto it = btDevices.begin(); it != btDevices.end(); it++) {
            if((*it)->getMac()==MAC) {
                removed = *it;
                removed->removeFromLocalList();
                btDevices.erase(it);
                break;
            }
        }
        remaining = btDevices.size();
    }
    Serial.println(remaining);
    if (removed) removed->disconnectForRemoval();
}

void BT_Device::removeDevice(std::shared_ptr<BT_Device> device) {
    if (!device) return;

    bool removed = false;
    {
        BluetoothRegistryGuard guard;
        auto it = std::find(btDevices.begin(), btDevices.end(), device);
        if (it != btDevices.end()) {
            (*it)->removeFromLocalList();
            btDevices.erase(it);
            removed = true;
        }
    }
    if (removed) device->disconnectForRemoval();
}

void BT_Device::disconnect_callback(uint16_t conn_handle, uint8_t reason) {
    const auto device = getDeviceWithConnectionHandle(conn_handle);
    if (device) device->disconnect(conn_handle, reason);
}

void BT_Device::disconnectForRemoval() {
    _disconnected = true;
    if (_conn_handle != BLE_CONN_HANDLE_INVALID) {
        Bluefruit.disconnect(_conn_handle);
    }
}

void BT_Device::disconnect(uint16_t conn_handle, uint8_t reason) {
    BluetoothDiagnostics::recordFromBle(
        BluetoothDiagCode::Disconnected, MAC, static_cast<uint8_t>(bt_type),
        conn_handle, reason, _disconnected ? 1u : 0u);
    _disconnected = true;

    const uint32_t retryDelay = scheduleReconnect(millis());
    if (retryDelay > 0) {
        BluetoothDiagnostics::recordFromBle(
            BluetoothDiagCode::RetryScheduled, MAC,
            static_cast<uint8_t>(bt_type), conn_handle,
            retryCount(), retryDelay);
    }
    _connectionPhase.store(ConnectionPhase::Disconnected,
                           std::memory_order_relaxed);
    _conn_handle = BLE_CONN_HANDLE_INVALID;

    Serial.print("Disconnected, reason = 0x");
    Serial.println(String(reason, HEX));

    MacAddress macToRemove = MAC;

    // Queue UI-facing work instead of notifying the UI from the BLE task.
    if (_onUnexpectedDisconnect) {
        _onUnexpectedDisconnect(macToRemove);
    }
}

void BT_Device::disconnect(uint8_t reason) { disconnect(_conn_handle, reason); }

void BT_Device::bat_notify_callback(BLEClientCharacteristic* chr, uint8_t* data, uint16_t len) {
    if (!chr) return;
    const auto device = getDeviceWithConnectionHandle(chr->connHandle());
    if (device) device->bat_notify(chr, data, len);
}

void BT_Device::bat_notify(BLEClientCharacteristic* chr, uint8_t* data, uint16_t len) { u8_Batt = *data; }

bool BT_Device::all_devices_discovered() {
    BluetoothRegistryGuard guard;
    for (const auto& device : btDevices) {
        if (!device->ready()) return false;
    }
    return true;
}