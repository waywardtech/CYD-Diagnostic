#include "lan.h"

#include <ArduinoJson.h>
#include <SD.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiUdp.h>

#include "lwip/etharp.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "mdns.h"

#include "model.h"
#include "state.h"

// The survey is a state machine stepped from loop(). Each step is bounded --
// the longest is one mDNS browse at 700 ms -- so touch, the serial link and
// the redraw clock keep running while it works.

const uint16_t LAN_PORTS[LAN_PORT_COUNT] = {
    22, 23, 80, 111, 443, 445, 548, 631, 3389, 5900, 7000, 8008, 8009, 9100, 9295, 62078,
};

int lanSelected = -1;

namespace {

enum class Phase : uint8_t { IDLE, ARP, MDNS, SSDP, NBNS, PORTS };

// Bit positions in NetDevice::ports, named so the classifier reads clearly.
enum PortBit : uint8_t {
  P_SSH, P_TELNET, P_HTTP, P_RPC, P_HTTPS, P_SMB, P_AFP, P_IPP, P_RDP, P_VNC,
  P_AIRPLAY, P_CAST_HTTP, P_CAST_TLS, P_JETDIRECT, P_PS_REMOTE, P_IOS_SYNC,
};

NetDevice devices[LAN_MAX_DEVICES];
int deviceCount = 0;

LanState state = LanState::IDLE;
Phase phase = Phase::IDLE;
char statusText[40] = "READY";
int progress = 0;
uint32_t revision = 1;
uint32_t finishedAt = 0;

uint8_t selfIp[4];
uint8_t gateIp[4];
uint8_t net3[3];
int rangeLow = 1, rangeHigh = 254;

int arpNext = 1;
int arpPass = 0;
int mdnsIndex = 0;
bool mdnsOwned = false;
int ssdpStage = 0;
uint32_t ssdpDeadline = 0;
int nbnsStage = 0;
uint32_t nbnsDeadline = 0;
int portDevice = 0;
int portIndex = 0;
int portTimeouts = 0;

WiFiUDP udp;

void touch() { ++revision; }

void say(const char* text, int percent) {
  setField(statusText, sizeof(statusText), text);
  progress = percent;
  touch();
}

// --------------------------------------------------------------------- text

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

bool hasText(const char* haystack, const char* needle) {
  if (haystack == nullptr || needle == nullptr || needle[0] == '\0') return false;
  for (const char* h = haystack; *h != '\0'; ++h) {
    const char* a = h;
    const char* b = needle;
    while (*a != '\0' && *b != '\0' && lower(*a) == lower(*b)) { ++a; ++b; }
    if (*b == '\0') return true;
  }
  return false;
}

bool startsWith(const char* text, const char* prefix) {
  return text != nullptr && strncmp(text, prefix, strlen(prefix)) == 0;
}

void appendTag(char* destination, size_t size, const char* tag) {
  if (hasText(destination, tag)) return;
  size_t used = strlen(destination);
  size_t need = strlen(tag) + (used > 0 ? 1 : 0);
  if (used + need + 1 > size) return;
  if (used > 0) destination[used++] = ' ';
  strcpy(destination + used, tag);
}

// Printable ASCII only: names come off the network and are drawn on the glass.
void cleanInto(char* destination, size_t size, const char* source) {
  size_t out = 0;
  for (const char* c = source; *c != '\0' && out + 1 < size; ++c) {
    unsigned char u = static_cast<unsigned char>(*c);
    destination[out++] = (u >= 32 && u < 127) ? *c : '_';
  }
  while (out > 0 && destination[out - 1] == ' ') --out;
  destination[out] = '\0';
}

// ------------------------------------------------------------------ devices

int findIp(const uint8_t* ip) {
  for (int i = 0; i < deviceCount; ++i) {
    if (memcmp(devices[i].ip, ip, 4) == 0) return i;
  }
  return -1;
}

int addDevice(const uint8_t* ip) {
  int existing = findIp(ip);
  if (existing >= 0) return existing;
  if (deviceCount >= LAN_MAX_DEVICES) return -1;
  if (memcmp(ip, selfIp, 4) == 0) return -1;  // the survey is not about us
  NetDevice& d = devices[deviceCount];
  d = NetDevice();
  memcpy(d.ip, ip, 4);
  d.gateway = memcmp(ip, gateIp, 4) == 0;
  touch();
  return deviceCount++;
}

// ------------------------------------------------------------------- vendors

struct Oui {
  uint32_t prefix;
  const char* vendor;
};

// A small hand-written subset, enough to recognise the makers a home is full
// of. A vendor is a hint: the table is not the IEEE registry and a randomised
// MAC address carries no maker at all.
const Oui kOui[] = {
    {0xB827EB, "Raspberry"}, {0xDCA632, "Raspberry"}, {0xE45F01, "Raspberry"},
    {0xD83ADD, "Raspberry"}, {0x2CCF67, "Raspberry"}, {0x28CDC1, "Raspberry"},

    {0x240AC4, "Espressif"}, {0x246F28, "Espressif"}, {0x30AEA4, "Espressif"},
    {0x3C71BF, "Espressif"}, {0x5CCF7F, "Espressif"}, {0x84F3EB, "Espressif"},
    {0xA4CF12, "Espressif"}, {0xBCDDC2, "Espressif"}, {0xC44F33, "Espressif"},
    {0xCC50E3, "Espressif"}, {0xDC4F22, "Espressif"}, {0xECFABC, "Espressif"},

    {0x000393, "Apple"}, {0x000A95, "Apple"}, {0x001124, "Apple"}, {0x001451, "Apple"},
    {0x0016CB, "Apple"}, {0x0017F2, "Apple"}, {0x0019E3, "Apple"}, {0x001B63, "Apple"},
    {0x001CB3, "Apple"}, {0x001E52, "Apple"}, {0x001F5B, "Apple"}, {0x0021E9, "Apple"},
    {0x002312, "Apple"}, {0x002500, "Apple"}, {0x002608, "Apple"}, {0x28CFE9, "Apple"},
    {0x3C0754, "Apple"}, {0x406C8F, "Apple"}, {0x8C8590, "Apple"}, {0xA45E60, "Apple"},
    {0xA85B78, "Apple"}, {0xF01898, "Apple"},

    {0x00FC8B, "Amazon"}, {0x0C47C9, "Amazon"}, {0x34D270, "Amazon"}, {0x40B4CD, "Amazon"},
    {0x44650D, "Amazon"}, {0x6854FD, "Amazon"}, {0x74C246, "Amazon"}, {0x84D6D0, "Amazon"},
    {0xA002DC, "Amazon"}, {0xAC63BE, "Amazon"}, {0xB47C9C, "Amazon"}, {0xF0272D, "Amazon"},
    {0xFC65DE, "Amazon"}, {0xFCA667, "Amazon"},

    {0x0000F0, "Samsung"}, {0x001247, "Samsung"}, {0x001599, "Samsung"}, {0x001632, "Samsung"},
    {0x0017C9, "Samsung"}, {0x001A8A, "Samsung"}, {0x001D25, "Samsung"}, {0x002119, "Samsung"},
    {0x002339, "Samsung"}, {0x002454, "Samsung"}, {0x002637, "Samsung"}, {0x5C0A5B, "Samsung"},
    {0x78BDBC, "Samsung"}, {0x8C79F5, "Samsung"}, {0xCC07AB, "Samsung"}, {0xE8508B, "Samsung"},

    {0x00041F, "Sony PS"}, {0x001315, "Sony PS"}, {0x0015C1, "Sony PS"}, {0x0019C5, "Sony PS"},
    {0x001D0D, "Sony PS"}, {0x001FA7, "Sony PS"}, {0x00248D, "Sony PS"}, {0x00D9D1, "Sony PS"},
    {0x280DFC, "Sony PS"}, {0x2CCC44, "Sony PS"}, {0x706655, "Sony PS"}, {0x78C881, "Sony PS"},
    {0xA8E3EE, "Sony PS"}, {0xBC60A7, "Sony PS"}, {0xF8461C, "Sony PS"}, {0xFC0FE6, "Sony PS"},
    {0x0CFE45, "Sony PS"},

    {0x0003FF, "Microsoft"}, {0x000D3A, "Microsoft"}, {0x00125A, "Microsoft"},
    {0x00155D, "Microsoft"}, {0x0017FA, "Microsoft"}, {0x0050F2, "Microsoft"},
    {0x281878, "Microsoft"}, {0x7C1E52, "Microsoft"}, {0x985FD3, "Microsoft"},

    {0x3C5AB4, "Google"}, {0x546009, "Google"}, {0x94EB2C, "Google"}, {0xA47733, "Google"},
    {0xF4F5D8, "Google"}, {0xF88FCA, "Google"}, {0x1CF29A, "Google"}, {0x30FD38, "Google"},

    {0x000E58, "Sonos"}, {0x347E5C, "Sonos"}, {0x48A6B8, "Sonos"}, {0x542A1B, "Sonos"},
    {0x5CAAFD, "Sonos"}, {0x7828CA, "Sonos"}, {0x949F3E, "Sonos"}, {0xB8E937, "Sonos"},

    {0x000D4B, "Roku"}, {0x080581, "Roku"}, {0xB0A737, "Roku"}, {0xCC6DA0, "Roku"},
    {0xD83134, "Roku"}, {0xDC3A5E, "Roku"},

    {0x0009BF, "Nintendo"}, {0x001656, "Nintendo"}, {0x0017AB, "Nintendo"},
    {0x00191D, "Nintendo"}, {0x001AE9, "Nintendo"}, {0x001BEA, "Nintendo"},
    {0x001CBE, "Nintendo"}, {0x001E35, "Nintendo"}, {0x001F32, "Nintendo"},
    {0x002147, "Nintendo"}, {0x0022AA, "Nintendo"}, {0x002444, "Nintendo"},
    {0x002659, "Nintendo"},

    {0x14CC20, "TP-Link"}, {0x50C7BF, "TP-Link"}, {0x60E327, "TP-Link"}, {0x98DAC4, "TP-Link"},
    {0xA0F3C1, "TP-Link"}, {0xC04A00, "TP-Link"}, {0xEC086B, "TP-Link"}, {0xF4F26D, "TP-Link"},

    {0x00095B, "Netgear"}, {0x000FB5, "Netgear"}, {0x00146C, "Netgear"}, {0x001B2F, "Netgear"},
    {0x001E2A, "Netgear"}, {0x001F33, "Netgear"}, {0x00223F, "Netgear"}, {0x0024B2, "Netgear"},
    {0x0026F2, "Netgear"},

    {0x00156D, "Ubiquiti"}, {0x002722, "Ubiquiti"}, {0x0418D6, "Ubiquiti"},
    {0x24A43C, "Ubiquiti"}, {0x44D9E7, "Ubiquiti"}, {0x687251, "Ubiquiti"},
    {0x788A20, "Ubiquiti"}, {0x802AA8, "Ubiquiti"}, {0xFCECDA, "Ubiquiti"},
};

const char* vendorFor(const uint8_t* mac) {
  uint32_t prefix = (static_cast<uint32_t>(mac[0]) << 16) | (static_cast<uint32_t>(mac[1]) << 8) | mac[2];
  for (const Oui& entry : kOui) {
    if (entry.prefix == prefix) return entry.vendor;
  }
  return nullptr;
}

void identifyMaker(NetDevice& d) {
  bool anyMac = false;
  for (int i = 0; i < 6; ++i) anyMac |= d.mac[i] != 0;
  if (!anyMac) return;
  d.randomMac = (d.mac[0] & 0x02) != 0;
  if (d.randomMac) return;  // a locally administered address names no maker
  const char* vendor = vendorFor(d.mac);
  if (vendor != nullptr) setField(d.vendor, sizeof(d.vendor), vendor);
}

// --------------------------------------------------------------------- mDNS

struct Service {
  const char* type;
  const char* tag;
};

// What each host announces. One browse per type; the tag is what the detail
// screen shows and what the classifier reads.
const Service kServices[] = {
    {"_airplay", "airplay"},   {"_raop", "airtunes"},  {"_googlecast", "cast"},
    {"_amzn-wplay", "alexa"},  {"_companion-link", "apple"}, {"_hap", "homekit"},
    {"_ssh", "ssh"},           {"_smb", "smb"},        {"_ipp", "print"},
    {"_http", "web"},          {"_workstation", "linux"}, {"_device-info", "info"},
};
constexpr int SERVICE_COUNT = sizeof(kServices) / sizeof(kServices[0]);

const char* txtValue(const mdns_result_t* r, const char* key) {
  for (size_t i = 0; i < r->txt_count; ++i) {
    if (r->txt[i].key != nullptr && strcmp(r->txt[i].key, key) == 0) return r->txt[i].value;
  }
  return nullptr;
}

void absorbMdns(const mdns_result_t* r, const Service& service) {
  const char* friendly = nullptr;
  const char* model = nullptr;
  if (strcmp(service.tag, "cast") == 0) {
    friendly = txtValue(r, "fn");
    model = txtValue(r, "md");
  } else if (strcmp(service.tag, "airplay") == 0 || strcmp(service.tag, "info") == 0) {
    model = txtValue(r, "model");
  } else if (strcmp(service.tag, "airtunes") == 0) {
    model = txtValue(r, "am");
  } else if (strcmp(service.tag, "homekit") == 0) {
    model = txtValue(r, "md");
  }
  for (const mdns_ip_addr_t* a = r->addr; a != nullptr; a = a->next) {
    if (a->addr.type != ESP_IPADDR_TYPE_V4) continue;
    uint32_t v = a->addr.u_addr.ip4.addr;  // network order, first octet lowest
    uint8_t ip[4] = {static_cast<uint8_t>(v & 0xFF), static_cast<uint8_t>((v >> 8) & 0xFF),
                     static_cast<uint8_t>((v >> 16) & 0xFF), static_cast<uint8_t>((v >> 24) & 0xFF)};
    int index = findIp(ip);
    if (index < 0) index = addDevice(ip);
    if (index < 0) continue;
    NetDevice& d = devices[index];
    d.sources |= SRC_MDNS;
    appendTag(d.services, sizeof(d.services), service.tag);
    // The name a person gave the device beats the name its network stack did.
    if (friendly != nullptr && friendly[0] != '\0') {
      cleanInto(d.name, sizeof(d.name), friendly);
    } else if (d.name[0] == '\0') {
      if (r->hostname != nullptr && r->hostname[0] != '\0') {
        cleanInto(d.name, sizeof(d.name), r->hostname);
      } else if (r->instance_name != nullptr) {
        cleanInto(d.name, sizeof(d.name), r->instance_name);
      }
    }
    if (model != nullptr && model[0] != '\0' && d.model[0] == '\0') {
      cleanInto(d.model, sizeof(d.model), model);
    }
    touch();
  }
}

void stepMdns() {
  if (mdnsIndex == 0) {
    esp_err_t err = mdns_init();
    mdnsOwned = err == ESP_OK;
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
      mdnsIndex = SERVICE_COUNT;  // no resolver: skip the phase, keep the survey
    }
  }
  if (mdnsIndex < SERVICE_COUNT) {
    const Service& service = kServices[mdnsIndex];
    char text[40];
    snprintf(text, sizeof(text), "MDNS %s", service.tag);
    say(text, 15 + 25 * mdnsIndex / SERVICE_COUNT);
    mdns_result_t* results = nullptr;
    if (mdns_query_ptr(service.type, "_tcp", 700, 12, &results) == ESP_OK && results != nullptr) {
      for (const mdns_result_t* r = results; r != nullptr; r = r->next) absorbMdns(r, service);
      mdns_query_results_free(results);
    }
    ++mdnsIndex;
    return;
  }
  if (mdnsOwned) {
    mdns_free();
    mdnsOwned = false;
  }
  phase = Phase::SSDP;
  ssdpStage = 0;
}

