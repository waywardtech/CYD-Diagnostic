#include "ui.h"

#include <WiFi.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "display.h"
#include "probe.h"
#include "protocol.h"
#include "selftest.h"
#include "wifi_portal.h"

// ---------------------------------------------------------------------------
// The visual language here is the Discovery's instrument panels from 2001.
// Five primitives carry all of it:
//
//   tracked()   wide letter-spaced caps, standing in for Eurostile Extended
//   slab()      reverse video -- a solid block of hue, label punched out black
//   window()    the inverse: a black cut-out inset into a bar of colour
//   brackets()  corner ticks instead of a drawn rectangle
//   segments()  discrete meter cells, unlit ones shaded from their own hue
//
// Two rules keep it legible rather than merely stylish:
//
//   1. Tracking is for labels, codes and verdicts. Data strings and prose stay
//      at the font's own 6 px advance -- a 40-character device name tracked to
//      8 px per glyph does not fit on a 320 px panel, and the film's own
//      panels paired tracked headings with dense untracked numeric columns.
//   2. No grey draws structure. Inactive cells are a dark mix of their own
//      hue; the only muted tones in the palette are for text that is
//      genuinely secondary, and for rows that are genuinely disabled.
// ---------------------------------------------------------------------------

namespace {

constexpr int CHAR_W = 6;  // default LovyanGFX font, size 1
constexpr int CHAR_H = 8;
constexpr int NAV_COUNT = 4;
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

// The gap between glyphs stays constant as the type grows: scaling it too
// would push a seven-character reading past the edge of its tile.
int trackAdvance(int size) { return CHAR_W * size + (TRACK_ADV - CHAR_W); }

int trackedWidth(const char* text, int size = 1) {
  if (text == nullptr) return 0;
  int length = static_cast<int>(strlen(text));
  if (length == 0) return 0;
  return length * trackAdvance(size) - (TRACK_ADV - CHAR_W);
}

// Draws text one glyph at a time with a wider advance than the font's own.
// Background is always transparent: callers clear the band first, which is
// also what keeps the 1 Hz value refresh from strobing the whole screen.
void tracked(int x, int y, const char* text, uint16_t colour, int size = 1,
             int maxChars = 64) {
  if (text == nullptr) return;
  lcd.setTextSize(size);
  lcd.setTextColor(colour);
  int advance = trackAdvance(size);
  int drawn = 0;
  for (const char* p = text; *p != '\0' && drawn < maxChars; ++p, ++drawn) {
    lcd.setCursor(x + drawn * advance, y);
    lcd.write(*p);
  }
}

// Untracked, for data strings and prose. Truncates with a tilde rather than
// running off the edge of the panel.
void printClipped(int x, int y, const char* text, int maxChars, uint16_t colour,
                  uint8_t size = 1) {
  if (text == nullptr) return;
  lcd.setTextSize(size);
  lcd.setTextColor(colour);
  lcd.setCursor(x, y);
  int limit = maxChars / size;
  int length = static_cast<int>(strlen(text));
  if (length <= limit) {
    lcd.print(text);
    return;
  }
  for (int i = 0; i < limit - 1 && i < length; ++i) lcd.write(text[i]);
  lcd.write('~');
}

// Reverse video. The signature graphic of the whole interface: a filled block
// of one hue with its label knocked out in black. `text` may be null to fill
// the block and label it separately.
void slab(int x, int y, int w, int h, const char* text, uint16_t colour,
          int size = 1) {
  lcd.fillRect(x, y, w, h, colour);
  if (text == nullptr) return;
  int width = trackedWidth(text, size);
  int textX = x + (w - width) / 2;
  if (textX < x + 2) textX = x + 2;
  int maxChars = (w - 4) / trackAdvance(size);
  tracked(textX, y + (h - CHAR_H * size) / 2, text, COL_BLACK, size, maxChars);
}

// A slab labelled from the left edge, with an optional right-aligned code.
// This is how every panel in the film identified itself: mnemonic, then index.
void slabCoded(int x, int y, int w, int h, const char* label, const char* code,
               uint16_t colour) {
  lcd.fillRect(x, y, w, h, colour);
  int top = y + (h - CHAR_H) / 2;
  if (label != nullptr) tracked(x + 3, top, label, COL_BLACK, 1, (w - 6) / TRACK_ADV);
  if (code != nullptr) {
    tracked(x + w - 3 - trackedWidth(code), top, code, COL_BLACK, 1, 6);
  }
}

// The inverse of a slab: a black cut-out inset into a bar of colour, with the
// text in its own hue. Lets a status colour survive on a coloured header.
void window(int x, int y, int w, int h, const char* text, uint16_t colour) {
  lcd.fillRect(x, y, w, h, COL_BLACK);
  if (text == nullptr) return;
  int width = trackedWidth(text);
  tracked(x + (w - width) / 2, y + (h - CHAR_H) / 2, text, colour, 1,
          (w - 2) / TRACK_ADV);
}

// Corner ticks rather than a drawn box. Reads as a bounded readout at a
// quarter of the pixels, and matches how the film framed its data fields.
void brackets(int x, int y, int w, int h, uint16_t colour, int arm = 6) {
  lcd.drawFastHLine(x, y, arm, colour);
  lcd.drawFastVLine(x, y, arm, colour);
  lcd.drawFastHLine(x + w - arm, y, arm, colour);
  lcd.drawFastVLine(x + w - 1, y, arm, colour);
  lcd.drawFastHLine(x, y + h - 1, arm, colour);
  lcd.drawFastVLine(x, y + h - arm, arm, colour);
  lcd.drawFastHLine(x + w - arm, y + h - 1, arm, colour);
  lcd.drawFastVLine(x + w - 1, y + h - arm, arm, colour);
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
    lcd.fillRect(x + i * stride, y, cell, h, i < lit ? colour : off);
  }
}

