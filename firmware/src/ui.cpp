#include "ui.h"

#include <WiFi.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "display.h"
#include "protocol.h"
#include "selftest.h"
#include "wifi_portal.h"

namespace {

constexpr int CHAR_W = 6;   // default LovyanGFX font, size 1
constexpr int CHAR_H = 8;
constexpr int NAV_COUNT = 4;
constexpr int NAV_GAP = 3;
constexpr int NAV_W = (SCREEN_W - NAV_GAP * (NAV_COUNT + 1)) / NAV_COUNT;

int scrollOffset = 0;
bool problemsOnly = false;

int navX(int index) { return NAV_GAP + index * (NAV_W + NAV_GAP); }

void printClipped(int x, int y, const char* text, int maxChars, uint16_t colour,
                  uint8_t size = 1, uint16_t background = COL_BLACK) {
  if (text == nullptr) return;
  lcd.setTextSize(size);
  lcd.setTextColor(colour, background);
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

void button(int x, int y, int w, int h, const char* text, uint16_t colour) {
  lcd.drawRoundRect(x, y, w, h, 4, colour);
  if (text == nullptr) return;
  int width = static_cast<int>(strlen(text)) * CHAR_W;
  int textX = x + (w - width) / 2;
  if (textX < x + 2) textX = x + 2;
  printClipped(textX, y + (h - CHAR_H) / 2, text, (w - 4) / CHAR_W, colour);
}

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

void drawHeader(const char* title, const char* subtitle) {
  lcd.fillRect(0, 0, SCREEN_W, HEADER_H, COL_BLACK);
  printClipped(6, 4, title, 22, COL_GREEN, 2);
  // Link chip, right aligned. Shown on every screen: the operator should never
  // have to guess whether the numbers on screen are still arriving.
  const char* state = reviewingHistory ? "SAVED" : linkLabel();
  uint16_t colour = reviewingHistory ? COL_CYAN : linkColour();
  int width = static_cast<int>(strlen(state)) * CHAR_W + 8;
  lcd.drawRoundRect(SCREEN_W - width - 4, 4, width, 13, 3, colour);
  printClipped(SCREEN_W - width, 7, state, 8, colour);
  if (subtitle != nullptr) printClipped(6, 22, subtitle, 50, COL_PALE);
  lcd.drawFastHLine(0, HEADER_H, SCREEN_W, COL_GRID);
}

void drawNav() {
  const char* labels[NAV_COUNT] = {nullptr, nullptr, nullptr, nullptr};
  uint16_t colours[NAV_COUNT] = {COL_PALE, COL_PALE, COL_PALE, COL_PALE};
  uiNavLabels(labels, colours);
  lcd.fillRect(0, NAV_Y - 2, SCREEN_W, SCREEN_H - NAV_Y + 2, COL_BLACK);
  for (int i = 0; i < NAV_COUNT; ++i) {
    if (labels[i] == nullptr) continue;
    button(navX(i), NAV_Y, NAV_W, NAV_H, labels[i], colours[i]);
  }
}

void pixelMeter(int x, int y, int width, int height, float ratio) {
  constexpr int ROWS = 6;
  constexpr int COLS = 16;
  int cellW = (width - COLS) / COLS;
  int cellH = (height - ROWS) / ROWS;
  if (cellW < 1) cellW = 1;
  if (cellH < 1) cellH = 1;
  int active = isnan(ratio) ? 0 : static_cast<int>(lroundf(ratio * ROWS * COLS));
  if (active < 0) active = 0;
  if (active > ROWS * COLS) active = ROWS * COLS;
  for (int row = ROWS - 1; row >= 0; --row) {
    for (int col = 0; col < COLS; ++col) {
      int index = (ROWS - 1 - row) * COLS + col;
      uint16_t colour = index < active
                            ? meterColour(static_cast<float>(index + 1) / (ROWS * COLS))
                            : COL_DIM;
      lcd.fillRect(x + col * (cellW + 1), y + row * (cellH + 1), cellW, cellH, colour);
    }
  }
}

void drawTrace(int x, int y, int width, int height, const Series& series, float maximum, bool grid) {
  lcd.fillRect(x, y, width, height, COL_BLACK);
  if (grid) {
    for (int row = 0; row <= 4; ++row) lcd.drawFastHLine(x, y + row * height / 4, width, COL_GRID);
    for (int col = 0; col <= 6; ++col) lcd.drawFastVLine(x + col * width / 6, y, height, COL_GRID);
  }
  int previousX = -1;
  int previousY = -1;
  for (int i = 0; i < HISTORY_POINTS; ++i) {
    float value = series.at(i);
    if (isnan(value)) {
      previousX = -1;
      continue;
    }
    float ratio = safeRatio(value, maximum);
    int px = x + i * (width - 2) / (HISTORY_POINTS - 1);
    int py = y + height - 2 - static_cast<int>(ratio * (height - 3));
    uint16_t colour = meterColour(ratio);
    if (previousX >= 0) lcd.drawLine(previousX, previousY, px, py, colour);
    lcd.fillRect(px, py - 1, 2, 2, colour);
    previousX = px;
    previousY = py;
  }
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
    snprintf(out, size, megabytes < 10.0f ? "%.1f%s" : "%.0f%s", megabytes, metricUnit(metric));
    return;
  }
  snprintf(out, size, value < 10.0f ? "%.1f%s" : "%.0f%s", value, metricUnit(metric));
}

// ---------------------------------------------------------------- dashboard

constexpr int TILE_W = 100;
constexpr int TILE_H = 76;
constexpr int TILE_X[3] = {4, 110, 216};
constexpr int TILE_Y[2] = {46, 128};
const Metric kTileMetric[6] = {Metric::CPU,     Metric::MEMORY,  Metric::DISK,
                               Metric::NETWORK, Metric::DISK_IO, Metric::TEMPERATURE};

void tileBounds(int index, int& x, int& y) {
  x = TILE_X[index % 3];
  y = TILE_Y[index / 3];
}

void drawTileFrame(int index) {
  int x, y;
  tileBounds(index, x, y);
  Metric metric = kTileMetric[index];
  lcd.drawRoundRect(x, y, TILE_W, TILE_H, 5, COL_GRID);
  printClipped(x + 5, y + 5, metricLabel(metric), 15, COL_PALE);
}

void drawTileValues(int index) {
  int x, y;
  tileBounds(index, x, y);
  Metric metric = kTileMetric[index];
  const Context& context = displayed();
  float value = metricValue(context.metrics, metric);
  float ratio = safeRatio(value, metricMaximum(metric));

  char text[16];
  metricText(text, sizeof(text), context.metrics, metric);
  lcd.fillRect(x + 4, y + 16, TILE_W - 8, 16, COL_BLACK);
  printClipped(x + 5, y + 17, text, TILE_W - 10, meterColour(ratio), 2);
  pixelMeter(x + 5, y + 36, TILE_W - 10, 12, ratio);
  drawTrace(x + 5, y + 52, TILE_W - 10, 20, context.series[static_cast<int>(metric)],
            metricMaximum(metric), false);
}

void dashboardSubtitle(char* out, size_t size) {
  const Context& context = displayed();
  const HostInfo& host = context.host;
  if (!host.valid) {
    snprintf(out, size, "no host yet - start the agent");
    return;
  }
  if (context.healthCount > 0) {
    snprintf(out, size, "%s", context.health[0]);
    return;
  }
  if (host.model[0] != '\0') snprintf(out, size, "%s - %s", host.name, host.model);
  else snprintf(out, size, "%s", host.name);
}

void renderDashboard() {
  char subtitle[96];
  dashboardSubtitle(subtitle, sizeof(subtitle));
  const Context& context = displayed();
  drawHeader("SYSTEM INSPECTOR", subtitle);
  // Health lines are warnings from the host; colour them, not the host name.
  if (context.healthCount > 0) printClipped(6, 22, subtitle, 50, COL_AMBER);
  for (int i = 0; i < 6; ++i) {
    drawTileFrame(i);
    drawTileValues(i);
  }
  int devices = totalDevices(context);
  const Diagnostics& diagnostics = context.diagnostics;
  char footer[52];
  if (diagnostics.valid) {
    snprintf(footer, sizeof(footer), "%d devices | %u warn %u fail", devices,
             static_cast<unsigned>(diagnostics.warned), static_cast<unsigned>(diagnostics.failed));
  } else if (devices > 0) {
    snprintf(footer, sizeof(footer), "%d devices | scanning...", devices);
  } else {
    snprintf(footer, sizeof(footer), "waiting for inventory");
  }
  uint16_t colour = diagnostics.failed > 0 ? COL_RED
                    : diagnostics.warned > 0 ? COL_AMBER
                                             : COL_PALE;
  lcd.fillRect(0, 207, SCREEN_W, CHAR_H, COL_BLACK);
  printClipped(6, 207, footer, 52, colour);
  drawNav();
}

void refreshDashboard() {
  for (int i = 0; i < 6; ++i) drawTileValues(i);
  char subtitle[96];
  dashboardSubtitle(subtitle, sizeof(subtitle));
  lcd.fillRect(0, 21, SCREEN_W - 70, 10, COL_BLACK);
  printClipped(6, 22, subtitle, 40, displayed().healthCount > 0 ? COL_AMBER : COL_PALE);
  // The link chip changes without any record arriving, so repaint it too.
  const char* state = reviewingHistory ? "SAVED" : linkLabel();
  uint16_t colour = reviewingHistory ? COL_CYAN : linkColour();
  int width = static_cast<int>(strlen(state)) * CHAR_W + 8;
  lcd.fillRect(SCREEN_W - width - 5, 3, width + 5, 15, COL_BLACK);
  lcd.drawRoundRect(SCREEN_W - width - 4, 4, width, 13, 3, colour);
  printClipped(SCREEN_W - width, 7, state, 8, colour);
}

// ------------------------------------------------------------------- detail

void renderDetail() {
  const Context& context = displayed();
  drawHeader(metricLabel(selectedMetric), context.host.valid ? context.host.name : "no host");
  float maximum = metricMaximum(selectedMetric);
  const Series& series = context.series[static_cast<int>(selectedMetric)];

  char text[16];
  metricText(text, sizeof(text), context.metrics, selectedMetric);
  printClipped(8, 42, text, 90, meterColour(safeRatio(metricValue(context.metrics, selectedMetric), maximum)), 3);
  pixelMeter(180, 42, 134, 30, safeRatio(metricValue(context.metrics, selectedMetric), maximum));
  drawTrace(10, 84, 300, 86, series, maximum, true);

  float low, average, high;
  char line[64];
  if (series.stats(low, average, high)) {
    snprintf(line, sizeof(line), "LOW %.1f   AVG %.1f   HIGH %.1f", low, average, high);
  } else {
    snprintf(line, sizeof(line), "NO SAMPLES YET");
  }
  printClipped(10, 176, line, 52, COL_PALE);

  const Metrics& metrics = context.metrics;
  char rxBuffer[12];
  char txBuffer[12];
  line[0] = '\0';
  switch (selectedMetric) {
    case Metric::NETWORK:
      formatBytes(rxBuffer, sizeof(rxBuffer), metrics.rx);
      formatBytes(txBuffer, sizeof(txBuffer), metrics.tx);
      snprintf(line, sizeof(line), "RX %s/s    TX %s/s", rxBuffer, txBuffer);
      break;
    case Metric::DISK_IO:
      formatBytes(rxBuffer, sizeof(rxBuffer), metrics.diskRead);
      formatBytes(txBuffer, sizeof(txBuffer), metrics.diskWrite);
      snprintf(line, sizeof(line), "READ %s/s  WRITE %s/s", rxBuffer, txBuffer);
      break;
    case Metric::MEMORY:
      formatBytes(rxBuffer, sizeof(rxBuffer), metrics.memUsed);
      formatBytes(txBuffer, sizeof(txBuffer), metrics.memTotal);
      snprintf(line, sizeof(line), "%s of %s   SWAP %.0f%%", rxBuffer, txBuffer,
               isnan(metrics.swap) ? 0.0f : metrics.swap);
      break;
    case Metric::DISK:
      formatBytes(rxBuffer, sizeof(rxBuffer), metrics.diskUsed);
      formatBytes(txBuffer, sizeof(txBuffer), metrics.diskTotal);
      snprintf(line, sizeof(line), "%s of %s used", rxBuffer, txBuffer);
      break;
    case Metric::CPU:
      if (!isnan(metrics.load) || !isnan(metrics.freq)) {
        snprintf(line, sizeof(line), "LOAD %.2f   %.0f MHz   %ld procs",
                 isnan(metrics.load) ? 0.0f : metrics.load,
                 isnan(metrics.freq) ? 0.0f : metrics.freq,
                 static_cast<long>(metrics.processes));
      }
      break;
    case Metric::BATTERY:
      snprintf(line, sizeof(line), "%s", metrics.batteryPlugged ? "ON AC / CHARGING" : "ON BATTERY");
      break;
    default:
      break;
  }
  if (line[0] != '\0') printClipped(10, 190, line, 52, COL_CYAN);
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
    else if (worst == DeviceStatus::UNKNOWN && status == DeviceStatus::OK) worst = DeviceStatus::OK;
  }
  return worst;
}

