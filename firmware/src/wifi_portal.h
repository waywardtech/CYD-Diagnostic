#pragma once
#include <Arduino.h>

#include "state.h"

// On-device Wi-Fi setup and the explicit, read-only documentation lookup.
//
// Wi-Fi serves two purposes, both operator-initiated: looking up the host
// hardware the operator is standing in front of, and the read-only survey of
// the local network in lan.h. Credentials are stored in NVS on the CYD and are
// never transmitted. No telemetry is ever uploaded.

void wifiBegin();
void wifiLoop();

bool portalRunning();
void startPortal();
void stopPortal();

// Runs the lookup for the currently displayed host. Blocking, a few seconds.
void runResearch(const HostInfo& host);

// Records a pending lookup on the microSD card so it can be done later.
void queueResearch(const HostInfo& host);

const char* researchText();
