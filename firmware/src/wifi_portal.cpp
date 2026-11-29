#include "wifi_portal.h"

#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <SD.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WiFiUdp.h>
#include <esp_system.h>

#include "agent_bundle.h"

namespace {

WebServer portal(80);
Preferences preferences;
WiFiUDP ssdp;
char research[232] = "No lookup yet";

constexpr const char* kHotspotSsid = "CYD-INSPECTOR";
constexpr const char* kHostName = "cyd";
// Where the served setup scripts learn their own address: the CYD swaps this
// for the real base URL as it sends them.
constexpr const char* kBaseMarker = "@@CYD_BASE@@";
constexpr uint32_t kJoinWaitMs = 12000;   // how long the saved Wi-Fi gets to answer
constexpr uint32_t kLanLostMs = 15000;    // LAN dropped this long: fall back to the hotspot
constexpr uint32_t kLockoutMs = 60000;
constexpr uint8_t kWrongCodesAllowed = 5;

PortalMode mode = PortalMode::OFF;
bool attempted = false;  // wifiBegin() has already tried the saved network
bool handlersAdded = false;
bool serverUp = false;
bool mdnsUp = false;
bool ssdpUp = false;
bool pendingJoin = false;
uint32_t joinDeadline = 0;
uint32_t lanLostSince = 0;

char accessKey[9] = "";    // hotspot Wi-Fi key
char accessCode[7] = "";   // six digits, in every address this serves
char address[16] = "";
char networkName[33] = "";
char baseUrl[44] = "";     // http://a.b.c.d/dddddd
char udn[48] = "";

bool pageOpened = false;
bool setupFetched = false;
bool agentFetched = false;
uint8_t wrongCodes = 0;
uint32_t lockedUntil = 0;

const char* kStyle =
    "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>CYD System Inspector</title><style>body{background:#081008;color:#bfffbf;"
    "font:16px monospace;padding:1em;max-width:42em}input,select{display:block;width:95%;"
    "margin:.7em 0;padding:.7em}button{padding:.6em .9em;background:#0b3;color:#000;border:0;"
    "margin:.3em 0}pre{background:#000;border:1px solid #2a4;padding:.8em;white-space:pre-wrap;"
    "word-break:break-all}a{color:#7f7}h3{margin:1.4em 0 .3em}summary{cursor:pointer;"
    "margin:1em 0}</style>";

void urlEncode(const char* input, char* out, size_t size) {
  static const char* hex = "0123456789ABCDEF";
  size_t written = 0;
  for (const char* cursor = input; *cursor != '\0' && written + 4 < size; ++cursor) {
    unsigned char c = static_cast<unsigned char>(*cursor);
    if (isalnum(c) || c == '-' || c == '_' || c == '.') {
      out[written++] = static_cast<char>(c);
    } else {
      out[written++] = '%';
      out[written++] = hex[(c >> 4) & 0x0F];
      out[written++] = hex[c & 0x0F];
    }
  }
  out[written] = '\0';
}

String htmlEscape(const String& text) {
  String out;
  out.reserve(text.length() + 8);
  for (size_t i = 0; i < text.length(); ++i) {
    char c = text[i];
    if (c == '&') out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '"') out += "&quot;";
    else if (c == '\'') out += "&#39;";
    else out += c;
  }
  return out;
}

// ------------------------------------------------------------------ secrets

// The hotspot key is read off the CYD's own screen: only someone holding the
// device can join it, and nobody in radio range can read what is typed into
// the Wi-Fi form. No 0/O or 1/I/L.
//
// The code is in every address the CYD serves. On a hotspot it is a second
// check; on a home network, where anyone can reach port 80, it is what keeps
// the installer and the Wi-Fi form for whoever can see the screen.
void makeSecrets() {
  static const char* alphabet = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
  const size_t length = strlen(alphabet);
  if (accessKey[0] == '\0') {
    for (int i = 0; i < 8; ++i) accessKey[i] = alphabet[esp_random() % length];
    accessKey[8] = '\0';
  }
  if (accessCode[0] == '\0') {
    snprintf(accessCode, sizeof(accessCode), "%06lu",
             static_cast<unsigned long>(esp_random() % 1000000UL));
  }
}

