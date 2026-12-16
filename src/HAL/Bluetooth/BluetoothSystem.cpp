#include "BluetoothSystem.hpp"
#include <cstring>

namespace {
constexpr const char* DEVICES_PATH = "/devices.txt";
constexpr const char* DEVICES_TEMP_PATH = "/devices.txt.tmp";
constexpr const char* DEVICES_BACKUP_PATH = "/devices.txt.bak";

bool recoverDevicesFile(IStorage& storage, bool preparingForWrite) {
    if (!storage.exists(DEVICES_PATH) && storage.exists(DEVICES_BACKUP_PATH) &&
        !storage.rename(DEVICES_BACKUP_PATH, DEVICES_PATH)) {
        Serial.println("[BluetoothSystem] failed to restore devices backup");
        return false;
    }

    if (storage.exists(DEVICES_PATH) && storage.exists(DEVICES_BACKUP_PATH) &&
        !storage.remove(DEVICES_BACKUP_PATH)) {
        Serial.println("[BluetoothSystem] failed to remove stale devices backup");
        if (preparingForWrite) return false;
    }

    if (preparingForWrite && storage.exists(DEVICES_TEMP_PATH) &&
        !storage.remove(DEVICES_TEMP_PATH)) {
        Serial.println("[BluetoothSystem] failed to remove incomplete devices file");
        return false;
    }
    return true;
}

void removeDevicesTemp(IStorage& storage) {
    if (storage.exists(DEVICES_TEMP_PATH) && !storage.remove(DEVICES_TEMP_PATH)) {
        Serial.println("[BluetoothSystem] failed to remove temporary devices file");
    }
}
}

std::vector<BluetoothDevice> BluetoothSystem::deviceList;
BluetoothSystem::DeviceListCallback BluetoothSystem::deviceListCallback;
E_Type_BT_Mode BluetoothSystem::_mode, BluetoothSystem::_mode_prev;
IStorage* BluetoothSystem::_storage;
uint32_t BluetoothSystem::lastBatUpdate = millis() - 10000;
SpscRing<BluetoothDevice, 8> BluetoothSystem::pendingDiscovered;
SpscRing<MacAddress, 8> BluetoothSystem::pendingDisconnected;
MacAddress BluetoothSystem::pendingDiscoveryMACs[7];
uint8_t BluetoothSystem::pendingDiscoveryCount = 0;
std::atomic<bool> BluetoothSystem::deviceListDirty{false};
uint32_t BluetoothSystem::lastDiagSnapshotMs = 0;

namespace {
bool shouldLogAdvertisement(const MacAddress& mac, uint32_t now) {
    constexpr uint8_t SLOT_COUNT = 7;
    constexpr uint32_t LOG_INTERVAL_MS = 5000;
    static MacAddress addresses[SLOT_COUNT];
    static uint32_t lastLoggedMs[SLOT_COUNT] = {};
    static bool used[SLOT_COUNT] = {};
    static uint8_t nextSlot = 0;

    for (uint8_t i = 0; i < SLOT_COUNT; ++i) {
        if (used[i] && addresses[i] == mac) {
            if (now - lastLoggedMs[i] < LOG_INTERVAL_MS) return false;
            lastLoggedMs[i] = now;
            return true;
        }
    }

    const uint8_t slot = nextSlot;
    nextSlot = static_cast<uint8_t>((nextSlot + 1) % SLOT_COUNT);
    addresses[slot] = mac;
    lastLoggedMs[slot] = now;
    used[slot] = true;
    return true;
}

uint32_t advertisedServiceMask(ble_gap_evt_adv_report_t* report) {
    uint32_t mask = 0;
    if (Bluefruit.Scanner.checkReportForUuid(report, GATT_CSC_UUID)) mask |= 1u;
    if (Bluefruit.Scanner.checkReportForUuid(report, UUID16_SVC_HEART_RATE)) mask |= 2u;
    if (Bluefruit.Scanner.checkReportForUuid(report, GATT_CPS_UUID)) mask |= 4u;
    if (Bluefruit.Scanner.checkReportForUuid(report, GATT_BAT_UUID)) mask |= 8u;
    return mask;
}
}

