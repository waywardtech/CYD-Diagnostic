#include "ui.h"

#include <WiFi.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "display.h"
#include "probe.h"
#include "protocol.h"
#include "selftest.h"
#include <qrcode.h>

#include "lan.h"
#include "wifi_portal.h"

// Where the primitives draw. Normally the panel itself; while a tile is being
// composed it points at an off-screen sprite instead, which is what keeps the
// dashboard from flickering and lets the wireframe animate.
static lgfx::LovyanGFX* gfx = &lcd;

void renderCurrentView();
bool viewBlitsSprites();

// Defined below the anonymous namespace, because ui.h publishes them. They
// are declared out here so calls from inside the namespace resolve to these
// and not to a second, namespace-scoped copy.
bool uiWireframeTile(int panel);
bool uiSchematicVisible();
int uiSchematicSlotIndex();
bool uiMenuRowEnabled(int row);
void uiAdvanceWireframe();

// ---------------------------------------------------------------------------
// The visual language here is the Discovery's instrument panels from 2001.
// Five primitives carry all of it:
//
//   tracked()   wide letter-spaced caps, standing in for Eurostile Extended
//   slab()      reverse video -- a solid block of hue, label punched out black
//   codeCell()  a slab sized to one mnemonic: the only chrome that fills
//   brackets()  corner ticks instead of a drawn rectangle
//   segments()  discrete meter cells, unlit ones shaded from their own hue
//
// Three rules keep it legible rather than merely stylish:
//
//   1. Tracking is for labels, codes and verdicts. Data strings and prose stay
//      at the font's own 6 px advance -- a 40-character device name tracked to
//      8 px per glyph does not fit on a 320 px panel, and the film's own
//      panels paired tracked headings with dense untracked numeric columns.
//   2. No grey draws structure. Inactive cells are a dark mix of their own
//      hue; the only muted tones in the palette are for text that is
//      genuinely secondary, and for rows that are genuinely disabled.
//   3. Filling a region is a statement, so the chrome barely fills at all.
//      Headers, nav and tile bands identify themselves with a code cell and
//      a hairline; the brightest pixels inside any frame belong to the
//      reading it frames, and a solid block means a state, not a label.
// ---------------------------------------------------------------------------