// --------------------------------------------------------------------- SSDP

void stepSsdp() {
  say("SSDP", 40);
  if (ssdpStage == 0) {
    udp.begin(51900);
    static const char search[] =
        "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\n"
        "MX: 2\r\nST: ssdp:all\r\nUSER-AGENT: cyd-inspector/1\r\n\r\n";
    for (int i = 0; i < 2; ++i) {
      udp.beginPacket(IPAddress(239, 255, 255, 250), 1900);
      udp.write(reinterpret_cast<const uint8_t*>(search), sizeof(search) - 1);
      udp.endPacket();
      delay(120);
    }
    ssdpDeadline = millis() + 2500;
    ssdpStage = 1;
    return;
  }
  char buffer[512];
  while (udp.parsePacket() > 0) {
    int length = udp.read(buffer, sizeof(buffer) - 1);
    if (length <= 0) break;
    buffer[length] = '\0';
    IPAddress from = udp.remoteIP();
    uint8_t ip[4] = {from[0], from[1], from[2], from[3]};
    int index = findIp(ip);
    if (index < 0) index = addDevice(ip);
    if (index < 0) continue;
    NetDevice& d = devices[index];
    d.sources |= SRC_SSDP;
    // Find the SERVER: header, whichever case the device sent it in.
    for (char* line = buffer; line != nullptr && *line != '\0';) {
      char* next = strchr(line, '\n');
      if (startsWith(line, "SERVER:") || startsWith(line, "Server:") || startsWith(line, "server:")) {
        const char* value = line + 7;
        while (*value == ' ') ++value;
        char clean[40];
        size_t out = 0;
        for (; *value != '\0' && *value != '\r' && *value != '\n' && out + 1 < sizeof(clean); ++value) {
          clean[out++] = *value;
        }
        clean[out] = '\0';
        if (d.web[0] == '\0') cleanInto(d.web, sizeof(d.web), clean);
      }
      line = next != nullptr ? next + 1 : nullptr;
    }
    touch();
  }
  if (static_cast<int32_t>(millis() - ssdpDeadline) >= 0) {
    udp.stop();
    phase = Phase::NBNS;
    nbnsStage = 0;
  }
}