void BluetoothSystem::setMode(E_Type_BT_Mode mode) {
    if (_mode == mode) return;
    _mode = mode;
    BluetoothDiagnostics::recordFromMain(
        BluetoothDiagCode::Mode, MacAddress(), 0xFF, BLE_CONN_HANDLE_INVALID,
        static_cast<uint32_t>(mode));
}

void BluetoothSystem::init(IStorage* storage) {
    {
        BluetoothRegistryGuard guard;
        deviceList.clear();
    }
    _storage = storage;
    BluetoothDiagnostics::init(storage);
    Bluefruit.configCentralBandwidth(BANDWIDTH_NORMAL);
    Bluefruit.configAttrTableSize(256); // Minimal GATT server table since prph_count = 0
    Bluefruit.begin(0, 5);
    Bluefruit.setName("OBike");

    // Increase Blink rate to different from PrPh advertising mode
    Bluefruit.setConnLedInterval(250);

    // Callbacks for Central
    Bluefruit.Central.setDisconnectCallback(BT_Device::disconnect_callback);
    Bluefruit.Central.setConnectCallback(connect_callback);
    BT_Device::onUnexpectedDisconnect(onDeviceUnexpectedDisconnect);

    /* Start Central Scanning
    * - Enable auto scan if disconnected
    * - Interval = 100 ms, window = 80 ms
    * - Don't use active scan
    * - Filter only accept csc service
    * - Start(timeout) with timeout = 0 will scan forever (until connected)
    */
    Bluefruit.Scanner.restartOnDisconnect(true);
    Bluefruit.Scanner.setInterval(160, 80);  // in unit of 0.625 ms
}

void BluetoothSystem::drainPendingEvents() {
    bool changed = false;

    // Devices discovered by the scanner, queued from the BLE task.
    BluetoothDevice found;
    while (pendingDiscovered.pop(found)) {
        bool added = false;
        {
            BluetoothRegistryGuard guard;
            for (uint8_t i = 0; i < pendingDiscoveryCount; ++i) {
                if (pendingDiscoveryMACs[i] == found.MAC) {
                    for (uint8_t j = i + 1; j < pendingDiscoveryCount; ++j) {
                        pendingDiscoveryMACs[j - 1] = pendingDiscoveryMACs[j];
                    }
                    --pendingDiscoveryCount;
                    break;
                }
            }

            bool known = false;
            for (const auto& device : deviceList) {
                if (device.MAC == found.MAC) { known = true; break; }
            }
            if (!known) {
                deviceList.push_back(found);
                added = true;
            }
        }
        if (added) {
            Serial.print("New device found: "); Serial.println(found.name);
            changed = true;
        }
    }

    // Unexpected disconnects, queued from Bluefruit's disconnect callback.
    MacAddress gone;
    while (pendingDisconnected.pop(gone)) {
        for (auto it = deviceList.begin(); it != deviceList.end(); it++) {
            if ((*it).MAC == gone) {
                (*it).connected = false;
                Serial.println("device disconnected");
                changed = true;
                break;
            }
        }
    }

    if (deviceListDirty.exchange(false)) {
        changed = true;
    }

    if (changed && deviceListCallback) {
        deviceListCallback(deviceList);
    }
}