namespace {

constexpr int CHAR_W = 6;  // default LovyanGFX font, size 1
constexpr int CHAR_H = 8;
constexpr int TEXT_H = CHAR_H * TEXT;  // one line of body type
constexpr int TILE_BAND_H = 20;        // the code band across a tile
constexpr int NAV_COUNT = 4;
// The link state sits in a fixed slot at the right of the header. Sizing it
// to the current label instead let the title grow into the space a longer one
// would need, and left residue when STALE was replaced by LIVE.
constexpr int LINK_SLOT_W = 56;

uint16_t viewHue();  // the card colour of the screen being drawn
uint16_t viewInk();  // the same hue as ink on black

constexpr int NAV_W = 78;
constexpr int NAV_STRIDE = 80;
constexpr int NAV_LEFT = 1;

int scrollOffset = 0;
bool problemsOnly = false;

int navX(int index) { return NAV_LEFT + index * NAV_STRIDE; }

// --------------------------------------------------------------- primitives

// Scales an RGB565 colour towards black, channel by channel. Used for unlit
// meter cells and faint rules so that no part of the panel needs a grey.
uint16_t shade(uint16_t colour, uint8_t numerator, uint8_t denominator) {
  if (denominator == 0) return COL_BLACK;
  uint32_t r = (colour >> 11) & 0x1F;
  uint32_t g = (colour >> 5) & 0x3F;
  uint32_t b = colour & 0x1F;
  r = r * numerator / denominator;
  g = g * numerator / denominator;
  b = b * numerator / denominator;
  return static_cast<uint16_t>((r << 11) | (g << 5) | b);
}

// Which of black and white reads on a filled field, by luma. Reverse video
// used to knock everything out in black because every fill was a light hue;
// the cards are dark and saturated, so their ink is white, and the light
// amber of a caution keeps black.
uint16_t inkOn(uint16_t fill) {
  int r = ((fill >> 11) & 0x1F) * 8;
  int g = ((fill >> 5) & 0x3F) * 4;
  int b = (fill & 0x1F) * 8;
  return (r * 299 + g * 587 + b * 114) / 1000 >= 128 ? COL_BLACK : COL_WHITE;
}

// Part of the way from `colour` to white. Secondary marks on a card -- the
// index, the body of a trace -- are the card's own colour, lifted.
uint16_t lift(uint16_t colour, uint8_t numerator, uint8_t denominator) {
  int r = (colour >> 11) & 0x1F;
  int g = (colour >> 5) & 0x3F;
  int b = colour & 0x1F;
  r += (0x1F - r) * numerator / denominator;
  g += (0x3F - g) * numerator / denominator;
  b += (0x1F - b) * numerator / denominator;
  return static_cast<uint16_t>((r << 11) | (g << 5) | b);
}

// Secondary ink on a field: lifted toward white on a dark card, darkened on a
// light one.
uint16_t quietOn(uint16_t fill) {
  return inkOn(fill) == COL_WHITE ? lift(fill, 1, 2) : shade(fill, 3, 5);
}

// A card colour as ink on black. The dark fields are too dim to draw a
// one-pixel rule or a line of type in, so each has a brighter twin.
uint16_t glow(uint16_t colour) {
  if (colour == COL_BLUE) return COL_SKY;
  if (colour == COL_PURPLE) return COL_LILAC;
  if (colour == COL_BRICK) return COL_RED;
  return colour;
}

uint32_t hashText(const char* text, uint32_t seed) {
  uint32_t h = seed ^ 2166136261u;
  if (text != nullptr) {
    for (; *text != 0; ++text) h = (h ^ static_cast<uint8_t>(*text)) * 16777619u;
  }
  return h;
}

// Text drawn opaque, padded to its full width, replaces what was there
// without a clear first. Used where a line is rewritten in place.
static bool opaqueText = false;

// The gap between glyphs stays constant as the type grows: scaling it too
// would push a seven-character reading past the edge of its tile.
int trackAdvance(int size) { return CHAR_W * size + (TRACK_ADV - CHAR_W); }

int trackedWidth(const char* text, int size = TEXT) {
  if (text == nullptr) return 0;
  int length = static_cast<int>(strlen(text));
  if (length == 0) return 0;
  return length * trackAdvance(size) - (TRACK_ADV - CHAR_W);
}

// Draws text one glyph at a time with a wider advance than the font's own.
// Background is always transparent: callers clear the band first, which is
// also what keeps the 1 Hz value refresh from strobing the whole screen.
void tracked(int x, int y, const char* text, uint16_t colour, int size = TEXT,
             int maxChars = 64) {
  if (text == nullptr) return;
  gfx->setTextSize(size);
  gfx->setTextColor(colour);
  int advance = trackAdvance(size);
  int drawn = 0;
  for (const char* p = text; *p != '\0' && drawn < maxChars; ++p, ++drawn) {
    gfx->setCursor(x + drawn * advance, y);
    gfx->write(*p);
  }
}

// The largest size at which `text` still fits `width`, never below TEXT.
// Readings are the point of the instrument, so a short one is drawn big and
// a long one only as small as it has to be -- 18% gets three times the
// height of the body type, 0.5MB/s gets two.
int fittingSize(const char* text, int width, int limit = 4) {
  for (int size = limit; size > TEXT; --size) {
    if (trackedWidth(text, size) <= width) return size;
  }
  return TEXT;
}

// Untracked, for data strings and prose. Truncates with a tilde rather than
// running off the edge of the panel.
void printClipped(int x, int y, const char* text, int maxChars, uint16_t colour,
                  uint8_t size = TEXT) {
  if (text == nullptr) return;
  gfx->setTextSize(size);
  gfx->setCursor(x, y);
  int limit = maxChars / size;
  int length = static_cast<int>(strlen(text));
  if (opaqueText) {
    gfx->setTextColor(colour, COL_BLACK);
    int i = 0;
    for (; i < limit && i < length; ++i) {
      gfx->write(i == limit - 1 && length > limit ? '~' : text[i]);
    }
    for (; i < limit; ++i) gfx->write(' ');
    gfx->setTextColor(colour);
    return;
  }
  gfx->setTextColor(colour);
  if (length <= limit) {
    gfx->print(text);
    return;
  }
  for (int i = 0; i < limit - 1 && i < length; ++i) gfx->write(text[i]);
  gfx->write('~');
}

// The compact face, for text that is read rather than glanced at: prose, a
// byte stream, the detail line under a row. Labels, readings and anything you
// tap stay at TEXT; this is what lets a dense screen hold its content.
void printSmall(int x, int y, const char* text, int maxChars, uint16_t colour) {
  printClipped(x, y, text, maxChars, colour, 1);
}

// Reverse video. The signature graphic of the whole interface: a filled block
// of one hue with its label knocked out in black. `text` may be null to fill
// the block and label it separately.
void slab(int x, int y, int w, int h, const char* text, uint16_t colour,
          int size = TEXT) {
  gfx->fillRect(x, y, w, h, colour);
  if (text == nullptr) return;
  int width = trackedWidth(text, size);
  int textX = x + (w - width) / 2;
  if (textX < x + 2) textX = x + 2;
  int maxChars = (w - 4) / trackAdvance(size);
  tracked(textX, y + (h - CHAR_H * size) / 2, text, inkOn(colour), size, maxChars);
}

// A slab labelled from the left edge, with an optional right-aligned code.
// This is how every panel in the film identified itself: mnemonic, then index.
void slabCoded(int x, int y, int w, int h, const char* label, const char* code,
               uint16_t colour) {
  gfx->fillRect(x, y, w, h, colour);
  int top = y + (h - TEXT_H) / 2;
  if (label != nullptr) tracked(x + 3, top, label, inkOn(colour), TEXT, (w - 6) / trackAdvance(TEXT));
  if (code != nullptr) {
    tracked(x + w - 3 - trackedWidth(code), top, code, inkOn(colour), TEXT, 6);
  }
}

// A tile's caption: the mnemonic in white at the left of the card, the index
// lifted from the card's own colour at the right. The card is the field, so
// nothing else has to fill -- on the film's panels the code simply sat in the
// corner of the colour.
void tileBand(int x, int y, int w, const char* label, const char* code,
              uint16_t field) {
  const int top = y + (TILE_BAND_H - TEXT_H) / 2;
  tracked(x + 4, top, label, inkOn(field), TEXT, 6);
  tracked(x + w - 4 - trackedWidth(code), top, code, quietOn(field), TEXT, 4);
}

// Corner ticks rather than a drawn box. Reads as a bounded readout at a
// quarter of the pixels, and matches how the film framed its data fields.
void brackets(int x, int y, int w, int h, uint16_t colour, int arm = 6) {
  gfx->drawFastHLine(x, y, arm, colour);
  gfx->drawFastVLine(x, y, arm, colour);
  gfx->drawFastHLine(x + w - arm, y, arm, colour);
  gfx->drawFastVLine(x + w - 1, y, arm, colour);
  gfx->drawFastHLine(x, y + h - 1, arm, colour);
  gfx->drawFastVLine(x, y + h - arm, arm, colour);
  gfx->drawFastHLine(x + w - arm, y + h - 1, arm, colour);
  gfx->drawFastVLine(x + w - 1, y + h - arm, arm, colour);
}

// Discrete meter cells. Unlit cells are the same hue at a fifth brightness,
// so an empty meter still states which instrument it belongs to.
void segments(int x, int y, int w, int h, float ratio, uint16_t colour,
              int count = 12) {
  if (count < 1) count = 1;
  int cell = (w + 1) / count - 1;
  if (cell < 1) cell = 1;
  int stride = cell + 1;
  int lit = isnan(ratio) ? 0 : static_cast<int>(lroundf(ratio * count));
  if (lit < 0) lit = 0;
  if (lit > count) lit = count;
  uint16_t off = shade(colour, 1, 5);
  for (int i = 0; i < count; ++i) {
    gfx->fillRect(x + i * stride, y, cell, h, i < lit ? colour : off);
  }
}

// A column chart, not a polyline. Solid columns rising from the baseline with
// a bright cap read correctly at this size and belong to the same family of
// shapes as the segment meters.
void drawTrace(int x, int y, int width, int height, const Series& series,
               float maximum, uint16_t cap, uint16_t body, uint16_t ground,
               bool baseline) {
  gfx->fillRect(x, y, width, height, ground);
  int columns = width / 2;
  if (columns > HISTORY_POINTS) columns = HISTORY_POINTS;
  if (columns < 1) return;
  for (int c = 0; c < columns; ++c) {
    // Right-align the newest sample: the history is filled from index 0, so
    // a part-full series should hug the right edge of the field, not the left.
    int index = HISTORY_POINTS - columns + c;
    float value = series.at(index);
    if (isnan(value)) continue;
    float ratio = safeRatio(value, maximum);
    int tall = static_cast<int>(ratio * (height - 1));
    if (tall < 1) tall = 1;
    if (tall > height) tall = height;
    int px = x + c * 2;
    gfx->fillRect(px, y + height - tall, 2, tall, body);
    gfx->fillRect(px, y + height - tall, 2, 1, cap);
  }
  if (baseline) gfx->drawFastHLine(x, y + height - 1, width, body);
}

// Formats a metric value with its unit into `out`.
void metricText(char* out, size_t size, const Metrics& metrics, Metric metric) {
  float value = metricValue(metrics, metric);
  if (isnan(value)) {
    snprintf(out, size, "---");
    return;
  }
  if (metric == Metric::NETWORK || metric == Metric::DISK_IO) {
    float megabytes = value / (1024.0f * 1024.0f);
    snprintf(out, size, megabytes < 10.0f ? "%.1f%s" : "%.0f%s", megabytes,
             metricUnit(metric));
    return;
  }
  snprintf(out, size, value < 10.0f ? "%.1f%s" : "%.0f%s", value, metricUnit(metric));
}

// ------------------------------------------------------------- chrome / link

const char* linkLabel() {
  switch (hostLink.state) {
    case LinkState::LIVE: return "LIVE";
    case LinkState::STALE: return "STALE";
    case LinkState::LOST: return "LOST";
    default: return "WAIT";
  }
}

uint16_t linkColour() {
  switch (hostLink.state) {
    case LinkState::LIVE: return viewInk();
    case LinkState::STALE: return COL_AMBER;
    case LinkState::LOST: return COL_RED;
    default: return COL_GRID;
  }
}

// Each screen owns a hue. The film gave every console its own colour field and
// it is what makes a glance at the panel enough to know where you are.
// A screen owns one card colour. Blue is a measured load, purple is flow,
// structure and the things you act on, and green belongs to the port probe
// alone -- listening rather than reporting, as on the pod's radar film.
uint16_t viewHue() {
  switch (view) {
    case View::DIAGNOSTICS:
    case View::MENU:
    case View::SETTINGS:
    case View::NETWORK:
    case View::NET_DEVICE:
    case View::INSTALL:
    case View::SCHEMATIC: return COL_PURPLE;
    case View::PROBE: return COL_GREEN;
    default: return COL_BLUE;
  }
}

uint16_t viewInk() {
  if (view == View::BOOT) return COL_PALE;
  return glow(viewHue());
}

// Three-letter panel mnemonics, in the manner of the Discovery's NAV / ATM /
// COM / VEH readouts. Honest abbreviations, not invented ones.
const char* metricCode(Metric metric);

const char* viewCode() {
  switch (view) {
    case View::DASHBOARD: return "SYS";
    case View::DETAIL: return metricCode(selectedMetric);
    case View::DEVICE_GROUPS_VIEW:
    case View::DEVICE_LIST: return "DEV";
    case View::DIAGNOSTICS: return "DGN";
    case View::SELF: return "CYD";
    case View::HISTORY: return "LOG";
    case View::MENU: return "CMD";
    case View::EVENTS: return "EVT";
    case View::SETTINGS: return "COM";
    case View::PROBE: return "PRB";
    case View::SCHEMATIC: return "SCH";
    case View::NETWORK:
    case View::NET_DEVICE: return "NET";
    case View::INSTALL: return "SET";
    default: return "---";
  }
}

// The header band: a code cell at the left, the title and the link state
// drawn in the hue on black, and a rule along the bottom. The solid bar this
// replaced was 320 x 20 of saturated colour above every screen -- the loudest
// element on the panel, saying only which screen you were already looking at.
static uint32_t linkKey = 0;

void drawLinkState() {
  const char* state = reviewingHistory ? "SAVED" : linkLabel();
  uint16_t colour = reviewingHistory ? shade(viewInk(), 3, 5) : linkColour();
  gfx->fillRect(SCREEN_W - LINK_SLOT_W, 1, LINK_SLOT_W, HEADER_H - 3, COL_BLACK);
  tracked(SCREEN_W - 3 - trackedWidth(state, 1), 3, state, colour, 1);
  linkKey = hashText(state, colour);
}

// The link state changes without any record arriving, so a refresh checks it,
// but it only draws when the word or its colour is different.
void refreshLinkState() {
  const char* state = reviewingHistory ? "SAVED" : linkLabel();
  uint16_t colour = reviewingHistory ? shade(viewInk(), 3, 5) : linkColour();
  if (hashText(state, colour) != linkKey) drawLinkState();
}

void drawHeader(const char* title) {
  gfx->fillRect(0, 0, SCREEN_W, HEADER_H, COL_BLACK);

  // Compact throughout: the code cell says which instrument this is, the
  // title and the link state are captions, and the readings below get the
  // 24 px this band used to take.
  const int cellH = HEADER_H - 3;
  const int cell = trackedWidth(viewCode(), 1) + 6;
  gfx->fillRect(0, 1, cell, cellH, viewHue());
  tracked(3, 1 + (cellH - CHAR_H) / 2, viewCode(), inkOn(viewHue()), 1, 8);

  drawLinkState();

  int titleX = cell + 6;
  int room = (SCREEN_W - LINK_SLOT_W - 4) - titleX;
  tracked(titleX, 1 + (cellH - CHAR_H) / 2, title, viewInk(), 1,
          room / trackAdvance(1));

  // The rule does the work the solid bar used to: it closes the band off from
  // the data field at one pixel instead of twenty rows.
  gfx->drawFastHLine(0, HEADER_H - 2, SCREEN_W, viewInk());
}

void drawSubtitle(const char* text, uint16_t colour) {
  gfx->fillRect(0, SUBTITLE_Y - 2, SCREEN_W, TEXT_H + 4, COL_BLACK);
  // 20 characters: the pager and the page counter own the right end.
  if (text != nullptr) printClipped(5, SUBTITLE_Y, text, 40, colour);
}

// The page counter lives at the right of the subtitle row, so the data field
// never has to give up a line to it.
void drawPageCounter(int first, int last, int total, const char* suffix) {
  if (total <= 0) return;
  char text[28];
  snprintf(text, sizeof(text), "%d-%d/%d%s", first, last, total,
           suffix != nullptr ? suffix : "");
  int width = static_cast<int>(strlen(text)) * CHAR_W * TEXT;
  printClipped(SCREEN_W - 5 - width, SUBTITLE_Y, text, 26, COL_GRID);
}

// Four bracketed cells along the bottom edge, labelled in the hue. These
// used to be flat colour blocks, which put a sixth of the panel's area into
// four controls that carry no reading at all.
void drawNav() {
  const char* labels[NAV_COUNT] = {nullptr, nullptr, nullptr, nullptr};
  uint16_t colours[NAV_COUNT] = {COL_PALE, COL_PALE, COL_PALE, COL_PALE};
  uiNavLabels(labels, colours);
  gfx->fillRect(0, NAV_Y - 2, SCREEN_W, SCREEN_H - NAV_Y + 2, COL_BLACK);
  for (int i = 0; i < NAV_COUNT; ++i) {
    if (labels[i] == nullptr) continue;
    int nx = navX(i);
    brackets(nx, NAV_Y, NAV_W, NAV_H, shade(colours[i], 2, 5), 5);
    int labelW = trackedWidth(labels[i]);
    tracked(nx + (NAV_W - labelW) / 2, NAV_Y + (NAV_H - TEXT_H) / 2, labels[i],
            colours[i], TEXT, (NAV_W - 6) / trackAdvance(TEXT));
  }
}

// A full-width verdict bar, which fills only when the verdict is one. Amber
// and red are states the panel is asserting, so they take the whole band in
// reverse video; a calm or unmeasured verdict is drawn on black with a rule.
// Filling it unconditionally meant a healthy machine carried a 320 x 10 bar
// of near-white across the dashboard for saying that nothing was wrong.
void drawVerdictBar(int y, const char* text, uint16_t colour) {
  constexpr int h = TEXT_H + 4;
  // Amber is a caution, not an assertion: it is ink with a rule, and only a
  // fault fills the bar. A warning across the whole bottom of a screen was the
  // loudest object on it.
  const bool asserting = colour == COL_RED || colour == COL_BRICK;
  if (asserting) {
    slab(0, y, SCREEN_W, h, nullptr, colour);
    tracked(5, y + 2, text, inkOn(colour), TEXT, (SCREEN_W - 10) / trackAdvance(TEXT));
    return;
  }
  gfx->fillRect(0, y, SCREEN_W, h, COL_BLACK);
  tracked(5, y + 2, text, glow(colour), TEXT, (SCREEN_W - 10) / trackAdvance(TEXT));
  gfx->drawFastHLine(0, y + h - 1, SCREEN_W, shade(glow(colour), 2, 5));
}

// ---------------------------------------------------------------- dashboard

// Two rows of two between CONTENT_Y and the summary bar. A tile carries a
// 20 px code band, a reading up to 24 px tall and a 22 px trace; the segment
// meter it used to have as well was saying what the reading and the trace
// already say, and it survives on the detail screen where there is room for
// all three.
constexpr int TILE_W = 157;
constexpr int TILE_H = 74;

// One tile-sized sprite, reused for all six. 104 x 78 x 2 bytes is 16 KB --
// cheap enough on an ESP32 with no PSRAM, where a full-screen buffer (150 KB)
// would not fit. Composing a tile off-screen and pushing it in one go removes
// the black-wipe-then-redraw flash that made the panel flicker at 4 Hz.
static LGFX_Sprite tileCanvas(&lcd);
static bool tileCanvasReady = false;

// A second off-screen buffer for the regions that change on every refresh.
// Clearing a region to black and drawing over it puts the black on the glass
// for a few milliseconds, which at 4 Hz reads as flicker; composing the
// region here and sending it in one write never shows the intermediate. The
// buffer is wrapped, not allocated, per use, so one block serves every
// region up to 20000 pixels (a 320 x 62 strip, or the 200 x 100 schematic).
constexpr int STRIP_PIXELS = 20000;
static uint16_t* stripBuf = nullptr;
static LGFX_Sprite strip(&lcd);

// Runs `draw(ox, oy)` with the region's own origin. Where the buffer exists
// that origin is (0, 0) and the result is pushed in one write; where it does
// not, the region is cleared and drawn in place, which flickers but is right.
template <typename Draw>
void composeRegion(int x, int y, int w, int h, uint16_t ground, Draw draw) {
  if (stripBuf != nullptr && w * h <= STRIP_PIXELS) {
    strip.setBuffer(stripBuf, w, h, 16);
    strip.fillScreen(ground);
    gfx = &strip;
    draw(0, 0);
    gfx = &lcd;
    strip.pushSprite(&lcd, x, y);
    return;
  }
  gfx->fillRect(x, y, w, h, ground);
  draw(x, y);
}


constexpr int TILE_X[2] = {2, 161};
constexpr int TILE_Y[2] = {CONTENT_Y, CONTENT_Y + TILE_H + 4};
constexpr int SUMMARY_Y = CONTENT_BOTTOM - TEXT_H - 4;

// Seven panels across two pages of four. At six tiles to a page the type
// had to stay small to fit; at four there is room for a reading three times
// the height of the body text, and nothing has to be displaced to make room
// for the schematic -- every metric still has a tile.
constexpr int PANEL_COUNT = 7;
constexpr int TILES_PER_PAGE = 4;
constexpr int PAGE_COUNT = (PANEL_COUNT + TILES_PER_PAGE - 1) / TILES_PER_PAGE;
constexpr int SCHEMATIC_PANEL = 0;

const Metric kPanelMetric[PANEL_COUNT] = {
    Metric::CPU,  // slot 0 draws the schematic; this is what its nav offers
    Metric::CPU,     Metric::MEMORY,  Metric::DISK,
    Metric::NETWORK, Metric::TEMPERATURE, Metric::DISK_IO};
// Panel mnemonics, with the index as the film would have printed it: a code
// and a number, nothing else.
const char* kPanelCode[PANEL_COUNT] = {"SCH", "CPU", "MEM", "STO",
                                       "NET", "THM", "I/O"};
const char* kPanelIndex[PANEL_COUNT] = {"01", "02", "03", "04", "05", "06", "07"};

int dashboardPage = 0;

// `slot` is the position on the page, 0..3, not the panel it holds.
void tileBounds(int slot, int& x, int& y) {
  x = TILE_X[slot % 2];
  y = TILE_Y[slot / 2];
}

// The panel a page slot shows, or -1 where a page runs short.
int panelAt(int slot) {
  int panel = dashboardPage * TILES_PER_PAGE + slot;
  return panel < PANEL_COUNT ? panel : -1;
}

// A card's colour is its role while all is well -- blue for a measured load,
// purple for flow and for the schematic -- and its status when it is not:
// amber at caution, brick at critical. The film uses red as the one warm
// colour, for peril, and it reads because everything around it is cool.
const uint16_t kPanelField[PANEL_COUNT] = {COL_PURPLE, COL_BLUE, COL_BLUE, COL_BLUE,
                                           COL_PURPLE, COL_BLUE, COL_PURPLE};

uint16_t tileField(int panel, Level level) {
  switch (level) {
    case Level::CAUTION: return COL_AMBER;
    case Level::CRITICAL: return COL_BRICK;
    case Level::UNKNOWN: return COL_DIM;  // an unlit panel, not a confident zero
    default: return kPanelField[panel];
  }
}

// ---------------------------------------------------------------- wireframe
//
// The Discovery's panels do not only plot numbers; several of them show plain
// orthographic wireframe schematics of the ship and the pods, turning slowly.
// That is the piece this panel was missing, and it costs almost nothing: a
// model is a list of signed bytes.
//
// Vertices are int8 in a -100..100 box, so a 20-vertex model is 60 bytes.
// Projection is orthographic on purpose -- no perspective divide, because the
// film's displays have none and because it keeps the maths to two multiplies
// per vertex.

struct Wireframe {
  const char* label;
  const int8_t* verts;   // x, y, z triples
  uint8_t vertCount;
  const uint8_t* edges;  // index pairs
  uint8_t edgeCount;
};

// A box, given as 8 corners and the 12 edges that join them.
#define BOX_EDGES(o)                                                      \
  (o) + 0, (o) + 1, (o) + 1, (o) + 2, (o) + 2, (o) + 3, (o) + 3, (o) + 0, \
  (o) + 4, (o) + 5, (o) + 5, (o) + 6, (o) + 6, (o) + 7, (o) + 7, (o) + 4, \
  (o) + 0, (o) + 4, (o) + 1, (o) + 5, (o) + 2, (o) + 6, (o) + 3, (o) + 7

// A single-board computer: the board, a port stack at one end, and the pin
// header along the back edge. This is the La Frite, and near enough every
// Raspberry Pi too.
const int8_t kSbcVerts[] PROGMEM = {
    // board slab
    -85, -4, -52,  85, -4, -52,  85, -4, 52,  -85, -4, 52,
    -85,  4, -52,  85,  4, -52,  85,  4, 52,  -85,  4, 52,
    // port stack, standing on the board at +x
     40,  4, -34,  86,  4, -34,  86,  4, 6,   40,  4, 6,
     40, 32, -34,  86, 32, -34,  86, 32, 6,   40, 32, 6,
    // pin header ridge along the back edge
    -74,  4, -50,  26,  4, -50,  26,  4, -40, -74,  4, -40,
    -74, 12, -50,  26, 12, -50,  26, 12, -40, -74, 12, -40,
};
const uint8_t kSbcEdges[] PROGMEM = {BOX_EDGES(0), BOX_EDGES(8), BOX_EDGES(16)};

// A tower: a tall case with a front panel line across it.
const int8_t kTowerVerts[] PROGMEM = {
    -44, -92, -60, 44, -92, -60, 44, -92, 60, -44, -92, 60,
    -44,  92, -60, 44,  92, -60, 44,  92, 60, -44,  92, 60,
    -44,  34,  60, 44,  34,  60, -44, 60,  60, 44,  60,  60,
};
const uint8_t kTowerEdges[] PROGMEM = {BOX_EDGES(0), 8, 9, 10, 11, 8, 10, 9, 11};

// A clamshell: base plus a lid hinged open behind it.
const int8_t kLaptopVerts[] PROGMEM = {
    -80, -30, -46, 80, -30, -46, 80, -30, 50, -80, -30, 50,
    -80, -18, -46, 80, -18, -46, 80, -18, 50, -80, -18, 50,
    -74,  62, -74, 74,  62, -74, 74, -18, -46, -74, -18, -46,
};
const uint8_t kLaptopEdges[] PROGMEM = {BOX_EDGES(0), 8, 9, 9, 10, 10, 11, 11, 8};

// The honest answer when the host has not said what it is.
const int8_t kBoxVerts[] PROGMEM = {
    -60, -60, -60, 60, -60, -60, 60, -60, 60, -60, -60, 60,
    -60,  60, -60, 60,  60, -60, 60,  60, 60, -60,  60, 60,
};
const uint8_t kBoxEdges[] PROGMEM = {BOX_EDGES(0)};

const Wireframe kWireframes[] = {
    {"BOARD", kSbcVerts, 24, kSbcEdges, 36},
    {"TOWER", kTowerVerts, 12, kTowerEdges, 16},
    {"PORTABLE", kLaptopVerts, 12, kLaptopEdges, 16},
    {"HOST", kBoxVerts, 8, kBoxEdges, 12},
};

// Pick a model from whatever the host has told us about itself. A known board
// gets its own shape; everything else falls back honestly rather than
// pretending to know.
const Wireframe& hostWireframe() {
  const HostInfo& host = displayed().host;
  // Wide enough for every field at full length plus separators, so the
  // match is never decided by where the buffer happened to stop.
  char haystack[NAME_LEN * 3 + 33 + 17 + 8];
  snprintf(haystack, sizeof(haystack), "%s %s %s %s %s", host.model, host.vendor,
           host.chassis, host.name, host.platform);
  for (char* c = haystack; *c != '\0'; ++c) {
    if (*c >= 'A' && *c <= 'Z') *c = static_cast<char>(*c - 'A' + 'a');
  }
  auto has = [&](const char* needle) { return strstr(haystack, needle) != nullptr; };

  if (has("frite") || has("raspberry") || has("libre") || has("odroid") ||
      has("rock") || has("orange pi") || has("banana") || has("jetson") ||
      has("beagle")) {
    return kWireframes[0];
  }
  if (has("laptop") || has("notebook") || has("macbook") || has("thinkpad") ||
      has("latitude") || has("xps") || has("ideapad")) {
    return kWireframes[2];
  }
  if (has("desktop") || has("tower") || has("workstation") || has("optiplex") ||
      has("poweredge") || has("precision") || has("server")) {
    return kWireframes[1];
  }
  return kWireframes[3];
}

// Orthographic, one rotation about the vertical and a fixed tilt so the top
// face reads. No perspective divide: the film's wireframes have none.
void drawWireframe(int x, int y, int w, int h, const Wireframe& model,
                   uint16_t colour, float angle) {
  constexpr float kTilt = 0.42f;  // ~24 degrees, enough to see the top
  const float cosA = cosf(angle), sinA = sinf(angle);
  const float cosT = cosf(kTilt), sinT = sinf(kTilt);

  // The widest the model can get as it turns, and the tallest the tilt can
  // make it. Both are invariant under the rotation, so the model neither
  // grows nor shrinks as it spins -- it just fits.
  float radius = 1.0f, height = 1.0f;
  for (uint8_t v = 0; v < model.vertCount; ++v) {
    float vx = model.verts[v * 3];
    float vy = model.verts[v * 3 + 1];
    float vz = model.verts[v * 3 + 2];
    float r = sqrtf(vx * vx + vz * vz);
    if (r > radius) radius = r;
    float ay = vy < 0 ? -vy : vy;
    if (ay > height) height = ay;
  }
  const float spanX = radius;
  const float spanY = height * cosT + radius * sinT;
  const float byWidth = w * 0.46f / spanX;
  const float byHeight = h * 0.46f / spanY;
  const float scale = byWidth < byHeight ? byWidth : byHeight;
  const float cx = x + w * 0.5f, cy = y + h * 0.5f;

  // Hard bound: whatever the projection produces, it stays in this box.
  gfx->setClipRect(x, y, w, h);

  int16_t px[32];
  int16_t py[32];
  const uint8_t count = model.vertCount < 32 ? model.vertCount : 32;
  for (uint8_t i = 0; i < count; ++i) {
    const float vx = static_cast<int8_t>(pgm_read_byte(&model.verts[i * 3 + 0]));
    const float vy = static_cast<int8_t>(pgm_read_byte(&model.verts[i * 3 + 1]));
    const float vz = static_cast<int8_t>(pgm_read_byte(&model.verts[i * 3 + 2]));
    const float rx = vx * cosA + vz * sinA;
    const float rz = vz * cosA - vx * sinA;
    px[i] = static_cast<int16_t>(cx + rx * scale);
    py[i] = static_cast<int16_t>(cy - (vy * cosT - rz * sinT) * scale);
  }
  for (uint8_t e = 0; e < model.edgeCount; ++e) {
    const uint8_t a = pgm_read_byte(&model.edges[e * 2 + 0]);
    const uint8_t b = pgm_read_byte(&model.edges[e * 2 + 1]);
    if (a >= count || b >= count) continue;
    gfx->drawLine(px[a], py[a], px[b], py[b], colour);
  }
  gfx->clearClipRect();
}

// Panel 01 is the schematic: it reads first, which is what you want from the
// thing that says what the machine physically is, and at four tiles to a page
// it displaces nothing -- every metric still has a panel of its own.
static float wireframeAngle = 0.0f;



void drawWireframeTile(int x, int y) {
  const Wireframe& model = hostWireframe();
  const uint16_t field = kPanelField[SCHEMATIC_PANEL];
  gfx->fillRect(x, y, TILE_W, TILE_H, field);
  tileBand(x, y, TILE_W, "SCH", kPanelIndex[SCHEMATIC_PANEL], field);
  drawWireframe(x + 2, y + TILE_BAND_H, TILE_W - 4, TILE_H - TILE_BAND_H - 2, model,
                COL_WHITE, wireframeAngle);
}

// The schematic's own screen: the same model, six times the area. The field
// is deliberately not a sprite -- 196 x 156 x 2 is 61 KB and this board has
// no PSRAM -- so each frame erases the last one edge by edge instead. That is
// exact, because it is the same projection at the same angle with the same
// rounding, and it costs two line draws per edge rather than a full wipe.
constexpr int SCHEMA_X = (SCREEN_W - 200) / 2;
constexpr int SCHEMA_Y = CONTENT_Y + 2;
constexpr int SCHEMA_W = 200;
constexpr int SCHEMA_H = 100;
constexpr int FACT_Y = SCHEMA_Y + SCHEMA_H + 4;
constexpr int FACT_STEP = 20;

static float schematicAngle = 0.0f;
// Composed off-screen and sent in one write. The previous version erased the
// last frame edge by edge and drew the new one on the glass, which showed
// both states between the two.
void drawSchematicModel() {
  const Wireframe& model = hostWireframe();
  const uint16_t field = kPanelField[SCHEMATIC_PANEL];
  composeRegion(SCHEMA_X, SCHEMA_Y, SCHEMA_W, SCHEMA_H, field, [&](int ox, int oy) {
    drawWireframe(ox, oy, SCHEMA_W, SCHEMA_H, model, COL_WHITE, schematicAngle);
  });
}

// One fact to a line, full width. Stacked beside the model instead, a value
// got nine characters before the tilde, which is no use on the one screen
// whose job is to say what the machine is.
void drawFact(int y, const char* code, const char* value) {
  if (value == nullptr || value[0] == 0) value = "UNREPORTED";
  tracked(4, y, code, viewInk(), TEXT, 5);
  printClipped(4 + 5 * trackAdvance(TEXT), y, value, 42, COL_PALE);
}

void renderSchematic() {
  const Context& context = displayed();
  const HostInfo& host = context.host;
  const Wireframe& model = hostWireframe();

  drawHeader("SCHEMATIC");
  char line[48];
  snprintf(line, sizeof(line), "%s  %u EDGES", model.label,
           static_cast<unsigned>(model.edgeCount / 2));
  drawSubtitle(host.valid ? line : "NO HOST REPORTING",
               host.valid ? viewInk() : COL_GRID);

  drawSchematicModel();

  drawFact(FACT_Y, "MAKE", host.vendor);
  drawFact(FACT_Y + FACT_STEP, "MODL", host.model);
  drawFact(FACT_Y + FACT_STEP * 2, "FORM", host.chassis);
  drawNav();
}


void drawTileInto(int x, int y, int panel) {
  Metric metric = kPanelMetric[panel];
  const Context& context = displayed();
  const Series& series = context.series[static_cast<int>(metric)];
  float value = metricValue(context.metrics, metric);
  // The level is deliberately not the ratio the trace is drawn against:
  // they are the same number for CPU, memory, storage and temperature, and
  // must not be for throughput, which is scaled to its own peak.
  Level level = isnan(value)             ? Level::UNKNOWN
                : !metricHasCeiling(metric) ? Level::CALM
                : meterLevel(safeRatio(value, metricMaximum(metric)));

  // The card is the field and its ink is white, or black on the light amber.
  const uint16_t field = tileField(panel, level);
  const uint16_t ink = inkOn(field);
  gfx->fillRect(x, y, TILE_W, TILE_H, field);
  // Brick alone is one step from amber, and this is the one state that must
  // not be mistaken for anything else, so it also takes a white frame.
  if (level == Level::CRITICAL) gfx->drawRect(x, y, TILE_W, TILE_H, COL_WHITE);

  tileBand(x, y, TILE_W, kPanelCode[panel], kPanelIndex[panel], field);

  char text[16];
  metricText(text, sizeof(text), context.metrics, metric);
  int size = fittingSize(text, TILE_W - 8, 3);
  tracked(x + 4, y + TILE_BAND_H + 2 + (24 - CHAR_H * size) / 2, text,
          isnan(value) ? COL_GRID : ink, size, 8);

  drawTrace(x + 2, y + TILE_BAND_H + 28, TILE_W - 4, TILE_H - TILE_BAND_H - 30,
            series, metricScale(metric, series, value), ink, quietOn(field), field,
            true);
}

void drawTile(int slot) {
  int x, y;
  tileBounds(slot, x, y);
  int panel = panelAt(slot);
  if (panel < 0) {
    // A short page leaves its last slot empty rather than padding it with
    // something to look at.
    gfx->fillRect(x, y, TILE_W, TILE_H, COL_BLACK);
    return;
  }
  const bool schematic = panel == SCHEMATIC_PANEL;

  // Compose off-screen where we can, so the tile appears in one write rather
  // than as a wipe followed by a redraw.
  if (tileCanvasReady) {
    gfx = &tileCanvas;
    tileCanvas.fillScreen(COL_BLACK);
    if (schematic) drawWireframeTile(0, 0);
    else drawTileInto(0, 0, panel);
    gfx = &lcd;
    tileCanvas.pushSprite(&lcd, x, y);
    return;
  }
  if (schematic) {
    gfx->fillRect(x, y, TILE_W, TILE_H, COL_BLACK);
    drawWireframeTile(x, y);
  } else {
    drawTileInto(x, y, panel);
  }
}

void dashboardSubtitle(char* out, size_t size) {
  const Context& context = displayed();
  const HostInfo& host = context.host;
  if (!host.valid) {
    // After a while of silence, stop repeating the obvious and offer to find
    // out what the cable is actually connected to.
    if (uiSetupOffered()) {
      snprintf(out, size, "NO AGENT - TAP SETUP");
      return;
    }
    snprintf(out, size, "WAITING FOR HOST");
    return;
  }
  if (context.healthCount > 0) {
    snprintf(out, size, "%s", context.health[0]);
    return;
  }
  if (host.model[0] != '\0') snprintf(out, size, "%s / %s", host.name, host.model);
  else snprintf(out, size, "%s", host.name);
}

// The page indicator, right of the subtitle row: a filled cell, because it
// is the one control up here and reverse video is how this panel says so.
static uint32_t pagerKey = 0, subtitleKey = 0, summaryKey = 0;

void drawPager(bool force = true) {
  char text[8];
  snprintf(text, sizeof(text), "%d/%d", (dashboardPage + 1) % 10, PAGE_COUNT % 10);
  int w = trackedWidth(text) + 6;
  uint32_t key = hashText(text, viewHue());
  if (!force && key == pagerKey) return;
  pagerKey = key;
  slab(SCREEN_W - w, SUBTITLE_Y - 2, w, TEXT_H + 2, text, viewHue());
}

void drawDashboardSummary(bool force = true) {
  const Context& context = displayed();
  const Diagnostics& diagnostics = context.diagnostics;
  int devices = totalDevices(context);
  char text[56];
  // 22 characters is the whole band at body size, so the words go and the
  // counts stay: they are the reading, PASS and WARN were the label.
  if (diagnostics.valid) {
    snprintf(text, sizeof(text), "%d DEV %u WARN %u FAIL", devices,
             static_cast<unsigned>(diagnostics.warned),
             static_cast<unsigned>(diagnostics.failed));
  } else if (devices > 0) {
    snprintf(text, sizeof(text), "%d DEV  DGN PENDING", devices);
  } else {
    snprintf(text, sizeof(text), "AWAITING INVENTORY");
  }
  uint16_t colour = diagnostics.failed > 0   ? COL_RED
                    : diagnostics.warned > 0 ? COL_AMBER
                    : diagnostics.valid      ? COL_PALE
                                             : COL_GRID;
  uint32_t key = hashText(text, colour);
  if (!force && key == summaryKey) return;
  summaryKey = key;
  drawVerdictBar(SUMMARY_Y, text, colour);
}

void renderDashboard() {
  char subtitle[96];
  dashboardSubtitle(subtitle, sizeof(subtitle));
  drawHeader("SYSTEM");
  uint16_t subtitleColour = displayed().healthCount > 0 ? COL_AMBER
                            : uiSetupOffered()          ? viewInk()
                                                        : COL_PALE;
  subtitleKey = hashText(subtitle, subtitleColour);
  drawSubtitle(subtitle, subtitleColour);
  drawPager();
  for (int i = 0; i < TILES_PER_PAGE; ++i) drawTile(i);
  drawDashboardSummary();
  drawNav();
}

// Everything but the tiles is drawn only when it differs from what is on the
// glass: a band that is cleared and redrawn with identical text still shows
// the clear.
void refreshDashboard() {
  for (int i = 0; i < TILES_PER_PAGE; ++i) drawTile(i);
  char subtitle[96];
  dashboardSubtitle(subtitle, sizeof(subtitle));
  uint16_t colour = displayed().healthCount > 0 ? COL_AMBER
                    : uiSetupOffered()          ? viewInk()
                                                : COL_PALE;
  uint32_t key = hashText(subtitle, colour);
  if (key != subtitleKey) {
    subtitleKey = key;
    drawSubtitle(subtitle, colour);
  }
  drawPager(false);
  drawDashboardSummary(false);
  refreshLinkState();
}

// ------------------------------------------------------------------- detail

const char* metricCode(Metric metric) {
  switch (metric) {
    case Metric::CPU: return "CPU";
    case Metric::MEMORY: return "MEM";
    case Metric::DISK: return "STO";
    case Metric::NETWORK: return "NET";
    case Metric::DISK_IO: return "I/O";
    case Metric::TEMPERATURE: return "THM";
    case Metric::BATTERY: return "PWR";
    default: return "MTR";
  }
}

void drawDetailLive() {
  const Context& context = displayed();
  const Series& series = context.series[static_cast<int>(selectedMetric)];
  float value = metricValue(context.metrics, selectedMetric);
  const bool ceiling = metricHasCeiling(selectedMetric);
  float maximum = metricScale(selectedMetric, series, value);
  float ratio = safeRatio(value, maximum);
  uint16_t hue = isnan(value) ? COL_GRID
                 : !ceiling   ? COL_PURPLE
                 : meterColour(safeRatio(value, metricMaximum(selectedMetric)));

  char text[16];
  metricText(text, sizeof(text), context.metrics, selectedMetric);
  int size = fittingSize(text, 136, 4);

  float low, average, high;
  char line[72];
  if (series.stats(low, average, high) && !ceiling) {
    char av[12], hi[12];
    formatBytes(av, sizeof(av), average);
    formatBytes(hi, sizeof(hi), high);
    // 22 characters is the whole bar at body size: the average and the peak
    // are the two that matter for a link, and the floor is nearly always zero.
    snprintf(line, sizeof(line), "AVG %s  MAX %s", av, hi);
  } else if (series.stats(low, average, high)) {
    snprintf(line, sizeof(line), "MIN %.0f AVG %.0f MAX %.0f", low, average, high);
  } else {
    snprintf(line, sizeof(line), "NO SAMPLES YET");
  }

  const Metrics& metrics = context.metrics;
  char a[12];
  char b[12];
  char extra[72];
  extra[0] = '\0';
  switch (selectedMetric) {
    case Metric::NETWORK:
      formatBytes(a, sizeof(a), metrics.rx);
      formatBytes(b, sizeof(b), metrics.tx);
      snprintf(extra, sizeof(extra), "RX %s TX %s", a, b);
      break;
    case Metric::DISK_IO:
      formatBytes(a, sizeof(a), metrics.diskRead);
      formatBytes(b, sizeof(b), metrics.diskWrite);
      snprintf(extra, sizeof(extra), "RD %s WR %s", a, b);
      break;
    case Metric::MEMORY:
      formatBytes(a, sizeof(a), metrics.memUsed);
      formatBytes(b, sizeof(b), metrics.memTotal);
      snprintf(extra, sizeof(extra), "%s/%s SWAP %.0f%%", a, b,
               isnan(metrics.swap) ? 0.0f : metrics.swap);
      break;
    case Metric::DISK:
      formatBytes(a, sizeof(a), metrics.diskUsed);
      formatBytes(b, sizeof(b), metrics.diskTotal);
      snprintf(extra, sizeof(extra), "%s/%s USED", a, b);
      break;
    case Metric::CPU:
      if (!isnan(metrics.load) || !isnan(metrics.freq)) {
        snprintf(extra, sizeof(extra), "LOAD %.2f %.0fMHZ",
                 isnan(metrics.load) ? 0.0f : metrics.load,
                 isnan(metrics.freq) ? 0.0f : metrics.freq);
      }
      break;
    case Metric::BATTERY:
      snprintf(extra, sizeof(extra), "%s",
               metrics.batteryPlugged ? "ON AC / CHARGING" : "ON BATTERY");
      break;
    default:
      break;
  }

  // Three regions, each composed off-screen and sent in one write. Redrawing
  // the whole screen in place four times a second was the flicker.
  composeRegion(0, CONTENT_Y, SCREEN_W, 56, COL_BLACK, [&](int ox, int oy) {
    slabCoded(ox + 4, oy, 140, TILE_BAND_H, metricCode(selectedMetric),
              metricUnit(selectedMetric), hue);
    tracked(ox + 6, oy + TILE_BAND_H + 4, text, isnan(value) ? COL_GRID : COL_WHITE,
            size, 8);
    segments(ox + 152, oy + 2, 164, 38, ratio, glow(hue), 16);
    brackets(ox + 150, oy, 168, 42, shade(glow(hue), 3, 5), 7);
  });
  composeRegion(4, CONTENT_Y + 56, 312, 64, COL_BLACK, [&](int ox, int oy) {
    drawTrace(ox, oy, 312, 64, series, maximum, glow(hue), shade(glow(hue), 2, 5),
              COL_BLACK, true);
  });
  composeRegion(0, CONTENT_Y + 126, SCREEN_W, 40, COL_BLACK, [&](int ox, int oy) {
    drawVerdictBar(oy, line, hue);
    if (extra[0] != '\0') printClipped(ox + 5, oy + 24, extra, 52, COL_PALE);
  });
}

void renderDetail() {
  const Context& context = displayed();
  drawHeader(metricLabel(selectedMetric));
  drawSubtitle(context.host.valid ? context.host.name : "NO HOST", COL_PALE);
  drawDetailLive();
  drawNav();
}

// Only the values move: the header, subtitle and nav stay where they are.
void refreshDetail() {
  drawDetailLive();
  refreshLinkState();
}

// ------------------------------------------------------------------ devices

DeviceStatus worstStatus(const DeviceGroup& group) {
  DeviceStatus worst = DeviceStatus::UNKNOWN;
  for (int i = 0; i < group.count; ++i) {
    DeviceStatus status = group.items[i].status;
    if (status == DeviceStatus::ERROR) return DeviceStatus::ERROR;
    if (status == DeviceStatus::WARN) worst = DeviceStatus::WARN;
    else if (worst == DeviceStatus::UNKNOWN && status == DeviceStatus::OK)
      worst = DeviceStatus::OK;
  }
  return worst;
}

// A list row: a solid status tab at the left edge, the label, and a right
// aligned count in a black window. No boxes -- the tab and the rule carry it.
void drawListRow(int y, int height, uint16_t tab, const char* label,
                 const char* right, uint16_t rightColour, bool trackLabel) {
  gfx->fillRect(4, y, 5, height - 4, tab);
  if (trackLabel) {
    tracked(15, y + (height - 4 - TEXT_H) / 2, label, COL_PALE, TEXT, 33);
  } else {
    printClipped(15, y + (height - 4 - TEXT_H) / 2, label, 48, COL_PALE);
  }
  if (right != nullptr) {
    int width = trackedWidth(right);
    tracked(SCREEN_W - 6 - width, y + (height - 4 - TEXT_H) / 2, right, rightColour,
            1, 8);
  }
  gfx->drawFastHLine(4, y + height - 3, SCREEN_W - 8, shade(viewInk(), 1, 4));
}

void renderDeviceGroups() {
  const Context& context = displayed();
  char subtitle[52];
  snprintf(subtitle, sizeof(subtitle), "%d DEVICES / %d CATEGORIES",
           totalDevices(context), populatedGroupCount(context));
  drawHeader("CONNECTED");
  drawSubtitle(subtitle, COL_PALE);

  int indices[DEVICE_GROUPS];
  int available = 0;
  for (int i = 0; i < DEVICE_GROUPS; ++i) {
    if (context.groups[i].count > 0) indices[available++] = i;
  }
  if (available == 0) {
    brackets(4, CONTENT_Y, SCREEN_W - 8, 40, viewInk());
    tracked(14, CONTENT_Y + 16, "NO INVENTORY YET", viewInk(), TEXT, 36);
    drawNav();
    return;
  }
  int rows = uiRowsPerPage(ROW_H);
  for (int row = 0; row < rows; ++row) {
    int item = scrollOffset + row;
    if (item >= available) break;
    const DeviceGroup& group = context.groups[indices[item]];
    char count[8];
    snprintf(count, sizeof(count), "%u", static_cast<unsigned>(group.count));
    drawListRow(CONTENT_Y + row * ROW_H, ROW_H, deviceStatusColour(worstStatus(group)),
                group.title, count, viewInk(), true);
  }
  drawPageCounter(scrollOffset + 1, min(scrollOffset + rows, available), available,
                  nullptr);
  drawNav();
}

void renderDeviceList() {
  const Context& context = displayed();
  if (selectedGroup < 0 || selectedGroup >= DEVICE_GROUPS) {
    view = View::DEVICE_GROUPS_VIEW;
    renderDeviceGroups();
    return;
  }
  const DeviceGroup& group = context.groups[selectedGroup];
  char subtitle[64];
  if (group.overflow > 0) {
    snprintf(subtitle, sizeof(subtitle), "%u SHOWN / %u MORE ON HOST",
             static_cast<unsigned>(group.count), static_cast<unsigned>(group.overflow));
  } else {
    snprintf(subtitle, sizeof(subtitle), "%u DEVICES",
             static_cast<unsigned>(group.count));
  }
  drawHeader(group.title);
  drawSubtitle(subtitle, COL_PALE);

  int rows = uiRowsPerPage(DEVICE_ROW_H);
  for (int row = 0; row < rows; ++row) {
    int item = scrollOffset + row;
    if (item >= group.count) break;
    const Device& device = group.items[item];
    int y = CONTENT_Y + row * DEVICE_ROW_H;
    gfx->fillRect(4, y, 5, DEVICE_ROW_H - 5, deviceStatusColour(device.status));
    // Device names and bus details are data, not labels: left untracked so a
    // 40-character descriptor still fits across the panel.
    printClipped(15, y + 1, device.name, 50, COL_WHITE);
    printSmall(15, y + 20, device.detail, 50, COL_MUTED);
    gfx->drawFastHLine(4, y + DEVICE_ROW_H - 3, SCREEN_W - 8, shade(viewInk(), 1, 4));
  }
  drawPageCounter(scrollOffset + 1,
                  min(scrollOffset + rows, static_cast<int>(group.count)),
                  group.count, nullptr);
  drawNav();
}

// -------------------------------------------------------------- diagnostics

int visibleChecks(const Diagnostics& diagnostics, int indices[MAX_CHECKS]) {
  int count = 0;
  for (int i = 0; i < diagnostics.count; ++i) {
    CheckStatus status = diagnostics.items[i].status;
    if (problemsOnly && status != CheckStatus::WARN && status != CheckStatus::FAIL)
      continue;
    indices[count++] = i;
  }
  return count;
}

void renderDiagnostics() {
  const Context& context = displayed();
  const Diagnostics& diagnostics = context.diagnostics;
  drawHeader("DIAGNOSTIC");

  if (!diagnostics.valid) {
    drawSubtitle("NO SWEEP YET", viewInk());
    brackets(4, CONTENT_Y, SCREEN_W - 8, 40, viewInk());
    tracked(14, CONTENT_Y + 16, "TAP RUN TO SWEEP", viewInk(), TEXT, 36);
    drawNav();
    return;
  }

  char subtitle[64];
  snprintf(subtitle, sizeof(subtitle), "%u OK %u WARN %u FAIL",
           static_cast<unsigned>(diagnostics.passed),
           static_cast<unsigned>(diagnostics.warned),
           static_cast<unsigned>(diagnostics.failed));
  drawSubtitle(subtitle, COL_PALE);

  // The verdict, as a solid bar: score on the left, verdict knocked out right.
  uint16_t verdictColour = diagnostics.failed > 0   ? COL_BRICK
                           : diagnostics.warned > 0 ? COL_AMBER
                                                    : viewHue();
  char verdict[40];
  snprintf(verdict, sizeof(verdict), "SCORE %d", diagnostics.score);
  slab(4, CONTENT_Y, SCREEN_W - 8, TEXT_H + 4, nullptr, verdictColour);
  tracked(8, CONTENT_Y + 2, verdict, inkOn(verdictColour), TEXT, 14);
  char upper[12];
  snprintf(upper, sizeof(upper), "%s", diagnostics.verdict);
  for (char* p = upper; *p != '\0'; ++p) {
    if (*p >= 'a' && *p <= 'z') *p = static_cast<char>(*p - 'a' + 'A');
  }
  tracked(SCREEN_W - 12 - trackedWidth(upper), CONTENT_Y + 2, upper,
          inkOn(verdictColour), TEXT, 8);

  int indices[MAX_CHECKS];
  int available = visibleChecks(diagnostics, indices);
  int top = uiListTop();
  int rows = uiRowsPerPage(CHECK_ROW_H);
  if (available == 0) {
    tracked(14, top + 12, "ALL CLEAR", COL_PALE, TEXT, 36);
    drawNav();
    return;
  }
  for (int row = 0; row < rows; ++row) {
    int item = scrollOffset + row;
    if (item >= available) break;
    const Check& entry = diagnostics.items[indices[item]];
    int y = top + row * CHECK_ROW_H;
    uint16_t colour = checkStatusColour(entry.status);
    slab(4, y, 62, TEXT_H + 2, checkStatusLabel(entry.status), colour);
    printClipped(72, y + 1, entry.title, 40, COL_WHITE);
    printSmall(72, y + 20, entry.detail, 41, COL_MUTED);
    gfx->drawFastHLine(4, y + CHECK_ROW_H - 3, SCREEN_W - 8, shade(viewInk(), 1, 4));
  }
  drawPageCounter(scrollOffset + 1, min(scrollOffset + rows, available), available,
                  problemsOnly ? " ISS" : nullptr);
  drawNav();
}

// --------------------------------------------------------------------- self

// A section heading inside a dense readout: a thin slab, label knocked out.
// `size` exists for the SELF screen alone. Everything else on the panel
// stepped up to TEXT; that screen is a dense reference dump of eighteen
// lines, and at body size it would need three pages of scrolling to say
// what it now says at a glance. It keeps the compact face on purpose.
int sectionSlab(int y, const char* label, uint16_t colour, int size = TEXT) {
  const int h = CHAR_H * size + 2;
  slab(4, y, SCREEN_W - 8, h, nullptr, colour);
  tracked(7, y + 1, label, inkOn(colour), size, 20);
  return y + h + 2;
}

void renderSelf() {
  refreshSelfReport();
  char subtitle[72];
  snprintf(subtitle, sizeof(subtitle), "%s %uC %uM", selfReport.chip,
           static_cast<unsigned>(selfReport.cores),
           static_cast<unsigned>(selfReport.cpuMHz));
  drawHeader("DISPLAY");
  drawSubtitle(subtitle, COL_PALE);

  char line[80];
  char a[12];
  char b[12];
  char c[12];
  int y = CONTENT_Y;

  y = sectionSlab(y, "SILICON", viewHue());
  formatBytes(a, sizeof(a), static_cast<float>(selfReport.flashBytes));
  formatBytes(b, sizeof(b), static_cast<float>(selfReport.psramBytes));
  snprintf(line, sizeof(line), "FLASH %s   PSRAM %s", a,
           selfReport.psramBytes ? b : "none");
  printClipped(7, y, line, 52, COL_PALE, 1);
  y += 9;
  snprintf(line, sizeof(line), "MAC %s   SDK %s", selfReport.mac, selfReport.sdk);
  printClipped(7, y, line, 52, COL_MUTED, 1);
  y += 9;
  snprintf(line, sizeof(line), "LAST RESET %s", selfReport.resetReason);
  printClipped(7, y, line, 52, COL_MUTED, 1);
  y += 9;
  // An instrument for identifying hardware should be able to say what its
  // own panel is. It also settles the only question a photograph cannot: if
  // this reads 320x240 and a strip of glass is still dark, the dead band is
  // the controller's visible-area offset, not the layout.
  snprintf(line, sizeof(line), "PANEL %s %dx%d  BUFFER %s",
#if defined(CYD_PANEL_ST7789) && CYD_PANEL_ST7789
           "ST7789",
#else
           "ILI9341",
#endif
           static_cast<int>(lcd.width()), static_cast<int>(lcd.height()),
           tileCanvasReady ? "on" : "direct");
  printClipped(7, y, line, 52, COL_MUTED, 1);
  y += 11;

  y = sectionSlab(y, "MEMORY", viewHue());
  formatBytes(a, sizeof(a), static_cast<float>(selfReport.heapFree));
  formatBytes(b, sizeof(b), static_cast<float>(selfReport.heapTotal));
  formatBytes(c, sizeof(c), static_cast<float>(selfReport.heapLargestBlock));
  snprintf(line, sizeof(line), "HEAP %s of %s, block %s", a, b, c);
  printClipped(7, y, line, 52, selfReport.heapFree < 40000 ? COL_AMBER : COL_PALE, 1);
  y += 9;
  formatBytes(a, sizeof(a), static_cast<float>(selfReport.sketchUsed));
  formatBytes(b, sizeof(b), static_cast<float>(selfReport.sketchFree));
  snprintf(line, sizeof(line), "SKETCH %s used, %s free", a, b);
  printClipped(7, y, line, 52, COL_PALE, 1);
  y += 11;

  y = sectionSlab(y, "STORAGE / LINK", viewHue());
  if (selfReport.sdPresent) {
    formatBytes(a, sizeof(a), static_cast<float>(selfReport.sdBytes));
    formatBytes(b, sizeof(b), static_cast<float>(selfReport.sdUsedBytes));
    snprintf(line, sizeof(line), "SD %s card %s, %s used", selfReport.sdType, a, b);
    printClipped(7, y, line, 52, COL_PALE, 1);
  } else {
    printClipped(7, y, "SD  not present - logging disabled", 52, COL_AMBER);
  }
  y += 9;
  formatBytes(a, sizeof(a), static_cast<float>(hostLink.bytes));
  snprintf(line, sizeof(line), "%s v%u  %lu snap  %lu bad  %s", linkLabel(),
           static_cast<unsigned>(hostLink.protocolVersion),
           static_cast<unsigned long>(hostLink.snapshots),
           static_cast<unsigned long>(hostLink.parseErrors), a);
  printClipped(7, y, line, 52, linkColour());
  y += 11;

  y = sectionSlab(y, "I2C BUS", viewHue());
  if (!selfReport.i2cScanned) {
    snprintf(line, sizeof(line), "TAP SCAN TO PROBE GPIO%d/%d", PIN_I2C_SDA,
             PIN_I2C_SCL);
    printClipped(7, y, line, 52, COL_PALE, 1);
  } else if (selfReport.i2cCount == 0) {
    snprintf(line, sizeof(line), "nothing answered on GPIO%d/%d", PIN_I2C_SDA,
             PIN_I2C_SCL);
    printClipped(7, y, line, 52, COL_MUTED, 1);
  } else {
    for (int i = 0; i < selfReport.i2cCount && i < 3 && y < CONTENT_BOTTOM - 8; ++i) {
      snprintf(line, sizeof(line), "0x%02X  %s", selfReport.i2c[i].address,
               selfReport.i2c[i].guess);
      printClipped(7, y, line, 52, COL_PALE, 1);
      y += 9;
    }
  }
  drawNav();
}

// ------------------------------------------------------------------ history

void renderHistory() {
  drawHeader("SESSIONS");
  drawSubtitle(sdReady ? "TAP A CAPTURE" : "NO MICROSD CARD",
               sdReady ? COL_PALE : COL_AMBER);
  if (!sdReady) {
    brackets(4, CONTENT_Y, SCREEN_W - 8, 40, viewInk());
    tracked(14, CONTENT_Y + 16, "INSERT A FAT32 CARD", viewInk(), TEXT, 36);
    drawNav();
    return;
  }
  if (sessionCount == 0) {
    brackets(4, CONTENT_Y, SCREEN_W - 8, 40, viewInk());
    tracked(14, CONTENT_Y + 16, "NO SESSIONS YET", COL_PALE, TEXT, 36);
    drawNav();
    return;
  }
  int rows = uiRowsPerPage(ROW_H);
  for (int row = 0; row < rows; ++row) {
    int item = scrollOffset + row;
    if (item >= sessionCount) break;
    drawListRow(CONTENT_Y + row * ROW_H, ROW_H, viewHue(), sessionFiles[item], nullptr,
                COL_PALE, false);
  }
  drawPageCounter(scrollOffset + 1, min(scrollOffset + rows, sessionCount),
                  sessionCount, nullptr);
  drawNav();
}

// ------------------------------------------------------------------ network

// The words under the header: what the survey is doing, or what it found.
void netSubtitle(char* out, size_t size, uint16_t& colour) {
  colour = COL_PALE;
  switch (lanState()) {
    case LanState::SCANNING:
      snprintf(out, size, "%d%%  %s", lanProgress(), lanStatus());
      colour = viewInk();
      break;
    case LanState::NO_WIFI:
      snprintf(out, size, "NOT ON WI-FI - SEE COM");
      colour = COL_AMBER;
      break;
    case LanState::REFUSED:
      snprintf(out, size, "NOT A PRIVATE NETWORK");
      colour = COL_AMBER;
      break;
    case LanState::DONE: {
      uint32_t ago = (millis() - lanFinishedAt()) / 60000;
      snprintf(out, size, "%d FOUND  %lum AGO", lanCount(), static_cast<unsigned long>(ago));
      break;
    }
    default:
      snprintf(out, size, WiFi.status() == WL_CONNECTED ? "TAP SCAN TO SURVEY" : "NOT ON WI-FI - SEE COM");
      colour = WiFi.status() == WL_CONNECTED ? COL_PALE : COL_AMBER;
      break;
  }
}

uint16_t netKindColour(NetKind kind) {
  switch (kind) {
    case NetKind::ROUTER: return COL_PURPLE;
    case NetKind::UNKNOWN: return COL_GRID;
    case NetKind::PHONE:
    case NetKind::IOT: return COL_BLUE;
    default: return COL_BLUE;
  }
}

static uint32_t netListKey = 0, netSubKey = 0;

uint32_t netListHash() {
  uint32_t h = 2166136261u ^ static_cast<uint32_t>(lanCount());
  for (int i = 0; i < lanCount(); ++i) {
    const NetDevice& d = lanDevice(i);
    h = (h ^ static_cast<uint8_t>(d.kind)) * 16777619u;
    h = hashText(d.name, h);
    h = (h ^ d.ip[3]) * 16777619u;
  }
  return h;
}

void renderNetwork() {
  char subtitle[48];
  uint16_t colour;
  netSubtitle(subtitle, sizeof(subtitle), colour);
  drawHeader("NETWORK SURVEY");
  netSubKey = hashText(subtitle, colour);
  drawSubtitle(subtitle, colour);
  netListKey = netListHash();

  const int count = lanCount();
  if (count == 0) {
    brackets(4, CONTENT_Y, SCREEN_W - 8, 40, viewInk());
    tracked(14, CONTENT_Y + 16,
            lanBusy() ? "LOOKING..." : "NO SURVEY YET", viewInk(), TEXT, 36);
    drawNav();
    return;
  }
  const int rows = uiRowsPerPage(DEVICE_ROW_H);
  for (int row = 0; row < rows; ++row) {
    const int item = scrollOffset + row;
    if (item >= count) break;
    const NetDevice& d = lanDevice(item);
    const int y = CONTENT_Y + row * DEVICE_ROW_H;
    const int h = DEVICE_ROW_H - 4;
    // The code cell is the type: three letters on a card of its own colour.
    const uint16_t card = netKindColour(d.kind);
    gfx->fillRect(4, y, 44, h, card);
    tracked(4 + (44 - trackedWidth(lanKindCode(d.kind))) / 2, y + (h - TEXT_H) / 2,
            lanKindCode(d.kind), inkOn(card), TEXT, 3);
    char ip[20];
    snprintf(ip, sizeof(ip), "%u.%u.%u.%u", d.ip[0], d.ip[1], d.ip[2], d.ip[3]);
    printClipped(54, y + 1, d.name[0] ? d.name : ip, 42, COL_WHITE);
    char detail[56];
    const char* maker = d.vendor[0] ? d.vendor : d.randomMac ? "private MAC" : "";
    snprintf(detail, sizeof(detail), "%s %s%s%s", ip, maker, d.model[0] ? " " : "", d.model);
    printSmall(54, y + 20, detail, 42, COL_MUTED);
    gfx->drawFastHLine(4, y + DEVICE_ROW_H - 3, SCREEN_W - 8, shade(viewInk(), 1, 4));
  }
  drawPageCounter(scrollOffset + 1, min(scrollOffset + rows, count), count, nullptr);
  drawNav();
}

// While a survey runs the words under the header move every moment and the
// list only when a device appears. So the words are rewritten in place and
// the list is redrawn only when something in it differs.
void uiRefreshNetwork() {
  char subtitle[48];
  uint16_t colour;
  netSubtitle(subtitle, sizeof(subtitle), colour);
  const uint32_t key = hashText(subtitle, colour);
  if (key != netSubKey) {
    netSubKey = key;
    gfx->startWrite();
    opaqueText = true;
    printClipped(5, SUBTITLE_Y, subtitle, 40, colour);
    opaqueText = false;
    gfx->endWrite();
  }
  if (netListHash() != netListKey) uiRepaint();
}

void netLine(int& y, const char* label, const char* value) {
  if (value == nullptr || value[0] == '\0') return;
  printSmall(7, y, label, 8, COL_MUTED);
  printSmall(7 + 9 * CHAR_W, y, value, 40, COL_PALE);
  y += 10;
}

void renderNetDevice() {
  if (lanSelected < 0 || lanSelected >= lanCount()) {
    view = View::NETWORK;
    renderNetwork();
    return;
  }
  const NetDevice& d = lanDevice(lanSelected);
  drawHeader("DEVICE");
  char ip[20], mac[20], title[40];
  snprintf(ip, sizeof(ip), "%u.%u.%u.%u", d.ip[0], d.ip[1], d.ip[2], d.ip[3]);
  snprintf(title, sizeof(title), "%s", d.name[0] ? d.name : ip);
  drawSubtitle(title, COL_PALE);
  drawPageCounter(lanSelected + 1, lanSelected + 1, lanCount(), nullptr);

  int y = CONTENT_Y;
  y = sectionSlab(y, lanKindName(d.kind), netKindColour(d.kind), 1);
  netLine(y, "ADDRESS", ip);
  bool anyMac = false;
  for (int i = 0; i < 6; ++i) anyMac |= d.mac[i] != 0;
  if (anyMac) {
    snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X", d.mac[0], d.mac[1], d.mac[2],
             d.mac[3], d.mac[4], d.mac[5]);
    netLine(y, "MAC", mac);
  }
  netLine(y, "MAKER", d.vendor[0] ? d.vendor : d.randomMac ? "hidden: private MAC address" : "");
  netLine(y, "MODEL", d.model);
  y += 2;