// --------------------------------------------------------------------- NBNS

void stepNbns() {
  say("NETBIOS", 50);
  if (nbnsStage == 0) {
    udp.begin(51137);
    uint8_t query[50] = {0x13, 0x37, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
                         0x00, 0x00, 0x00, 0x00, 0x20};
    query[13] = 'C';
    query[14] = 'K';
    for (int i = 15; i < 45; ++i) query[i] = 'A';
    query[45] = 0x00;
    query[46] = 0x00;
    query[47] = 0x21;  // NBSTAT
    query[48] = 0x00;
    query[49] = 0x01;
    for (int i = 0; i < deviceCount; ++i) {
      udp.beginPacket(IPAddress(devices[i].ip[0], devices[i].ip[1], devices[i].ip[2], devices[i].ip[3]), 137);
      udp.write(query, sizeof(query));
      udp.endPacket();
      delay(4);
    }
    nbnsDeadline = millis() + 900;
    nbnsStage = 1;
    return;
  }
  uint8_t buffer[400];
  while (udp.parsePacket() > 0) {
    int length = udp.read(buffer, sizeof(buffer));
    IPAddress from = udp.remoteIP();
    if (length < 57 + 18) continue;
    uint8_t ip[4] = {from[0], from[1], from[2], from[3]};
    int index = findIp(ip);
    if (index < 0) continue;
    int names = buffer[56];
    for (int n = 0; n < names && 57 + (n + 1) * 18 <= length; ++n) {
      const uint8_t* entry = buffer + 57 + n * 18;
      bool unique = (entry[16] & 0x80) == 0;
      if (entry[15] != 0x00 || !unique) continue;  // the workstation name
      char raw[16];
      memcpy(raw, entry, 15);
      raw[15] = '\0';
      NetDevice& d = devices[index];
      d.sources |= SRC_NBNS;
      if (d.name[0] == '\0') cleanInto(d.name, sizeof(d.name), raw);
      appendTag(d.services, sizeof(d.services), "netbios");
      touch();
      break;
    }
  }
  if (static_cast<int32_t>(millis() - nbnsDeadline) >= 0) {
    udp.stop();
    phase = Phase::PORTS;
    portDevice = 0;
    portIndex = 0;
    portTimeouts = 0;
  }
}

