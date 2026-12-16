#include "bluefruit.h"
#include "SPI.h"
#include "Wire.h"

BluefruitStub Bluefruit;
SPIClass SPI;
TwoWire Wire;

namespace {
std::vector<BLEConnection> g_connections;

struct GattSetting {
    uint16_t uuid = 0;
    bool discoveryAllowed = true;
    bool notifyAllowed = true;
    bool used = false;
};

GattSetting g_gattSettings[16];

GattSetting& settingFor(uint16_t uuid) {
    for (GattSetting& setting : g_gattSettings) {
        if (setting.used && setting.uuid == uuid) return setting;
    }
    for (GattSetting& setting : g_gattSettings) {
        if (!setting.used) {
            setting.used = true;
            setting.uuid = uuid;
            return setting;
        }
    }
    static GattSetting fallback;
    return fallback;
}
}

bool simGattDiscoveryAllowed(uint16_t uuid) {
    return settingFor(uuid).discoveryAllowed;
}

bool simGattNotifyAllowed(uint16_t uuid) {
    return settingFor(uuid).notifyAllowed;
}

void simSetGattDiscoveryAllowed(uint16_t uuid, bool allowed) {
    settingFor(uuid).discoveryAllowed = allowed;
}

void simSetGattNotifyAllowed(uint16_t uuid, bool allowed) {
    settingFor(uuid).notifyAllowed = allowed;
}

void simDisconnectGatt(uint16_t connHandle) {
    for (BLEClientCharacteristic* characteristic :
         BLEClientCharacteristic::all()) {
        characteristic->simDisconnect(connHandle);
    }
    for (BLEClientService* service : BLEClientService::all()) {
        service->simDisconnect(connHandle);
    }
}

// A synthetic connection handle allocator. Each simulated peripheral gets a
// distinct handle so the firmware's per-connection dispatch (which matches
// chr->connHandle() against a device's service handle) works unmodified.
static uint16_t g_nextHandle = 1;

bool BluefruitCentral::connect(ble_gap_evt_adv_report_t* report) {
    ++connectCalls;
    if (!connectAccepted) return false;
    Bluefruit.Scanner.stop();
    const uint16_t handle = g_nextHandle++;
    ble_gap_addr_t peerAddress = {};
    if (report) peerAddress = report->peer_addr;
    Bluefruit.simRegisterConnection(handle, peerAddress);
    if (invokeConnectCallback && onConnect) onConnect(handle);
    return true;
}

BLEConnection* BluefruitStub::Connection(uint16_t connHandle) {
    for (BLEConnection& connection : g_connections) {
        if (connection.handle() == connHandle) return &connection;
    }
    return nullptr;
}

void BluefruitStub::simRegisterConnection(
    uint16_t connHandle, const ble_gap_addr_t& peerAddress) {
    g_connections.emplace_back(connHandle, peerAddress);
}

void BluefruitStub::disconnect(uint16_t conn_handle) {
    simDisconnectGatt(conn_handle);
    if (Central.onDisconnect) Central.onDisconnect(conn_handle, 0x13 /* remote user terminated */);
}