  y = sectionSlab(y, "SEEN BY", netKindColour(d.kind), 1);
  char seen[40] = "";
  if (d.sources & SRC_ARP) strcat(seen, "ARP ");
  if (d.sources & SRC_MDNS) strcat(seen, "MDNS ");
  if (d.sources & SRC_SSDP) strcat(seen, "SSDP ");
  if (d.sources & SRC_NBNS) strcat(seen, "NETBIOS ");
  if (d.sources & SRC_TCP) strcat(seen, "TCP");
  netLine(y, "SOURCES", seen);
  netLine(y, "SERVICES", d.services);
  y += 2;

  y = sectionSlab(y, "OPEN PORTS", netKindColour(d.kind), 1);
  char ports[64] = "";
  for (int i = 0; i < LAN_PORT_COUNT; ++i) {
    if (!(d.ports & (1u << i))) continue;
    char one[8];
    snprintf(one, sizeof(one), "%u ", static_cast<unsigned>(LAN_PORTS[i]));
    if (strlen(ports) + strlen(one) < sizeof(ports)) strcat(ports, one);
  }
  netLine(y, "PORTS", ports[0] ? ports : "none answered");
  netLine(y, "GREETING", d.banner);
  netLine(y, "SERVER", d.web);
  drawNav();
}