// A column chart, not a polyline. Solid columns rising from the baseline with
// a bright cap read correctly at this size and belong to the same family of
// shapes as the segment meters.
void drawTrace(int x, int y, int width, int height, const Series& series,
               float maximum, uint16_t colour, bool baseline) {
  lcd.fillRect(x, y, width, height, COL_BLACK);
  uint16_t body = shade(colour, 2, 5);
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
    lcd.fillRect(px, y + height - tall, 2, tall, body);
    lcd.fillRect(px, y + height - tall, 2, 1, colour);
  }
  if (baseline) lcd.drawFastHLine(x, y + height - 1, width, shade(colour, 3, 5));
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
    case LinkState::LIVE: return COL_GREEN;
    case LinkState::STALE: return COL_AMBER;
    case LinkState::LOST: return COL_RED;
    default: return COL_GRID;
  }
}

// Each screen owns a hue. The film gave every console its own colour field and
// it is what makes a glance at the panel enough to know where you are.
uint16_t viewAccent() {
  switch (view) {
    case View::DASHBOARD:
    case View::DETAIL: return COL_AMBER;
    case View::DEVICE_GROUPS_VIEW:
    case View::DEVICE_LIST: return COL_CYAN;
    case View::DIAGNOSTICS: return COL_MAGENTA;
    case View::SELF:
    case View::HISTORY: return COL_BLUE;
    case View::MENU:
    case View::EVENTS: return COL_GREEN;
    case View::SETTINGS: return COL_CYAN;
    case View::PROBE: return COL_YELLOW;
    default: return COL_PALE;
  }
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
    default: return "---";
  }
}

// The header bar: one solid band of the screen's hue with its code and title
// punched out in black, and the link state in a black window at the right so
// that green / amber / red survives on a coloured field.
void drawHeader(const char* title) {
  uint16_t accent = viewAccent();
  lcd.fillRect(0, 0, SCREEN_W, HEADER_H, accent);

  const char* state = reviewingHistory ? "SAVED" : linkLabel();
  uint16_t stateColour = reviewingHistory ? COL_CYAN : linkColour();
  int windowW = trackedWidth(state) + 10;
  window(SCREEN_W - windowW - 3, 3, windowW, HEADER_H - 6, state, stateColour);

  const char* code = viewCode();
  tracked(5, 6, code, COL_BLACK);
  int titleX = 5 + trackedWidth(code) + 10;
  // A short vertical rule separates the mnemonic from the title, as on the
  // film's panels where the code sat in its own cell.
  lcd.drawFastVLine(titleX - 6, 4, HEADER_H - 8, COL_BLACK);
  int room = (SCREEN_W - windowW - 8) - titleX;
  tracked(titleX, 6, title, COL_BLACK, 1, room / TRACK_ADV);
}

void drawSubtitle(const char* text, uint16_t colour) {
  lcd.fillRect(0, SUBTITLE_Y - 2, SCREEN_W, 12, COL_BLACK);
  if (text != nullptr) printClipped(5, SUBTITLE_Y, text, 52, colour);
}

// The page counter lives at the right of the subtitle row, so the data field
// never has to give up a line to it.
void drawPageCounter(int first, int last, int total, const char* suffix) {
  if (total <= 0) return;
  char text[28];
  snprintf(text, sizeof(text), "%d-%d/%d%s", first, last, total,
           suffix != nullptr ? suffix : "");
  int width = static_cast<int>(strlen(text)) * CHAR_W;
  printClipped(SCREEN_W - 5 - width, SUBTITLE_Y, text, 26, COL_GRID);
}

// Four flat colour blocks, edge to edge. Reverse video again: the label is
// black on the hue, which is what the Discovery's console rows looked like.
void drawNav() {
  const char* labels[NAV_COUNT] = {nullptr, nullptr, nullptr, nullptr};
  uint16_t colours[NAV_COUNT] = {COL_PALE, COL_PALE, COL_PALE, COL_PALE};
  uiNavLabels(labels, colours);
  lcd.fillRect(0, NAV_Y - 2, SCREEN_W, SCREEN_H - NAV_Y + 2, COL_BLACK);
  for (int i = 0; i < NAV_COUNT; ++i) {
    if (labels[i] == nullptr) continue;
    slab(navX(i), NAV_Y, NAV_W, NAV_H, labels[i], colours[i]);
  }
}

// A full-width verdict bar. Used where a screen has one overall answer.
void drawVerdictBar(int y, const char* text, uint16_t colour) {
  slab(0, y, SCREEN_W, 10, nullptr, colour);
  tracked(5, y + 1, text, COL_BLACK, 1, (SCREEN_W - 10) / TRACK_ADV);
}

// ---------------------------------------------------------------- dashboard

constexpr int TILE_W = 104;
constexpr int TILE_H = 78;
constexpr int TILE_X[3] = {2, 108, 214};
constexpr int TILE_Y[2] = {CONTENT_Y, CONTENT_Y + 82};
constexpr int SUMMARY_Y = 200;

const Metric kTileMetric[6] = {Metric::CPU,     Metric::MEMORY,  Metric::DISK,
                               Metric::NETWORK, Metric::DISK_IO, Metric::TEMPERATURE};
// Panel mnemonics for the six tiles, with their index as the film would have
// printed it: a code and a number, nothing else.
const char* kTileCode[6] = {"CPU", "MEM", "STO", "NET", "I/O", "THM"};
const char* kTileIndex[6] = {"01", "02", "03", "04", "05", "06"};

