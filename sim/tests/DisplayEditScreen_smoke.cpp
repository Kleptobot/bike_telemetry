// Standalone smoke test for adding widgets at the right edge after widening
// a 4x4 layout. Build and run from sim/:
//   g++ -std=gnu++17 -DARDUINO=10800 -I stubs -I ..\src -I "..\.pio\libdeps\seeed-xiao-afruitnrf52-nrf52840-sense\Adafruit GFX Library" tests\DisplayEditScreen_smoke.cpp ..\src\ui\Screens\DisplayEditScreen.cpp ..\src\display\Display.cpp ..\src\ui\Widgets\SelectableText.cpp ..\src\ui\Widgets\SelectableTextIcon.cpp stubs\Arduino.cpp stubs\Adafruit_ST7789.cpp "..\.pio\libdeps\seeed-xiao-afruitnrf52-nrf52840-sense\Adafruit GFX Library\Adafruit_GFX.cpp" -o build\DisplayEditScreen_smoke.exe
//   build\DisplayEditScreen_smoke.exe

#include "ui/Screens/DisplayEditScreen.hpp"

#include <cstdio>

extern const bool ENABLE_INVALIDATE_DEBUG = false;

static void tap(DisplayEditScreen& screen, buttonState physIO::*button) {
    physIO input{};
    (input.*button).press = true;
    screen.handleInput(input);
    screen.update(0.0f);
}

int main() {
    DataModel model;
    LayoutData layout;
    layout.rows = 4;
    layout.cols = 4;
    for (uint8_t y = 0; y < 2; ++y) {
        for (uint8_t x = 0; x < 4; ++x) {
            layout.displays.push_back({
                Topic::EstimatedSpeed, x, y,
                static_cast<uint8_t>(x + 1), static_cast<uint8_t>(y + 1)
            });
        }
    }
    model.layout().update(layout);

    Disp::init();
    DisplayEditScreen screen(model);
    screen.onEnter();

    tap(screen, &physIO::Select);  // Select column count.
    tap(screen, &physIO::Up);      // Widen from four to five columns.
    tap(screen, &physIO::Select);  // Finish editing the column count.
    tap(screen, &physIO::Down);    // Focus the grid.
    tap(screen, &physIO::Select);  // Enter grid navigation.
    for (int i = 0; i < 4; ++i) tap(screen, &physIO::Right);

    tap(screen, &physIO::Select);  // Add x4..x5, y0..y1.
    screen.render();
    tap(screen, &physIO::Select);  // Open the new widget's menu.
    screen.render();               // Draw menu arrows at the right edge.
    for (int i = 0; i < 4; ++i) tap(screen, &physIO::Right);
    tap(screen, &physIO::Select);  // Finish editing and return to grid mode.

    tap(screen, &physIO::Down);    // Move to x4..x5, y1..y2.
    tap(screen, &physIO::Select);  // Add the second right-edge widget.
    screen.render();

    std::printf("PASS: widened 4x4 layout accepts widgets in the top-right column\n");
    return 0;
}