void renderDeviceGroups() {
  const Context& context = displayed();
  char subtitle[52];
  snprintf(subtitle, sizeof(subtitle), "%d devices in %d categories", totalDevices(context),
           populatedGroupCount(context));
  drawHeader("CONNECTED", subtitle);

  int indices[DEVICE_GROUPS];
  int available = 0;
  for (int i = 0; i < DEVICE_GROUPS; ++i) {
    if (context.groups[i].count > 0) indices[available++] = i;
  }
  int rows = uiRowsPerPage(ROW_H);
  if (available == 0) {
    printClipped(8, 44, "No inventory yet. Tap RESCAN to ask the host.", 52, COL_AMBER);
    drawNav();
    return;
  }
  for (int row = 0; row < rows; ++row) {
    int item = scrollOffset + row;
    if (item >= available) break;
    const DeviceGroup& group = context.groups[indices[item]];
    int y = HEADER_H + 6 + row * ROW_H;
    lcd.drawRoundRect(4, y, SCREEN_W - 8, ROW_H - 4, 3, COL_GRID);
    lcd.fillRect(9, y + 6, 6, 6, deviceStatusColour(worstStatus(group)));
    printClipped(20, y + 6, group.title, 36, COL_PALE);
    char count[12];
    snprintf(count, sizeof(count), "%u", static_cast<unsigned>(group.count));
    printClipped(SCREEN_W - 14 - static_cast<int>(strlen(count)) * CHAR_W, y + 6, count, 6, COL_CYAN);
  }
  char footer[40];
  snprintf(footer, sizeof(footer), "%d-%d of %d", scrollOffset + 1,
           min(scrollOffset + rows, available), available);
  printClipped(6, 208, footer, 30, COL_MUTED);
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
    snprintf(subtitle, sizeof(subtitle), "%u shown, %u more on the host",
             static_cast<unsigned>(group.count), static_cast<unsigned>(group.overflow));
  } else {
    snprintf(subtitle, sizeof(subtitle), "%u device(s)", static_cast<unsigned>(group.count));
  }
  drawHeader(group.title, subtitle);

  constexpr int DEVICE_ROW_H = 28;
  int rows = (NAV_Y - 8 - (HEADER_H + 6)) / DEVICE_ROW_H;
  for (int row = 0; row < rows; ++row) {
    int item = scrollOffset + row;
    if (item >= group.count) break;
    const Device& device = group.items[item];
    int y = HEADER_H + 6 + row * DEVICE_ROW_H;
    lcd.fillRect(4, y, 3, DEVICE_ROW_H - 6, deviceStatusColour(device.status));
    printClipped(12, y + 1, device.name, 51, COL_PALE);
    printClipped(12, y + 12, device.detail, 51, COL_MUTED);
  }
  char footer[40];
  snprintf(footer, sizeof(footer), "%d-%d of %u", scrollOffset + 1,
           min(scrollOffset + rows, static_cast<int>(group.count)),
           static_cast<unsigned>(group.count));
  printClipped(6, 208, footer, 30, COL_MUTED);
  drawNav();
}

