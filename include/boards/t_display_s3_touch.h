/*
Adapted from LILYGO's T-Display-S3 profile (4540634) for LovyanGFX 1.3.0.

MIT License

Copyright (c) 2026 LILYGO

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/
#pragma once
#define LGFX_USE_V1
#define LGFX_USE_QSPI
#include <LovyanGFX.hpp>

#include <TouchDrvCST.hpp>

namespace board {
constexpr int WIDTH = 320;
constexpr int HEIGHT = 170;
constexpr int LCD_POWER = 15;
constexpr uint8_t ROTATION = 1;
constexpr uint8_t BRIGHTNESS = 255;

using Touch = TouchDrvCSTXXX;
constexpr int HOME_X = 85;
constexpr int HOME_Y = 360;

// Touch I2C
constexpr int TOUCH_SDA = 18;
constexpr int TOUCH_SCL = 17;
constexpr int TOUCH_IRQ = 16;
constexpr int TOUCH_RST = 21;

// WM8805 I2S
constexpr int PIN_MCLK  = 1;
constexpr int PIN_LRCK  = 2;
constexpr int PIN_BCLK  = 10;
constexpr int PIN_SDATA = 11;

// SPI micro-SD module
constexpr int PIN_SD_CS = 43;
constexpr int PIN_SD_CLK = 44;
constexpr int PIN_SD_MOSI = 12;
constexpr int PIN_SD_MISO = 13;

class Display : public lgfx::LGFX_Device {
    lgfx::Panel_ST7789  _panel_instance;
    lgfx::Bus_Parallel8 _bus_instance;
    lgfx::Light_PWM     _light_instance;

public:
    Display() {
        {
            auto cfg = _bus_instance.config();
            cfg.port       = 0;
            cfg.freq_write = 20000000;
            cfg.pin_wr     = 8;
            cfg.pin_rd     = 9;
            cfg.pin_rs     = 7;
            cfg.pin_d0     = 39;
            cfg.pin_d1     = 40;
            cfg.pin_d2     = 41;
            cfg.pin_d3     = 42;
            cfg.pin_d4     = 45;
            cfg.pin_d5     = 46;
            cfg.pin_d6     = 47;
            cfg.pin_d7     = 48;
            _bus_instance.config(cfg);
            _panel_instance.setBus(&_bus_instance);
        }
        {
            auto cfg = _panel_instance.config();
            cfg.pin_cs           = 6;
            cfg.pin_rst          = 5;
            cfg.pin_busy         = -1;
            cfg.memory_width     = 240;
            cfg.memory_height    = WIDTH;
            cfg.panel_width      = HEIGHT;
            cfg.panel_height     = WIDTH;
            cfg.offset_x         = 35;
            cfg.offset_y         = 0;
            cfg.offset_rotation  = 0;
            cfg.dummy_read_pixel = 8;
            cfg.dummy_read_bits  = 1;
            cfg.readable         = false;
            cfg.invert           = true;
            cfg.rgb_order        = false;
            cfg.dlen_16bit       = false;
            cfg.bus_shared       = false;
            _panel_instance.config(cfg);
        }
        {
            auto cfg = _light_instance.config();
            cfg.pin_bl      = 38;
            cfg.invert      = false;
            cfg.freq        = 44100;
            cfg.pwm_channel = 7;
            _light_instance.config(cfg);
            _panel_instance.setLight(&_light_instance);
        }
        setPanel(&_panel_instance);
    }

    bool init() {
        lgfx::pinMode(LCD_POWER, lgfx::pin_mode_t::output);
        lgfx::gpio_hi(LCD_POWER);
        return lgfx::LGFX_Device::init();
    }

    bool begin(uint8_t rotation = ROTATION, uint8_t brightness = BRIGHTNESS) {
        bool ok = init();
        setRotation(rotation);
        setBrightness(brightness);
        fillScreen(TFT_BLACK);
        return ok;
    }
};
} // namespace board