void clearSecrets() {
  accessKey[0] = '\0';
  accessCode[0] = '\0';
}

void resetProgress() {
  pageOpened = false;
  setupFetched = false;
  agentFetched = false;
  wrongCodes = 0;
  lockedUntil = 0;
}

bool savedWifi(String& ssid, String& pass) {
  preferences.begin("inspector", true);
  ssid = preferences.getString("ssid", "");
  pass = preferences.getString("pass", "");
  preferences.end();
  return !ssid.isEmpty();
}

void setAddress(const IPAddress& ip) {
  strlcpy(address, ip.toString().c_str(), sizeof(address));
  snprintf(baseUrl, sizeof(baseUrl), "http://%s/%s", address, accessCode);
}

// --------------------------------------------------------------------- pages

enum class Os : uint8_t { WINDOWS, MAC, LINUX, OTHER };

Os detectOs(const String& agent) {
  if (agent.indexOf("Windows") >= 0) return Os::WINDOWS;
  if (agent.indexOf("iPhone") >= 0 || agent.indexOf("iPad") >= 0 || agent.indexOf("Android") >= 0) {
    return Os::OTHER;
  }
  if (agent.indexOf("Macintosh") >= 0) return Os::MAC;
  if (agent.indexOf("Linux") >= 0 || agent.indexOf("X11") >= 0) return Os::LINUX;
  return Os::OTHER;
}

// A shell, not a browser: the answer should be text it can read and pipe.
bool isCommandLine(const String& agent) {
  if (agent.length() == 0) return true;
  static const char* tools[] = {"curl/", "Wget", "wget", "PowerShell", "HTTPie", "python-requests",
                                "Go-http-client", "libwww", "fetch"};
  for (const char* tool : tools) {
    if (agent.indexOf(tool) >= 0) return true;
  }
  return false;
}

void addOsBlock(String& page, Os os) {
  const String base = baseUrl;
  if (os == Os::WINDOWS) {
    page += "<h3>WINDOWS</h3><p>Open PowerShell (Start, type powershell), paste this and press "
            "Enter. No administrator rights are needed.</p><pre id=w>powershell -NoProfile "
            "-ExecutionPolicy Bypass -Command \"irm ";
    page += base + "/setup.ps1 | iex\"</pre><button onclick=\"cp('w')\">Copy</button> <a href=\"/";
    page += String(accessCode) + "/setup.ps1\">read it first</a>";
  } else if (os == Os::MAC) {
    page += "<h3>MAC</h3><p>Open Terminal, paste this and press Return.</p><pre id=m>curl -fsSL ";
    page += base + "/setup.sh | bash</pre><button onclick=\"cp('m')\">Copy</button> <a href=\"/";
    page += String(accessCode) + "/setup.sh\">read it first</a>";
  } else {
    page += "<h3>LINUX / RASPBERRY PI</h3><p>Open a terminal, paste this and press Enter. No "
            "root is needed.</p><pre id=l>curl -fsSL ";
    page += base + "/setup.sh | bash</pre><button onclick=\"cp('l')\">Copy</button> <a href=\"/";
    page += String(accessCode) + "/setup.sh\">read it first</a>";
  }
}