// -------------------------------------------------------------- diagnostics

int visibleChecks(const Diagnostics& diagnostics, int indices[MAX_CHECKS]) {
  int count = 0;
  for (int i = 0; i < diagnostics.count; ++i) {
    CheckStatus status = diagnostics.items[i].status;
    if (problemsOnly && status != CheckStatus::WARN && status != CheckStatus::FAIL) continue;
    indices[count++] = i;
  }
  return count;
}

void renderDiagnostics() {
  const Context& context = displayed();
  const Diagnostics& diagnostics = context.diagnostics;
  char subtitle[52];
  if (!diagnostics.valid) {
    snprintf(subtitle, sizeof(subtitle), "no sweep yet");
  } else {
    snprintf(subtitle, sizeof(subtitle), "%s  score %d  %u pass %u warn %u fail",
             diagnostics.verdict, diagnostics.score, static_cast<unsigned>(diagnostics.passed),
             static_cast<unsigned>(diagnostics.warned), static_cast<unsigned>(diagnostics.failed));
  }
  drawHeader("DIAGNOSTIC", subtitle);
  uint16_t verdictColour = diagnostics.failed > 0 ? COL_RED
                           : diagnostics.warned > 0 ? COL_AMBER
                                                    : COL_GREEN;
  if (diagnostics.valid) printClipped(6, 22, subtitle, 50, verdictColour);

  if (!diagnostics.valid) {
    printClipped(8, 44, "No diagnostic yet. Tap RUN to sweep the host.", 52, COL_AMBER);
    drawNav();
    return;
  }

  int indices[MAX_CHECKS];
  int available = visibleChecks(diagnostics, indices);
  constexpr int CHECK_ROW_H = 28;
  int rows = (NAV_Y - 8 - (HEADER_H + 6)) / CHECK_ROW_H;
  if (available == 0) {
    printClipped(8, 44, "Nothing to worry about in this sweep.", 52, COL_GREEN);
    drawNav();
    return;
  }
  for (int row = 0; row < rows; ++row) {
    int item = scrollOffset + row;
    if (item >= available) break;
    const Check& entry = diagnostics.items[indices[item]];
    int y = HEADER_H + 6 + row * CHECK_ROW_H;
    uint16_t colour = checkStatusColour(entry.status);
    lcd.drawRoundRect(4, y, 30, 11, 2, colour);
    printClipped(7, y + 2, checkStatusLabel(entry.status), 8, colour);
    printClipped(40, y + 2, entry.title, 46, COL_PALE);
    printClipped(40, y + 14, entry.detail, 46, COL_MUTED);
  }
  char footer[56];
  snprintf(footer, sizeof(footer), "%d-%d of %d%s", scrollOffset + 1,
           min(scrollOffset + rows, available), available, problemsOnly ? " (problems)" : "");
  printClipped(6, 208, footer, 40, COL_MUTED);
  drawNav();
}