void BluetoothSystem::update() {

    const uint32_t now = millis();
    BluetoothDiagnostics::update(now);

    // Apply anything the BLE task queued since the last iteration, before
    // touching deviceList below.
    drainPendingEvents();

    switch (_mode) {
        case E_Type_BT_Mode::connect:
            if (_mode != _mode_prev) {
                const bool stopped = Bluefruit.Scanner.stop();
                BluetoothDiagnostics::recordFromMain(
                    BluetoothDiagCode::ScanStop, MacAddress(), 0xFF,
                    BLE_CONN_HANDLE_INVALID, stopped ? 1u : 0u);
                Bluefruit.Scanner.setRxCallback(scan_callback);
                if (ENABLE_BT_DIAG) {
                    Bluefruit.Scanner.clearFilters();
                } else {
                    Bluefruit.Scanner.filterUuid(
                        GATT_CSC_UUID, UUID16_SVC_HEART_RATE,
                        GATT_CPS_UUID, GATT_BAT_UUID);
                }
                Bluefruit.Scanner.useActiveScan(true);
                if (!all_devices_discovered()) {
                    const bool started = Bluefruit.Scanner.start(0);
                    BluetoothDiagnostics::recordFromMain(
                        BluetoothDiagCode::ScanStart, MacAddress(), 0xFF,
                        BLE_CONN_HANDLE_INVALID, static_cast<uint32_t>(_mode),
                        started ? 1u : 0u);
                }
            }
            break;

        case E_Type_BT_Mode::scan:
            if (_mode != _mode_prev) {
                const bool stopped = Bluefruit.Scanner.stop();
                BluetoothDiagnostics::recordFromMain(
                    BluetoothDiagCode::ScanStop, MacAddress(), 0xFF,
                    BLE_CONN_HANDLE_INVALID, stopped ? 1u : 0u);
                Bluefruit.Scanner.setRxCallback(scan_discovery);
                Bluefruit.Scanner.filterUuid(GATT_CSC_UUID, UUID16_SVC_HEART_RATE, GATT_CPS_UUID);
                Bluefruit.Scanner.useActiveScan(true);
                const bool started = Bluefruit.Scanner.start(0);
                BluetoothDiagnostics::recordFromMain(
                    BluetoothDiagCode::ScanStart, MacAddress(), 0xFF,
                    BLE_CONN_HANDLE_INVALID, static_cast<uint32_t>(_mode),
                    started ? 1u : 0u);
            }
            break;

        case E_Type_BT_Mode::idle:
            if (_mode != _mode_prev) {
                const bool stopped = Bluefruit.Scanner.stop();
                BluetoothDiagnostics::recordFromMain(
                    BluetoothDiagCode::ScanStop, MacAddress(), 0xFF,
                    BLE_CONN_HANDLE_INVALID, stopped ? 1u : 0u);
            }
            break;

        default:
            if (_mode != _mode_prev) {
                Bluefruit.Scanner.stop();
            }
            break;
    }
    _mode_prev = _mode;

    bool connectionInProgress = false;
    bool connectionStateChanged = false;
    for (auto it = deviceList.begin(); it != deviceList.end(); ++it) {
        const auto dev = BT_Device::getDeviceWithMAC((*it).MAC);
        const bool connected = dev && dev->ready();
        connectionStateChanged |= (*it).connected != connected;
        (*it).connected = connected;
        if (!dev) continue;

        dev->updateConnectionHealth(now);
        const uint32_t retryDelay = dev->expireConnectionAttempt(now);
        if (retryDelay > 0) {
            BluetoothDiagnostics::recordFromMain(
                BluetoothDiagCode::RetryScheduled, dev->getMac(),
                static_cast<uint8_t>(dev->getType()), BLE_CONN_HANDLE_INVALID,
                dev->retryCount(), retryDelay);
        }
        connectionInProgress |= dev->connectionAttemptInProgress();

        if ((*it).connected) {
            (*it).batt = dev->readBatt();
            dev->update(now);
        }
    }

    if (connectionStateChanged && deviceListCallback) {
        deviceListCallback(deviceList);
    }

    if (_mode == E_Type_BT_Mode::connect &&
        !all_devices_discovered() && !connectionInProgress &&
        !Bluefruit.Scanner.isRunning()) {
        const bool started = Bluefruit.Scanner.start(0);
        BluetoothDiagnostics::recordFromMain(
            BluetoothDiagCode::ScanStart, MacAddress(), 0xFF,
            BLE_CONN_HANDLE_INVALID, static_cast<uint32_t>(_mode),
            started ? 1u : 0u);
        if (!started) {
            Serial.println("Couldn't restart Bluetooth scan");
        }
    } else if (_mode != E_Type_BT_Mode::connect &&
               _mode != E_Type_BT_Mode::scan &&
               Bluefruit.Scanner.isRunning()) {
        Bluefruit.Scanner.stop();
    }

    if (ENABLE_BT_DIAG && now - lastDiagSnapshotMs >= 5000) {
        lastDiagSnapshotMs = now;
        BluetoothDiagnostics::recordFromMain(
            BluetoothDiagCode::SystemState, MacAddress(), 0xFF,
            BLE_CONN_HANDLE_INVALID, static_cast<uint32_t>(_mode),
            Bluefruit.Scanner.isRunning() ? 1u : 0u,
            all_devices_discovered() ? 1u : 0u);

        for (const BluetoothDevice& entry : deviceList) {
            const auto dev = BT_Device::getDeviceWithMAC(entry.MAC);
            const bool discovered = dev && dev->ready();
            uint32_t notificationAge = 0xFFFFFFFFu;
            if (dev && dev->getType() == E_Type_BT_Device::bt_csc) {
                const auto* cscDev = static_cast<const csc*>(dev.get());
                if (cscDev->hasNotification()) {
                    notificationAge = now - cscDev->lastNotificationMs();
                }
            }
            BluetoothDiagnostics::recordFromMain(
                BluetoothDiagCode::DeviceState, entry.MAC,
                static_cast<uint8_t>(entry.type),
                dev ? dev->getConnHandle() : BLE_CONN_HANDLE_INVALID,
                entry.connected ? 1u : 0u, discovered ? 1u : 0u,
                notificationAge);

            if (dev && dev->getType() == E_Type_BT_Device::bt_csc) {
                const auto* cscDev = static_cast<const csc*>(dev.get());
                BluetoothDiagnostics::recordFromMain(
                    BluetoothDiagCode::CrankState, entry.MAC,
                    static_cast<uint8_t>(entry.type),
                    dev->getConnHandle(),
                    cscDev->hasCrankSample() ? 1u : 0u,
                    cscDev->crankRevTotal(),
                    cscDev->lastCrankEvt1024());
            }
        }
    }

    if (now - lastBatUpdate > 10000) {
        lastBatUpdate = now;
        if (deviceListCallback) {
            deviceListCallback(deviceList);
        }
    }
}
void BluetoothSystem::connect_callback(uint16_t conn_handle) {
    BLEConnection* connection = Bluefruit.Connection(conn_handle);
    if (!connection) {
        Bluefruit.disconnect(conn_handle);
        return;
    }
    const ble_gap_addr_t peerAddress = connection->getPeerAddr();
    const MacAddress mac(peerAddress.addr);
    const auto device = BT_Device::getDeviceWithMAC(mac);
    BluetoothDiagnostics::recordFromBle(
        BluetoothDiagCode::Connected, mac,
        device ? static_cast<uint8_t>(device->getType()) : 0xFF,
        conn_handle);
    if (!device || !device->acceptConnection(conn_handle)) {
        Bluefruit.disconnect(conn_handle);
        return;
    }

    Serial.println("Discovering connected sensor");
    if (!device->discover(conn_handle)) {
        const uint32_t retryDelay = device->connectionSetupFailed(millis());
        if (retryDelay > 0) {
            BluetoothDiagnostics::recordFromBle(
                BluetoothDiagCode::RetryScheduled, device->getMac(),
                static_cast<uint8_t>(device->getType()), conn_handle,
                device->retryCount(), retryDelay);
        }
        Bluefruit.disconnect(conn_handle);
        return;
    }

    device->markReady(millis());
    BluetoothDiagnostics::recordFromBle(
        BluetoothDiagCode::SetupReady, device->getMac(),
        static_cast<uint8_t>(device->getType()), conn_handle);
    deviceListDirty.store(true);

    if (_mode == E_Type_BT_Mode::connect &&
        !BT_Device::all_devices_discovered()) {
        Serial.println("More to discover");
        const bool started = Bluefruit.Scanner.start(0);
        BluetoothDiagnostics::recordFromBle(
            BluetoothDiagCode::ScanStart, mac,
            device ? static_cast<uint8_t>(device->getType()) : 0xFF,
            conn_handle, 0, started ? 1u : 0u);
    }
}
void BluetoothSystem::scan_callback(ble_gap_evt_adv_report_t* report) {
    const auto device = BT_Device::getDeviceWithMAC(report->peer_addr.addr);
    const MacAddress mac(report->peer_addr.addr);
    const uint32_t serviceMask = ENABLE_BT_DIAG
        ? advertisedServiceMask(report) : 0;
    if (!ENABLE_BT_DIAG || device) {
        Serial.println("Found Device:");
        Serial.print("MAC: ");
        Serial.printBufferReverse(report->peer_addr.addr, 6, ':');
        Serial.print("\n");
    }
    if (_mode != E_Type_BT_Mode::connect) {
        Bluefruit.Scanner.resume();
        return;
    }
    if (device) {
        Serial.println("Match!");
        if (ENABLE_BT_DIAG && shouldLogAdvertisement(mac, millis())) {
            BluetoothDiagnostics::recordFromBle(
                BluetoothDiagCode::Advertisement, mac,
                static_cast<uint8_t>(device->getType()),
                BLE_CONN_HANDLE_INVALID,
                static_cast<uint8_t>(report->rssi),
                serviceMask);
        }
        if (!device->startConnectionAttempt(millis())) {
            Bluefruit.Scanner.resume();
            return;
        }
        const bool accepted = Bluefruit.Central.connect(report);
        BluetoothDiagnostics::recordFromBle(
            BluetoothDiagCode::ConnectAttempt, mac,
            static_cast<uint8_t>(device->getType()),
            BLE_CONN_HANDLE_INVALID, accepted ? 1u : 0u,
            serviceMask);
        if (!accepted) {
            const uint32_t retryDelay =
                device->connectionRequestFailed(millis());
            if (retryDelay > 0) {
                BluetoothDiagnostics::recordFromBle(
                    BluetoothDiagCode::RetryScheduled, mac,
                    static_cast<uint8_t>(device->getType()),
                    BLE_CONN_HANDLE_INVALID, device->retryCount(),
                    retryDelay);
            }
            Bluefruit.Scanner.resume();
        }
    }else{
        if (ENABLE_BT_DIAG) {
            char advName[24] = {0};
            const uint8_t nameLength = Bluefruit.Scanner.parseReportByType(
                report, BLE_GAP_AD_TYPE_COMPLETE_LOCAL_NAME,
                reinterpret_cast<uint8_t*>(advName), sizeof(advName) - 1);
            const bool cycplusName = nameLength >= 7 &&
                                     std::strncmp(advName, "CYCPLUS", 7) == 0;
            if ((serviceMask & 1u) != 0 || cycplusName) {
                if (shouldLogAdvertisement(mac, millis())) {
                    BluetoothDiagnostics::recordFromBle(
                        BluetoothDiagCode::Advertisement, mac, 0xFF,
                        BLE_CONN_HANDLE_INVALID,
                        static_cast<uint8_t>(report->rssi), serviceMask,
                        cycplusName ? 1u : 0u);
                }
            }
        }
        Bluefruit.Scanner.resume();
    }
}

