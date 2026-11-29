#pragma once
#include <stdint.h>

// ---------------------------------------------------------------------------
// Board wiring: ESP32-2432S028R, the micro-USB ILI9341 "Cheap Yellow Display".
// The LCD and the microSD slot sit on *separate* SPI buses on this board.
// The USB-C ST7789 variant needs a different panel class; see README.
// ---------------------------------------------------------------------------

// Display (HSPI)
constexpr int PIN_TFT_SCLK = 14;
constexpr int PIN_TFT_MOSI = 13;
constexpr int PIN_TFT_MISO = 12;
constexpr int PIN_TFT_DC = 2;
constexpr int PIN_TFT_CS = 15;
constexpr int PIN_TFT_BL = 21;

// Resistive touch (XPT2046 on its own software SPI)
constexpr int PIN_TOUCH_SCLK = 25;
constexpr int PIN_TOUCH_MOSI = 32;
constexpr int PIN_TOUCH_MISO = 39;
constexpr int PIN_TOUCH_CS = 33;

// Touch calibration. Clone-to-clone variance is real: if taps land offset or
// mirrored, adjust these four numbers and reflash. SELF > CALIBRATE shows the
// raw values so you can read off the corners.
constexpr int TOUCH_X_MIN = 300;
constexpr int TOUCH_X_MAX = 3900;
constexpr int TOUCH_Y_MIN = 3700;
constexpr int TOUCH_Y_MAX = 200;

// microSD (VSPI)
constexpr int PIN_SD_SCLK = 18;
constexpr int PIN_SD_MISO = 19;
constexpr int PIN_SD_MOSI = 23;
constexpr int PIN_SD_CS = 5;

// The CYD's exposed expansion header. On this board the P3 connector carries
// GND / GPIO22 / GPIO27 / 3V3, which is the pair the I2C scanner uses to find
// whatever sensor you have plugged into the display itself.
// GPIO21 is deliberately NOT used: it drives the LCD backlight on this board.
constexpr int PIN_I2C_SDA = 22;
constexpr int PIN_I2C_SCL = 27;
constexpr uint32_t I2C_FREQUENCY = 100000;

// ---------------------------------------------------------------------------
// Screen geometry.
//
// The layout follows the instrument panels of the Discovery in 2001: a solid
// bar of colour across the top with its labels punched out in black, a field
// of pure black beneath it, and a row of flat colour blocks along the bottom.
// Every band is a fixed pixel row so the renderer and the touch router cannot
// drift apart -- both read these numbers.
// ---------------------------------------------------------------------------
constexpr int SCREEN_W = 320;
constexpr int SCREEN_H = 240;

// One step up, everywhere. The 6 x 8 font at 1:1 is about 1.6 mm tall on a
// 2.8-inch panel -- legible held close, not from across a desk, which is
// where a diagnostic panel is read from. Every label, row and reading draws
// at TEXT or larger; the bands below are sized to carry it. Readings pick
// the largest size that still fits their field, so they come out larger.
constexpr int TEXT = 2;

constexpr int HEADER_H = 14;      // code cell, title and link state, all compact
constexpr int SUBTITLE_Y = 18;    // one line of prose under the band
constexpr int CONTENT_Y = 38;     // top of the data field
constexpr int CONTENT_BOTTOM = 212;
constexpr int NAV_Y = 216;        // bracketed cells, edge to edge
constexpr int NAV_H = 22;

// The menu draws seven rows unscrolled, so ROW_H x 7 must clear the data
// field: 22 is the ceiling, and a 18 px slab carries 16 px type with 1 px
// either side. Device and check rows are two lines, so they need the double.
constexpr int ROW_H = 22;         // group rows
// The command menu has eight rows, one more than seven at ROW_H would
// leave room for, so it keeps its own pitch.
constexpr int MENU_ROW_H = 21;
constexpr int MENU_ROWS_SHOWN = 8;
constexpr int DEVICE_ROW_H = 36;  // two lines: name over detail
constexpr int CHECK_ROW_H = 36;

// Tracking. A 6x8 bitmap font cannot be Eurostile Bold Extended, and the one
// lever that still reads as it is letter spacing: every label is drawn glyph
// by glyph with a wider advance than the font's own. This single number does
// most of the work of the whole visual language.
constexpr int TRACK_ADV = 8;      // 6 px glyph + 2 px of air

// ---------------------------------------------------------------------------
// Capacities. All storage is statically allocated: the ESP32 has no room for
// heap fragmentation across a multi-day session.
// ---------------------------------------------------------------------------
constexpr int HISTORY_POINTS = 120;      // 2 minutes at 1 Hz
constexpr int MAX_SESSIONS = 24;         // microSD session files listed
constexpr int DEVICE_GROUPS = 14;        // must match the agent's group list
constexpr int MAX_DEVICES_PER_GROUP = 16;  // beyond this the row count is
                                           // shown as an overflow instead
