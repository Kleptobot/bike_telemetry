#include <Wire.h>
#include "Display.hpp"
#include <vector>

#define TFT_CS         D0
#define TFT_RST        -1
#define TFT_DC         D2

Adafruit_ST7789 Display = Adafruit_ST7789(TFT_CS, TFT_DC, TFT_RST);
GFXcanvas8 canvas(SCREEN_WIDTH, SCREEN_HEIGHT);

namespace {
constexpr uint8_t MAX_PALETTE = 64;
uint16_t s_palette[MAX_PALETTE] = { ST77XX_BLACK, ST77XX_WHITE };
uint8_t s_paletteCount = 2;

uint8_t toIdx(uint16_t color565) {
    for (uint8_t i = 0; i < s_paletteCount; ++i) {
        if (s_palette[i] == color565) return i;
    }
    if (s_paletteCount < MAX_PALETTE) {
        s_palette[s_paletteCount] = color565;
        return s_paletteCount++;
    }
    return 1; // fallback to white
}
}

std::vector<DirtyRect> dirtyRects;

namespace Disp {
    void init() {
        Display.init(240, 320, SPI_MODE3);
        Display.setSPISpeed(48000000);     // faster if stable
        Display.fillScreen(ST77XX_BLACK);
        Display.invertDisplay(false);
        clear();
    }

    void clear(uint16_t color) {
        canvas.fillScreen(toIdx(color));
    }

    void markDirty(int16_t x, int16_t y, int16_t w, int16_t h) {
        if (w <= 0 || h <= 0) return;
        int16_t nx = x;
        int16_t ny = y;
        if (nx < 0) nx = 0;
        if (ny < 0) ny = 0;
        if (nx >= SCREEN_WIDTH || ny >= SCREEN_HEIGHT) return;
        int16_t nw = w;
        int16_t nh = h;
        if (nx + nw > SCREEN_WIDTH) nw = SCREEN_WIDTH - nx;
        if (ny + nh > SCREEN_HEIGHT) nh = SCREEN_HEIGHT - ny;
        if (nw <= 0 || nh <= 0) return;

        int16_t nr = nx + nw;
        int16_t nb = ny + nh;

        for (size_t i = 0; i < dirtyRects.size(); i++) {
            DirtyRect& e = dirtyRects[i];
            int16_t er = e.x + e.w;
            int16_t eb = e.y + e.h;

            if (e.x <= nx && e.y <= ny && er >= nr && eb >= nb) return;

            if (nx <= e.x && ny <= e.y && nr >= er && nb >= eb) {
                e = {nx, ny, nw, nh};
                return;
            }
        }

        dirtyRects.push_back({nx, ny, nw, nh});
    }

    void resetDirty() {
        dirtyRects.clear();
    }

    void flush() {
        static uint16_t lineBuf[SCREEN_WIDTH]; // Static: keeps 480 B off the loop stack

        for (size_t i = 0; i < dirtyRects.size(); i++) {
            auto& r = dirtyRects[i];

            int16_t x = max<int16_t>(0, r.x);
            int16_t y = max<int16_t>(0, r.y);
            int16_t w = min<int16_t>(r.w, SCREEN_WIDTH - x);
            int16_t h = min<int16_t>(r.h, SCREEN_HEIGHT - y);

            if (w <= 0 || h <= 0) continue;

            Display.startWrite();
            Display.setAddrWindow(x, y, w, h);

            uint8_t* buf = canvas.getBuffer() + (y * SCREEN_WIDTH) + x;

            uint32_t rows = (uint32_t)h;
            uint32_t cols = (uint32_t)w;

            for (uint32_t row = 0; row < rows; row++) {
                for (uint32_t col = 0; col < cols; col++) {
                    lineBuf[col] = s_palette[buf[col]];
                }
                Display.writePixels(lineBuf, cols);
                buf += SCREEN_WIDTH;
            }

            Display.endWrite();
        }

        dirtyRects.clear();
    }

    void setTextSize(uint8_t s) { canvas.setTextSize(s); }
    void setCursor(int x, int y) { canvas.setCursor(x, y); }

    void setTextColor(uint16_t c) { canvas.setTextColor(toIdx(c), toIdx(!c)); }
    void setTextColor(uint16_t c, uint16_t bg) { canvas.setTextColor(toIdx(c), toIdx(bg)); }

    void text(int x, int y, const String& s, bool invert) {
        if (invert) {
            canvas.fillRect(0, y - 1, SCREEN_WIDTH, 10, toIdx(ST77XX_WHITE));
            canvas.setTextColor(toIdx(ST77XX_BLACK));
        } else {
            canvas.setTextColor(toIdx(ST77XX_WHITE));
        }
        canvas.setCursor(x, y);
        canvas.print(s);
    }

    void drawText(int x, int y, const String &s, uint16_t color) {
        canvas.setTextColor(toIdx(color));
        canvas.setCursor(x, y);
        canvas.print(s);
    }

    void drawTextInverted(int x, int y, const String& s) {
        int16_t x1, y1;
        uint16_t w, h;
        canvas.getTextBounds(s, x, y, &x1, &y1, &w, &h);
        canvas.fillRect(x1, y1, w, h, toIdx(ST77XX_WHITE));
        canvas.setTextColor(toIdx(ST77XX_BLACK));
        canvas.setCursor(x, y);
        canvas.print(s);
    }

    void fillRect(int x, int y, int w, int h, uint16_t color) {
        canvas.fillRect(x, y, w, h, toIdx(color));
    }

    void drawRect(int x, int y, int w, int h, uint16_t color) {
        canvas.drawRect(x, y, w, h, toIdx(color));
    }

    void getTextBounds(const String& text, int16_t x, int16_t y, int16_t* x1, int16_t* y1, uint16_t* w, uint16_t* h) {
        canvas.getTextBounds(text, x, y, x1, y1, w, h);
    }

    void getTextBounds(const char* text, int16_t x, int16_t y, int16_t* x1, int16_t* y1, uint16_t* w, uint16_t* h) {
        canvas.getTextBounds(text, x, y, x1, y1, w, h);
    }

    void drawBitmap(int16_t x, int16_t y, const uint8_t* bitmap, int16_t w, int16_t h, uint16_t color) {
        canvas.drawBitmap(x, y, bitmap, w, h, toIdx(color));
    }

    void drawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint16_t color) {
        canvas.drawLine(x0, y0, x1, y1, toIdx(color));
    }

    void fillTriangle(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2, uint16_t color) {
        canvas.fillTriangle(x0, y0, x1, y1, x2, y2, toIdx(color));
    }

    int16_t getCursorX() {
        return canvas.getCursorX();
    }

    int16_t getCursorY() {
        return canvas.getCursorY();
    }

    void printFloat(float data, int precision) { canvas.print(data, precision); }
    void printDouble(double value, int precision) { canvas.print(value, precision); }
}