void BluetoothSystem::scan_discovery(ble_gap_evt_adv_report_t* report) {
    BluetoothDevice newDevice(report->peer_addr.addr);
    memset(newDevice.name, 0, sizeof(newDevice.name));

    // Leave room for a terminator: parseReportByType fills up to the length
    // given and does not NUL-terminate, so a name of exactly sizeof(name)
    // characters would leave the buffer unterminated for the Serial.println
    // and String conversion below.
    Bluefruit.Scanner.parseReportByType(report, BLE_GAP_AD_TYPE_COMPLETE_LOCAL_NAME,
                                        (uint8_t*)newDevice.name, sizeof(newDevice.name) - 1);

    if(Bluefruit.Scanner.checkReportForUuid(report, GATT_CSC_UUID))
        newDevice.type = E_Type_BT_Device::bt_csc;
    if(Bluefruit.Scanner.checkReportForUuid(report, UUID16_SVC_HEART_RATE))
        newDevice.type = E_Type_BT_Device::bt_hrm;
    if(Bluefruit.Scanner.checkReportForUuid(report, GATT_CPS_UUID))
        newDevice.type = E_Type_BT_Device::bt_cps;

    // Keep the duplicate check and enqueue atomic with respect to the main
    // loop draining the queue and appending to deviceList.
    {
        BluetoothRegistryGuard guard;
        bool known = false;
        for (const auto& device : deviceList) {
            if (device.MAC == newDevice.MAC) {
                known = true;
                break;
            }
        }
        for (uint8_t i = 0; !known && i < pendingDiscoveryCount; ++i) {
            known = pendingDiscoveryMACs[i] == newDevice.MAC;
        }

        if (!known &&
            pendingDiscoveryCount < (sizeof(pendingDiscoveryMACs) / sizeof(pendingDiscoveryMACs[0])) &&
            pendingDiscovered.push(newDevice)) {
            pendingDiscoveryMACs[pendingDiscoveryCount++] = newDevice.MAC;
        }
    }

    // For Softdevice v6: after received a report, scanner will be paused
    // We need to call Scanner resume() to continue scanning
    Bluefruit.Scanner.resume();
}

