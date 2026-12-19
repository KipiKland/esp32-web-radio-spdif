#pragma once

#ifdef H705_USB
#include "boards/t_display_s3_amoled_touch.h"

namespace board {
constexpr int HOME_X = 600, HOME_Y = 120;
constexpr int PIN_MCLK = -1;

constexpr int UI_WIDTH = WIDTH, UI_HEIGHT = HEIGHT;
constexpr bool amoled = true;

class UsbScreen : public LGFX_Sprite {
    Display panel;
    uint16_t* previous = nullptr;
    uint32_t last = 0;
public:
    bool startPanel() {
        if (!panel.init()) return false;
        panel.setRotation(ROTATION);
        panel.setBrightness(BRIGHTNESS);
        setPsram(true);
        setColorDepth(16);
        if (!createSprite(WIDTH, HEIGHT)) return false;
        previous = static_cast<uint16_t*>(ps_calloc(UI_WIDTH * UI_HEIGHT, sizeof(uint16_t)));
        panel.fillScreen(TFT_BLACK);
        return previous != nullptr;
    }

    void present(bool force = false) {
        if (!previous || (!force && millis() - last < 33)) return;
        last = millis();
        auto src = static_cast<const uint16_t*>(getBuffer());
        // The RM67162 needs even columns. Transfer full-width changed rows
        // from the native sprite without allocating a second scaled image.
        constexpr size_t stride = WIDTH * sizeof(uint16_t);
        int first = 0, end = HEIGHT;
        if (!force) {
            while (first < end && !memcmp(src + first * WIDTH, previous + first * WIDTH, stride)) ++first;
            if (first == end) return;
            while (end > first && !memcmp(src + (end-1) * WIDTH, previous + (end-1) * WIDTH, stride)) --end;
        }
        memcpy(previous + first * WIDTH, src + first * WIDTH, (end - first) * stride);
        panel.setClipRect(0, first, WIDTH, end - first);
        pushSprite(&panel, 0, 0);
        panel.clearClipRect();
    }
};
}
#else
#include "boards/t_display_s3_touch.h"
namespace board {
constexpr bool amoled = false;
constexpr int UI_WIDTH = WIDTH, UI_HEIGHT = HEIGHT;
}
#endif