// --------------------------------------------------------------------- self

void renderSelf() {
  refreshSelfReport();
  char subtitle[72];
  snprintf(subtitle, sizeof(subtitle), "%s rev%u  %u cores  %u MHz", selfReport.chip,
           static_cast<unsigned>(selfReport.revision), static_cast<unsigned>(selfReport.cores),
           static_cast<unsigned>(selfReport.cpuMHz));
  drawHeader("THIS CYD", subtitle);

  int y = HEADER_H + 5;
  char line[80];
  char a[12];
  char b[12];

  formatBytes(a, sizeof(a), static_cast<float>(selfReport.flashBytes));
  formatBytes(b, sizeof(b), static_cast<float>(selfReport.psramBytes));
  snprintf(line, sizeof(line), "FLASH %s   PSRAM %s", a, selfReport.psramBytes ? b : "none");
  printClipped(8, y, line, 52, COL_PALE);
  y += 11;

  formatBytes(a, sizeof(a), static_cast<float>(selfReport.heapFree));
  formatBytes(b, sizeof(b), static_cast<float>(selfReport.heapTotal));
  char c[12];
  formatBytes(c, sizeof(c), static_cast<float>(selfReport.heapLargestBlock));
  snprintf(line, sizeof(line), "HEAP %s free of %s, block %s", a, b, c);
  printClipped(8, y, line, 52, selfReport.heapFree < 40000 ? COL_AMBER : COL_PALE);
  y += 11;

  formatBytes(a, sizeof(a), static_cast<float>(selfReport.sketchUsed));
  formatBytes(b, sizeof(b), static_cast<float>(selfReport.sketchFree));
  snprintf(line, sizeof(line), "SKETCH %s used, %s free", a, b);
  printClipped(8, y, line, 52, COL_PALE);
  y += 11;

  snprintf(line, sizeof(line), "MAC %s   SDK %s", selfReport.mac, selfReport.sdk);
  printClipped(8, y, line, 52, COL_MUTED);
  y += 11;

  snprintf(line, sizeof(line), "LAST RESET  %s", selfReport.resetReason);
  printClipped(8, y, line, 52, COL_MUTED);
  y += 13;

  if (selfReport.sdPresent) {
    formatBytes(a, sizeof(a), static_cast<float>(selfReport.sdBytes));
    formatBytes(b, sizeof(b), static_cast<float>(selfReport.sdUsedBytes));
    snprintf(line, sizeof(line), "microSD %s card %s, %s used", selfReport.sdType, a, b);
    printClipped(8, y, line, 52, COL_GREEN);
  } else {
    printClipped(8, y, "microSD  not present - logging disabled", 52, COL_AMBER);
  }
  y += 13;

  snprintf(line, sizeof(line), "LINK  %s  v%u  %lu snapshots", linkLabel(),
           static_cast<unsigned>(hostLink.protocolVersion), static_cast<unsigned long>(hostLink.snapshots));
  printClipped(8, y, line, 52, linkColour());
  y += 11;
  formatBytes(a, sizeof(a), static_cast<float>(hostLink.bytes));
  snprintf(line, sizeof(line), "      %lu lines, %lu bad, %s received",
           static_cast<unsigned long>(hostLink.lines), static_cast<unsigned long>(hostLink.parseErrors), a);
  printClipped(8, y, line, 52, COL_MUTED);
  y += 13;

  if (!selfReport.i2cScanned) {
    snprintf(line, sizeof(line), "I2C  tap SCAN to probe GPIO%d/%d", PIN_I2C_SDA, PIN_I2C_SCL);
    printClipped(8, y, line, 52, COL_CYAN);
  } else if (selfReport.i2cCount == 0) {
    snprintf(line, sizeof(line), "I2C  nothing answered on GPIO%d/%d", PIN_I2C_SDA, PIN_I2C_SCL);
    printClipped(8, y, line, 52, COL_MUTED);
  } else {
    snprintf(line, sizeof(line), "I2C  %u device(s) on GPIO%d/%d",
             static_cast<unsigned>(selfReport.i2cCount), PIN_I2C_SDA, PIN_I2C_SCL);
    printClipped(8, y, line, 52, COL_GREEN);
    y += 11;
    for (int i = 0; i < selfReport.i2cCount && i < 3; ++i) {
      snprintf(line, sizeof(line), "     0x%02X  %s", selfReport.i2c[i].address,
               selfReport.i2c[i].guess);
      printClipped(8, y, line, 52, COL_PALE);
      y += 10;
    }
  }
  drawNav();
}