// -------------------------------------------------------------------- ports

// Reads whatever a freshly opened connection volunteers, for a moment only.
int readFor(WiFiClient& client, char* out, size_t size, uint32_t waitMs) {
  uint32_t start = millis();
  while (!client.available() && millis() - start < waitMs && client.connected()) delay(5);
  size_t count = 0;
  uint32_t quietSince = millis();
  while (count + 1 < size && millis() - quietSince < 120) {
    if (client.available()) {
      out[count++] = static_cast<char>(client.read());
      quietSince = millis();
    } else {
      delay(3);
    }
  }
  out[count] = '\0';
  return static_cast<int>(count);
}

bool jsonString(const char* json, const char* key, char* out, size_t size) {
  char pattern[24];
  snprintf(pattern, sizeof(pattern), "\"%s\":\"", key);
  const char* at = strstr(json, pattern);
  if (at == nullptr) return false;
  at += strlen(pattern);
  size_t n = 0;
  while (*at != '\0' && *at != '"' && n + 1 < size) out[n++] = *at++;
  out[n] = '\0';
  return n > 0;
}

void greet(NetDevice& d, int bit, WiFiClient& client) {
  char text[480];
  if (bit == P_SSH) {
    if (readFor(client, text, 96, 400) > 0 && startsWith(text, "SSH-")) {
      char* end = strpbrk(text, "\r\n");
      if (end != nullptr) *end = '\0';
      const char* banner = text + 4;
      const char* dash = strchr(banner, '-');  // drop "2.0-"
      if (dash != nullptr) banner = dash + 1;
      cleanInto(d.banner, sizeof(d.banner), banner);
    }
  } else if (bit == P_HTTP) {
    client.print("HEAD / HTTP/1.0\r\nHost: ");
    client.print(IPAddress(d.ip[0], d.ip[1], d.ip[2], d.ip[3]));
    client.print("\r\nUser-Agent: cyd-inspector/1\r\nConnection: close\r\n\r\n");
    if (readFor(client, text, sizeof(text), 600) > 0) {
      const char* server = strstr(text, "\nServer:");
      if (server == nullptr) server = strstr(text, "\nserver:");
      if (server != nullptr && d.web[0] == '\0') {
        server += 8;
        while (*server == ' ') ++server;
        char clean[40];
        size_t out = 0;
        while (*server != '\0' && *server != '\r' && *server != '\n' && out + 1 < sizeof(clean)) {
          clean[out++] = *server++;
        }
        clean[out] = '\0';
        cleanInto(d.web, sizeof(d.web), clean);
      }
    }
  } else if (bit == P_CAST_HTTP) {
    // A Chromecast or a Google speaker publishes its name and model here.
    client.print("GET /setup/eureka_info?params=name,device_info HTTP/1.0\r\nHost: x\r\n\r\n");
    if (readFor(client, text, sizeof(text), 700) > 0) {
      char value[24];
      if (jsonString(text, "name", value, sizeof(value))) cleanInto(d.name, sizeof(d.name), value);
      if (jsonString(text, "model_name", value, sizeof(value)) && d.model[0] == '\0') {
        cleanInto(d.model, sizeof(d.model), value);
      }
      appendTag(d.services, sizeof(d.services), "cast");
    }
  }
}

