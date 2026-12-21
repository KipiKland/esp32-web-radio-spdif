#pragma once
#define LGFX_USE_V1
#define LGFX_USE_QSPI
#include <lgfx_user/Lilygo_T_Display_S3_AMOLED.hpp>
#include <TouchDrvCST.hpp>

namespace board {
// LilyGO BOARD_AMOLED_191 uses GPIO38 for power. GPIO9 is TE,
// not the power output used by the stock LovyanGFX profile.
class Display : public Lilygo_T_Display_S3_AMOLED {
public:
    bool init() {
        pinMode(9, INPUT);
        pinMode(38, OUTPUT);
        digitalWrite(38, HIGH);
        delay(200);
        return lgfx::LGFX_Device::init();
    }
};
using Touch = TouchDrvCSTXXX;
constexpr int WIDTH = 536, HEIGHT = 240;
constexpr int TOUCH_SDA = 3, TOUCH_SCL = 2, TOUCH_IRQ = 21, TOUCH_RST = -1;
// P6 pins 6 through 9, in header order.
constexpr int PIN_SD_CS = 11, PIN_SD_MOSI = 12, PIN_SD_MISO = 13, PIN_SD_CLK = 14;
constexpr uint8_t ROTATION = 1, BRIGHTNESS = 128;
}