// ------------------------------------------------------------------ history

void renderHistory() {
  drawHeader("SESSIONS", sdReady ? "tap a capture to replay it" : "no microSD card");
  if (!sdReady) {
    printClipped(8, 44, "Insert a FAT32 microSD card to retain sessions.", 52, COL_AMBER);
    drawNav();
    return;
  }
  if (sessionCount == 0) {
    printClipped(8, 44, "No saved sessions yet.", 52, COL_PALE);
    drawNav();
    return;
  }
  int rows = uiRowsPerPage(ROW_H);
  for (int row = 0; row < rows; ++row) {
    int item = scrollOffset + row;
    if (item >= sessionCount) break;
    int y = HEADER_H + 6 + row * ROW_H;
    lcd.drawRoundRect(4, y, SCREEN_W - 8, ROW_H - 4, 3, COL_GRID);
    printClipped(10, y + 6, sessionFiles[item], 50, COL_PALE);
  }
  char footer[40];
  snprintf(footer, sizeof(footer), "%d-%d of %d", scrollOffset + 1,
           min(scrollOffset + rows, sessionCount), sessionCount);
  printClipped(6, 208, footer, 30, COL_MUTED);
  drawNav();
}

// --------------------------------------------------------------------- menu

const char* kMenuRows[] = {
    "RESCAN CONNECTED DEVICES",
    "RUN FULL DIAGNOSTIC",
    "SESSION HISTORY",
    "WI-FI AND RESEARCH",
    "RECENT DEVICE CHANGES",
    "RETURN TO LIVE HOST",
};
constexpr int MENU_ROWS = sizeof(kMenuRows) / sizeof(kMenuRows[0]);