constexpr int MAX_CHECKS = 48;
constexpr int MAX_EVENTS = 8;            // recent attach/detach notices
constexpr int MAX_I2C_FOUND = 16;

constexpr size_t NAME_LEN = 41;          // 40 chars + NUL, matches the agent
constexpr size_t DETAIL_LEN = 49;        // diagnostic detail is up to 48
constexpr size_t SERIAL_LINE_MAX = 1400;  // input line budget (agent sends <= 900)

// ---------------------------------------------------------------------------
// Timing
// ---------------------------------------------------------------------------
constexpr uint32_t TOUCH_DEBOUNCE_MS = 220;
constexpr uint32_t LINK_STALE_MS = 5000;     // no snapshot => link suspect
constexpr uint32_t LINK_LOST_MS = 12000;     // no snapshot => link lost
constexpr uint32_t HELLO_RETRY_MS = 5000;    // ask the host to re-announce
constexpr uint32_t LOG_FLUSH_MS = 5000;
constexpr uint32_t REDRAW_MIN_MS = 250;      // ceiling on dashboard repaints
constexpr uint32_t LIST_REDRAW_MIN_MS = 400; // ceiling on list and probe repaints

// Where a reading stops being calm. The old thresholds called 60% memory a
// caution, which lit most of the dashboard on a perfectly healthy machine.
constexpr float LEVEL_CAUTION = 0.78f;
constexpr float LEVEL_CRITICAL = 0.90f;
constexpr uint32_t SETUP_OFFER_MS = 4000;    // silence before the dashboard
                                             // offers to set up an agent

// ---------------------------------------------------------------------------
// Palette: flat, saturated, and deliberately small.
//
// The Discovery's screens carry no gradients, no bevels and -- importantly --
// almost no grey: structure is drawn by putting one saturated hue against
// black, never by shading. Unlit meter segments are therefore a dark mix of
// their own hue (see shade() in ui.cpp) rather than a grey.
//
// Names are kept from the previous palette so model.cpp keeps compiling; the
// values are new.
// ---------------------------------------------------------------------------
// The instrument speaks in one hue.
//
// The Discovery's panels are not colourful. Each display is a single
// saturated colour on black, and a second colour appears only when something
// has gone wrong. The first version of this panel missed that: measured on
// one dashboard it ran 21% amber against 15% green, with a cyan / magenta /
// blue nav strip underneath -- five saturated hues competing on a 2.8-inch
// screen. It read as decoration rather than as an instrument.
//
// So: amber IS the instrument. Red means a fault and is used for nothing
// else, anywhere. Cyan belongs to the port probe alone, because the probe is
// a different instrument doing a different job -- listening, not reporting.
// Everything secondary is a shade() of the hue it belongs to, never a new
// colour. Four hues in the whole firmware, down from eight.
// Cards. An instrument is a saturated field with white ink, the way the
// film's panels and the HAL 9000 theme draw them. Contrast is against the
// white ink printed on each.
constexpr uint16_t COL_BLUE = 0x1B7A;     // #1E6FD2 a measured load        4.9:1
constexpr uint16_t COL_PURPLE = 0x4951;   // #4B2A8F flow, and the schematic 10.2:1
constexpr uint16_t COL_BRICK = 0xB1C5;    // #B03A2A a card in trouble       6.0:1
constexpr uint16_t COL_GREEN = 0x2E48;    // #2EC846 the port probe only, 9.5:1 on black
constexpr uint16_t COL_WHITE = 0xFFFF;    // ink on every card

// The same hues as ink on black, where a dark card colour is too dim to draw
// a one-pixel rule or a line of type in.
constexpr uint16_t COL_SKY = 0x4CDF;      // #4A9BFF blue as ink,   7.4:1 on black
constexpr uint16_t COL_LILAC = 0x9BDF;    // #9A7BFF purple as ink, 6.6:1 on black

constexpr uint16_t COL_BLACK = 0x0000;
constexpr uint16_t COL_AMBER = 0xFBC0;    // #FF7900 caution, and nothing else
constexpr uint16_t COL_RED = 0xF800;      // #FF0000 a fault as ink on black
constexpr uint16_t COL_PALE = 0xD6B8;     // #D6D7C5 prose on black
constexpr uint16_t COL_MUTED = 0x7BCF;    // #7B797B secondary text
constexpr uint16_t COL_GRID = 0x5AEB;     // #5A5D5A present but inactive; skipped
constexpr uint16_t COL_DIM = 0x2124;      // #212421 disabled rows only
