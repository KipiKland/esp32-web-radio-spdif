#include <Arduino.h>
#include <Wire.h>
#include "boards/t_display_s3_amoled_touch.h"

board::Display screen;
constexpr uint8_t addr = 0x15;
uint8_t chip;
unsigned errors, home, invalid;
bool readRegs(uint8_t reg, uint8_t* buf, size_t n) {
    Wire.beginTransmission(addr);
    Wire.write(reg);
    if (Wire.endTransmission(false) || Wire.requestFrom(addr, n) != n) {
        ++errors;
        return false;
    }
    for (size_t i=0; i<n; ++i) buf[i] = Wire.read();
    return true;
}
LGFX_Sprite frame(&screen);
bool panelReady, touchReady, frameReady;
// Two passes over the same targets. Keep results in RAM for USB readback.
constexpr int xs[] = {71, 202, 333, 464};
constexpr int ys[] = {117, 36, 202};
constexpr unsigned total = 24;
struct Sample {
    int firstX, firstY, lastX, lastY;
    uint32_t sumX, sumY, count;
};
Sample samples[total] = {};
unsigned step = 0;
int targetX(unsigned i) { return xs[i % 4]; }
int targetY(unsigned i) { return ys[(i / 4) % 3]; }

void report(unsigned i) {
    const auto& a = samples[i];
    Serial.printf("CAL %u target=%d,%d first=%d,%d mean=%u,%u last=%d,%d n=%u\n",
        i+1, targetX(i), targetY(i), a.firstX, a.firstY,
        unsigned(a.sumX/a.count), unsigned(a.sumY/a.count), a.lastX, a.lastY, unsigned(a.count));
}

void render() {
    if (!frameReady) return;
    frame.fillScreen(TFT_BLACK);
    frame.setTextColor(TFT_WHITE);
    frame.setTextSize(2);
    if (!touchReady || step == total) {
        frame.setCursor(36, 105);
        frame.print(touchReady ? "Termine ! Gardez la carte branchee" : "Tactile non detecte");
    } else {
        const int x = targetX(step), y = targetY(step);
        frame.setCursor(20, y < 70 ? 186 : 12);
        frame.printf("I2C - Touchez le centre   %02u/%u", step + 1, total);
        frame.drawCircle(x, y, 24, TFT_ORANGE);
        frame.drawCircle(x, y, 23, TFT_ORANGE);
        frame.drawFastHLine(x-15, y, 31, TFT_WHITE);
        frame.drawFastVLine(x, y-15, 31, TFT_WHITE);
        frame.fillCircle(x, y, 4, TFT_ORANGE);
    }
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
    Wire.begin(board::TOUCH_SDA, board::TOUCH_SCL, 100000);
    pinMode(board::TOUCH_IRQ, INPUT_PULLUP);
    render();
}

void loop() {
    static uint32_t last, lastContact;
    static bool armed = false;
    if (Serial.available() && Serial.read() == 'R') {
        for (unsigned i=0; i<step; ++i) report(i);
    }
    if (!touchReady) {
        if (readRegs(0xA7, &chip, 1) && chip == 0xB5) {
            Wire.beginTransmission(addr);
            Wire.write(0xFE);
            Wire.write(0x01); // Match previous auto-sleep setting
            touchReady = Wire.endTransmission() == 0;
            if (touchReady) render();
        }
        delay(50);
    } else if (step < total) {
        auto& a = samples[step];
        uint8_t b[5];
        if (!readRegs(0x02, b, sizeof b)) {
            // A failed transaction cannot establish a release.
            lastContact = millis();
        } else if ((b[0] & 15) == 1) {
            struct {int x, y;} p{((b[1]&15)<<8)|b[2], ((b[3]&15)<<8)|b[4]};
            if (p.x == 600 && p.y == 120) ++home;
            else if (p.x >= board::WIDTH || p.y >= board::HEIGHT) ++invalid;
            else {
                lastContact = millis();
                if (armed && a.count < 1000) {
                    if (!a.count) { a.firstX = p.x; a.firstY = p.y; }
                    a.lastX = p.x; a.lastY = p.y;
                    a.sumX += p.x; a.sumY += p.y; ++a.count;
                }
            }
        } else if (b[0] != 0) {
            ++invalid;
        } else if (millis() - lastContact >= 100) {
            armed = true;
            if (a.count) {
                report(step++);
                render();
            }
        }
    }
    if (millis() - last >= 2000 && Serial.availableForWrite() >= 64) {
        last = millis();
        Serial.printf("I2C frame=%d chip=%02X ready=%d err=%u home=%u invalid=%u completed=%u/%u\n",
                      frameReady, chip, touchReady, errors, home, invalid, step, total);
    }
    delay(10);
}
