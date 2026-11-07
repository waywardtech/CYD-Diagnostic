#include "wifi_portal.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <SD.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

namespace {

WebServer portal(80);
Preferences preferences;
bool running = false;
bool attempted = false;
char research[232] = "No lookup yet";

const char* kPortalPage =
    "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>CYD System Inspector</title><style>body{background:#081008;color:#bfffbf;"
    "font:16px monospace;padding:1em}input{display:block;width:95%;margin:.7em 0;padding:.7em}"
    "button{padding:.8em;background:#0b3;color:#000;border:0}</style>"
    "<h2>CYD SYSTEM INSPECTOR</h2><p>Connect this CYD to Wi-Fi. Credentials are stored only on "
    "this device and are never transmitted.</p><form method=post action=/save>"
    "<input name=ssid placeholder='Wi-Fi name' required>"
    "<input name=pass type=password placeholder='Password'>"
    "<button>Save and connect</button></form>";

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

}  // namespace

bool portalRunning() { return running; }
const char* researchText() { return research; }

void wifiBegin() {
  if (running || attempted) return;
  preferences.begin("inspector", true);
  String ssid = preferences.getString("ssid", "");
  String pass = preferences.getString("pass", "");
  preferences.end();
  if (ssid.isEmpty()) return;
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), pass.c_str());
  attempted = true;
}

void startPortal() {
  WiFi.disconnect(true, true);
  delay(100);
  WiFi.mode(WIFI_AP);
  WiFi.softAP("CYD-INSPECTOR");
  portal.on("/", HTTP_GET, []() { portal.send(200, "text/html", kPortalPage); });
  portal.on("/save", HTTP_POST, []() {
    preferences.begin("inspector", false);
    preferences.putString("ssid", portal.arg("ssid"));
    preferences.putString("pass", portal.arg("pass"));
    preferences.end();
    portal.send(200, "text/html",
                "<body style='background:#081008;color:#bfffbf;font:16px monospace'>"
                "<h2>Saved.</h2><p>Return to the CYD; it is joining the network.</p></body>");
    stopPortal();
    attempted = false;  // let wifiBegin() pick up the new credentials
  });
  portal.begin();
  running = true;
}

void stopPortal() {
  if (!running) return;
  portal.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  running = false;
}

void wifiLoop() {
  if (running) portal.handleClient();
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
