#include "ResetDiagnostics.hpp"

#include <Arduino.h>
#include "HAL/StorageInterface.hpp"

#if defined(NRF52_SERIES) || defined(NRF52)
#include <nrf.h>

#include <cstddef>
#include <cstdio>

extern "C" [[noreturn]] void resetDiagnosticsCaptureHardFault(
    uint32_t* stackFrame, uint32_t exceptionReturn);
extern "C" __attribute__((naked, noreturn)) void resetDiagnosticsHardFaultVector();

namespace {
constexpr uint32_t RETAINED_MAGIC = 0x52535444;
constexpr uint32_t RETAINED_VERSION = 1;
constexpr size_t PENDING_RECORD_COUNT = 4;
constexpr size_t VECTOR_TABLE_ENTRIES = 64;

struct LiveRecord {
    uint32_t magic;
    uint32_t version;
    uint32_t sequence;
    uint32_t stage;
    uint32_t appState;
    uint32_t uptimeMs;
    uint32_t faultCode;
    uint32_t faultPc;
    uint32_t faultLr;
    uint32_t faultCfsr;
    uint32_t faultHfsr;
    uint32_t faultBfar;
    uint32_t faultMmar;
    uint32_t faultExcReturn;
    uint32_t checksum;
};

struct PendingRecord {
    uint32_t magic;
    uint32_t version;
    uint32_t sequence;
    uint32_t resetReason;
    uint32_t lastStage;
    uint32_t appState;
    uint32_t uptimeMs;
    uint32_t faultCode;
    uint32_t faultPc;
    uint32_t faultLr;
    uint32_t faultCfsr;
    uint32_t faultHfsr;
    uint32_t faultBfar;
    uint32_t faultMmar;
    uint32_t faultExcReturn;
    uint32_t checksum;
};

struct RetainedState {
    LiveRecord live;
    PendingRecord pending[PENDING_RECORD_COUNT];
};

// The Arduino startup clears .bss, but leaves this orphan .noinit section
// untouched across an MCU reset.
__attribute__((section(".noinit"), used)) RetainedState s_retained;
alignas(256) uint32_t s_ramVectorTable[VECTOR_TABLE_ENTRIES];

uint32_t crc32Words(const volatile uint32_t* words, size_t count) {
    uint32_t crc = 0xFFFFFFFFUL;
    for (size_t i = 0; i < count; ++i) {
        const uint32_t word = words[i];
        for (uint8_t byte = 0; byte < sizeof(word); ++byte) {
            crc ^= (word >> (byte * 8)) & 0xFFU;
            for (uint8_t bit = 0; bit < 8; ++bit) {
                crc = (crc >> 1) ^ (0xEDB88320UL & (0UL - (crc & 1UL)));
            }
        }
    }
    return ~crc;
}

template <typename Record>
uint32_t recordChecksum(const volatile Record& record) {
    constexpr size_t checksumWord = offsetof(Record, checksum) / sizeof(uint32_t);
    return crc32Words(reinterpret_cast<const volatile uint32_t*>(&record), checksumWord);
}

bool valid(const volatile LiveRecord& record) {
    return record.magic == RETAINED_MAGIC &&
           record.version == RETAINED_VERSION &&
           record.checksum == recordChecksum(record);
}

bool valid(const volatile PendingRecord& record) {
    return record.magic == RETAINED_MAGIC &&
           record.version == RETAINED_VERSION &&
           record.checksum == recordChecksum(record);
}

void updateChecksum(volatile LiveRecord& record) {
    record.checksum = recordChecksum(record);
}

void updateChecksum(volatile PendingRecord& record) {
    record.checksum = recordChecksum(record);
}

void initializeLive(uint32_t sequence) {
    volatile LiveRecord& live = s_retained.live;
    live.checksum = 0;
    live.magic = RETAINED_MAGIC;
    live.version = RETAINED_VERSION;
    live.sequence = sequence;
    live.stage = static_cast<uint32_t>(ResetDiagnostics::Stage::Startup);
    live.appState = 0;
    live.uptimeMs = 0;
    live.faultCode = 0;
    live.faultPc = 0;
    live.faultLr = 0;
    live.faultCfsr = 0;
    live.faultHfsr = 0;
    live.faultBfar = 0;
    live.faultMmar = 0;
    live.faultExcReturn = 0;
    updateChecksum(live);
}

void appendPending(const volatile LiveRecord& live, uint32_t resetReason) {
    const uint32_t sequence = live.sequence;
    volatile PendingRecord& pending =
        s_retained.pending[sequence % PENDING_RECORD_COUNT];
    pending.checksum = 0;
    pending.magic = RETAINED_MAGIC;
    pending.version = RETAINED_VERSION;
    pending.sequence = sequence;
    pending.resetReason = resetReason;
    pending.lastStage = live.stage;
    pending.appState = live.appState;
    pending.uptimeMs = live.uptimeMs;
    pending.faultCode = live.faultCode;
    pending.faultPc = live.faultPc;
    pending.faultLr = live.faultLr;
    pending.faultCfsr = live.faultCfsr;
    pending.faultHfsr = live.faultHfsr;
    pending.faultBfar = live.faultBfar;
    pending.faultMmar = live.faultMmar;
    pending.faultExcReturn = live.faultExcReturn;
    updateChecksum(pending);
}

const char* stageName(uint32_t stage) {
    switch (static_cast<ResetDiagnostics::Stage>(stage)) {
        case ResetDiagnostics::Stage::Startup: return "startup";
        case ResetDiagnostics::Stage::InitLow: return "init_low";
        case ResetDiagnostics::Stage::HalInit: return "hal_init";
        case ResetDiagnostics::Stage::AppBegin: return "app_begin";
        case ResetDiagnostics::Stage::HalUpdate: return "hal_update";
        case ResetDiagnostics::Stage::ResetLogWrite: return "reset_log_write";
        case ResetDiagnostics::Stage::AppUpdate: return "app_update";
        case ResetDiagnostics::Stage::LoopComplete: return "loop_complete";
        case ResetDiagnostics::Stage::HardFault: return "hard_fault";
    }
    return "unknown";
}

bool writePending(File32& file, const volatile PendingRecord& record) {
    char line[256];
    const int length = snprintf(
        line, sizeof(line),
        "seq=%lu reason=0x%08lX stage=%s app=%lu uptime_ms=%lu "
        "fault=%lu pc=0x%08lX lr=0x%08lX cfsr=0x%08lX hfsr=0x%08lX "
        "bfar=0x%08lX mmfar=0x%08lX exc_return=0x%08lX\n",
        static_cast<unsigned long>(record.sequence),
        static_cast<unsigned long>(record.resetReason),
        stageName(record.lastStage),
        static_cast<unsigned long>(record.appState),
        static_cast<unsigned long>(record.uptimeMs),
        static_cast<unsigned long>(record.faultCode),
        static_cast<unsigned long>(record.faultPc),
        static_cast<unsigned long>(record.faultLr),
        static_cast<unsigned long>(record.faultCfsr),
        static_cast<unsigned long>(record.faultHfsr),
        static_cast<unsigned long>(record.faultBfar),
        static_cast<unsigned long>(record.faultMmar),
        static_cast<unsigned long>(record.faultExcReturn));
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(line)) return false;
    return file.write(reinterpret_cast<const uint8_t*>(line),
                      static_cast<size_t>(length)) == static_cast<size_t>(length) &&
           !file.getWriteError();
}