void probePort(NetDevice& d, int bit) {
  WiFiClient client;
  IPAddress ip(d.ip[0], d.ip[1], d.ip[2], d.ip[3]);
  uint32_t started = millis();
  bool open = client.connect(ip, LAN_PORTS[bit], 120);
  uint32_t took = millis() - started;
  if (!open) {
    // A closed port answers at once with a reset; a silent one is filtered or
    // asleep. Several silences in a row mean there is nobody home to ask.
    if (took >= 100) ++portTimeouts; else portTimeouts = 0;
    return;
  }
  portTimeouts = 0;
  d.ports |= static_cast<uint16_t>(1u << bit);
  d.sources |= SRC_TCP;
  greet(d, bit, client);
  client.stop();
}

// ----------------------------------------------------------- classification

bool isOpen(const NetDevice& d, int bit) { return (d.ports & (1u << bit)) != 0; }

NetKind classify(const NetDevice& d) {
  if (d.gateway) return NetKind::ROUTER;
  const bool alexa = hasText(d.services, "alexa") || hasText(d.model, "Echo") ||
                     hasText(d.name, "Echo") || hasText(d.name, "Alexa");
  if (alexa || strcmp(d.vendor, "Amazon") == 0) return NetKind::SPEAKER;

  if (hasText(d.model, "iPhone") || hasText(d.model, "iPad") || hasText(d.name, "iPhone") ||
      hasText(d.name, "iPad") || isOpen(d, P_IOS_SYNC)) {
    return NetKind::PHONE;
  }
  if (hasText(d.model, "AppleTV")) return NetKind::TV;
  if (hasText(d.model, "AudioAccessory") || hasText(d.model, "HomePod")) return NetKind::SPEAKER;
  if (hasText(d.model, "Mac") || hasText(d.name, "MacBook") || hasText(d.name, "iMac") ||
      hasText(d.name, "Mac-mini") || hasText(d.name, "Mac-Studio")) {
    return NetKind::MAC;
  }

  if (strcmp(d.vendor, "Sony PS") == 0 || isOpen(d, P_PS_REMOTE) || hasText(d.name, "PS4") ||
      hasText(d.name, "PS5") || hasText(d.name, "PlayStation")) {
    return NetKind::CONSOLE;
  }
  if (strcmp(d.vendor, "Nintendo") == 0) return NetKind::CONSOLE;

  if (hasText(d.services, "cast") || isOpen(d, P_CAST_HTTP) || isOpen(d, P_CAST_TLS)) {
    if (hasText(d.model, "Home") || hasText(d.model, "Nest") || hasText(d.model, "Audio")) {
      return NetKind::SPEAKER;
    }
    return NetKind::MEDIA;
  }
  if (strcmp(d.vendor, "Sonos") == 0) return NetKind::SPEAKER;
  if (strcmp(d.vendor, "Roku") == 0) return NetKind::MEDIA;

  if (strcmp(d.vendor, "Raspberry") == 0 || hasText(d.banner, "Raspbian")) return NetKind::RASPI;
  if (isOpen(d, P_JETDIRECT) || isOpen(d, P_IPP) || hasText(d.services, "print")) {
    return NetKind::PRINTER;
  }
  if (hasText(d.web, "Tizen") || hasText(d.web, "WebOS") || hasText(d.web, "Bravia") ||
      hasText(d.web, "VIZIO") || (strcmp(d.vendor, "Samsung") == 0 && (d.sources & SRC_SSDP))) {
    return NetKind::TV;
  }

  if (isOpen(d, P_RDP) || strcmp(d.vendor, "Microsoft") == 0 || hasText(d.services, "netbios")) {
    return NetKind::COMPUTER;
  }
  if (hasText(d.banner, "Ubuntu") || hasText(d.banner, "Debian") || hasText(d.banner, "FreeBSD") ||
      hasText(d.services, "linux")) {
    return NetKind::COMPUTER;
  }
  if (strcmp(d.vendor, "Apple") == 0) {
    return (isOpen(d, P_AFP) || isOpen(d, P_VNC) || isOpen(d, P_SSH) || isOpen(d, P_SMB)) ? NetKind::MAC
                                                                                  : NetKind::PHONE;
  }
  if (isOpen(d, P_AFP) || isOpen(d, P_VNC)) return NetKind::MAC;
  if (strcmp(d.vendor, "Espressif") == 0 || hasText(d.services, "homekit")) return NetKind::IOT;
  // Telnet and RPC with nothing modern on top is what an old UNIX box looks
  // like from outside -- a NeXT among them.
  if (isOpen(d, P_TELNET) || isOpen(d, P_RPC)) return NetKind::UNIX;
  if (isOpen(d, P_SMB)) return NetKind::COMPUTER;
  if (d.randomMac) return NetKind::PHONE;  // randomised addressing is a phone habit
  return NetKind::UNKNOWN;
}