void renderMenu() {
  drawHeader("MENU", "ask the host for a fresh scan");
  for (int row = 0; row < MENU_ROWS; ++row) {
    int y = HEADER_H + 6 + row * ROW_H;
    bool enabled = true;
    if (row == 5) enabled = reviewingHistory;
    if (row <= 1) enabled = hostLink.state == LinkState::LIVE || hostLink.state == LinkState::STALE;
    lcd.drawRoundRect(4, y, SCREEN_W - 8, ROW_H - 4, 3, enabled ? COL_GRID : COL_DIM);
    printClipped(12, y + 6, kMenuRows[row], 50, enabled ? COL_PALE : COL_DIM);
  }
  // Recent hotplug notices, newest first, under the menu.
  if (eventCount > 0) {
    const DeviceEvent& latest = events[eventCount - 1];
    char line[64];
    snprintf(line, sizeof(line), "last change: %s %s", latest.attached ? "+" : "-", latest.name);
    printClipped(6, 206, line, 52, latest.attached ? COL_GREEN : COL_AMBER);
  }
  drawNav();
}

void renderEvents() {
  drawHeader("DEVICE CHANGES", "attach and detach notices");
  if (eventCount == 0) {
    printClipped(8, 44, "Nothing has been plugged or unplugged yet.", 52, COL_PALE);
    drawNav();
    return;
  }
  for (int i = 0; i < eventCount; ++i) {
    const DeviceEvent& entry = events[eventCount - 1 - i];
    int y = HEADER_H + 6 + i * 20;
    if (y > NAV_Y - 24) break;
    char line[72];
    snprintf(line, sizeof(line), "%s %s", entry.attached ? "+" : "-", entry.name);
    printClipped(8, y, line, 52, entry.attached ? COL_GREEN : COL_AMBER);
    printClipped(20, y + 9, entry.group, 40, COL_MUTED);
  }
  drawNav();
}