void installHardFaultHandler() {
    const volatile uint32_t* source =
        reinterpret_cast<const volatile uint32_t*>(SCB->VTOR);
    for (size_t i = 0; i < VECTOR_TABLE_ENTRIES; ++i) {
        s_ramVectorTable[i] = source[i];
    }

    s_ramVectorTable[3] =
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
            &resetDiagnosticsHardFaultVector)) | 1UL;
    __DSB();
    __ISB();
    SCB->VTOR = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(s_ramVectorTable));
    __DSB();
    __ISB();
}
}

namespace ResetDiagnostics {

void begin() {
    const uint32_t resetReason = readResetReason();
    installHardFaultHandler();
    uint32_t nextSequence = 1;
    if (valid(s_retained.live)) {
        appendPending(s_retained.live, resetReason);
        nextSequence = s_retained.live.sequence + 1;
        if (nextSequence == 0) nextSequence = 1;
    }
    initializeLive(nextSequence);
}

void setStage(Stage stage, uint32_t appState) {
    volatile LiveRecord& live = s_retained.live;
    live.stage = static_cast<uint32_t>(stage);
    live.appState = appState;
    live.uptimeMs = millis();
    updateChecksum(live);
}

void flushPending(IStorage* storage, bool mounted) {
    if (!storage || !mounted) return;

    bool hasPending = false;
    for (size_t i = 0; i < PENDING_RECORD_COUNT; ++i) {
        hasPending = hasPending || valid(s_retained.pending[i]);
    }
    if (!hasPending) return;

    File32 file = storage->openFile(
        "reset.log", O_WRONLY | O_CREAT | O_APPEND);
    if (!file.isOpen()) {
        Serial.println("[ResetDiagnostics] Could not open reset.log");
        return;
    }

    bool success = true;
    for (size_t i = 0; i < PENDING_RECORD_COUNT; ++i) {
        if (valid(s_retained.pending[i]) &&
            !writePending(file, s_retained.pending[i])) {
            success = false;
            break;
        }
    }
    if (!file.sync()) success = false;
    if (!file.close()) success = false;

    if (!success) {
        Serial.println("[ResetDiagnostics] Failed writing reset.log; keeping records");
        return;
    }

    for (size_t i = 0; i < PENDING_RECORD_COUNT; ++i) {
        if (valid(s_retained.pending[i])) {
            s_retained.pending[i].magic = 0;
            s_retained.pending[i].checksum = 0;
        }
    }
}

}

extern "C" [[noreturn]] void resetDiagnosticsCaptureHardFault(
    uint32_t* stackFrame, uint32_t exceptionReturn) {
    volatile LiveRecord& live = s_retained.live;
    if (!valid(live)) initializeLive(1);

    const uint32_t fpFrameWords = (exceptionReturn & (1UL << 4)) ? 0 : 18;
    uint32_t* coreFrame = stackFrame + fpFrameWords;
    live.stage = static_cast<uint32_t>(ResetDiagnostics::Stage::HardFault);
    live.faultCode = 1;
    live.faultLr = coreFrame[5];
    live.faultPc = coreFrame[6];
    live.faultCfsr = SCB->CFSR;
    live.faultHfsr = SCB->HFSR;
    live.faultBfar = SCB->BFAR;
    live.faultMmar = SCB->MMFAR;
    live.faultExcReturn = exceptionReturn;
    updateChecksum(live);
    NVIC_SystemReset();
    for (;;) {}
}

extern "C" __attribute__((naked, noreturn)) void resetDiagnosticsHardFaultVector() {
    __asm volatile(
        "tst lr, #4\n"
        "ite eq\n"
        "mrseq r0, msp\n"
        "mrsne r0, psp\n"
        "mov r1, lr\n"
        "b resetDiagnosticsCaptureHardFault\n");
}

#else

namespace ResetDiagnostics {

void begin() {}
void setStage(Stage, uint32_t) {}
void flushPending(IStorage*, bool) {}

}

#endif