// --------------------------------------------------------------------- menu

const char* kMenuRows[] = {
    "RESCAN DEVICES",   "RUN DIAGNOSTIC", "PROBE THIS PORT", "SURVEY NETWORK",
    "SESSION HISTORY",  "WI-FI / RESEARCH", "DEVICE CHANGES", "RETURN TO LIVE",
};
const char* kMenuCodes[] = {"DEV", "DGN", "PRB", "NET", "LOG", "COM", "EVT", "SYS"};
constexpr int MENU_ROWS = sizeof(kMenuRows) / sizeof(kMenuRows[0]);

// The menu is six solid blocks of colour. Of everything on the panel this is
// the most direct quotation of the film's consoles -- and it also happens to
// be the largest, most forgiving touch target the screen can offer.

void renderMenu() {
  drawHeader("COMMAND");
  // Eight rows leave no room under them, so the last change takes the
  // subtitle line, which only ever said what the rows were for.
  if (eventCount > 0) {
    const DeviceEvent& latest = events[eventCount - 1];
    char line[64];
    snprintf(line, sizeof(line), "LAST CHANGE %s %s", latest.attached ? "+" : "-",
             latest.name);
    drawSubtitle(line, latest.attached ? viewInk() : shade(viewInk(), 3, 5));
  } else {
    drawSubtitle("ASK HOST TO RESCAN", COL_PALE);
  }
  for (int row = 0; row < MENU_ROWS; ++row) {
    int y = CONTENT_Y + row * MENU_ROW_H;
    const bool enabled = uiMenuRowEnabled(row);
    if (enabled) {
      // The probe is the one command that is most useful when nothing else
      // works, so it keeps its own colour and is never greyed out.
      slabCoded(4, y, SCREEN_W - 8, MENU_ROW_H - 4, kMenuRows[row], kMenuCodes[row],
                row == 2 ? COL_GREEN : viewHue());
    } else {
      // Disabled rows are drawn, not hidden: the operator should see that the
      // command exists and know why it is unavailable.
      gfx->fillRect(4, y, SCREEN_W - 8, MENU_ROW_H - 4, COL_DIM);
      int top = y + (MENU_ROW_H - 4 - TEXT_H) / 2;
      tracked(7, top, kMenuRows[row], COL_GRID, TEXT, 30);
      tracked(SCREEN_W - 11 - trackedWidth(kMenuCodes[row]), top, kMenuCodes[row],
              COL_GRID, TEXT, 4);
    }
  }
  drawNav();
}

