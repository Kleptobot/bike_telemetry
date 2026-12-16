#include "LogListScreen.hpp"
#include "HAL/HAL.hpp"
#include "ui/GFX.h"
#include "ui/Screens/LogViewer.hpp"
#include <algorithm>
#include <cstring>
#include <new>

namespace {
constexpr uint8_t kLogPageSize = 6;
constexpr const char* kNewerPage = "\x01" "newer";
constexpr const char* kOlderPage = "\x01" "older";
constexpr const char* kNoLogs = "\x01" "empty";
StorageEntry s_logEntries[64];
}

LogListScreen::LogListScreen(DataModel& model)
    : UIScreen(model),
      listView(5, 5, 9) {
    listView.onItemSelected([this](SelectableTextIconWidget&) {
        const int i = listView.selectedIndex();
        if (i < 0 || static_cast<size_t>(i) >= _paths.size()) return;
        if (_paths[i] == kNewerPage) {
            _pageStart = _pageStart > kLogPageSize
                ? _pageStart - kLogPageSize : 0;
            buildPage();
            return;
        }
        if (_paths[i] == kOlderPage) {
            _pageStart += kLogPageSize;
            buildPage();
            return;
        }
        if (_paths[i] == kNoLogs) {
            return;
        }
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

void LogListScreen::onExit() {
    const int selectedIndex = listView.selectedIndex();
    if (selectedIndex >= 0 &&
        static_cast<size_t>(selectedIndex) < _paths.size() &&
        _paths[selectedIndex].length() == 0) {
        _pageStart = 0;
        _lastSelectedIndex = 0;
    } else {
        _lastSelectedIndex = std::max(selectedIndex, 0);
    }

    listView.clear();
    std::vector<String>().swap(_paths);
}

void LogListScreen::refreshLogList() {
    // Collect matching logs (up to the storage listing limit), then sort
    // newest-first. Timestamped filenames sort by descending string order.
    //
    // Keep directory scratch storage off the small loop stack and compact
    // matching entries in place to avoid allocating a temporary String array.
    _logCount = 0;
    uint8_t n = 0;
    const bool listed = HAL::inst().SD() &&
        HAL::inst().SD()->listFiles("/", s_logEntries, 64, n);
    if (listed) {
        Serial.printf("[LogList] listed %u entries\n", (unsigned)n);
        for (uint8_t i = 0; i < n; i++) {
            const bool isLog = isLogExtension(s_logEntries[i].name);
            Serial.printf("[LogList] entry[%u]: name='%s' isDir=%d isLog=%d\n",
                          i, s_logEntries[i].name, (int)s_logEntries[i].isDir,
                          (int)isLog);
            if (isLog) {
                if (_logCount != i) s_logEntries[_logCount] = s_logEntries[i];
                ++_logCount;
            }
        }
    } else {
        Serial.println("[LogList] listFiles failed (unmounted or no card)");
    }

    std::sort(s_logEntries, s_logEntries + _logCount,
              [](const StorageEntry& a, const StorageEntry& b) {
                  return strcmp(a.name, b.name) > 0;
              });

    if (_logCount == 0) {
        _pageStart = 0;
    } else {
        const uint8_t lastPageStart =
            ((_logCount - 1) / kLogPageSize) * kLogPageSize;
        _pageStart = std::min(_pageStart, lastPageStart);
    }
    Serial.printf("[LogList] building %u logs in pages heap=%u\n",
                  (unsigned)_logCount,
                  (unsigned)(dbgHeapTotal() - dbgHeapUsed()));
    buildPage(true);
}

void LogListScreen::buildPage(bool restoreSelection) {
    // The canvas is cleared each frame, so flush the old page's entire area to
    // erase rows that do not exist on the new (shorter) page.
    Disp::markDirty(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
    listView.clear();
    _paths.clear();

    // Build only the current page instead of allocating one widget per log.
    auto addItem = [this](const String& text, const uint8_t* icon) -> bool {
        SelectableTextIconWidget* w =
            new (std::nothrow) SelectableTextIconWidget(0, 0, text, icon, 1, 16);
        if (!w) return false;
        listView.addItem(std::unique_ptr<SelectableTextIconWidget>(w));
        return true;
    };

    auto addRow = [this, &addItem](const String& label, const char* path,
                                   const uint8_t* icon) {
        if (!addItem(label, icon)) return false;
        _paths.push_back(path);
        return true;
    };

    if (_pageStart > 0 &&
        !addRow("Newer logs", kNewerPage, epd_bitmap_left)) {
        Serial.println("[LogList] out of memory creating page navigation");
        return;
    }

    const uint8_t pageEnd =
        std::min<uint8_t>(_pageStart + kLogPageSize, _logCount);
    for (uint8_t i = _pageStart; i < pageEnd; i++) {
        String name(s_logEntries[i].name);
        char path[sizeof(s_logEntries[i].name) + 1];
        const size_t nameLength = strlen(s_logEntries[i].name);
        path[0] = '/';
        memcpy(path + 1, s_logEntries[i].name, nameLength);
        path[nameLength + 1] = '\0';
        if (!addRow(name, path, epd_bitmap_save)) {
            Serial.println("[LogList] out of memory; page truncated");
            break;
        }
    }

    if (_pageStart + kLogPageSize < _logCount) {
        if (!addRow("Older logs", kOlderPage, epd_bitmap_left)) {
            Serial.println("[LogList] out of memory creating page navigation");
            return;
        }
    } else if (_logCount == 0) {
        if (!addRow("No logs", kNoLogs, epd_bitmap_save)) {
            Serial.println("[LogList] out of memory creating empty-state row");
            return;
        }
    }

    if (!addRow("Back", "", epd_bitmap_left)) {
        Serial.println("[LogList] out of memory creating Back row");
    }
    if (restoreSelection && listView.size() > 0) {
        const int lastIndex = std::min(
            _lastSelectedIndex, static_cast<int>(listView.size()) - 1);
        listView.setIndex(static_cast<uint>(lastIndex));
    } else {
        listView.setIndex(0);
    }
    Serial.printf("[LogList] page rows=%u heap=%u\n",
                  (unsigned)listView.size(),
                  (unsigned)(dbgHeapTotal() - dbgHeapUsed()));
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