// The landing page, for whoever opened the CYD's address with its code. The
// computer's own operating system goes first; the others stay one tap away.
String landingPage(const String& userAgent) {
  const Os mine = detectOs(userAgent);
  String page = kStyle;
  page += "<h2>CYD SYSTEM INSPECTOR</h2>";
  if (mine == Os::OTHER) {
    page += "<p>This looks like a phone or tablet. The agent installs on a computer: open this "
            "page on the Windows, Mac or Linux machine you want the CYD to watch.</p>";
  } else {
    page += "<p>Run one line, once. The CYD will start showing this computer.</p>";
  }
  page += "<p>It copies a small agent into your user folder, starts it when you sign in, and "
          "reads only CPU, memory, storage, network and the computer's name. It sends them over "
          "the USB cable to the CYD and nowhere else. It can be removed again with the "
          "uninstall script it leaves beside it.</p>";
  if (mine != Os::OTHER) addOsBlock(page, mine);
  page += "<details";
  if (mine == Os::OTHER) page += " open";
  page += "><summary>OTHER COMPUTERS</summary>";
  if (mine != Os::WINDOWS) addOsBlock(page, Os::WINDOWS);
  if (mine != Os::MAC) addOsBlock(page, Os::MAC);
  if (mine != Os::LINUX) addOsBlock(page, Os::LINUX);
  page += "</details><h3>NO BROWSER (SSH, HEADLESS)</h3><p>Any shell that has curl or wget can do it "
          "without this page; the CYD picks the right script.</p><pre id=h>curl -fsSL ";
  page += String(baseUrl) + "/i | bash</pre><button onclick=\"cp('h')\">Copy</button>";
  page += "<p><a href=\"/" + String(accessCode) + "/wifi\">Join a Wi-Fi network instead</a></p>"
          "<script>function cp(i){var e=document.getElementById(i),r=document.createRange();"
          "r.selectNodeContents(e);var s=getSelection();s.removeAllRanges();s.addRange(r);"
          "try{document.execCommand('copy')}catch(x){}}</script>";
  return page;
}

// The same thing as plain text, for curl and PowerShell.
String commandLinePage() {
  const String base = baseUrl;
  String text = "CYD System Inspector: set up this computer\n\n";
  text += "Linux, macOS, Raspberry Pi, any shell with curl or wget:\n";
  text += "  curl -fsSL " + base + "/i | bash\n";
  text += "  wget -qO- " + base + "/i | bash\n\n";
  text += "Windows PowerShell:\n";
  text += "  irm " + base + "/setup.ps1 | iex\n\n";
  text += "It copies a small agent into your user folder, starts it at login, and starts it\n"
          "now. The agent reads CPU, memory, storage, network and the computer's name and\n"
          "sends them to the CYD over USB, nowhere else. No root. The script leaves an\n"
          "uninstall script beside the agent.\n\n";
  text += "Read it first:  curl -fsSL " + base + "/setup.sh   (or setup.ps1)\n";
  return text;
}

String codeForm(bool wrong) {
  String page = kStyle;
  page += "<h2>CYD SYSTEM INSPECTOR</h2><p>Type the six digits shown on the CYD's screen.</p>";
  if (wrong) page += "<p>That was not the code.</p>";
  page += "<form method=get action=/><input name=c inputmode=numeric autocomplete=off "
          "maxlength=6 placeholder='six digits' autofocus><button>Open</button></form>";
  return page;
}

String wifiPage() {
  String page = kStyle;
  page += "<h2>CYD SYSTEM INSPECTOR</h2><p>Choose the Wi-Fi network for this CYD to join. The "
          "password is stored only on the CYD and is never sent anywhere.</p>";
  page += "<form method=post action=\"/" + String(accessCode) + "/save\">";
  const int found = WiFi.scanNetworks(false, false, false, 300);
  page += "<select name=pick><option value=''>Choose a network</option>";
  String seen = "|";
  int listed = 0;
  for (int i = 0; i < found && listed < 15; ++i) {
    String name = WiFi.SSID(i);
    if (name.isEmpty() || seen.indexOf("|" + name + "|") >= 0) continue;
    seen += name + "|";
    const String safe = htmlEscape(name);
    page += "<option value=\"" + safe + "\">" + safe + "</option>";
    ++listed;
  }
  WiFi.scanDelete();
  page += "</select><input name=ssid placeholder='or type a name (a hidden network)'>"
          "<input name=pass type=password placeholder='Password'>"
          "<button>Save and connect</button></form>"
          "<p>The CYD will join it and show its address on its own screen. If it cannot join, "
          "it goes back to this hotspot.</p>";
  return page;
}

// ------------------------------------------------------------ the web server