void renderEvents() {
  drawHeader("CHANGES");
  drawSubtitle("ATTACH / DETACH", COL_PALE);
  if (eventCount == 0) {
    brackets(4, CONTENT_Y, SCREEN_W - 8, 40, viewInk());
    tracked(14, CONTENT_Y + 16, "NO CHANGES YET", COL_PALE, TEXT, 36);
    drawNav();
    return;
  }
  for (int i = 0; i < eventCount; ++i) {
    const DeviceEvent& entry = events[eventCount - 1 - i];
    int y = CONTENT_Y + i * 28;
    if (y > CONTENT_BOTTOM - 26) break;
    uint16_t colour = entry.attached ? viewHue() : shade(viewHue(), 3, 5);
    slab(4, y, 22, TEXT_H + 2, entry.attached ? "+" : "-", colour);
    printClipped(32, y + 1, entry.name, 46, COL_WHITE);
    printSmall(32, y + 19, entry.group, 46, COL_MUTED);
  }
  drawNav();
}

// ------------------------------------------------------------------ install

bool installLive() { return hostLink.state == LinkState::LIVE; }

// What the screen is showing, as one number: which mode the setup server is
// in, and whether an agent is talking. When it changes the whole screen is
// redrawn.
static uint32_t installStateShown = 0;

