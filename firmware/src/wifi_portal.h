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

// The setup server. It hands a new computer the portable agent and its
// installer, and lets whoever is at the CYD point it at a different Wi-Fi.
//
//   LAN       the CYD is on the saved Wi-Fi: serve there, announce as
//             cyd.local (Bonjour) and as a UPnP device, which is what puts it
//             in Windows Explorer's Network folder.
//   HOTSPOT   it is not (or has no saved Wi-Fi): put up its own network,
//             CYD-INSPECTOR, protected by a key shown only on the screen.
//
// startPortal() picks: the saved network if it answers within a few seconds,
// otherwise the hotspot. Either way every address carries a six-digit code that
// is also only on the screen, because on a home network anyone can reach port
// 80, and the installer and the Wi-Fi form are for whoever can see the CYD.
//
// Everything served is read-only and comes from flash. Wi-Fi credentials are
// stored in NVS and never leave the device.
enum class PortalMode : uint8_t { OFF, CONNECTING, LAN, HOTSPOT };

PortalMode portalMode();
bool portalRunning();      // anything but OFF
void startPortal();        // saved Wi-Fi if it answers, else the hotspot
void startHotspot();       // the hotspot now, e.g. to choose a different network
void stopPortal();

const char* portalSsid();      // the network being joined, or the hotspot's name
const char* portalKey();       // hotspot only; empty otherwise
const char* portalCode();      // six digits
const char* portalAddress();   // 192.168.1.42, or 192.168.4.1 on the hotspot
const char* portalUrl();       // http://192.168.1.42/482915
const char* portalHostName();  // "cyd.local" on a LAN where that is announced, else ""
int portalClients();           // hotspot: computers joined
bool portalPageOpened();       // someone got past the code
bool portalSetupFetched();     // a setup script was downloaded this session
bool portalAgentFetched();     // and the agent it installs

// Runs the lookup for the currently displayed host. Blocking, a few seconds.
void runResearch(const HostInfo& host);

// Records a pending lookup on the microSD card so it can be done later.
void queueResearch(const HostInfo& host);

const char* researchText();