bool locked() {
  return lockedUntil != 0 && static_cast<int32_t>(millis() - lockedUntil) < 0;
}

void noteWrongCode() {
  if (++wrongCodes >= kWrongCodesAllowed) {
    lockedUntil = millis() + kLockoutMs;
    wrongCodes = 0;
  }
}

void serveScript(const char* name) {
  const BundleFile* file = bundleFind(name);
  if (file == nullptr) {
    portal.send(404, "text/plain", "not found\n");
    return;
  }
  const bool isSetup = strncmp(name, "setup.", 6) == 0;
  if (isSetup) setupFetched = true;
  else agentFetched = true;
  portal.sendHeader("Cache-Control", "no-store");
  if (isSetup) {
    String body(file->data);
    body.replace(kBaseMarker, baseUrl);
    portal.send(200, "text/plain; charset=utf-8", body);
  } else {
    portal.send_P(200, "text/plain; charset=utf-8", file->data, file->size);
  }
}

void serveDescription() {
  String xml = "<?xml version=\"1.0\"?><root xmlns=\"urn:schemas-upnp-org:device-1-0\">"
               "<specVersion><major>1</major><minor>0</minor></specVersion><device>"
               "<deviceType>urn:schemas-upnp-org:device:Basic:1</deviceType>"
               "<friendlyName>CYD System Inspector</friendlyName>"
               "<manufacturer>CYD System Inspector</manufacturer>"
               "<modelName>System Inspector</modelName><UDN>";
  xml += udn;
  // The front door, not the code: opening it asks for the digits on the screen.
  xml += "</UDN><presentationURL>http://";
  xml += address;
  xml += "/</presentationURL></device></root>";
  portal.send(200, "text/xml", xml);
}

void saveWifi() {
  String ssid = portal.arg("ssid");
  ssid.trim();
  if (ssid.isEmpty()) ssid = portal.arg("pick");
  if (ssid.isEmpty()) {
    portal.send(400, "text/html", String(kStyle) + "<p>Choose or type a network name.</p>");
    return;
  }
  preferences.begin("inspector", false);
  preferences.putString("ssid", ssid);
  preferences.putString("pass", portal.arg("pass"));
  preferences.end();
  portal.send(200, "text/html",
              String(kStyle) + "<h2>Saved.</h2><p>The CYD is joining <b>" + htmlEscape(ssid) +
                  "</b>. This connection will drop now. Look at the CYD's screen: it shows the "
                  "new address, or its hotspot again if it could not join.</p>");
  portal.client().flush();
  pendingJoin = true;  // acted on once this request has been answered
}

// Everything the CYD serves comes through here, so that every address can be
// checked for the code before anything is handed out.
void handleRequest() {
  const String uri = portal.uri();
  if (uri == "/upnp.xml") {
    serveDescription();
    return;
  }
  const String agent = portal.header("User-Agent");
  const bool shell = isCommandLine(agent);
  if (locked()) {
    portal.send(429, "text/plain",
                "Too many wrong codes. Wait a minute, then read the code again on the CYD.\n");
    return;
  }
  if (uri == "/") {
    if (portal.hasArg("c")) {
      String given = portal.arg("c");
      given.trim();
      if (given == accessCode) {
        pageOpened = true;
        portal.sendHeader("Location", String("/") + accessCode);
        portal.send(302, "text/plain", "");
      } else {
        noteWrongCode();
        portal.send(403, "text/html", codeForm(true));
      }
      return;
    }
    if (shell) {
      portal.send(200, "text/plain",
                  String("CYD System Inspector. Add the six-digit code from the CYD's screen:\n") +
                      "  http://" + address + "/<code>\n");
    } else {
      portal.send(200, "text/html", codeForm(false));
    }
    return;
  }
  // /dddddd or /dddddd/something. Anything else is not for us and costs nothing.
  bool digits = uri.length() >= 7 && uri[0] == '/';
  for (int i = 1; digits && i < 7; ++i) digits = isdigit(static_cast<unsigned char>(uri[i]));
  if (!digits || (uri.length() > 7 && uri[7] != '/')) {
    portal.send(404, "text/plain", "not found\n");
    return;
  }
  if (uri.substring(1, 7) != accessCode) {
    noteWrongCode();
    portal.send(404, "text/plain", "not found\n");
    return;
  }
  wrongCodes = 0;
  pageOpened = true;
  const String rest = uri.substring(7);
  const bool post = portal.method() == HTTP_POST;
  if (rest.isEmpty() || rest == "/") {
    if (shell) portal.send(200, "text/plain", commandLinePage());
    else portal.send(200, "text/html", landingPage(agent));
  } else if (rest == "/i") {
    serveScript(agent.indexOf("PowerShell") >= 0 ? "setup.ps1" : "setup.sh");
  } else if (rest == "/setup.ps1") {
    serveScript("setup.ps1");
  } else if (rest == "/setup.sh") {
    serveScript("setup.sh");
  } else if (rest == "/cyd-agent.ps1") {
    serveScript("cyd-agent.ps1");
  } else if (rest == "/cyd-agent.sh") {
    serveScript("cyd-agent.sh");
  } else if (rest == "/wifi" && !post) {
    portal.send(200, "text/html", wifiPage());
  } else if (rest == "/save" && post) {
    saveWifi();
  } else {
    portal.send(404, "text/plain", "not found\n");
  }
}

