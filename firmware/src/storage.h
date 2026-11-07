#pragma once
#include <Arduino.h>

#include "state.h"

// microSD session logging and replay.
//
// Every received record is appended verbatim, so a capture replays into the
// same state the live link produced: metrics, inventory and diagnostics alike.
// Each line is independently valid JSON, so a card pulled mid-write loses at
// most the final line.

bool storageBegin();

// Opens a new session file for the given host. Safe to call repeatedly.
void storageOpenSession(const char* hostId);

// Appends one raw NDJSON line to the open session file.
void storageAppend(const char* line);

void storageFlush();

// Fills `sessionFiles`/`sessionCount` with the captures on the card.
void storageListSessions();

// Replays a capture into `viewed`. Returns true when it held samples.
bool storageLoadSession(const char* fileName);
