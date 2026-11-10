#pragma once
#include <Arduino.h>

// ---------------------------------------------------------------------------
// LAN survey: who else is on this network, and what are they?
//
// USB serial cannot see an Alexa, a games console, a television or an old
// NeXT: none of them can run an agent. They can all be seen from the network,
// though, because every one of them talks on it. This module looks at the
// local subnet from the CYD's own Wi-Fi connection and builds a short list of
// what answers, with a guess at what each one is.
//
// What it does, in order, and all of it read-only:
//
//   ARP      who is on the /24: one ARP request per address, no payload
//   mDNS     what each host says it is (Bonjour: Macs, Apple TV, Chromecast,
//            Echo, printers, Pis)
//   SSDP     UPnP announcements (televisions, routers, consoles, media boxes)
//   NBNS     NetBIOS name, which is how a Windows PC says its name
//   ports    a TCP connect to sixteen well-known ports per host, and the
//            greeting some of them volunteer (the SSH banner, an HTTP Server
//            header, a Chromecast's published name)
//
// What it does not do: log in, guess a password, send anything beyond a
// connect and a one-line HEAD/GET, leave the local /24, or run unless the
// operator pressed SCAN. It refuses any network that is not private address
// space. Nothing is sent off the device.
//
// HONEST LIMITS. A modern phone or laptop uses a randomised MAC address per
// network, which hides its maker; the survey says so rather than guessing. A
// device in Wi-Fi power save may not answer the first ARP, so a second pass
// runs. The vendor table is a small hand-written subset, so a vendor is a
// hint and not a fact.
// ---------------------------------------------------------------------------

enum class NetKind : uint8_t {
  UNKNOWN, ROUTER, COMPUTER, MAC, PHONE, RASPI, TV, SPEAKER, CONSOLE, PRINTER,
  MEDIA, IOT, UNIX,
};

constexpr int LAN_MAX_DEVICES = 32;
constexpr int LAN_PORT_COUNT = 16;

// The ports probed, in bit order of NetDevice::ports.
extern const uint16_t LAN_PORTS[LAN_PORT_COUNT];

enum LanSource : uint8_t {
  SRC_ARP = 1,
  SRC_MDNS = 2,
  SRC_SSDP = 4,
  SRC_NBNS = 8,
  SRC_TCP = 16,
};

struct NetDevice {
  uint8_t ip[4] = {0, 0, 0, 0};
  uint8_t mac[6] = {0, 0, 0, 0, 0, 0};
  char name[24] = "";
  char vendor[12] = "";
  char model[22] = "";
  char banner[34] = "";    // SSH greeting, or what an HTTP server calls itself
  char web[28] = "";       // SSDP SERVER header
  char services[34] = "";  // space separated tags from mDNS
  uint16_t ports = 0;      // bit i set: LAN_PORTS[i] accepted a connection
  uint8_t sources = 0;
  NetKind kind = NetKind::UNKNOWN;
  bool randomMac = false;  // locally administered: the maker is hidden
  bool gateway = false;
};

enum class LanState : uint8_t { IDLE, SCANNING, DONE, NO_WIFI, REFUSED };

// Starts a survey. Returns false when the CYD is not on a private Wi-Fi
// network; lanState() says which.
bool lanStart();
void lanCancel();
// Does one bounded step of the running survey. Call from loop().
void lanTick();

LanState lanState();
bool lanBusy();
int lanCount();
const NetDevice& lanDevice(int index);
const char* lanStatus();       // "ARP 120/254", "MDNS AIRPLAY", ...
int lanProgress();             // 0-100
uint32_t lanRevision();        // changes when the list or status changes
uint32_t lanFinishedAt();      // millis() of the last completed survey, 0 if none

const char* lanKindCode(NetKind kind);
const char* lanKindName(NetKind kind);

// The device the operator is looking at on the detail screen.
extern int lanSelected;
