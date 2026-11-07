#pragma once
#include "model.h"

// Shared instrument state. One definition, in state.cpp.
//
// `live` always tracks the attached host. `viewed` is what the screen shows:
// normally a reference to live, but a loaded microSD session while the
// operator is reviewing history. Keeping the two apart is what lets a saved
// session be inspected without the streaming host overwriting it.

extern Context live;
extern Link hostLink;

// The replay context is ~28 kB, which does not fit alongside `live` in the
// static data segment once the Wi-Fi stack has taken its share. It is
// allocated the first time a capture is opened and released on return to live.
extern Context* viewedContext;
bool ensureViewed();
void releaseViewed();

extern DeviceEvent events[MAX_EVENTS];
extern uint8_t eventCount;

extern View view;
extern Metric selectedMetric;
extern int selectedGroup;     // index into Context::groups
extern int listOffset;        // first visible row in a scrolling list
extern int selectedCheck;     // -1 when no check row is expanded
extern bool reviewingHistory;

extern bool sdReady;
extern char sessionFiles[MAX_SESSIONS][48];
extern int sessionCount;

// What the screen should show: the saved capture while reviewing history,
// otherwise the live host.
Context& displayed();

void resetContext(Context& context);
void copyContext(Context& destination, const Context& source);
void noteEvent(const char* group, const char* name, bool attached);

// Group lookup by the agent's key ("usb", "storage", ...). Returns nullptr
// when the key is unknown, which keeps a newer agent from corrupting state.
DeviceGroup* findGroup(Context& context, const char* key);
int groupIndex(const Context& context, const char* key);

// How many groups currently hold at least one device.
int populatedGroupCount(const Context& context);
int totalDevices(const Context& context);

// Installs the fixed group keys and screen titles. Must be called before any
// inventory record is parsed, or every group lookup misses.
void initialiseGroups(Context& context);