uint32_t installStateNow() {
  return static_cast<uint32_t>(portalMode()) | (installLive() ? 0x10u : 0u);
}

// The words under the header follow a computer through the steps.
void installSubtitle(char* out, size_t size, uint16_t& colour) {
  colour = COL_PALE;
  const PortalMode mode = portalMode();
  if (mode == PortalMode::OFF) {
    snprintf(out, size, installLive() ? "AGENT CONNECTED" : "SETUP IS OFF");
    colour = installLive() ? viewInk() : COL_AMBER;
  } else if (mode == PortalMode::CONNECTING) {
    snprintf(out, size, "TRYING YOUR WI-FI");
  } else if (portalAgentFetched()) {
    snprintf(out, size, "AGENT FETCHED");
    colour = viewInk();
  } else if (portalSetupFetched()) {
    snprintf(out, size, "SCRIPT FETCHED");
    colour = viewInk();
  } else if (portalPageOpened()) {
    snprintf(out, size, "PAGE OPENED");
    colour = viewInk();
  } else if (mode == PortalMode::HOTSPOT) {
    snprintf(out, size, portalClients() > 0 ? "JOINED - OPEN PAGE" : "JOIN THIS NETWORK");
  } else {
    snprintf(out, size, "OPEN THE ADDRESS");
  }
}

// A QR code is dark modules on a light field, whatever the theme: a scanner
// reads contrast, not colour, and a white block on a black panel is the most
// reliable thing a 2.8-inch screen can show.
void drawQr(int x, int y, int scale, const char* text) {
  const int version = 3;
  uint8_t* data = static_cast<uint8_t*>(malloc(qrcode_getBufferSize(version)));
  if (data == nullptr) return;
  QRCode code;
  if (qrcode_initText(&code, data, version, ECC_MEDIUM, text) == 0) {
    const int quiet = 2 * scale;  // two modules of margin, which is what a scanner wants
    const int box = code.size * scale + 2 * quiet;
    gfx->fillRect(x, y, box, box, COL_WHITE);
    for (int row = 0; row < code.size; ++row) {
      int start = -1;
      for (int col = 0; col <= code.size; ++col) {
        const bool dark = col < code.size && qrcode_getModule(&code, col, row);
        if (dark && start < 0) start = col;
        if (!dark && start >= 0) {
          gfx->fillRect(x + quiet + start * scale, y + quiet + row * scale,
                        (col - start) * scale, scale, COL_BLACK);
          start = -1;
        }
      }
    }
  }
  free(data);
}

static uint32_t installSubKey = 0, installStatusKey = 0;

// One line that ticks over as a computer works through the steps, rewritten
// in place and only when one of them changes. On the hotspot the first step is
// joining it; on a home network there is nothing to join, so it is the page.
void drawInstallStatus(bool force) {
  const bool hotspot = portalMode() == PortalMode::HOTSPOT;
  const bool first = hotspot ? portalClients() > 0 : portalPageOpened();
  const bool script = portalSetupFetched();
  const bool agent = portalAgentFetched();
  const uint32_t key = (first ? 1u : 0u) | (script ? 2u : 0u) | (agent ? 4u : 0u) |
                       (hotspot ? 8u : 0u) | 0x100u;
  if (!force && key == installStatusKey) return;
  installStatusKey = key;
  const char* labels[3] = {hotspot ? "JOINED" : "PAGE", "SCRIPT", "AGENT"};
  const bool done[3] = {first, script, agent};
  gfx->startWrite();
  opaqueText = true;
  for (int i = 0; i < 3; ++i) {
    char text[24];
    snprintf(text, sizeof(text), "%-7s%s", labels[i], done[i] ? "YES" : "-");
    printSmall(6 + i * 106, 182, text, 17, done[i] ? viewInk() : COL_MUTED);
  }
  opaqueText = false;
  gfx->endWrite();
}

// An address is the thing someone types, so it is drawn at body size; only an
// address too long for the column drops to the small face.
void drawAddressText(int x, int y, const char* text) {
  if (strlen(text) <= 14) printClipped(x, y, text, 28, COL_WHITE);
  else printClipped(x, y, text, 28, COL_WHITE, 1);
}