// ----------------------------------------------------------------- settings

void renderSettings() {
  drawHeader("WI-FI & RESEARCH", "credentials never leave this device");
  int y = HEADER_H + 10;
  char line[72];
  if (portalRunning()) {
    printClipped(8, y, "SETUP AP: CYD-INSPECTOR", 52, COL_AMBER);
    y += 12;
    printClipped(8, y, "Open http://192.168.4.1 on your phone", 52, COL_PALE);
  } else if (WiFi.status() == WL_CONNECTED) {
    snprintf(line, sizeof(line), "WI-FI: %s", WiFi.SSID().c_str());
    printClipped(8, y, line, 52, COL_GREEN);
    y += 12;
    snprintf(line, sizeof(line), "IP: %s", WiFi.localIP().toString().c_str());
    printClipped(8, y, line, 52, COL_PALE);
  } else {
    printClipped(8, y, "WI-FI: offline - logging still active", 52, COL_PALE);
  }
  y += 18;

  const HostInfo& host = displayed().host;
  snprintf(line, sizeof(line), "HOST MODEL: %s", host.model[0] ? host.model : "not supplied");
  printClipped(8, y, line, 52, COL_PALE);
  y += 14;
  printClipped(8, y, "LATEST RESEARCH:", 52, COL_AMBER);
  y += 12;

  // Wrap the lookup text at word boundaries across the remaining lines.
  const char* text = researchText();
  int limit = 52;
  while (*text != '\0' && y < NAV_Y - 14) {
    int length = static_cast<int>(strlen(text));
    int take = length < limit ? length : limit;
    if (take == limit) {
      int cut = take;
      while (cut > 16 && text[cut] != ' ') --cut;
      if (cut > 16) take = cut;
    }
    char chunk[56];
    int copy = take < static_cast<int>(sizeof(chunk)) - 1 ? take : static_cast<int>(sizeof(chunk)) - 1;
    memcpy(chunk, text, copy);
    chunk[copy] = '\0';
    printClipped(8, y, chunk, limit, COL_PALE);
    text += take;
    while (*text == ' ') ++text;
    y += 11;
  }
  drawNav();
}

}  // namespace

// ---------------------------------------------------------------- interface

