#include "storage.h"

#include <SD.h>
#include <SPI.h>
#include <string.h>

#include "protocol.h"

namespace {

SPIClass sdSpi(VSPI);
File logFile;
uint32_t lastFlush = 0;

void sanitise(const char* input, char* out, size_t size) {
  size_t written = 0;
  for (const char* cursor = input; *cursor != '\0' && written + 1 < size; ++cursor) {
    char c = *cursor;
    bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                c == '-' || c == '_';
    out[written++] = safe ? c : '_';
  }
  out[written] = '\0';
}

}  // namespace

bool storageBegin() {
  sdSpi.begin(PIN_SD_SCLK, PIN_SD_MISO, PIN_SD_MOSI, PIN_SD_CS);
  sdReady = SD.begin(PIN_SD_CS, sdSpi, 10000000);
  return sdReady;
}

void storageOpenSession(const char* hostId) {
  if (!sdReady || hostId == nullptr || hostId[0] == '\0') return;
  if (logFile) logFile.close();
  SD.mkdir("/sessions");
  char safe[24];
  sanitise(hostId, safe, sizeof(safe));
  char path[64];
  // millis() is the only clock the CYD has before the host sends a timestamp;
  // it is enough to keep successive sessions from colliding.
  snprintf(path, sizeof(path), "/sessions/%s_%lu.ndjson", safe, static_cast<unsigned long>(millis()));
  logFile = SD.open(path, FILE_APPEND);
  lastFlush = millis();
}

void storageAppend(const char* line) {
  if (!sdReady || !logFile || line == nullptr) return;
  logFile.println(line);
  if (millis() - lastFlush > LOG_FLUSH_MS) {
    logFile.flush();
    lastFlush = millis();
  }
}

void storageFlush() {
  if (sdReady && logFile) logFile.flush();
}

void storageListSessions() {
  sessionCount = 0;
  if (!sdReady) return;
  File folder = SD.open("/sessions");
  if (!folder) return;
  if (!folder.isDirectory()) {
    folder.close();
    return;
  }
  while (sessionCount < MAX_SESSIONS) {
    File entry = folder.openNextFile();
    if (!entry) break;
    if (!entry.isDirectory()) {
      const char* name = entry.name();
      // Depending on core version this is either a bare name or a full path.
      const char* slash = strrchr(name, '/');
      setField(sessionFiles[sessionCount], sizeof(sessionFiles[0]), slash ? slash + 1 : name);
      ++sessionCount;
    }
    entry.close();
  }
  folder.close();
}

bool storageLoadSession(const char* fileName) {
  if (!sdReady || fileName == nullptr) return false;
  char path[80];
  if (fileName[0] == '/') snprintf(path, sizeof(path), "%s", fileName);
  else snprintf(path, sizeof(path), "/sessions/%s", fileName);

  if (!ensureViewed()) return false;  // out of memory: keep showing the host
  File file = SD.open(path);
  if (!file) return false;

  Context& target = *viewedContext;
  resetContext(target);
  initialiseGroups(target);
  setField(target.host.name, sizeof(target.host.name), "SAVED HOST");

  static char buffer[SERIAL_LINE_MAX];
  bool sawSnapshot = false;
  while (file.available()) {
    size_t length = file.readBytesUntil('\n', buffer, sizeof(buffer) - 1);
    buffer[length] = '\0';
    if (length == 0) continue;
    // Strip a trailing CR from a card written on Windows.
    if (buffer[length - 1] == '\r') buffer[length - 1] = '\0';
    RecordKind kind = handleLine(buffer, target, true);
    if (kind == RecordKind::SNAPSHOT) sawSnapshot = true;
  }
  file.close();
  target.valid = sawSnapshot;
  return sawSnapshot;
}
