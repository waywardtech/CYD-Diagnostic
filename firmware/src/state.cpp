#include "state.h"

#include <new>
#include <string.h>

Context live;
Context* viewedContext = nullptr;
Link hostLink;

DeviceEvent events[MAX_EVENTS];
uint8_t eventCount = 0;

View view = View::BOOT;
Metric selectedMetric = Metric::CPU;
int selectedGroup = 0;
int listOffset = 0;
int selectedCheck = -1;
bool reviewingHistory = false;

bool sdReady = false;
char sessionFiles[MAX_SESSIONS][48] = {};
int sessionCount = 0;

Context& displayed() {
  if (reviewingHistory && viewedContext != nullptr) return *viewedContext;
  return live;
}

bool ensureViewed() {
  if (viewedContext != nullptr) return true;
  viewedContext = new (std::nothrow) Context();
  if (viewedContext == nullptr) return false;
  initialiseGroups(*viewedContext);
  return true;
}

void releaseViewed() {
  delete viewedContext;
  viewedContext = nullptr;
}

namespace {
// Keys and order must match the agent's inventory.GROUPS exactly; titles are
// the on-screen headings and are sized for a 320 px row.
struct GroupSpec {
  const char* key;
  const char* title;
};
const GroupSpec kGroupSpecs[DEVICE_GROUPS] = {
    {"compute", "CPU / GPU / MEMORY"},
    {"storage", "PHYSICAL DISKS"},
    {"volumes", "MOUNTED VOLUMES"},
    {"network", "NETWORK LINKS"},
    {"usb", "USB DEVICES"},
    {"display", "DISPLAYS"},
    {"audio", "AUDIO"},
    {"input", "INPUT DEVICES"},
    {"wireless", "BLUETOOTH / RADIO"},
    {"bus", "I2C / SPI / GPIO"},
    {"serial", "SERIAL PORTS"},
    {"power", "BATTERY / POWER"},
    {"sensors", "SENSORS / FANS"},
    {"peripherals", "OTHER PERIPHERALS"},
};
}  // namespace

void initialiseGroups(Context& context) {
  for (int i = 0; i < DEVICE_GROUPS; ++i) {
    setField(context.groups[i].key, sizeof(context.groups[i].key), kGroupSpecs[i].key);
    setField(context.groups[i].title, sizeof(context.groups[i].title), kGroupSpecs[i].title);
  }
}

void resetContext(Context& context) {
  for (int i = 0; i < static_cast<int>(Metric::COUNT); ++i) context.series[i].clear();
  context.metrics = Metrics();
  context.host = HostInfo();
  context.diagnostics = Diagnostics();
  for (int i = 0; i < DEVICE_GROUPS; ++i) {
    context.groups[i].count = 0;
    context.groups[i].overflow = 0;
    context.groups[i].scan = 0;
    context.groups[i].pagesSeen = 0;
    context.groups[i].pagesExpected = 0;
  }
  context.healthCount = 0;
  context.valid = false;
}

void copyContext(Context& destination, const Context& source) { destination = source; }

void noteEvent(const char* group, const char* name, bool attached) {
  if (eventCount == MAX_EVENTS) {
    // Keep the most recent: shift the oldest out.
    for (int i = 1; i < MAX_EVENTS; ++i) events[i - 1] = events[i];
    --eventCount;
  }
  DeviceEvent& slot = events[eventCount++];
  setField(slot.group, sizeof(slot.group), group);
  setField(slot.name, sizeof(slot.name), name);
  slot.attached = attached;
  slot.at = millis();
}

int groupIndex(const Context& context, const char* key) {
  if (key == nullptr) return -1;
  for (int i = 0; i < DEVICE_GROUPS; ++i) {
    if (!strcmp(context.groups[i].key, key)) return i;
  }
  return -1;
}

DeviceGroup* findGroup(Context& context, const char* key) {
  int index = groupIndex(context, key);
  return index < 0 ? nullptr : &context.groups[index];
}

int populatedGroupCount(const Context& context) {
  int count = 0;
  for (int i = 0; i < DEVICE_GROUPS; ++i) {
    if (context.groups[i].count > 0) ++count;
  }
  return count;
}

int totalDevices(const Context& context) {
  int total = 0;
  for (int i = 0; i < DEVICE_GROUPS; ++i) total += context.groups[i].count;
  return total;
}