void uiBegin() {
  lcd.setTextWrap(false);
  lcd.fillScreen(COL_BLACK);
}

int uiNavLabels(const char* labels[4], uint16_t colours[4]) {
  labels[0] = labels[1] = labels[2] = labels[3] = nullptr;
  colours[0] = colours[1] = colours[2] = colours[3] = COL_PALE;
  switch (view) {
    case View::DASHBOARD:
      labels[0] = "DEVICES"; colours[0] = COL_CYAN;
      labels[1] = "DIAG";    colours[1] = COL_AMBER;
      labels[2] = "SELF";    colours[2] = COL_PALE;
      labels[3] = "MENU";    colours[3] = COL_GREEN;
      return 4;
    case View::DETAIL:
      labels[0] = "BACK"; colours[0] = COL_CYAN;
      labels[1] = "PREV";
      labels[2] = "NEXT";
      if (reviewingHistory) { labels[3] = "LIVE"; colours[3] = COL_GREEN; }
      return 4;
    case View::DEVICE_GROUPS_VIEW:
      labels[0] = "BACK"; colours[0] = COL_CYAN;
      labels[1] = "UP";
      labels[2] = "DOWN";
      labels[3] = "RESCAN"; colours[3] = COL_AMBER;
      return 4;
    case View::DEVICE_LIST:
      labels[0] = "BACK"; colours[0] = COL_CYAN;
      labels[1] = "UP";
      labels[2] = "DOWN";
      labels[3] = "RESCAN"; colours[3] = COL_AMBER;
      return 4;
    case View::DIAGNOSTICS:
      labels[0] = "BACK"; colours[0] = COL_CYAN;
      labels[1] = "UP";
      labels[2] = "DOWN";
      labels[3] = problemsOnly ? "ALL" : "ISSUES"; colours[3] = COL_AMBER;
      return 4;
    case View::SELF:
      labels[0] = "BACK"; colours[0] = COL_CYAN;
      labels[1] = "I2C SCAN"; colours[1] = COL_AMBER;
      labels[2] = "REFRESH";
      labels[3] = "RUN DIAG"; colours[3] = COL_GREEN;
      return 4;
    case View::HISTORY:
      labels[0] = "BACK"; colours[0] = COL_CYAN;
      labels[1] = "UP";
      labels[2] = "DOWN";
      if (reviewingHistory) { labels[3] = "LIVE"; colours[3] = COL_GREEN; }
      return 4;
    case View::MENU:
    case View::EVENTS:
      labels[0] = "BACK"; colours[0] = COL_CYAN;
      return 4;
    case View::SETTINGS:
      labels[0] = "BACK"; colours[0] = COL_CYAN;
      labels[1] = "WI-FI"; colours[1] = COL_AMBER;
      labels[2] = "RESEARCH"; colours[2] = COL_CYAN;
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

void uiBoot(const char* phase, int percent) {
  lcd.startWrite();
  lcd.fillScreen(COL_BLACK);
  printClipped(26, 60, "SYSTEM INSPECTOR", 40, COL_GREEN, 2);
  printClipped(26, 84, "host and peripheral diagnostics", 48, COL_MUTED);
  printClipped(26, 108, phase, 48, COL_PALE);
  lcd.drawRoundRect(26, 130, 268, 14, 4, COL_PALE);
  int width = (percent < 0 ? 0 : percent > 100 ? 100 : percent) * 262 / 100;
  lcd.fillRoundRect(29, 133, width, 8, 3, COL_GREEN);
  char line[48];
  snprintf(line, sizeof(line), "%s rev%u  %u MHz", selfReport.chip,
           static_cast<unsigned>(selfReport.revision), static_cast<unsigned>(selfReport.cpuMHz));
  printClipped(26, 156, line, 48, COL_MUTED);
  lcd.endWrite();
}

int uiNavHit(int x, int y) {
  if (y < NAV_Y - 4 || y > NAV_Y + NAV_H + 2) return -1;
  for (int i = 0; i < NAV_COUNT; ++i) {
    int left = navX(i);
    if (x >= left - 2 && x <= left + NAV_W + 2) return i;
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

int uiRowsPerPage(int rowHeight) {
  if (rowHeight <= 0) return 0;
  return (NAV_Y - 8 - (HEADER_H + 6)) / rowHeight;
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
