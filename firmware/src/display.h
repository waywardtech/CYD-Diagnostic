#pragma once
#include <LovyanGFX.hpp>

#include "config.h"

// ESP32-2432S028R. The LCD and the microSD slot use separate SPI buses on this
// board, so the panel does not share its bus.
//
// Two panel controllers ship under the same board name. The micro-USB boards
// are ILI9341; several later USB-C boards are ST7789 with inverted colour.
// Select with -DCYD_PANEL_ST7789=1 (the cyd_st7789 build environment).
#if defined(CYD_PANEL_ST7789) && CYD_PANEL_ST7789
using CYDPanel = lgfx::Panel_ST7789;
constexpr bool PANEL_INVERT = true;
#else
using CYDPanel = lgfx::Panel_ILI9341;
constexpr bool PANEL_INVERT = false;
#endif

class CYDDisplay : public lgfx::LGFX_Device {
  CYDPanel panel_;
  lgfx::Bus_SPI bus_;
  lgfx::Light_PWM backlight_;
  lgfx::Touch_XPT2046 touch_;

 public:
  CYDDisplay() {
    {
      auto cfg = bus_.config();
      cfg.spi_host = HSPI_HOST;
      cfg.spi_mode = 0;
      cfg.freq_write = 40000000;
      cfg.freq_read = 16000000;
      cfg.spi_3wire = false;
      cfg.use_lock = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk = PIN_TFT_SCLK;
      cfg.pin_mosi = PIN_TFT_MOSI;
      cfg.pin_miso = PIN_TFT_MISO;
      cfg.pin_dc = PIN_TFT_DC;
      bus_.config(cfg);
      panel_.setBus(&bus_);
    }
    {
      auto cfg = panel_.config();
      cfg.pin_cs = PIN_TFT_CS;
      cfg.pin_rst = -1;
      cfg.pin_busy = -1;
      cfg.memory_width = 240;
      cfg.memory_height = 320;
      cfg.panel_width = 240;
      cfg.panel_height = 320;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      cfg.offset_rotation = 2;
      cfg.readable = true;
      cfg.invert = PANEL_INVERT;
      cfg.rgb_order = false;
      cfg.dlen_16bit = false;
      cfg.bus_shared = false;
      panel_.config(cfg);
    }
    {
      auto cfg = backlight_.config();
      cfg.pin_bl = PIN_TFT_BL;
      cfg.invert = false;
      cfg.freq = 12000;
      cfg.pwm_channel = 7;
      backlight_.config(cfg);
      panel_.setLight(&backlight_);
    }
    {
      auto cfg = touch_.config();
      cfg.x_min = TOUCH_X_MIN;
      cfg.x_max = TOUCH_X_MAX;
      cfg.y_min = TOUCH_Y_MIN;
      cfg.y_max = TOUCH_Y_MAX;
      cfg.pin_int = -1;
      cfg.bus_shared = false;
      cfg.offset_rotation = 0;
      cfg.spi_host = -1;  // software SPI: the touch controller is on its own pins
      cfg.freq = 1000000;
      cfg.pin_sclk = PIN_TOUCH_SCLK;
      cfg.pin_mosi = PIN_TOUCH_MOSI;
      cfg.pin_miso = PIN_TOUCH_MISO;
      cfg.pin_cs = PIN_TOUCH_CS;
      touch_.config(cfg);
      panel_.setTouch(&touch_);
    }
    setPanel(&panel_);
  }
};

extern CYDDisplay lcd;
