#pragma once
#include <Arduino.h>

#include "config.h"

// ---------------------------------------------------------------------------
// All instrument state lives here. Nothing in this header draws or parses, so
// the rules about what counts as "stale", "worst status" or "newest sample"
// are stated exactly once.
// ---------------------------------------------------------------------------

enum class View : uint8_t {
  BOOT,
  DASHBOARD,
  DETAIL,
  DEVICE_GROUPS_VIEW,
  DEVICE_LIST,
  DIAGNOSTICS,
  SELF,
  HISTORY,
  MENU,
  EVENTS,
  SETTINGS,
  PROBE,
  SCHEMATIC,
  NETWORK,
  NET_DEVICE,
  INSTALL,
};

enum class Metric : uint8_t {
  CPU, MEMORY, DISK, TEMPERATURE, NETWORK, DISK_IO, BATTERY, COUNT
};

// Device row status, mirroring the agent's vocabulary.
enum class DeviceStatus : uint8_t { UNKNOWN, OK, WARN, ERROR, OFF };

// Diagnostic verdicts, mirroring the agent's vocabulary.
enum class CheckStatus : uint8_t { INFO, PASS, WARN, FAIL, SKIP };

DeviceStatus deviceStatusFrom(const char* text);
CheckStatus checkStatusFrom(const char* text);
const char* checkStatusLabel(CheckStatus status);
uint16_t deviceStatusColour(DeviceStatus status);
uint16_t checkStatusColour(CheckStatus status);

// ---------------------------------------------------------------------------
// Rolling sample history. A ring buffer, so replaying a long saved session
// costs one store per sample instead of shifting the whole window.
// ---------------------------------------------------------------------------
class Series {
 public:
  void clear();
  void push(float value);
  // Oldest sample first, so index 0 is the left edge of a trace.
  float at(int index) const;
  float newest() const;
  bool stats(float& low, float& average, float& high) const;

 private:
  float samples_[HISTORY_POINTS] = {};
  uint16_t head_ = 0;   // next write position
  uint16_t count_ = 0;  // valid samples, saturating at HISTORY_POINTS
};

struct Metrics {
  float cpu = NAN, memory = NAN, disk = NAN, temperature = NAN;
  float network = NAN, diskIo = NAN, battery = NAN;
  float rx = NAN, tx = NAN, diskRead = NAN, diskWrite = NAN;
  float swap = NAN, load = NAN, freq = NAN;
  float memUsed = NAN, memTotal = NAN, diskUsed = NAN, diskTotal = NAN;
  int32_t processes = -1;
  bool batteryPlugged = false;
};

struct HostInfo {
  char id[NAME_LEN] = "";
  char name[NAME_LEN] = "";
  char os[NAME_LEN] = "";
  char model[NAME_LEN] = "";
  char vendor[NAME_LEN] = "";
  char cpu[NAME_LEN] = "";
  char chassis[33] = "";
  char firmware[NAME_LEN] = "";
  char arch[17] = "";
  char platform[17] = "";
  char virtualised[25] = "";
  char address[41] = "";
  uint32_t uptime = 0;
  int16_t coresLogical = -1;
  int16_t coresPhysical = -1;
  float memTotal = NAN;
  bool privileged = false;
  bool valid = false;
};

struct Device {
  char name[NAME_LEN] = "";
  char detail[NAME_LEN] = "";
  DeviceStatus status = DeviceStatus::UNKNOWN;
};

struct DeviceGroup {
  char key[16] = "";
  char title[25] = "";
  Device items[MAX_DEVICES_PER_GROUP];
  uint8_t count = 0;
  uint8_t overflow = 0;
  uint32_t scan = 0;       // scan id the rows came from
  uint8_t pagesSeen = 0;
  uint8_t pagesExpected = 0;
};

struct Check {
  char title[36] = "";
  char detail[DETAIL_LEN] = "";
  char group[12] = "";
  CheckStatus status = CheckStatus::INFO;
};

struct Diagnostics {
  Check items[MAX_CHECKS];
  uint8_t count = 0;
  uint8_t passed = 0, warned = 0, failed = 0, info = 0, skipped = 0;
  int16_t score = -1;
  char verdict[8] = "";
  uint32_t scan = 0;
  uint8_t pagesSeen = 0;
  uint8_t pagesExpected = 0;
  bool valid = false;
};

struct DeviceEvent {
  char name[NAME_LEN] = "";
  char group[16] = "";
  bool attached = false;
  uint32_t at = 0;
};

// A snapshot of everything shown on screen, so a saved session can be examined
// without the attached host overwriting the view.
struct Context {
  Metrics metrics;
  Series series[static_cast<int>(Metric::COUNT)];
  HostInfo host;
  DeviceGroup groups[DEVICE_GROUPS];
  Diagnostics diagnostics;
  char health[3][DETAIL_LEN] = {};
  uint8_t healthCount = 0;
  bool valid = false;
};

// ---------------------------------------------------------------------------
// Link state: what the CYD knows about the serial connection itself.
// ---------------------------------------------------------------------------
enum class LinkState : uint8_t { WAITING, LIVE, STALE, LOST };

struct Link {
  LinkState state = LinkState::WAITING;
  uint32_t lastSnapshot = 0;
  uint32_t lastHello = 0;
  uint32_t snapshots = 0;
  uint32_t lines = 0;
  uint32_t parseErrors = 0;
  uint32_t bytes = 0;
  uint8_t protocolVersion = 0;
};

const char* metricLabel(Metric metric);
const char* metricUnit(Metric metric);
float metricMaximum(Metric metric);
bool metricHasCeiling(Metric metric);
float metricScale(Metric metric, const Series& series, float value);
float metricValue(const Metrics& metrics, Metric metric);
float safeRatio(float value, float maximum);
// How alarming a reading is. CALM draws a black tile with amber structure;
// CAUTION and CRITICAL fill the whole tile so it reads across a room.
enum class Level : uint8_t { CALM, CAUTION, CRITICAL, UNKNOWN };

uint16_t meterColour(float ratio);
Level meterLevel(float ratio);

// Copies `src` into a fixed field, always NUL terminated, never overrunning.
void setField(char* destination, size_t size, const char* src);

// Human-readable byte and duration formatting into a caller-owned buffer.
void formatBytes(char* out, size_t size, float bytes);
void formatDuration(char* out, size_t size, uint32_t seconds);