void BluetoothSystem::createDevice(const BluetoothDevice& device) {
    //check if the device has already been created
    const auto deviceptr = BT_Device::getDeviceWithMAC(device.MAC);

    //itterate the list of devices and set the save flage
    for (auto it = deviceList.begin(); it != deviceList.end(); it++ ) {
        if ((*it).MAC==device.MAC) {
            (*it).saved = true;
        }
    }

    //if not already in the list of bluetooth services create the appropriate one
    if (!deviceptr) {
        switch(device.type) {
            case E_Type_BT_Device::bt_csc:
                csc::create_csc(device.MAC);
                break;
            case E_Type_BT_Device::bt_hrm:
                hrm::create_hrm(device.MAC);
                break;
            case E_Type_BT_Device::bt_cps:
                cps::create_cps(device.MAC);
                break;
        }
    }
    if (deviceListCallback) {
        deviceListCallback(deviceList);
    }
}

void BluetoothSystem::disconnectDevice(const BluetoothDevice& device) {
    BT_Device::removeDeviceWithMAC(device.MAC);
    for (auto it = deviceList.begin(); it != deviceList.end(); it++ ) {
        if ( (*it).MAC == device.MAC) {
            (*it).connected = false;
            (*it).saved = false;
        }
    }
    if (deviceListCallback) {
        deviceListCallback(deviceList);
    }
}