void saveSurvey() {
  if (!sdReady) return;
  File file = SD.open("/lan.ndjson", FILE_APPEND);
  if (!file) return;
  for (int i = 0; i < deviceCount; ++i) {
    const NetDevice& d = devices[i];
    char ip[16], mac[18];
    snprintf(ip, sizeof(ip), "%u.%u.%u.%u", d.ip[0], d.ip[1], d.ip[2], d.ip[3]);
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", d.mac[0], d.mac[1], d.mac[2],
             d.mac[3], d.mac[4], d.mac[5]);
    JsonDocument row;
    row["v"] = 2;
    row["type"] = "lan";
    row["uptime_ms"] = millis();
    row["ip"] = ip;
    row["mac"] = mac;
    row["name"] = d.name;
    row["vendor"] = d.vendor;
    row["model"] = d.model;
    row["kind"] = lanKindCode(d.kind);
    row["services"] = d.services;
    row["ports"] = d.ports;
    serializeJson(row, file);
    file.println();
  }
  file.close();
}

void finish() {
  for (int i = 0; i < deviceCount; ++i) {
    identifyMaker(devices[i]);
  }
  for (int i = 0; i < deviceCount; ++i) devices[i].kind = classify(devices[i]);
  // The router first, then by address: the order a person reads a network in.
  for (int i = 1; i < deviceCount; ++i) {
    NetDevice held = devices[i];
    int j = i - 1;
    auto before = [](const NetDevice& a, const NetDevice& b) {
      if (a.gateway != b.gateway) return a.gateway;
      return a.ip[3] < b.ip[3];
    };
    while (j >= 0 && before(held, devices[j])) {
      devices[j + 1] = devices[j];
      --j;
    }
    devices[j + 1] = held;
  }
  saveSurvey();
  phase = Phase::IDLE;
  state = LanState::DONE;
  finishedAt = millis();
  char text[40];
  snprintf(text, sizeof(text), "%d DEVICES", deviceCount);
  say(text, 100);
}

