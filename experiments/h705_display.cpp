#include <Arduino.h>
#include "boards/t_display_s3_amoled_touch.h"

board::Display screen;
board::Touch sensor;
LGFX_Sprite frame(&screen);
bool panelReady, touchReady, frameReady, rtc;
unsigned hits;
int x = -1, y = -1;

void render() {
    if (!frameReady) return;
    frame.fillScreen(TFT_BLACK);
    frame.fillRect(0, 0, 178, 28, TFT_RED);
    frame.fillRect(178, 0, 180, 28, TFT_GREEN);
    frame.fillRect(358, 0, 178, 28, TFT_BLUE);
    frame.setTextColor(TFT_WHITE);
    frame.setTextSize(3);
    frame.setCursor(22, 55);
    frame.print("H705   RM67162   536 x 240");
    frame.setCursor(22, 112);
    frame.print(touchReady ? "Touchez l'ecran" : "Tactile non detecte");
    frame.setCursor(22, 170);
    frame.printf("X %d   Y %d   #%u", x, y, hits);
    if (hits) frame.fillCircle(x, y, 8, TFT_YELLOW);
    frame.pushSprite(0, 0);
}

void setup() {
    Serial.begin(115200);
    panelReady = screen.init();
    screen.setRotation(board::ROTATION);
    screen.setBrightness(board::BRIGHTNESS);
    frame.setColorDepth(16);
    frame.setPsram(true);
    frameReady = frame.createSprite(board::WIDTH, board::HEIGHT) != nullptr;
    if (!frameReady) screen.fillScreen(TFT_RED);
    sensor.setPins(board::TOUCH_RST, board::TOUCH_IRQ);
    touchReady = sensor.begin(Wire, CST816_SLAVE_ADDRESS, board::TOUCH_SDA, board::TOUCH_SCL)
              || sensor.begin(Wire, CST328_SLAVE_ADDRESS, board::TOUCH_SDA, board::TOUCH_SCL);
    if (touchReady) {
        sensor.setCenterButtonCoordinate(600, 120);
        sensor.disableAutoSleep();
    }
    Wire.beginTransmission(0x51);
    rtc = Wire.endTransmission() == 0;
    render();
}

void loop() {
    static uint32_t last;
    static bool down;
    if (touchReady) {
        const auto& points = sensor.getTouchPoints();
        if (points.hasPoints()) {
            const auto& p = points.getPoint(0);
            // CST816T already reports landscape coordinates for this panel orientation.
            const bool inside = unsigned(p.x) < board::WIDTH && unsigned(p.y) < board::HEIGHT;
            if (inside) {
                if (!down) ++hits;
                x = p.x;
                y = p.y;
                render();
            }
            down = inside;
        } else down = false;
    }
    if (millis() - last >= 1000) {
        last = millis();
        Serial.printf("H705 rtc=%d init=%d frame=%d touch=%s taps=%u x=%d y=%d\n",
            rtc, panelReady, frameReady, touchReady ? sensor.getModelName() : "none", hits, x, y);
    }
    delay(30);
}
