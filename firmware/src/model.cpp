#include "model.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

void Series::clear() {
  head_ = 0;
  count_ = 0;
  for (int i = 0; i < HISTORY_POINTS; ++i) samples_[i] = NAN;
}

void Series::push(float value) {
  samples_[head_] = value;
  head_ = static_cast<uint16_t>((head_ + 1) % HISTORY_POINTS);
  if (count_ < HISTORY_POINTS) ++count_;
}

float Series::at(int index) const {
  if (index < 0 || index >= count_) return NAN;
  // Oldest sample sits just after the write head once the ring has wrapped.
  int start = (count_ == HISTORY_POINTS) ? head_ : 0;
  return samples_[(start + index) % HISTORY_POINTS];
}

float Series::newest() const {
  if (count_ == 0) return NAN;
  return samples_[(head_ + HISTORY_POINTS - 1) % HISTORY_POINTS];
}

bool Series::stats(float& low, float& average, float& high) const {
  low = INFINITY;
  high = -INFINITY;
  float total = 0.0f;
  int valid = 0;
  for (int i = 0; i < count_; ++i) {
    float value = at(i);
    if (isnan(value)) continue;
    if (value < low) low = value;
    if (value > high) high = value;
    total += value;
    ++valid;
  }
  if (valid == 0) {
    low = average = high = NAN;
    return false;
  }
  average = total / static_cast<float>(valid);
  return true;
}

DeviceStatus deviceStatusFrom(const char* text) {
  if (text == nullptr) return DeviceStatus::UNKNOWN;
  if (!strcmp(text, "ok")) return DeviceStatus::OK;
  if (!strcmp(text, "warn")) return DeviceStatus::WARN;
  if (!strcmp(text, "error")) return DeviceStatus::ERROR;
  if (!strcmp(text, "off")) return DeviceStatus::OFF;
  return DeviceStatus::UNKNOWN;
}

CheckStatus checkStatusFrom(const char* text) {
  if (text == nullptr) return CheckStatus::INFO;
  if (!strcmp(text, "pass")) return CheckStatus::PASS;
  if (!strcmp(text, "warn")) return CheckStatus::WARN;
  if (!strcmp(text, "fail")) return CheckStatus::FAIL;
  if (!strcmp(text, "skip")) return CheckStatus::SKIP;
  return CheckStatus::INFO;
}

const char* checkStatusLabel(CheckStatus status) {
  switch (status) {
    case CheckStatus::PASS: return "PASS";
    case CheckStatus::WARN: return "WARN";
    case CheckStatus::FAIL: return "FAIL";
    case CheckStatus::SKIP: return "SKIP";
    default: return "INFO";
  }
}

// The ladder is pale -> amber -> red: a thing that is fine is quiet, a thing
// that wants attention is the instrument's own hue, a thing that has failed
// is the only other colour on the panel. A list of healthy devices should not
// light up, which is what a green chip on every row used to do.
uint16_t deviceStatusColour(DeviceStatus status) {
  switch (status) {
    case DeviceStatus::OK: return COL_PALE;
    case DeviceStatus::WARN: return COL_AMBER;
    case DeviceStatus::ERROR: return COL_RED;
    case DeviceStatus::OFF: return COL_GRID;
    default: return COL_PALE;
  }
}

uint16_t checkStatusColour(CheckStatus status) {
  switch (status) {
    case CheckStatus::PASS: return COL_PALE;
    case CheckStatus::WARN: return COL_AMBER;
    case CheckStatus::FAIL: return COL_RED;
    case CheckStatus::SKIP: return COL_GRID;
    default: return COL_PALE;
  }
}

const char* metricLabel(Metric metric) {
  switch (metric) {
    case Metric::CPU: return "CPU LOAD";
    case Metric::MEMORY: return "MEMORY";
    case Metric::DISK: return "DISK USED";
    case Metric::TEMPERATURE: return "CPU TEMP";
    case Metric::NETWORK: return "NETWORK";
    case Metric::DISK_IO: return "DISK I/O";
    case Metric::BATTERY: return "BATTERY";
    default: return "METRIC";
  }
}

const char* metricUnit(Metric metric) {
  switch (metric) {
    case Metric::CPU:
    case Metric::MEMORY:
    case Metric::DISK:
    case Metric::BATTERY: return "%";
    case Metric::TEMPERATURE: return "C";
    case Metric::NETWORK:
    case Metric::DISK_IO: return "MB/s";
    default: return "";
  }
}