void stepPorts() {
  if (portDevice >= deviceCount) {
    finish();
    return;
  }
  NetDevice& d = devices[portDevice];
  char text[40];
  snprintf(text, sizeof(text), "PORTS %u.%u.%u.%u", d.ip[0], d.ip[1], d.ip[2], d.ip[3]);
  say(text, 55 + 45 * portDevice / (deviceCount > 0 ? deviceCount : 1));
  for (int budget = 4; budget > 0 && portIndex < LAN_PORT_COUNT; --budget) {
    probePort(d, portIndex);
    ++portIndex;
    if (portTimeouts >= 5) portIndex = LAN_PORT_COUNT;
  }
  if (portIndex >= LAN_PORT_COUNT) {
    // Classify as each host completes so the list is useful while it fills.
    identifyMaker(d);
    d.kind = classify(d);
    ++portDevice;
    portIndex = 0;
    portTimeouts = 0;
  }
}

// ---------------------------------------------------------------------- ARP

struct netif* stationNetif() {
  const uint32_t local = static_cast<uint32_t>(WiFi.localIP());
  for (struct netif* n = netif_list; n != nullptr; n = n->next) {
    if (ip4_addr_get_u32(netif_ip4_addr(n)) == local) return n;
  }
  return nullptr;
}

void stepArp() {
  struct netif* nif = stationNetif();
  if (nif == nullptr) {
    state = LanState::NO_WIFI;
    phase = Phase::IDLE;
    say("NO NETWORK INTERFACE", 0);
    return;
  }
  // The ARP table holds ten entries, so ask a few addresses at a time and
  // read the answers before they are evicted.
  const int batch = 8;
  const int first = arpNext;
  const int last = min(first + batch - 1, rangeHigh);
  for (int host = first; host <= last; ++host) {
    if (host == selfIp[3]) continue;
    uint8_t probe[4] = {net3[0], net3[1], net3[2], static_cast<uint8_t>(host)};
    if (arpPass == 1 && findIp(probe) >= 0) continue;  // second pass: only the silent
    ip4_addr_t target;
    IP4_ADDR(&target, net3[0], net3[1], net3[2], host);
    etharp_request(nif, &target);
  }
  delay(55);
  for (int host = first; host <= last; ++host) {
    if (host == selfIp[3]) continue;
    ip4_addr_t target;
    IP4_ADDR(&target, net3[0], net3[1], net3[2], host);
    struct eth_addr* eth = nullptr;
    const ip4_addr_t* found = nullptr;
    if (etharp_find_addr(nif, &target, &eth, &found) >= 0 && eth != nullptr) {
      uint8_t ip[4] = {net3[0], net3[1], net3[2], static_cast<uint8_t>(host)};
      int index = addDevice(ip);
      if (index >= 0) {
        memcpy(devices[index].mac, eth->addr, 6);
        devices[index].sources |= SRC_ARP;
      }
    }
  }
  arpNext = last + 1;
  char text[40];
  snprintf(text, sizeof(text), "ARP %d/%d", min(arpNext - 1, rangeHigh), rangeHigh);
  const int span = rangeHigh - rangeLow + 1;
  say(text, (arpPass * span + (arpNext - rangeLow)) * 15 / (2 * span));
  if (arpNext > rangeHigh) {
    if (arpPass == 0) {
      arpPass = 1;
      arpNext = rangeLow;
    } else {
      phase = Phase::MDNS;
      mdnsIndex = 0;
    }
  }
}

}  // namespace