void tileBounds(int index, int& x, int& y) {
  x = TILE_X[index % 3];
  y = TILE_Y[index / 3];
}

// The tile's hue is its status, not its identity: a panel that goes solid
// orange or red is the alert, exactly as the film used it. Identity is carried
// by the mnemonic, which stays legible in black on every one of those hues.
uint16_t tileHue(int index) {
  const Context& context = displayed();
  Metric metric = kTileMetric[index];
  float value = metricValue(context.metrics, metric);
  if (isnan(value)) return COL_GRID;
  return meterColour(safeRatio(value, metricMaximum(metric)));
}

void drawTile(int index) {
  int x, y;
  tileBounds(index, x, y);
  Metric metric = kTileMetric[index];
  const Context& context = displayed();
  float value = metricValue(context.metrics, metric);
  float ratio = safeRatio(value, metricMaximum(metric));
  uint16_t hue = tileHue(index);

  slabCoded(x, y, TILE_W, 11, kTileCode[index], kTileIndex[index], hue);

  char text[16];
  metricText(text, sizeof(text), context.metrics, metric);
  lcd.fillRect(x, y + 12, TILE_W, 19, COL_BLACK);
  tracked(x + 3, y + 14, text, isnan(value) ? COL_GRID : COL_PALE, 2, 7);

  segments(x + 2, y + 33, TILE_W - 4, 8, ratio, hue, 10);
  drawTrace(x + 2, y + 44, TILE_W - 4, 32, context.series[static_cast<int>(metric)],
            metricMaximum(metric), hue, true);
}

void dashboardSubtitle(char* out, size_t size) {
  const Context& context = displayed();
  const HostInfo& host = context.host;
  if (!host.valid) {
    // After a while of silence, stop repeating the obvious and offer to find
    // out what the cable is actually connected to.
    if (uiProbeOffered()) {
      snprintf(out, size, probeReport.totalBytes > 0 ? "UNKNOWN TRAFFIC - TAP TO PROBE"
                                                     : "NO DATA - TAP TO PROBE PORT");
      return;
    }
    snprintf(out, size, "NO HOST - START THE AGENT");
    return;
  }
  if (context.healthCount > 0) {
    snprintf(out, size, "%s", context.health[0]);
    return;
  }
  if (host.model[0] != '\0') snprintf(out, size, "%s / %s", host.name, host.model);
  else snprintf(out, size, "%s", host.name);
}

void drawDashboardSummary() {
  const Context& context = displayed();
  const Diagnostics& diagnostics = context.diagnostics;
  int devices = totalDevices(context);
  char text[56];
  if (diagnostics.valid) {
    snprintf(text, sizeof(text), "%d DEV   %u PASS   %u WARN   %u FAIL", devices,
             static_cast<unsigned>(diagnostics.passed),
             static_cast<unsigned>(diagnostics.warned),
             static_cast<unsigned>(diagnostics.failed));
  } else if (devices > 0) {
    snprintf(text, sizeof(text), "%d DEV   DIAGNOSTIC PENDING", devices);
  } else {
    snprintf(text, sizeof(text), "AWAITING INVENTORY");
  }
  uint16_t colour = diagnostics.failed > 0   ? COL_RED
                    : diagnostics.warned > 0 ? COL_AMBER
                    : diagnostics.valid      ? COL_GREEN
                                             : COL_GRID;
  drawVerdictBar(SUMMARY_Y, text, colour);
}

void renderDashboard() {
  char subtitle[96];
  dashboardSubtitle(subtitle, sizeof(subtitle));
  drawHeader("SYSTEM INSPECTOR");
  drawSubtitle(subtitle, displayed().healthCount > 0 ? COL_AMBER
               : uiProbeOffered()                    ? COL_YELLOW
                                                     : COL_PALE);
  for (int i = 0; i < 6; ++i) drawTile(i);
  drawDashboardSummary();
  drawNav();
}