void renderInstall() {
  char subtitle[32];
  uint16_t colour;
  installSubtitle(subtitle, sizeof(subtitle), colour);
  drawHeader("SETUP");
  installSubKey = hashText(subtitle, colour);
  drawSubtitle(subtitle, colour);
  installStateShown = installStateNow();

  const PortalMode mode = portalMode();
  if (mode == PortalMode::HOTSPOT || mode == PortalMode::LAN) {
    char payload[64];
    // On the hotspot the code joins the network; on a home network it opens
    // the page. Either way a phone does the next step by itself.
    if (mode == PortalMode::HOTSPOT) {
      snprintf(payload, sizeof(payload), "WIFI:T:WPA;S:%s;P:%s;;", portalSsid(), portalKey());
    } else {
      snprintf(payload, sizeof(payload), "%s", portalUrl());
    }
    drawQr(6, 42, 4, payload);
    const int x = 146;
    if (mode == PortalMode::HOTSPOT) {
      printSmall(x, 44, "NETWORK", 28, COL_MUTED);
      printClipped(x, 54, portalSsid(), 26, COL_WHITE);
      printSmall(x, 72, "KEY", 28, COL_MUTED);
      tracked(x, 82, portalKey(), COL_WHITE, 3, 8);
      printSmall(x, 110, "THEN OPEN", 28, COL_MUTED);
      drawAddressText(x, 120, portalAddress());
      printSmall(x, 138, "CODE", 28, COL_MUTED);
      tracked(x, 148, portalCode(), COL_WHITE, 3, 6);
    } else {
      printSmall(x, 44, "WI-FI", 28, COL_MUTED);
      printClipped(x, 54, portalSsid(), 26, COL_WHITE);
      printSmall(x, 72, "ADDRESS", 28, COL_MUTED);
      drawAddressText(x, 82, portalAddress());
      printSmall(x, 100, "OR NAME", 28, COL_MUTED);
      printClipped(x, 110, portalHostName()[0] ? portalHostName() : "-", 28, COL_WHITE);
      printSmall(x, 128, "CODE", 28, COL_MUTED);
      tracked(x, 138, portalCode(), COL_WHITE, 3, 6);
    }
    installStatusKey = 0;
    drawInstallStatus(true);
    char line[64];
    snprintf(line, sizeof(line), "Open %s", portalUrl());
    printSmall(6, 194, line, 52, COL_PALE);
    snprintf(line, sizeof(line), "curl -fsSL %s/i | bash", portalUrl());
    printSmall(6, 204, line, 52, COL_PALE);
  } else if (mode == PortalMode::CONNECTING) {
    printSmall(16, 64, "Joining your saved Wi-Fi network:", 52, COL_PALE);
    printClipped(16, 80, portalSsid(), 44, COL_WHITE);
    printSmall(16, 108, "If it does not answer, the CYD starts its", 52, COL_PALE);
    printSmall(16, 120, "own hotspot instead.", 52, COL_PALE);
  } else if (installLive()) {
    tracked(16, 70, "THIS COMPUTER IS SET UP", viewInk(), TEXT, 24);
    printSmall(16, 100, "The agent is running and the CYD is showing it.", 52, COL_PALE);
    printSmall(16, 116, "Nothing to install. Unplug and replug later and", 52, COL_PALE);
    printSmall(16, 128, "it reconnects by itself.", 52, COL_PALE);
    printSmall(16, 152, "To set up another computer, tap START.", 52, COL_PALE);
  } else {
    printSmall(16, 64, "Tap START to set up a new computer. The CYD", 52, COL_PALE);
    printSmall(16, 76, "joins your saved Wi-Fi, or starts its own hotspot", 52, COL_PALE);
    printSmall(16, 88, "if it cannot.", 52, COL_PALE);
  }
  drawNav();
}

void uiRefreshInstall() {
  char subtitle[32];
  uint16_t colour;
  installSubtitle(subtitle, sizeof(subtitle), colour);
  const uint32_t key = hashText(subtitle, colour);
  if (key != installSubKey) {
    installSubKey = key;
    gfx->startWrite();
    opaqueText = true;
    printClipped(5, SUBTITLE_Y, subtitle, 40, colour);
    opaqueText = false;
    gfx->endWrite();
  }
  if (portalMode() == PortalMode::HOTSPOT || portalMode() == PortalMode::LAN) {
    drawInstallStatus(false);
  }
}

// ----------------------------------------------------------------- settings

void renderSettings() {
  drawHeader("NETWORK");
  drawSubtitle("PASSWORDS STAY HERE", COL_PALE);
  char line[72];
  int y = CONTENT_Y;

  y = sectionSlab(y, "NETWORK", viewHue());
  if (portalMode() == PortalMode::HOTSPOT) {
    snprintf(line, sizeof(line), "JOIN %s  KEY %s", portalSsid(), portalKey());
    printSmall(7, y, line, 52, viewInk());
    y += 10;
    snprintf(line, sizeof(line), "Then open %s/wifi", portalUrl());
    printSmall(7, y, line, 52, COL_PALE);
  } else if (portalMode() == PortalMode::LAN) {
    snprintf(line, sizeof(line), "Open %s/wifi", portalUrl());
    printSmall(7, y, line, 52, viewInk());
  } else if (WiFi.status() == WL_CONNECTED) {
    snprintf(line, sizeof(line), "%s", WiFi.SSID().c_str());
    printSmall(7, y, line, 52, COL_PALE);
    y += 10;
    snprintf(line, sizeof(line), "IP %s", WiFi.localIP().toString().c_str());
    printSmall(7, y, line, 52, COL_PALE);
  } else {
    printSmall(7, y, "offline - logging still active", 52, COL_PALE);
  }
  y += 12;

  const HostInfo& host = displayed().host;
  y = sectionSlab(y, "HOST MODEL", viewHue());
  printSmall(7, y, host.model[0] ? host.model : "not supplied", 52, COL_PALE);
  y += 12;

  y = sectionSlab(y, "LATEST RESEARCH", viewHue());
  // Wrap the lookup text at word boundaries across the remaining lines.
  const char* text = researchText();
  int limit = 52;
  while (*text != '\0' && y < CONTENT_BOTTOM - 8) {
    int length = static_cast<int>(strlen(text));
    int take = length < limit ? length : limit;
    if (take == limit) {
      int cut = take;
      while (cut > 16 && text[cut] != ' ') --cut;
      if (cut > 16) take = cut;
    }
    char chunk[56];
    int copy = take < static_cast<int>(sizeof(chunk)) - 1
                   ? take
                   : static_cast<int>(sizeof(chunk)) - 1;
    memcpy(chunk, text, copy);
    chunk[copy] = '\0';
    printSmall(7, y, chunk, limit, COL_PALE);
    text += take;
    while (*text == ' ') ++text;
    y += 10;
  }
  drawNav();
}


// ------------------------------------------------------------------- probe

// The verdict hue follows the strength of the finding, not a fixed screen
// colour: a port that turns out to be a host should look different at a
// glance from one that stayed quiet.
uint16_t tierColour() {
  switch (probeReport.tier) {
    case PortTier::POWER: return COL_GREEN;
    case PortTier::HOST: return COL_RED;
    case PortTier::TRAFFIC: return COL_AMBER;
    case PortTier::AGENT: return COL_GREEN;
    default: return COL_GRID;
  }
}

static uint32_t probeShape = 0, probeVerdictKey = 0, probeSubtitleKey = 0;
static int probeEndY = 0;

// `full` is the first paint after the screen was cleared; otherwise this
// rewrites each line over itself in opaque text and touches nothing that has
// not changed, so a live capture never shows a blank frame.
void drawProbe(bool full) {
  opaqueText = true;
  if (full) drawHeader("PORT PROBE");

  char line[80];
  if (probeReport.openedBaud != 115200) {
    snprintf(line, sizeof(line), "%lu BAUD DETECTED",
             static_cast<unsigned long>(probeReport.openedBaud));
  } else {
    snprintf(line, sizeof(line), "115200 BAUD");
  }
  uint32_t subKey = hashText(line, 1);
  if (full || subKey != probeSubtitleKey) {
    probeSubtitleKey = subKey;
    drawSubtitle(line, COL_PALE);
  }

  // The layout is the same from one refresh to the next unless one of these
  // changes; when it does, wipe the field once so nothing is left behind.
  uint32_t shape = (probeReport.guessCount << 0) | (probeReport.hostResetSeen ? 0x10 : 0) |
                   (probeReport.burstPeriodMs > 0 ? 0x20 : 0) |
                   (probeReport.totalBytes > 0 ? 0x40 : 0);
  if (!full && shape != probeShape) {
    gfx->fillRect(0, CONTENT_Y, SCREEN_W, CONTENT_BOTTOM - CONTENT_Y, COL_BLACK);
    probeVerdictKey = 0;
  }
  probeShape = shape;

  // 1. The verdict, as a solid bar, with the honest caveat under it.
  int y = CONTENT_Y;
  uint32_t verdictKey = hashText(probeTierLabel(), tierColour());
  if (full || verdictKey != probeVerdictKey) {
    probeVerdictKey = verdictKey;
    drawVerdictBar(y, probeTierLabel(), tierColour());
  }
  y += TEXT_H + 6;
  printSmall(5, y, probeTierDetail(), 52, COL_MUTED);
  y += 11;

  // 2. Evidence. Four numbers that between them say what is happening.
  char a[16];
  formatBytes(a, sizeof(a), static_cast<float>(probeReport.totalBytes));
  snprintf(line, sizeof(line), "%s IN   %lu B/s   %lu LINES", a,
           static_cast<unsigned long>(probeReport.bytesPerSecond),
           static_cast<unsigned long>(probeReport.totalLines));
  printSmall(5, y, line, 52, probeReport.totalBytes > 0 ? COL_PALE : COL_GRID);
  y += 10;

  if (probeReport.hostResetSeen) {
    snprintf(line, sizeof(line), "PORT OPENED %lums AFTER POWER-UP  BOOT %lu",
             static_cast<unsigned long>(probeReport.resetAfterMs),
             static_cast<unsigned long>(probeReport.bootCount));
    printSmall(5, y, line, 52, COL_RED);
  } else if (probeReport.burstPeriodMs > 0) {
    snprintf(line, sizeof(line), "BURSTS EVERY %lums   %u%% PRINTABLE",
             static_cast<unsigned long>(probeReport.burstPeriodMs),
             probeReport.printablePercent);
    printSmall(5, y, line, 52, COL_PALE);
  } else {
    snprintf(line, sizeof(line), "QUIET %lus   %u%% PRINTABLE   %u%% NULL",
             static_cast<unsigned long>(probeReport.quietMs / 1000),
             probeReport.printablePercent, probeReport.nullPercent);
    printSmall(5, y, line, 52, COL_MUTED);
  }
  y += 13;

  // 3. Ranked identification, each with a confidence bar.
  if (probeReport.guessCount == 0) {
    printSmall(5, y, "nothing to identify yet", 52, COL_GRID);
    y += 12;
  }
  for (int i = 0; i < probeReport.guessCount; ++i) {
    const ProbeGuess& guess = probeReport.guesses[i];
    uint16_t hue = i == 0 ? COL_GREEN : shade(COL_GREEN, 3, 5);
    printSmall(5, y, guess.name, 34, i == 0 ? COL_PALE : COL_MUTED);
    char percent[8];
    snprintf(percent, sizeof(percent), "%u%%", guess.confidence);
    printSmall(SCREEN_W - 5 - static_cast<int>(strlen(percent)) * CHAR_W, y, percent, 6, hue);
    segments(220, y + 1, 60, 6, guess.confidence / 100.0f, hue, 10);
    y += 11;
  }
  y += 2;

  // 4. The capture itself. Text when the stream is mostly printable, hex when
  //    it is not -- a console is unreadable as hex and a binary protocol is
  //    unreadable as text.
  char rows[PROBE_TEXT_ROWS][PROBE_TEXT_COLS + 1];
  bool hexMode = false;
  int count = probeRenderLines(rows, hexMode);
  gfx->drawFastHLine(4, y, SCREEN_W - 8, shade(COL_GREEN, 1, 3));
  y += 3;
  if (count == 0) {
    printSmall(7, y, "no bytes captured", 52, COL_GRID);
    y += 9;
  }
  for (int r = 0; r < count && y < CONTENT_BOTTOM - 8; ++r) {
    printSmall(7, y, rows[r], 52, hexMode ? COL_GREEN : COL_PALE);
    y += 9;
  }
  // A capture that shrank leaves its last lines behind.
  if (!full && y < probeEndY) {
    gfx->fillRect(0, y, SCREEN_W, probeEndY - y, COL_BLACK);
  }
  probeEndY = y;
  opaqueText = false;
  if (full) drawNav();
}

void renderProbe() { drawProbe(true); }

// A one-line overlay for the blocking actions, so a second of autobaud
// sampling does not look like a hung panel.
}  // namespace

// True for any view whose renderer blits a sprite. pushSprite() opens its
// own transaction and sets its own address window, so it must never run
// inside one we opened: nested, the blit lands in whatever window was set
// last, which is how the schematic ended up drawn over the tile beside it.
bool viewBlitsSprites() {
  return view == View::DASHBOARD || view == View::DETAIL || view == View::SCHEMATIC;
}