float metricMaximum(Metric metric) {
  switch (metric) {
    case Metric::TEMPERATURE: return 95.0f;
    case Metric::NETWORK:
    case Metric::DISK_IO: return 20.0f * 1024.0f * 1024.0f;
    default: return 100.0f;
  }
}

// Percent-of-capacity metrics have a real ceiling. Throughput does not: a
// link has no "full", and the 20 MB/s guessed for one drew every trace as a
// flat line along the bottom of its tile on any machine that was not
// saturating its interface -- which is every machine, nearly all the time.
bool metricHasCeiling(Metric metric) {
  return metric != Metric::NETWORK && metric != Metric::DISK_IO;
}

// What a meter and trace are drawn against. A fixed ceiling where one exists,
// otherwise the tallest sample in the window, floored at 256 KB/s so an idle
// link does not amplify its own noise into a mountain range.
float metricScale(Metric metric, const Series& series, float value) {
  if (metricHasCeiling(metric)) return metricMaximum(metric);
  float low, average, high;
  float peak = series.stats(low, average, high) ? high : 0.0f;
  if (!isnan(value) && value > peak) peak = value;
  const float quiet = 256.0f * 1024.0f;
  return peak > quiet ? peak : quiet;
}

float metricValue(const Metrics& metrics, Metric metric) {
  switch (metric) {
    case Metric::CPU: return metrics.cpu;
    case Metric::MEMORY: return metrics.memory;
    case Metric::DISK: return metrics.disk;
    case Metric::TEMPERATURE: return metrics.temperature;
    case Metric::NETWORK: return metrics.network;
    case Metric::DISK_IO: return metrics.diskIo;
    case Metric::BATTERY: return metrics.battery;
    default: return NAN;
  }
}

float safeRatio(float value, float maximum) {
  if (isnan(value) || maximum <= 0.0f) return NAN;
  float ratio = value / maximum;
  if (ratio < 0.0f) return 0.0f;
  if (ratio > 1.0f) return 1.0f;
  return ratio;
}

// Two hues, three readable states. Amber is the instrument working; red is
// the only colour that means a fault. The difference between calm and caution
// is carried by meterLevel(), which fills the tile rather than recolouring it.
uint16_t meterColour(float ratio) {
  if (isnan(ratio)) return COL_DIM;
  // The card colour of this level: cool while all is well, amber at caution,
  // brick at critical. Red is the one warm hue on the panel, which is why it
  // reads when it arrives.
  if (ratio < LEVEL_CAUTION) return COL_BLUE;
  return ratio < LEVEL_CRITICAL ? COL_AMBER : COL_BRICK;
}

Level meterLevel(float ratio) {
  if (isnan(ratio)) return Level::UNKNOWN;
  if (ratio < LEVEL_CAUTION) return Level::CALM;
  if (ratio < LEVEL_CRITICAL) return Level::CAUTION;
  return Level::CRITICAL;
}

void setField(char* destination, size_t size, const char* src) {
  if (destination == nullptr || size == 0) return;
  if (src == nullptr) {
    destination[0] = '\0';
    return;
  }
  strncpy(destination, src, size - 1);
  destination[size - 1] = '\0';
}

void formatBytes(char* out, size_t size, float bytes) {
  if (out == nullptr || size == 0) return;
  if (isnan(bytes) || bytes < 0.0f) {
    snprintf(out, size, "-");
    return;
  }
  static const char* units[] = {"B", "K", "M", "G", "T"};
  int unit = 0;
  float value = bytes;
  while (value >= 1024.0f && unit < 4) {
    value /= 1024.0f;
    ++unit;
  }
  if (unit == 0 || value >= 100.0f) snprintf(out, size, "%.0f%s", value, units[unit]);
  else snprintf(out, size, "%.1f%s", value, units[unit]);
}

void formatDuration(char* out, size_t size, uint32_t seconds) {
  if (out == nullptr || size == 0) return;
  uint32_t days = seconds / 86400;
  uint32_t hours = (seconds % 86400) / 3600;
  uint32_t minutes = (seconds % 3600) / 60;
  if (days > 0) snprintf(out, size, "%ud %uh", days, hours);
  else if (hours > 0) snprintf(out, size, "%uh %um", hours, minutes);
  else snprintf(out, size, "%um", minutes);
}