void BluetoothSystem::onDeviceUnexpectedDisconnect(MacAddress MAC) {
    // Invoked from BT_Device::disconnect, which runs in Bluefruit's
    // disconnect callback -- i.e. on the BLE task. Queue it; update() marks
    // the device disconnected and notifies the UI.
    pendingDisconnected.push(MAC);
}

void BluetoothSystem::loadDevices() {
    if (!_storage) {
        Serial.println("[BluetoothSystem] cannot load devices without storage");
        return;
    }
    if (!recoverDevicesFile(*_storage, false)) return;

    if (_storage->exists(DEVICES_PATH)) {
        Serial.println("Found devices.txt");

        // Open file for reading
        File32 dataFile = _storage->openFile(DEVICES_PATH, FILE_READ);
        if (!dataFile) {
            Serial.println("[BluetoothSystem] failed to open devices file for reading");
            return;
        }
        // Allocate the memory pool on the stack.
        JsonDocument jsonBuffer;
        // Parse the root object

        DeserializationError error = deserializeJson(jsonBuffer, dataFile);

        if (error) {
            Serial.print("[BluetoothSystem] failed to parse devices file: ");
            Serial.println(error.c_str());
            dataFile.close();
            return;
        }

        for (JsonObject device : jsonBuffer["devices"].as<JsonArray>()) {
            uint8_t MAC[6];

            JsonArray device_MAC = device["MAC"];
            MAC[0] = device_MAC[0];
            MAC[1] = device_MAC[1];
            MAC[2] = device_MAC[2];
            MAC[3] = device_MAC[3];
            MAC[4] = device_MAC[4];
            MAC[5] = device_MAC[5];

            BluetoothDevice newDevice(MAC);

            // Size argument must be the DESTINATION capacity, not the source
            // length -- newDevice.name is char[32] and this string comes from
            // a user-editable file on the SD card. toCharArray truncates and
            // NUL-terminates when given the real capacity.
            device["name"].as<String>().toCharArray(newDevice.name, sizeof(newDevice.name));

            newDevice.type = device["type"];
            newDevice.saved = true;

            bool deviceExists = false;
            {
                BluetoothRegistryGuard guard;
                for (auto& existingDevice : deviceList) {
                    if (existingDevice.MAC == newDevice.MAC) {
                        memcpy(existingDevice.name, newDevice.name,
                               sizeof(existingDevice.name));
                        existingDevice.type = newDevice.type;
                        existingDevice.saved = true;
                        deviceExists = true;
                        break;
                    }
                }
                if (!deviceExists) {
                    deviceList.push_back(newDevice);
                }
            }
            createDevice(newDevice);
            Serial.print("Loaded: "); Serial.println(newDevice.name);
        }
        dataFile.close();
    }
    if (deviceListCallback) {
        deviceListCallback(deviceList);
    }
}