void refreshDashboard() {
  for (int i = 0; i < 6; ++i) drawTile(i);
  char subtitle[96];
  dashboardSubtitle(subtitle, sizeof(subtitle));
  drawSubtitle(subtitle, displayed().healthCount > 0 ? COL_AMBER
               : uiProbeOffered()                    ? COL_YELLOW
                                                     : COL_PALE);
  drawDashboardSummary();
  // The link window changes without any record arriving, so repaint it too.
  const char* state = reviewingHistory ? "SAVED" : linkLabel();
  uint16_t colour = reviewingHistory ? COL_CYAN : linkColour();
  int windowW = trackedWidth(state) + 10;
  lcd.fillRect(SCREEN_W - windowW - 3, 0, windowW + 3, HEADER_H, viewAccent());
  window(SCREEN_W - windowW - 3, 3, windowW, HEADER_H - 6, state, colour);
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

void renderDetail() {
  const Context& context = displayed();
  drawHeader(metricLabel(selectedMetric));
  drawSubtitle(context.host.valid ? context.host.name : "NO HOST", COL_PALE);

  float maximum = metricMaximum(selectedMetric);
  float value = metricValue(context.metrics, selectedMetric);
  float ratio = safeRatio(value, maximum);
  uint16_t hue = isnan(value) ? COL_GRID : meterColour(ratio);
  const Series& series = context.series[static_cast<int>(selectedMetric)];

  // The reading, large, with its mnemonic above it in its own cell.
  slabCoded(4, CONTENT_Y, 140, 11, metricCode(selectedMetric),
            metricUnit(selectedMetric), hue);
  char text[16];
  metricText(text, sizeof(text), context.metrics, selectedMetric);
  tracked(6, CONTENT_Y + 16, text, isnan(value) ? COL_GRID : COL_PALE, 3, 6);

  segments(152, CONTENT_Y + 2, 164, 38, ratio, hue, 16);
  brackets(150, CONTENT_Y, 168, 42, shade(hue, 3, 5), 7);

  drawTrace(4, CONTENT_Y + 50, 312, 86, series, maximum, hue, true);

  float low, average, high;
  char line[72];
  if (series.stats(low, average, high)) {
    snprintf(line, sizeof(line), "LOW %.1f    AVG %.1f    HIGH %.1f", low, average,
             high);
  } else {
    snprintf(line, sizeof(line), "NO SAMPLES YET");
  }
  drawVerdictBar(CONTENT_Y + 142, line, hue);

  const Metrics& metrics = context.metrics;
  char a[12];
  char b[12];
  line[0] = '\0';
  switch (selectedMetric) {
    case Metric::NETWORK:
      formatBytes(a, sizeof(a), metrics.rx);
      formatBytes(b, sizeof(b), metrics.tx);
      snprintf(line, sizeof(line), "RX %s/s    TX %s/s", a, b);
      break;
    case Metric::DISK_IO:
      formatBytes(a, sizeof(a), metrics.diskRead);
      formatBytes(b, sizeof(b), metrics.diskWrite);
      snprintf(line, sizeof(line), "READ %s/s    WRITE %s/s", a, b);
      break;
    case Metric::MEMORY:
      formatBytes(a, sizeof(a), metrics.memUsed);
      formatBytes(b, sizeof(b), metrics.memTotal);
      snprintf(line, sizeof(line), "%s OF %s    SWAP %.0f%%", a, b,
               isnan(metrics.swap) ? 0.0f : metrics.swap);
      break;
    case Metric::DISK:
      formatBytes(a, sizeof(a), metrics.diskUsed);
      formatBytes(b, sizeof(b), metrics.diskTotal);
      snprintf(line, sizeof(line), "%s OF %s USED", a, b);
      break;
    case Metric::CPU:
      if (!isnan(metrics.load) || !isnan(metrics.freq)) {
        snprintf(line, sizeof(line), "LOAD %.2f    %.0f MHZ    %ld PROC",
                 isnan(metrics.load) ? 0.0f : metrics.load,
                 isnan(metrics.freq) ? 0.0f : metrics.freq,
                 static_cast<long>(metrics.processes));
      }
      break;
    case Metric::BATTERY:
      snprintf(line, sizeof(line), "%s",
               metrics.batteryPlugged ? "ON AC / CHARGING" : "ON BATTERY");
      break;
    default:
      break;
  }
  if (line[0] != '\0') printClipped(5, CONTENT_Y + 158, line, 52, COL_CYAN);
  drawNav();
}

void refreshDetail() { renderDetail(); }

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
  lcd.fillRect(4, y, 5, height - 4, tab);
  if (trackLabel) {
    tracked(15, y + (height - 4 - CHAR_H) / 2, label, COL_PALE, 1, 33);
  } else {
    printClipped(15, y + (height - 4 - CHAR_H) / 2, label, 48, COL_PALE);
  }
  if (right != nullptr) {
    int width = trackedWidth(right);
    tracked(SCREEN_W - 6 - width, y + (height - 4 - CHAR_H) / 2, right, rightColour,
            1, 8);
  }
  lcd.drawFastHLine(4, y + height - 3, SCREEN_W - 8, shade(viewAccent(), 1, 4));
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
    brackets(4, CONTENT_Y, SCREEN_W - 8, 40, COL_AMBER);
    tracked(14, CONTENT_Y + 16, "NO INVENTORY - TAP RESCAN", COL_AMBER, 1, 36);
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
                group.title, count, COL_CYAN, true);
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
    lcd.fillRect(4, y, 5, DEVICE_ROW_H - 5, deviceStatusColour(device.status));
    // Device names and bus details are data, not labels: left untracked so a
    // 40-character descriptor still fits across the panel.
    printClipped(15, y + 2, device.name, 50, COL_PALE);
    printClipped(15, y + 12, device.detail, 50, COL_MUTED);
    lcd.drawFastHLine(4, y + DEVICE_ROW_H - 3, SCREEN_W - 8, shade(COL_CYAN, 1, 4));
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
    drawSubtitle("NO SWEEP YET", COL_AMBER);
    brackets(4, CONTENT_Y, SCREEN_W - 8, 40, COL_AMBER);
    tracked(14, CONTENT_Y + 16, "TAP RUN TO SWEEP HOST", COL_AMBER, 1, 36);
    drawNav();
    return;
  }

  char subtitle[64];
  snprintf(subtitle, sizeof(subtitle), "%u PASS  %u WARN  %u FAIL  %u SKIP",
           static_cast<unsigned>(diagnostics.passed),
           static_cast<unsigned>(diagnostics.warned),
           static_cast<unsigned>(diagnostics.failed),
           static_cast<unsigned>(diagnostics.skipped));
  drawSubtitle(subtitle, COL_PALE);

  // The verdict, as a solid bar: score on the left, verdict knocked out right.
  uint16_t verdictColour = diagnostics.failed > 0   ? COL_RED
                           : diagnostics.warned > 0 ? COL_AMBER
                                                    : COL_GREEN;
  char verdict[40];
  snprintf(verdict, sizeof(verdict), "SCORE %d", diagnostics.score);
  slab(4, CONTENT_Y, SCREEN_W - 8, 12, nullptr, verdictColour);
  tracked(8, CONTENT_Y + 2, verdict, COL_BLACK, 1, 14);
  char upper[12];
  snprintf(upper, sizeof(upper), "%s", diagnostics.verdict);
  for (char* p = upper; *p != '\0'; ++p) {
    if (*p >= 'a' && *p <= 'z') *p = static_cast<char>(*p - 'a' + 'A');
  }
  tracked(SCREEN_W - 12 - trackedWidth(upper), CONTENT_Y + 2, upper, COL_BLACK, 1, 8);

  int indices[MAX_CHECKS];
  int available = visibleChecks(diagnostics, indices);
  int top = uiListTop();
  int rows = uiRowsPerPage(CHECK_ROW_H);
  if (available == 0) {
    tracked(14, top + 12, "NOTHING TO WORRY ABOUT", COL_GREEN, 1, 36);
    drawNav();
    return;
  }
  for (int row = 0; row < rows; ++row) {
    int item = scrollOffset + row;
    if (item >= available) break;
    const Check& entry = diagnostics.items[indices[item]];
    int y = top + row * CHECK_ROW_H;
    uint16_t colour = checkStatusColour(entry.status);
    slab(4, y, 38, 11, checkStatusLabel(entry.status), colour);
    printClipped(48, y + 2, entry.title, 44, COL_PALE);
    printClipped(48, y + 12, entry.detail, 44, COL_MUTED);
    lcd.drawFastHLine(4, y + CHECK_ROW_H - 3, SCREEN_W - 8, shade(COL_MAGENTA, 1, 4));
  }
  drawPageCounter(scrollOffset + 1, min(scrollOffset + rows, available), available,
                  problemsOnly ? " ISS" : nullptr);
  drawNav();
}

