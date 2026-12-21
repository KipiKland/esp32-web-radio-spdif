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
    bool dirty = true;
    uint32_t pageChangedAt = 0;
    bool pageChanged = false;
    bool replayPending = false;
public:
    void invalidate() { dirty = true; }

    void invalidatePage() {
        pageChanged = true;
    }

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
        const uint32_t now = millis();
        if (!previous) return;
        const bool replayDue = replayPending && now - pageChangedAt >= 120;
        if (!force && !pageChanged && !replayDue) {
            // Keep interactive refresh at 30 Hz. A low-rate comparison also
            // catches any drawing path that missed an explicit invalidation.
            if (now - last < (dirty ? 33u : 1000u)) return;
        }
        dirty = false;
        last = now;
        if (pageChanged) {
            pageChanged = false;
            pageChangedAt = now;
            replayPending = true;
            force = true;
        } else if (replayDue) {
            // The panel provides no acknowledgement of the displayed pixels.
            // Replay the current page once, even if the sprite hasn't changed.
            replayPending = false;
            force = true;
        }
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
        // Keep each QSPI window small and independently addressed. Wait on
        // the destination, not the source sprite, before reusing the pixels.
        constexpr int rows = 8;
        static_assert(WIDTH % 2 == 0 && HEIGHT % 2 == 0);
        first &= ~1;
        end = (end + 1) & ~1;
        for (int y = first; y < end; y += rows) {
            const int count = end - y < rows ? end - y : rows;
            panel.setClipRect(0, y, WIDTH, count);
            pushSprite(&panel, 0, 0);
            panel.waitDMA();
            memcpy(previous + y * WIDTH, src + y * WIDTH, count * stride);
        }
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