void startServer() {
  if (!handlersAdded) {
    const char* keys[] = {"User-Agent"};
    portal.collectHeaders(keys, 1);
    portal.onNotFound(handleRequest);
    handlersAdded = true;
  }
  if (serverUp) return;
  portal.begin();
  serverUp = true;
}

void stopServer() {
  if (!serverUp) return;
  portal.stop();
  serverUp = false;
}

// ---------------------------------------------------- discovery on the LAN

// A UPnP announcement is what makes the CYD show up in Windows Explorer's
// Network folder, where double-clicking it opens the front door in a browser.
// Bonjour (cyd.local) covers macOS and most Linux desktops.
const IPAddress kSsdpGroup(239, 255, 255, 250);
constexpr const char* kDeviceType = "urn:schemas-upnp-org:device:Basic:1";

void makeUdn() {
  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(udn, sizeof(udn), "uuid:8a1c0e55-2f4d-4b1a-9c3e-%02x%02x%02x%02x%02x%02x", mac[0],
           mac[1], mac[2], mac[3], mac[4], mac[5]);
}

void usnFor(const char* nt, char* out, size_t size) {
  if (strcmp(nt, udn) == 0) snprintf(out, size, "%s", udn);
  else snprintf(out, size, "%s::%s", udn, nt);
}

void ssdpAnnounce(const char* state) {
  const char* targets[3] = {"upnp:rootdevice", udn, kDeviceType};
  for (const char* nt : targets) {
    char usn[110];
    usnFor(nt, usn, sizeof(usn));
    ssdp.beginPacket(kSsdpGroup, 1900);
    ssdp.printf("NOTIFY * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nCACHE-CONTROL: max-age=1800\r\n"
                "LOCATION: http://%s/upnp.xml\r\nNT: %s\r\nNTS: %s\r\n"
                "SERVER: ESP32 UPnP/1.0 CYD/1.0\r\nUSN: %s\r\n\r\n",
                address, nt, state, usn);
    ssdp.endPacket();
  }
}

void ssdpBegin() {
  makeUdn();
  ssdpUp = ssdp.beginMulticast(kSsdpGroup, 1900);
  if (ssdpUp) ssdpAnnounce("ssdp:alive");
}