// --------------------------------------------------------------------- self

// A section heading inside a dense readout: a thin slab, label knocked out.
int sectionSlab(int y, const char* label, uint16_t colour) {
  slab(4, y, SCREEN_W - 8, 10, nullptr, colour);
  tracked(7, y + 1, label, COL_BLACK, 1, 20);
  return y + 12;
}

void renderSelf() {
  refreshSelfReport();
  char subtitle[72];
  snprintf(subtitle, sizeof(subtitle), "%s REV%u / %u CORES / %u MHZ", selfReport.chip,
           static_cast<unsigned>(selfReport.revision),
           static_cast<unsigned>(selfReport.cores),
           static_cast<unsigned>(selfReport.cpuMHz));
  drawHeader("THIS DISPLAY");
  drawSubtitle(subtitle, COL_PALE);

  char line[80];
  char a[12];
  char b[12];
  char c[12];
  int y = CONTENT_Y;

  y = sectionSlab(y, "SILICON", COL_BLUE);
  formatBytes(a, sizeof(a), static_cast<float>(selfReport.flashBytes));
  formatBytes(b, sizeof(b), static_cast<float>(selfReport.psramBytes));
  snprintf(line, sizeof(line), "FLASH %s   PSRAM %s", a,
           selfReport.psramBytes ? b : "none");
  printClipped(7, y, line, 52, COL_PALE);
  y += 10;
  snprintf(line, sizeof(line), "MAC %s   SDK %s", selfReport.mac, selfReport.sdk);
  printClipped(7, y, line, 52, COL_MUTED);
  y += 10;
  snprintf(line, sizeof(line), "LAST RESET %s", selfReport.resetReason);
  printClipped(7, y, line, 52, COL_MUTED);
  y += 12;

  y = sectionSlab(y, "MEMORY", COL_BLUE);
  formatBytes(a, sizeof(a), static_cast<float>(selfReport.heapFree));
  formatBytes(b, sizeof(b), static_cast<float>(selfReport.heapTotal));
  formatBytes(c, sizeof(c), static_cast<float>(selfReport.heapLargestBlock));
  snprintf(line, sizeof(line), "HEAP %s of %s, block %s", a, b, c);
  printClipped(7, y, line, 52, selfReport.heapFree < 40000 ? COL_AMBER : COL_PALE);
  y += 10;
  formatBytes(a, sizeof(a), static_cast<float>(selfReport.sketchUsed));
  formatBytes(b, sizeof(b), static_cast<float>(selfReport.sketchFree));
  snprintf(line, sizeof(line), "SKETCH %s used, %s free", a, b);
  printClipped(7, y, line, 52, COL_PALE);
  y += 12;

  y = sectionSlab(y, "STORAGE / LINK", COL_BLUE);
  if (selfReport.sdPresent) {
    formatBytes(a, sizeof(a), static_cast<float>(selfReport.sdBytes));
    formatBytes(b, sizeof(b), static_cast<float>(selfReport.sdUsedBytes));
    snprintf(line, sizeof(line), "SD %s card %s, %s used", selfReport.sdType, a, b);
    printClipped(7, y, line, 52, COL_GREEN);
  } else {
    printClipped(7, y, "SD  not present - logging disabled", 52, COL_AMBER);
  }
  y += 10;
  formatBytes(a, sizeof(a), static_cast<float>(hostLink.bytes));
  snprintf(line, sizeof(line), "%s v%u  %lu snap  %lu bad  %s", linkLabel(),
           static_cast<unsigned>(hostLink.protocolVersion),
           static_cast<unsigned long>(hostLink.snapshots),
           static_cast<unsigned long>(hostLink.parseErrors), a);
  printClipped(7, y, line, 52, linkColour());
  y += 12;

  y = sectionSlab(y, "I2C BUS", COL_BLUE);
  if (!selfReport.i2cScanned) {
    snprintf(line, sizeof(line), "TAP SCAN TO PROBE GPIO%d/%d", PIN_I2C_SDA,
             PIN_I2C_SCL);
    printClipped(7, y, line, 52, COL_CYAN);
  } else if (selfReport.i2cCount == 0) {
    snprintf(line, sizeof(line), "nothing answered on GPIO%d/%d", PIN_I2C_SDA,
             PIN_I2C_SCL);
    printClipped(7, y, line, 52, COL_MUTED);
  } else {
    for (int i = 0; i < selfReport.i2cCount && i < 3 && y < CONTENT_BOTTOM - 8; ++i) {
      snprintf(line, sizeof(line), "0x%02X  %s", selfReport.i2c[i].address,
               selfReport.i2c[i].guess);
      printClipped(7, y, line, 52, COL_PALE);
      y += 10;
    }
  }
  drawNav();
}

