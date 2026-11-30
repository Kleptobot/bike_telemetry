#ifndef RESET_DIAGNOSTICS_HPP
#define RESET_DIAGNOSTICS_HPP

#include <cstdint>

class IStorage;

namespace ResetDiagnostics {

enum class Stage : uint32_t {
    Startup,
    InitLow,
    HalInit,
    AppBegin,
    HalUpdate,
    ResetLogWrite,
    AppUpdate,
    LoopComplete,
    HardFault
};

void begin();
void setStage(Stage stage, uint32_t appState);
void flushPending(IStorage* storage, bool mounted);

}

#endif