void ssdpPoll() {
  if (!ssdpUp) return;
  const int size = ssdp.parsePacket();
  if (size <= 0) return;
  char packet[400];
  int length = ssdp.read(packet, sizeof(packet) - 1);
  if (length <= 0) return;
  packet[length] = '\0';
  if (strncmp(packet, "M-SEARCH", 8) != 0) return;
  // The ST line says what they are looking for.
  const char* line = strcasestr(packet, "\nST:");
  if (line == nullptr) return;
  line += 4;
  while (*line == ' ') ++line;
  char st[96];
  size_t n = 0;
  while (line[n] != '\0' && line[n] != '\r' && line[n] != '\n' && n < sizeof(st) - 1) {
    st[n] = line[n];
    ++n;
  }
  st[n] = '\0';
  const char* answer = nullptr;
  if (strcmp(st, "ssdp:all") == 0 || strcmp(st, "upnp:rootdevice") == 0) answer = "upnp:rootdevice";
  else if (strcmp(st, kDeviceType) == 0) answer = kDeviceType;
  else if (strcmp(st, udn) == 0) answer = udn;
  if (answer == nullptr) return;
  char usn[110];
  usnFor(answer, usn, sizeof(usn));
  ssdp.beginPacket(ssdp.remoteIP(), ssdp.remotePort());
  ssdp.printf("HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=1800\r\nEXT:\r\n"
              "LOCATION: http://%s/upnp.xml\r\nSERVER: ESP32 UPnP/1.0 CYD/1.0\r\nST: %s\r\n"
              "USN: %s\r\n\r\n",
              address, answer, usn);
  ssdp.endPacket();
}

void stopDiscovery() {
  if (ssdpUp) {
    ssdpAnnounce("ssdp:byebye");
    ssdp.stop();
    ssdpUp = false;
  }
  if (mdnsUp) {
    MDNS.end();  // the network survey needs the mDNS stack to itself
    mdnsUp = false;
  }
}

// -------------------------------------------------------------------- modes

void startLan() {
  strlcpy(networkName, WiFi.SSID().c_str(), sizeof(networkName));
  setAddress(WiFi.localIP());
  startServer();
  if (MDNS.begin(kHostName)) {
    MDNS.addService("http", "tcp", 80);
    mdnsUp = true;
  }
  ssdpBegin();
  lanLostSince = 0;
  mode = PortalMode::LAN;
}

// Joins the saved network and waits, without blocking the screen, to see
// whether it answers.
void beginJoin() {
  String ssid, pass;
  if (!savedWifi(ssid, pass)) return;
  pendingJoin = false;
  stopServer();
  stopDiscovery();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid.c_str(), pass.c_str());
  attempted = true;
  strlcpy(networkName, ssid.c_str(), sizeof(networkName));
  joinDeadline = millis() + kJoinWaitMs;
  mode = PortalMode::CONNECTING;
}

void beginHotspot() {
  makeSecrets();
  stopServer();
  stopDiscovery();
  // Left alone, the station side would drift back to the saved network and
  // take the hotspot's channel with it.
  WiFi.setAutoReconnect(false);
  WiFi.disconnect();
  WiFi.mode(WIFI_AP_STA);  // the station side is what scans for the Wi-Fi list
  if (!WiFi.softAP(kHotspotSsid, accessKey, 1, 0, 2)) {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    clearSecrets();
    attempted = false;
    mode = PortalMode::OFF;  // the screen shows the network as off, and START tries again
    return;
  }
  strlcpy(networkName, kHotspotSsid, sizeof(networkName));
  setAddress(WiFi.softAPIP());
  startServer();
  mode = PortalMode::HOTSPOT;
}

void portalTick() {
  switch (mode) {
    case PortalMode::CONNECTING:
      if (WiFi.status() == WL_CONNECTED) startLan();
      else if (static_cast<int32_t>(millis() - joinDeadline) >= 0) beginHotspot();
      break;
    case PortalMode::LAN:
      portal.handleClient();
      ssdpPoll();
      if (WiFi.status() == WL_CONNECTED) {
        lanLostSince = 0;
      } else if (lanLostSince == 0) {
        lanLostSince = millis();
      } else if (millis() - lanLostSince > kLanLostMs) {
        beginHotspot();
      }
      break;
    case PortalMode::HOTSPOT:
      portal.handleClient();
      break;
    default:
      break;
  }
  if (pendingJoin) beginJoin();
}

}  // namespace