// ------------------------------------------------------------------ history

void renderHistory() {
  drawHeader("SESSIONS");
  drawSubtitle(sdReady ? "TAP A CAPTURE TO REPLAY IT" : "NO MICROSD CARD",
               sdReady ? COL_PALE : COL_AMBER);
  if (!sdReady) {
    brackets(4, CONTENT_Y, SCREEN_W - 8, 40, COL_AMBER);
    tracked(14, CONTENT_Y + 16, "INSERT A FAT32 CARD", COL_AMBER, 1, 36);
    drawNav();
    return;
  }
  if (sessionCount == 0) {
    brackets(4, CONTENT_Y, SCREEN_W - 8, 40, COL_BLUE);
    tracked(14, CONTENT_Y + 16, "NO SAVED SESSIONS YET", COL_PALE, 1, 36);
    drawNav();
    return;
  }
  int rows = uiRowsPerPage(ROW_H);
  for (int row = 0; row < rows; ++row) {
    int item = scrollOffset + row;
    if (item >= sessionCount) break;
    drawListRow(CONTENT_Y + row * ROW_H, ROW_H, COL_BLUE, sessionFiles[item], nullptr,
                COL_PALE, false);
  }
  drawPageCounter(scrollOffset + 1, min(scrollOffset + rows, sessionCount),
                  sessionCount, nullptr);
  drawNav();
}

// --------------------------------------------------------------------- menu

const char* kMenuRows[] = {
    "RESCAN DEVICES",   "RUN DIAGNOSTIC", "PROBE THIS PORT", "SESSION HISTORY",
    "WI-FI / RESEARCH", "DEVICE CHANGES", "RETURN TO LIVE",
};
const char* kMenuCodes[] = {"DEV", "DGN", "PRB", "LOG", "COM", "EVT", "SYS"};
constexpr int MENU_ROWS = sizeof(kMenuRows) / sizeof(kMenuRows[0]);

// The menu is six solid blocks of colour. Of everything on the panel this is
// the most direct quotation of the film's consoles -- and it also happens to
// be the largest, most forgiving touch target the screen can offer.
void renderMenu() {
  drawHeader("COMMAND");
  drawSubtitle("ASK THE HOST FOR A FRESH SCAN", COL_PALE);
  for (int row = 0; row < MENU_ROWS; ++row) {
    int y = CONTENT_Y + row * ROW_H;
    bool enabled = true;
    if (row == 6) enabled = reviewingHistory;
    if (row <= 1)
      enabled = hostLink.state == LinkState::LIVE || hostLink.state == LinkState::STALE;
    if (enabled) {
      // The probe is the one command that is most useful when nothing else
      // works, so it keeps its own colour and is never greyed out.
      slabCoded(4, y, SCREEN_W - 8, ROW_H - 4, kMenuRows[row], kMenuCodes[row],
                row == 2 ? COL_YELLOW : COL_GREEN);
    } else {
      // Disabled rows are drawn, not hidden: the operator should see that the
      // command exists and know why it is unavailable.
      lcd.fillRect(4, y, SCREEN_W - 8, ROW_H - 4, COL_DIM);
      int top = y + (ROW_H - 4 - CHAR_H) / 2;
      tracked(7, top, kMenuRows[row], COL_GRID, 1, 30);
      tracked(SCREEN_W - 11 - trackedWidth(kMenuCodes[row]), top, kMenuCodes[row],
              COL_GRID, 1, 4);
    }
  }
  if (eventCount > 0) {
    const DeviceEvent& latest = events[eventCount - 1];
    char line[64];
    snprintf(line, sizeof(line), "LAST CHANGE  %s %s", latest.attached ? "+" : "-",
             latest.name);
    printClipped(5, CONTENT_Y + MENU_ROWS * ROW_H + 6, line, 52,
                 latest.attached ? COL_GREEN : COL_AMBER);
  }
  drawNav();
}

void renderEvents() {
  drawHeader("DEVICE CHANGES");
  drawSubtitle("ATTACH AND DETACH NOTICES", COL_PALE);
  if (eventCount == 0) {
    brackets(4, CONTENT_Y, SCREEN_W - 8, 40, COL_GREEN);
    tracked(14, CONTENT_Y + 16, "NOTHING HAS CHANGED YET", COL_PALE, 1, 36);
    drawNav();
    return;
  }
  for (int i = 0; i < eventCount; ++i) {
    const DeviceEvent& entry = events[eventCount - 1 - i];
    int y = CONTENT_Y + i * 21;
    if (y > CONTENT_BOTTOM - 20) break;
    uint16_t colour = entry.attached ? COL_GREEN : COL_AMBER;
    slab(4, y, 18, 11, entry.attached ? "+" : "-", colour);
    printClipped(28, y + 2, entry.name, 48, COL_PALE);
    printClipped(28, y + 11, entry.group, 48, COL_MUTED);
  }
  drawNav();
}