void BluetoothSystem::saveDevices() {
    if (!_storage) {
        Serial.println("[BluetoothSystem] cannot save devices without storage");
        return;
    }
    if (!recoverDevicesFile(*_storage, true)) return;

    File32 dataFile = _storage->openFile(DEVICES_TEMP_PATH, FILE_WRITE);
    if (!dataFile) {
        Serial.println("[BluetoothSystem] failed to open temporary devices file");
        removeDevicesTemp(*_storage);
        return;
    }

    size_t expected = 0;
    size_t written = 0;
    const auto writeText = [&](const char* text) {
        const size_t length = strlen(text);
        expected += length;
        written += dataFile.print(text);
    };
    writeText("{\"devices\":[");

    bool firstDevice = true;
    JsonDocument deviceDoc;
    for (const auto& device : deviceList) {
        if (!device.saved) continue;

        deviceDoc.clear();
        JsonObject savedDevice = deviceDoc.to<JsonObject>();
        savedDevice["name"] = device.name;
        savedDevice["type"] = device.type;
        JsonArray mac = savedDevice["MAC"].to<JsonArray>();
        for (uint8_t octet : device.MAC.bytes) {
            mac.add(octet);
        }

        if (deviceDoc.overflowed()) {
            Serial.println("[BluetoothSystem] not enough memory to serialize device");
            dataFile.close();
            removeDevicesTemp(*_storage);
            return;
        }

        if (!firstDevice) writeText(",");
        firstDevice = false;
        expected += measureJson(deviceDoc);
        written += serializeJson(deviceDoc, dataFile);
    }

    writeText("]}");
    const bool synced = dataFile.sync();
    const bool writeError = dataFile.getWriteError();
    const bool closed = dataFile.close();
    if (written != expected || !synced || writeError || !closed) {
        Serial.println("[BluetoothSystem] failed to write complete devices file");
        removeDevicesTemp(*_storage);
        return;
    }

    const bool hadOriginal = _storage->exists(DEVICES_PATH);
    if (hadOriginal && !_storage->rename(DEVICES_PATH, DEVICES_BACKUP_PATH)) {
        Serial.println("[BluetoothSystem] failed to preserve existing devices file");
        removeDevicesTemp(*_storage);
        return;
    }

    if (!_storage->rename(DEVICES_TEMP_PATH, DEVICES_PATH)) {
        Serial.println("[BluetoothSystem] failed to install new devices file");
        if (hadOriginal && !_storage->rename(DEVICES_BACKUP_PATH, DEVICES_PATH)) {
            Serial.println("[BluetoothSystem] failed to restore existing devices file");
        }
        removeDevicesTemp(*_storage);
        return;
    }

    if (hadOriginal && _storage->exists(DEVICES_BACKUP_PATH) &&
        !_storage->remove(DEVICES_BACKUP_PATH)) {
        Serial.println("[BluetoothSystem] saved devices but could not remove backup");
    }
}