PortalMode portalMode() { return mode; }
bool portalRunning() { return mode != PortalMode::OFF; }
const char* portalSsid() { return networkName; }
const char* portalKey() { return mode == PortalMode::HOTSPOT ? accessKey : ""; }
const char* portalCode() { return accessCode; }
const char* portalAddress() { return address; }
const char* portalUrl() { return baseUrl; }
const char* portalHostName() { return mode == PortalMode::LAN && mdnsUp ? "cyd.local" : ""; }
int portalClients() { return mode == PortalMode::HOTSPOT ? WiFi.softAPgetStationNum() : 0; }
bool portalPageOpened() { return pageOpened; }
bool portalSetupFetched() { return setupFetched; }
bool portalAgentFetched() { return agentFetched; }
const char* researchText() { return research; }

void wifiBegin() {
  if (mode != PortalMode::OFF || attempted) return;
  String ssid, pass;
  if (!savedWifi(ssid, pass)) return;
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), pass.c_str());
  attempted = true;
}

void startPortal() {
  if (mode != PortalMode::OFF) return;
  makeSecrets();
  resetProgress();
  String ssid, pass;
  if (WiFi.status() == WL_CONNECTED) startLan();
  else if (savedWifi(ssid, pass)) beginJoin();
  else beginHotspot();
}

void startHotspot() {
  if (mode == PortalMode::HOTSPOT) return;
  if (mode == PortalMode::OFF) {
    makeSecrets();
    resetProgress();
  }
  beginHotspot();
}

void stopPortal() {
  if (mode == PortalMode::OFF) return;
  stopServer();
  stopDiscovery();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  mode = PortalMode::OFF;
  pendingJoin = false;
  clearSecrets();
  // On the saved network already: do not drop it just to join it again.
  attempted = WiFi.status() == WL_CONNECTED;
}

void wifiLoop() {
  if (mode != PortalMode::OFF) portalTick();
  else wifiBegin();
}

void queueResearch(const HostInfo& host) {
  if (!sdReady || host.id[0] == '\0') return;
  File file = SD.open("/enrichment.ndjson", FILE_APPEND);
  if (!file) return;
  JsonDocument job;
  job["v"] = 2;
  job["type"] = "pending";
  job["host_id"] = host.id;
  job["name"] = host.name;
  job["model"] = host.model;
  serializeJson(job, file);
  file.println();
  file.close();
}

// Explicitly triggered, read-only public-documentation lookup. Only the model
// name is sent; no telemetry, no identifiers, and never automatically.
void runResearch(const HostInfo& host) {
  if (WiFi.status() != WL_CONNECTED) {
    setField(research, sizeof(research), "Wi-Fi is not connected. Tap WI-FI to set it up.");
    return;
  }
  if (host.model[0] == '\0') {
    setField(research, sizeof(research), "The host did not report a hardware model.");
    return;
  }
  char encoded[160];
  urlEncode(host.model, encoded, sizeof(encoded));
  String url = String("https://en.wikipedia.org/api/rest_v1/page/summary/") + encoded;

  // No certificate pinning: the ESP32 cannot carry a trust store and this is a
  // public read-only endpoint. Use it on a network you trust.
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(8000);
  http.setUserAgent("CYD-System-Inspector/0.3");
  if (!http.begin(client, url)) {
    setField(research, sizeof(research), "Could not start the lookup.");
    return;
  }
  int code = http.GET();
  String body = code == HTTP_CODE_OK ? http.getString() : String();
  http.end();
  if (body.isEmpty()) {
    setField(research, sizeof(research), "Documentation lookup unavailable.");
    return;
  }
  JsonDocument result;
  if (deserializeJson(result, body)) {
    setField(research, sizeof(research), "The lookup response was unreadable.");
    return;
  }
  const char* extract = result["extract"] | "No summary found.";
  setField(research, sizeof(research), extract);
  if (sdReady) {
    File file = SD.open("/enrichment.ndjson", FILE_APPEND);
    if (file) {
      file.println(body);
      file.close();
    }
  }
}
