#include "LogListScreen.hpp"
#include "HAL/HAL.hpp"
#include "ui/GFX.h"
#include "ui/Screens/LogViewer.hpp"
#include <algorithm>
#include <cstring>
#include <new>

LogListScreen::LogListScreen(DataModel& model)
    : UIScreen(model),
      listView(5, 5, 9) {
    listView.onItemSelected([this](SelectableTextIconWidget&) {
        const int i = listView.selectedIndex();
        if (i < 0) return;
        // When no logs are present, _paths has 1 element ("") from the "Back" entry
        // and "No logs" is at index 0 without a corresponding _paths entry
        if (_paths.empty() || (_paths.size() == 1 && _paths[0].length() == 0)) {
            // No logs present - both widgets should go to SettingsMenu
            emitUIEvent(UIEventType::ChangeScreen, ScreenID::SettingsMenu);
            return;
        }
        if (i >= (int)_paths.size() + 1) return;
        if (_paths[i].length() == 0) {
            emitUIEvent(UIEventType::ChangeScreen, ScreenID::SettingsMenu);
        } else {
            logViewerSelect(_paths[i].c_str());
            emitUIEvent(UIEventType::ChangeScreen, ScreenID::LogSummary);
        }
    });
}

static bool endsWith(const char* s, size_t capacity, const char* suf) {
    if (!s || !suf) return false;
    size_t n = strlen(suf);
    size_t len = 0;
    while (len < capacity && s[len] != '\0') ++len;
    if (len == capacity) return false;
    return len >= n && strncmp(s + len - n, suf, n) == 0;
}

static bool isLogExtension(const char* name) {
    constexpr size_t nameCapacity = sizeof(StorageEntry::name);
    return endsWith(name, nameCapacity, ".csv") ||
           endsWith(name, nameCapacity, ".TCX") ||
           endsWith(name, nameCapacity, ".tcx") ||
           endsWith(name, nameCapacity, ".FIT") ||
           endsWith(name, nameCapacity, ".fit");
}

void LogListScreen::onEnter() {
    // Listing is a read-only directory scan and is safe even while a ride is
    // being logged (the logger holds an open File32, but reading the directory
    // does not mutate the FAT). Only deletion is gated on idle, in
    // LogSummaryScreen::deleteCurrentLog().
    //
    // Remounting is deliberately NOT done here: sd.end()/re-init discards
    // cached FAT/dir sectors under any live logger handle and is the FAT-cache
    // corruption vector. No firmware file handle is open while this screen is
    // active, so a plain listFiles read is sufficient.
    refreshLogList();
    hints.setHint(0, epd_bitmap_UP, "move");
    hints.setHint(1, nullptr, "view");
}

void LogListScreen::refreshLogList() {
    listView.clear();
    _paths.clear();

    // Collect matching logs (up to a small cap) then sort newest-first. The
    // filenames are timestamped "YYYYMMDD_HHMMSS.ext", so a descending string
    // compare is a descending-time sort.
    //
    // Keep directory scratch storage off the small loop stack and compact
    // matching entries in place to avoid allocating a temporary String array.
    static StorageEntry entries[64];
    uint8_t n = 0;
    uint8_t logCount = 0;
    const bool listed = HAL::inst().SD() &&
        HAL::inst().SD()->listFiles("/", entries, 64, n);
    if (listed) {
        Serial.printf("[LogList] listed %u entries\n", (unsigned)n);
        for (uint8_t i = 0; i < n; i++) {
            const bool isLog = isLogExtension(entries[i].name);
            Serial.printf("[LogList] entry[%u]: name='%s' isDir=%d isLog=%d\n",
                          i, entries[i].name, (int)entries[i].isDir, (int)isLog);
            if (isLog) {
                if (logCount != i) entries[logCount] = entries[i];
                ++logCount;
            }
        }
    } else {
        Serial.println("[LogList] listFiles failed (unmounted or no card)");
    }

    std::sort(entries, entries + logCount,
              [](const StorageEntry& a, const StorageEntry& b) {
                  return strcmp(a.name, b.name) > 0;
              });

    // nothrow new + null checks: with -fno-exceptions a failed allocation
    // inside make_unique aborts -- i.e. "the MCU resets when navigating the
    // Logs screens", exactly the failure mode being hardened against. A
    // truncated list is recoverable; a factory reset is not.
    auto addItem = [this](const String& text, const uint8_t* icon) -> bool {
        SelectableTextIconWidget* w =
            new (std::nothrow) SelectableTextIconWidget(0, 0, text, icon, 1, 16);
        if (!w) return false;
        listView.addItem(std::unique_ptr<SelectableTextIconWidget>(w));
        return true;
    };

    for (uint8_t i = 0; i < logCount; i++) {
        String name(entries[i].name);
        if (!addItem(name, epd_bitmap_save)) {
            Serial.println("[LogList] out of memory; list truncated");
            break;
        }
        char path[sizeof(entries[i].name) + 1];
        const size_t nameLength = strlen(entries[i].name);
        path[0] = '/';
        memcpy(path + 1, entries[i].name, nameLength);
        path[nameLength + 1] = '\0';
        _paths.push_back(path);
    }

    // Empty state still lets the user back out.
    if (logCount == 0) addItem("No logs", epd_bitmap_save);
    // Selection is bounds-checked against _paths.size(), so if even the Back
    // row's widget cannot be allocated the screen degrades (no exit) instead
    // of resetting the device.
    if (addItem("Back", epd_bitmap_left)) _paths.push_back("");
    listView.setIndex(0);
}

void LogListScreen::update(float dt) {
    listView.update(dt);
}

void LogListScreen::render() {
    listView.render();
    hints.render();
}

void LogListScreen::handleInput(const physIO input) {
    listView.handleInput(input);
}