// ----------------------------------------------------------------- settings

void renderSettings() {
  drawHeader("WI-FI / RESEARCH");
  drawSubtitle("CREDENTIALS NEVER LEAVE THIS DEVICE", COL_PALE);
  char line[72];
  int y = CONTENT_Y;

  y = sectionSlab(y, "NETWORK", COL_CYAN);
  if (portalRunning()) {
    printClipped(7, y, "SETUP AP: CYD-INSPECTOR", 52, COL_AMBER);
    y += 10;
    printClipped(7, y, "Open http://192.168.4.1 on your phone", 52, COL_PALE);
  } else if (WiFi.status() == WL_CONNECTED) {
    snprintf(line, sizeof(line), "%s", WiFi.SSID().c_str());
    printClipped(7, y, line, 52, COL_GREEN);
    y += 10;
    snprintf(line, sizeof(line), "IP %s", WiFi.localIP().toString().c_str());
    printClipped(7, y, line, 52, COL_PALE);
  } else {
    printClipped(7, y, "offline - logging still active", 52, COL_PALE);
  }
  y += 12;

  const HostInfo& host = displayed().host;
  y = sectionSlab(y, "HOST MODEL", COL_CYAN);
  printClipped(7, y, host.model[0] ? host.model : "not supplied", 52, COL_PALE);
  y += 12;

  y = sectionSlab(y, "LATEST RESEARCH", COL_CYAN);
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
    printClipped(7, y, chunk, limit, COL_PALE);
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
    case PortTier::AGENT: return COL_CYAN;
    default: return COL_GRID;
  }
}

void renderProbe() {
  drawHeader("PORT PROBE");

  char line[80];
  if (probeReport.openedBaud != 115200) {
    snprintf(line, sizeof(line), "LISTENING AT %lu BAUD (DETECTED)",
             static_cast<unsigned long>(probeReport.openedBaud));
  } else {
    snprintf(line, sizeof(line), "LISTENING AT 115200 BAUD");
  }
  drawSubtitle(line, COL_PALE);

  // 1. The verdict, as a solid bar, with the honest caveat under it.
  int y = CONTENT_Y;
  drawVerdictBar(y, probeTierLabel(), tierColour());
  y += 12;
  printClipped(5, y, probeTierDetail(), 52, COL_MUTED);
  y += 11;

  // 2. Evidence. Four numbers that between them say what is happening.
  char a[16];
  formatBytes(a, sizeof(a), static_cast<float>(probeReport.totalBytes));
  snprintf(line, sizeof(line), "%s IN   %lu B/s   %lu LINES", a,
           static_cast<unsigned long>(probeReport.bytesPerSecond),
           static_cast<unsigned long>(probeReport.totalLines));
  printClipped(5, y, line, 52, probeReport.totalBytes > 0 ? COL_PALE : COL_GRID);
  y += 10;

  if (probeReport.hostResetSeen) {
    snprintf(line, sizeof(line), "PORT OPENED %lums AFTER POWER-UP  BOOT %lu",
             static_cast<unsigned long>(probeReport.resetAfterMs),
             static_cast<unsigned long>(probeReport.bootCount));
    printClipped(5, y, line, 52, COL_RED);
  } else if (probeReport.burstPeriodMs > 0) {
    snprintf(line, sizeof(line), "BURSTS EVERY %lums   %u%% PRINTABLE",
             static_cast<unsigned long>(probeReport.burstPeriodMs),
             probeReport.printablePercent);
    printClipped(5, y, line, 52, COL_PALE);
  } else {
    snprintf(line, sizeof(line), "QUIET %lus   %u%% PRINTABLE   %u%% NULL",
             static_cast<unsigned long>(probeReport.quietMs / 1000),
             probeReport.printablePercent, probeReport.nullPercent);
    printClipped(5, y, line, 52, COL_MUTED);
  }
  y += 13;

  // 3. Ranked identification, each with a confidence bar.
  if (probeReport.guessCount == 0) {
    printClipped(5, y, "nothing to identify yet", 52, COL_GRID);
    y += 12;
  }
  for (int i = 0; i < probeReport.guessCount; ++i) {
    const ProbeGuess& guess = probeReport.guesses[i];
    uint16_t hue = i == 0 ? COL_YELLOW : shade(COL_YELLOW, 3, 5);
    printClipped(5, y, guess.name, 34, i == 0 ? COL_PALE : COL_MUTED);
    char percent[8];
    snprintf(percent, sizeof(percent), "%u%%", guess.confidence);
    printClipped(SCREEN_W - 5 - static_cast<int>(strlen(percent)) * CHAR_W, y, percent, 6, hue);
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
  lcd.drawFastHLine(4, y, SCREEN_W - 8, shade(COL_YELLOW, 1, 3));
  y += 3;
  if (count == 0) {
    printClipped(7, y, "no bytes captured", 52, COL_GRID);
  }
  for (int r = 0; r < count && y < CONTENT_BOTTOM - 8; ++r) {
    printClipped(7, y, rows[r], 52, hexMode ? COL_CYAN : COL_PALE);
    y += 9;
  }
  drawNav();
}

// A one-line overlay for the blocking actions, so a second of autobaud
// sampling does not look like a hung panel.
}  // namespace

// ---------------------------------------------------------------- interface

void uiBegin() {
  lcd.setTextWrap(false);
  lcd.fillScreen(COL_BLACK);
}