// ---------------------------------------------------------------------------
// Published in ui.h. These sit outside the anonymous namespace but still see
// the file-scope state above them.
// ---------------------------------------------------------------------------

void uiBeginGraphics() {
  tileCanvas.setColorDepth(16);
  tileCanvasReady = tileCanvas.createSprite(TILE_W, TILE_H) != nullptr;
  stripBuf = static_cast<uint16_t*>(malloc(STRIP_PIXELS * sizeof(uint16_t)));
}

bool uiWireframeTile(int panel) { return panel == SCHEMATIC_PANEL; }

// Which slot the schematic owns. main.cpp routes a tap there to the big
// schematic, and names the reading it displaces on that screen's nav.
int uiSchematicSlotIndex() { return SCHEMATIC_PANEL; }

void uiAdvanceWireframe() {
  // A degree and a half per 90 ms frame, so a revolution takes twenty
  // seconds. The step is what was slowed, never the 90 ms tick: at this rate
  // the widest vertex moves under a pixel per frame, and ticking half as
  // often instead would turn that into a visible stutter rather than drift.
  wireframeAngle += 0.0275f;
  if (wireframeAngle > 6.2831853f) wireframeAngle -= 6.2831853f;
}

bool uiMenuRowEnabled(int row) {
  if (row == 2) return true;  // the probe is never unavailable
  if (row == 7) return reviewingHistory;
  if (row == 3) return true;  // the survey looks at the network, not the host
  if (row <= 1) {
    return hostLink.state == LinkState::LIVE || hostLink.state == LinkState::STALE;
  }
  return true;
}

// ---------------------------------------------------------------- interface

void uiBegin() {
  gfx->setTextWrap(false);
  gfx->fillScreen(COL_BLACK);
}

// True once the panel has waited long enough with no host to be worth
// offering setup: the agent that reports this computer's readings is not
// running, or was never installed. The dashboard turns its subtitle into that
// offer, and main.cpp turns the same strip into a touch target. The port probe
// is one tap further on, from the setup screen.
bool uiSetupOffered() {
  if (displayed().host.valid || hostLink.snapshots > 0) return false;
  return millis() > SETUP_OFFER_MS;
}

void uiProbeBusy(const char* message) {
  gfx->startWrite();
  slab(0, SUBTITLE_Y - 2, SCREEN_W, TEXT_H + 4, nullptr, COL_GREEN);
  tracked(5, SUBTITLE_Y, message, inkOn(COL_GREEN), TEXT, 38);
  gfx->endWrite();
}

int uiNavLabels(const char* labels[4], uint16_t colours[4]) {
  labels[0] = labels[1] = labels[2] = labels[3] = nullptr;
  colours[0] = colours[1] = colours[2] = colours[3] = COL_PALE;
  switch (view) {
    case View::DASHBOARD:
      labels[0] = "DEV";  colours[0] = viewInk();
      labels[1] = "DGN";  colours[1] = viewInk();
      labels[2] = "CYD";  colours[2] = viewInk();
      labels[3] = "CMD";  colours[3] = viewInk();
      return 4;
    case View::DETAIL:
      labels[0] = "BACK"; colours[0] = viewInk();
      labels[1] = "PREV";
      labels[2] = "NEXT";
      if (reviewingHistory) { labels[3] = "LIVE"; colours[3] = viewInk(); }
      return 4;
    case View::SCHEMATIC:
      labels[0] = "BACK"; colours[0] = viewInk();
      return 4;
    case View::DEVICE_GROUPS_VIEW:
    case View::DEVICE_LIST:
      labels[0] = "BACK";   colours[0] = viewInk();
      labels[1] = "UP";
      labels[2] = "DOWN";
      labels[3] = "SCAN"; colours[3] = viewInk();
      return 4;
    case View::DIAGNOSTICS:
      labels[0] = "BACK"; colours[0] = viewInk();
      labels[1] = "UP";
      labels[2] = "DOWN";
      labels[3] = problemsOnly ? "ALL" : "FAULT";
      colours[3] = viewInk();
      return 4;
    case View::SELF:
      labels[0] = "BACK"; colours[0] = viewInk();
      labels[1] = "SCAN"; colours[1] = viewInk();
      labels[2] = "RFRSH";
      labels[3] = "DIAG"; colours[3] = viewInk();
      return 4;
    case View::HISTORY:
      labels[0] = "BACK"; colours[0] = viewInk();
      labels[1] = "UP";
      labels[2] = "DOWN";
      if (reviewingHistory) { labels[3] = "LIVE"; colours[3] = viewInk(); }
      return 4;
    case View::MENU:
    case View::EVENTS:
      labels[0] = "BACK"; colours[0] = viewInk();
      return 4;
    case View::NETWORK:
      labels[0] = "BACK"; colours[0] = viewInk();
      labels[1] = "UP";
      labels[2] = "DOWN";
      labels[3] = lanBusy() ? "STOP" : "SCAN";
      colours[3] = lanBusy() ? COL_AMBER : viewInk();
      return 4;
    case View::NET_DEVICE:
      labels[0] = "BACK"; colours[0] = viewInk();
      labels[1] = "PREV";
      labels[2] = "NEXT";
      return 4;
    case View::SETTINGS:
      labels[0] = "BACK"; colours[0] = viewInk();
      labels[1] = "WI-FI"; colours[1] = viewInk();
      labels[2] = "INFO"; colours[2] = viewInk();
      labels[3] = "SETUP"; colours[3] = viewInk();
      return 4;
    case View::INSTALL:
      labels[0] = "BACK"; colours[0] = viewInk();
      labels[1] = portalRunning() ? "STOP" : "START";
      colours[1] = portalRunning() ? COL_AMBER : viewInk();
      // Pick the network: from the hotspot it tries the saved Wi-Fi again, from
      // the saved Wi-Fi it starts the hotspot so a different one can be chosen.
      labels[2] = "WI-FI"; colours[2] = viewInk();
      // The probe lives here: it is for when the cable carries something that
      // is not this agent.
      labels[3] = "PROBE"; colours[3] = COL_GREEN;
      return 4;
    case View::PROBE:
      labels[0] = "BACK"; colours[0] = COL_GREEN;
      labels[1] = "BAUD"; colours[1] = COL_GREEN;
      // POKE writes bytes into a system we have not identified, so it is a
      // button and never automatic.
      labels[2] = "POKE"; colours[2] = COL_AMBER;
      labels[3] = "SAVE"; colours[3] = COL_GREEN;
      return 4;
    default:
      return 0;
  }
}

void renderCurrentView() {
  switch (view) {
    case View::DASHBOARD: renderDashboard(); break;
    case View::DETAIL: renderDetail(); break;
    case View::DEVICE_GROUPS_VIEW: renderDeviceGroups(); break;
    case View::DEVICE_LIST: renderDeviceList(); break;
    case View::DIAGNOSTICS: renderDiagnostics(); break;
    case View::SELF: renderSelf(); break;
    case View::HISTORY: renderHistory(); break;
    case View::MENU: renderMenu(); break;
    case View::EVENTS: renderEvents(); break;
    case View::SETTINGS: renderSettings(); break;
    case View::PROBE: renderProbe(); break;
    case View::SCHEMATIC: renderSchematic(); break;
    case View::NETWORK: renderNetwork(); break;
    case View::NET_DEVICE: renderNetDevice(); break;
    case View::INSTALL: renderInstall(); break;
    default: break;
  }
}

void uiRender() {
  const bool batch = !viewBlitsSprites();
  if (batch) gfx->startWrite();
  gfx->fillScreen(COL_BLACK);
  renderCurrentView();
  if (batch) gfx->endWrite();
}

void uiRefreshNetworkView() { uiRefreshNetwork(); }
bool uiInstallNeedsRender() { return installStateNow() != installStateShown; }
void uiRefreshInstallView() { uiRefreshInstall(); }

void uiRefreshProbe() {
  gfx->startWrite();
  drawProbe(false);
  gfx->endWrite();
}

void uiRepaint() {
  if (view == View::PROBE) {
    uiRefreshProbe();
    return;
  }
  const bool batch = !viewBlitsSprites();
  if (batch) gfx->startWrite();
  gfx->fillRect(0, CONTENT_Y, SCREEN_W, CONTENT_BOTTOM - CONTENT_Y, COL_BLACK);
  renderCurrentView();
  if (batch) gfx->endWrite();
}

// The big schematic turns on the same clock as the tile, and like the tile
// it touches nothing but its own field.
void uiRefreshSchematic() {
  schematicAngle = wireframeAngle;
  drawSchematicModel();
}

void uiRefreshWireframe() {
  if (!uiSchematicVisible()) return;
  uiAdvanceWireframe();
  drawTile(SCHEMATIC_PANEL % TILES_PER_PAGE);  // the blit is its own write
}

void uiRefreshValues() {
  if (view == View::DASHBOARD) {
    refreshDashboard();  // each tile blits itself; no outer transaction
  } else if (view == View::DETAIL) {
    refreshDetail();  // composes its regions; no outer transaction
  }
}

// The boot screen sets the type for everything that follows: a black field, a
// tracked title, one solid bar of orange, and a segmented progress meter.
void uiBoot(const char* phase, int percent) {
  gfx->startWrite();
  gfx->fillScreen(COL_BLACK);
  slab(0, 44, SCREEN_W, 22, nullptr, COL_BLUE);
  tracked(14, 51, "SYSTEM INSPECTOR", COL_WHITE, TEXT, 20);
  tracked(14, 76, "HOST AND PERIPHERAL DIAGNOSTICS", COL_MUTED, TEXT, 36);

  brackets(14, 100, SCREEN_W - 28, 46, shade(COL_SKY, 3, 5), 8);
  tracked(22, 110, phase, COL_PALE, TEXT, 34);
  int clamped = percent < 0 ? 0 : percent > 100 ? 100 : percent;
  segments(22, 124, SCREEN_W - 44, 12, clamped / 100.0f, COL_SKY, 20);

  char line[48];
  snprintf(line, sizeof(line), "%s REV%u / %u MHZ", selfReport.chip,
           static_cast<unsigned>(selfReport.revision),
           static_cast<unsigned>(selfReport.cpuMHz));
  tracked(14, 162, line, COL_GRID, TEXT, 36);
  gfx->endWrite();
}

int uiNavHit(int x, int y) {
  if (y < NAV_Y - 4 || y > NAV_Y + NAV_H + 2) return -1;
  for (int i = 0; i < NAV_COUNT; ++i) {
    int left = navX(i);
    if (x >= left - 1 && x <= left + NAV_W + 1) return i;
  }
  return -1;
}

int uiRowHit(int y, int top, int rowHeight, int rows) {
  if (y < top || rowHeight <= 0) return -1;
  int index = (y - top) / rowHeight;
  if (index < 0 || index >= rows) return -1;
  return index;
}

// Returns the panel under the point, not the slot: callers care which
// instrument was touched, not where on the page it happened to be.
int uiTileHit(int x, int y) {
  for (int slot = 0; slot < TILES_PER_PAGE; ++slot) {
    int tx, ty;
    tileBounds(slot, tx, ty);
    if (x >= tx && x < tx + TILE_W && y >= ty && y < ty + TILE_H) {
      return panelAt(slot);
    }
  }
  return -1;
}

int uiListTop() {
  // The diagnostics screen spends its first band on the verdict bar.
  if (view == View::DIAGNOSTICS) return CONTENT_Y + TEXT_H + 8;
  return CONTENT_Y;
}

int uiRowsPerPage(int rowHeight) {
  if (rowHeight <= 0) return 0;
  return (CONTENT_BOTTOM - uiListTop()) / rowHeight;
}

void uiScroll(int delta, int itemCount, int rowHeight) {
  int rows = uiRowsPerPage(rowHeight);
  if (rows <= 0) return;
  int maximum = itemCount - rows;
  if (maximum < 0) maximum = 0;
  scrollOffset += delta * rows;
  if (scrollOffset > maximum) scrollOffset = maximum;
  if (scrollOffset < 0) scrollOffset = 0;
}

void uiResetScroll() { scrollOffset = 0; }

int uiFirstVisibleRow() { return scrollOffset; }

void uiToggleProblemFilter() {
  problemsOnly = !problemsOnly;
  scrollOffset = 0;
}

bool uiProblemFilter() { return problemsOnly; }

// The dashboard tile order is needed by the touch router in main.cpp.
Metric uiTileMetric(int panel) {
  if (panel < 0 || panel >= PANEL_COUNT) return Metric::CPU;
  return kPanelMetric[panel];
}

// The pager lives at the right of the subtitle row rather than taking a nav
// slot: all four of those are destinations, and a dashboard that cannot
// reach the device list to show you a second page is a bad trade.
bool uiPagerHit(int x, int y) {
  return y >= SUBTITLE_Y - 4 && y < CONTENT_Y && x >= SCREEN_W - 46;
}

void uiNextDashboardPage() {
  dashboardPage = (dashboardPage + 1) % PAGE_COUNT;
}

// The schematic only turns while the page holding it is on screen.
bool uiSchematicVisible() {
  return dashboardPage == SCHEMATIC_PANEL / TILES_PER_PAGE;
}

void uiDashboardPage(int& page, int& count) {
  page = dashboardPage + 1;
  count = PAGE_COUNT;
}
