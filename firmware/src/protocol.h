#pragma once
#include <Arduino.h>

#include "state.h"

// Serial protocol v2. One NDJSON record per line, in both directions.
//
// Records are routed into `live` unless `intoViewed` is set, which is how a
// saved session replayed from microSD lands in the history context.

constexpr uint8_t PROTOCOL_VERSION = 2;

enum class RecordKind : uint8_t {
  NONE, HELLO, SNAPSHOT, INVENTORY, INVENTORY_SUMMARY, DIAGNOSTIC, EVENT, ACK
};

// Parses one line. Returns what it was, so the caller can decide to redraw.
// Never throws, never allocates beyond the JSON document, and silently drops
// anything malformed after bumping hostLink.parseErrors.
RecordKind handleLine(const char* line, Context& target, bool recordHistory);

// Commands the CYD sends upstream. The agent acknowledges each one.
void requestHello();
void requestInventory();
void requestDiagnostics();
void requestSampleInterval(uint32_t seconds);
void requestProcesses(bool on);

// Updates hostLink.state from the clock. Call once per loop.
void updateLinkState();