// True once the panel has waited long enough with no host to be worth
// offering the probe. The dashboard turns its subtitle into that offer, and
// main.cpp turns the same strip into a touch target.
bool uiProbeOffered() {
  if (displayed().host.valid || hostLink.snapshots > 0) return false;
  return millis() > PROBE_OFFER_MS;
}

void uiProbeBusy(const char* message) {
  lcd.startWrite();
  slab(0, SUBTITLE_Y - 2, SCREEN_W, 12, nullptr, COL_YELLOW);
  tracked(5, SUBTITLE_Y, message, COL_BLACK, 1, 38);
  lcd.endWrite();
}

int uiNavLabels(const char* labels[4], uint16_t colours[4]) {
  labels[0] = labels[1] = labels[2] = labels[3] = nullptr;
  colours[0] = colours[1] = colours[2] = colours[3] = COL_PALE;
  switch (view) {
    case View::DASHBOARD:
      labels[0] = "DEV";  colours[0] = COL_CYAN;
      labels[1] = "DGN";  colours[1] = COL_MAGENTA;
      labels[2] = "CYD";  colours[2] = COL_BLUE;
      labels[3] = "CMD";  colours[3] = COL_GREEN;
      return 4;
    case View::DETAIL:
      labels[0] = "BACK"; colours[0] = COL_AMBER;
      labels[1] = "PREV";
      labels[2] = "NEXT";
      if (reviewingHistory) { labels[3] = "LIVE"; colours[3] = COL_GREEN; }
      return 4;
    case View::DEVICE_GROUPS_VIEW:
    case View::DEVICE_LIST:
      labels[0] = "BACK";   colours[0] = COL_CYAN;
      labels[1] = "UP";
      labels[2] = "DOWN";
      labels[3] = "RESCAN"; colours[3] = COL_AMBER;
      return 4;
    case View::DIAGNOSTICS:
      labels[0] = "BACK"; colours[0] = COL_MAGENTA;
      labels[1] = "UP";
      labels[2] = "DOWN";
      labels[3] = problemsOnly ? "ALL" : "ISSUES";
      colours[3] = COL_AMBER;
      return 4;
    case View::SELF:
      labels[0] = "BACK"; colours[0] = COL_BLUE;
      labels[1] = "SCAN"; colours[1] = COL_AMBER;
      labels[2] = "RFRSH";
      labels[3] = "DIAG"; colours[3] = COL_GREEN;
      return 4;
    case View::HISTORY:
      labels[0] = "BACK"; colours[0] = COL_BLUE;
      labels[1] = "UP";
      labels[2] = "DOWN";
      if (reviewingHistory) { labels[3] = "LIVE"; colours[3] = COL_GREEN; }
      return 4;
    case View::MENU:
    case View::EVENTS:
      labels[0] = "BACK"; colours[0] = COL_GREEN;
      return 4;
    case View::SETTINGS:
      labels[0] = "BACK"; colours[0] = COL_CYAN;
      labels[1] = "WI-FI"; colours[1] = COL_AMBER;
      labels[2] = "LOOKUP"; colours[2] = COL_CYAN;
      return 4;
    case View::PROBE:
      labels[0] = "BACK"; colours[0] = COL_YELLOW;
      labels[1] = "BAUD"; colours[1] = COL_CYAN;
      // POKE writes bytes into a system we have not identified, so it is a
      // button and never automatic.
      labels[2] = "POKE"; colours[2] = COL_AMBER;
      labels[3] = "SAVE"; colours[3] = COL_GREEN;
      return 4;
    default:
      return 0;
  }
}

void uiRender() {
  lcd.startWrite();
  lcd.fillScreen(COL_BLACK);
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
    default: break;
  }
  lcd.endWrite();
}

void uiRefreshValues() {
  lcd.startWrite();
  if (view == View::DASHBOARD) refreshDashboard();
  else if (view == View::DETAIL) refreshDetail();
  lcd.endWrite();
}

// The boot screen sets the type for everything that follows: a black field, a
// tracked title, one solid bar of orange, and a segmented progress meter.
void uiBoot(const char* phase, int percent) {
  lcd.startWrite();
  lcd.fillScreen(COL_BLACK);
  slab(0, 44, SCREEN_W, 22, nullptr, COL_AMBER);
  tracked(14, 51, "SYSTEM INSPECTOR", COL_BLACK, 1, 20);
  tracked(14, 76, "HOST AND PERIPHERAL DIAGNOSTICS", COL_MUTED, 1, 36);

  brackets(14, 100, SCREEN_W - 28, 46, shade(COL_AMBER, 3, 5), 8);
  tracked(22, 110, phase, COL_PALE, 1, 34);
  int clamped = percent < 0 ? 0 : percent > 100 ? 100 : percent;
  segments(22, 124, SCREEN_W - 44, 12, clamped / 100.0f, COL_AMBER, 20);

  char line[48];
  snprintf(line, sizeof(line), "%s REV%u / %u MHZ", selfReport.chip,
           static_cast<unsigned>(selfReport.revision),
           static_cast<unsigned>(selfReport.cpuMHz));
  tracked(14, 162, line, COL_GRID, 1, 36);
  lcd.endWrite();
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

int uiTileHit(int x, int y) {
  for (int i = 0; i < 6; ++i) {
    int tx, ty;
    tileBounds(i, tx, ty);
    if (x >= tx && x < tx + TILE_W && y >= ty && y < ty + TILE_H) return i;
  }
  return -1;
}

int uiListTop() {
  // The diagnostics screen spends its first band on the verdict bar.
  if (view == View::DIAGNOSTICS) return CONTENT_Y + 16;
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
Metric uiTileMetric(int index) {
  if (index < 0 || index >= 6) return Metric::CPU;
  return kTileMetric[index];
}