// ------------------------------------------------------------------ interface

const char* lanKindCode(NetKind kind) {
  switch (kind) {
    case NetKind::ROUTER: return "RTR";
    case NetKind::COMPUTER: return "PC";
    case NetKind::MAC: return "MAC";
    case NetKind::PHONE: return "PHN";
    case NetKind::RASPI: return "RPI";
    case NetKind::TV: return "TV";
    case NetKind::SPEAKER: return "SPK";
    case NetKind::CONSOLE: return "CON";
    case NetKind::PRINTER: return "PRN";
    case NetKind::MEDIA: return "MED";
    case NetKind::IOT: return "IOT";
    case NetKind::UNIX: return "NIX";
    default: return "???";
  }
}

const char* lanKindName(NetKind kind) {
  switch (kind) {
    case NetKind::ROUTER: return "ROUTER";
    case NetKind::COMPUTER: return "COMPUTER";
    case NetKind::MAC: return "MAC";
    case NetKind::PHONE: return "PHONE / TABLET";
    case NetKind::RASPI: return "RASPBERRY PI";
    case NetKind::TV: return "TELEVISION";
    case NetKind::SPEAKER: return "SMART SPEAKER";
    case NetKind::CONSOLE: return "GAMES CONSOLE";
    case NetKind::PRINTER: return "PRINTER";
    case NetKind::MEDIA: return "MEDIA PLAYER";
    case NetKind::IOT: return "SMART DEVICE";
    case NetKind::UNIX: return "UNIX HOST";
    default: return "UNIDENTIFIED";
  }
}

bool lanStart() {
  if (state == LanState::SCANNING) return true;
  if (WiFi.status() != WL_CONNECTED) {
    state = LanState::NO_WIFI;
    say("NOT ON WI-FI", 0);
    return false;
  }
  IPAddress ip = WiFi.localIP();
  IPAddress mask = WiFi.subnetMask();
  const bool isPrivate = ip[0] == 10 || (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) ||
                         (ip[0] == 192 && ip[1] == 168);
  if (!isPrivate) {
    // Probing a public network is somebody else's business, not an inventory.
    state = LanState::REFUSED;
    say("NOT A PRIVATE NETWORK", 0);
    return false;
  }
  for (int i = 0; i < 4; ++i) selfIp[i] = ip[i];
  IPAddress gate = WiFi.gatewayIP();
  for (int i = 0; i < 4; ++i) gateIp[i] = gate[i];
  for (int i = 0; i < 3; ++i) net3[i] = ip[i];
  if (mask[3] == 0 || mask[3] == 255) {
    rangeLow = 1;
    rangeHigh = 254;
  } else {
    rangeLow = (ip[3] & mask[3]) + 1;
    rangeHigh = (ip[3] | static_cast<uint8_t>(~mask[3])) - 1;
  }
  deviceCount = 0;
  lanSelected = -1;
  arpNext = rangeLow;
  arpPass = 0;
  state = LanState::SCANNING;
  phase = Phase::ARP;
  say("ARP", 0);
  return true;
}

void lanCancel() {
  if (state != LanState::SCANNING) return;
  udp.stop();
  if (mdnsOwned) {
    mdns_free();
    mdnsOwned = false;
  }
  phase = Phase::IDLE;
  state = LanState::DONE;
  for (int i = 0; i < deviceCount; ++i) {
    identifyMaker(devices[i]);
    devices[i].kind = classify(devices[i]);
  }
  char text[40];
  snprintf(text, sizeof(text), "STOPPED  %d DEVICES", deviceCount);
  say(text, 100);
}

void lanTick() {
  if (state != LanState::SCANNING) return;
  if (WiFi.status() != WL_CONNECTED) {
    lanCancel();
    state = LanState::NO_WIFI;
    say("WI-FI LOST", 0);
    return;
  }
  switch (phase) {
    case Phase::ARP: stepArp(); break;
    case Phase::MDNS: stepMdns(); break;
    case Phase::SSDP: stepSsdp(); break;
    case Phase::NBNS: stepNbns(); break;
    case Phase::PORTS: stepPorts(); break;
    default: break;
  }
}

LanState lanState() { return state; }
bool lanBusy() { return state == LanState::SCANNING; }
int lanCount() { return deviceCount; }
const NetDevice& lanDevice(int index) {
  static const NetDevice none;
  return (index >= 0 && index < deviceCount) ? devices[index] : none;
}
const char* lanStatus() { return statusText; }
int lanProgress() { return progress; }
uint32_t lanRevision() { return revision; }
uint32_t lanFinishedAt() { return finishedAt; }
