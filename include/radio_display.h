#pragma once

#ifdef H705_USB
#include "boards/t_display_s3_amoled_touch.h"

namespace board {
constexpr int HOME_X = 600, HOME_Y = 120;
constexpr int PIN_MCLK = -1;

// Keep the original layout during USB bring-up. The display and hit testing
// share one conversion between panel pixels and logical UI coordinates.
constexpr int UI_WIDTH = 320, UI_HEIGHT = 170;
constexpr int uiX(int x) { return x * UI_WIDTH / WIDTH; }
constexpr int uiY(int y) { return y * UI_HEIGHT / HEIGHT; }

class UsbScreen : public LGFX_Sprite {
    Display panel;
    LGFX_Sprite output;
    uint16_t* previous = nullptr;
    uint32_t last = 0;
public:
    bool startPanel() {
        if (!panel.init()) return false;
        panel.setRotation(ROTATION);
        panel.setBrightness(BRIGHTNESS);
        setPsram(true);
        setColorDepth(16);
        output.setPsram(true);
        output.setColorDepth(16);
        if (!createSprite(UI_WIDTH, UI_HEIGHT) || !output.createSprite(WIDTH, HEIGHT))
            return false;
        previous = static_cast<uint16_t*>(ps_calloc(UI_WIDTH * UI_HEIGHT, sizeof(uint16_t)));
        panel.fillScreen(TFT_BLACK);
        return previous != nullptr;
    }

    void present(bool force = false) {
        if (!previous || (!force && millis() - last < 33)) return;
        last = millis();
        auto src = static_cast<const uint16_t*>(getBuffer());
        auto dst = static_cast<uint16_t*>(output.getBuffer());
        constexpr size_t bytes = UI_WIDTH * UI_HEIGHT * sizeof(uint16_t);
        if (!force && !memcmp(src, previous, bytes)) return;
        memcpy(previous, src, bytes);
        for (int y = 0; y < HEIGHT; ++y) {
            auto row = src + uiY(y) * UI_WIDTH;
            for (int x = 0; x < WIDTH; ++x) *dst++ = row[uiX(x)];
        }
        output.pushSprite(&panel, 0, 0);
    }
};
}
#else
#include "boards/t_display_s3_touch.h"
namespace board {
constexpr int UI_WIDTH = WIDTH, UI_HEIGHT = HEIGHT;
}
#endif
