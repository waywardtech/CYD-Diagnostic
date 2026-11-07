#include "probe.h"

#include <SD.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <stdio.h>
#include <string.h>

#include "soc/uart_reg.h"
#include "state.h"

ProbeReport probeReport;

namespace {

// ---------------------------------------------------------------------------
// Reset provenance.
//
// On the ESP32 an EN-pin reset reports itself as ESP_RST_POWERON -- the SDK
// header says ESP_RST_EXT is "not applicable for ESP32" -- so the reset reason
// alone cannot tell "someone pulled EN low" from "I was just plugged in".
//
// RTC no-init memory can. It survives a reset but not a loss of power. So a
// boot that finds the magic word still in place happened without VDD ever
// dropping, which on this board means the bridge pulled EN low: a host
// opened the serial port. A charger cannot do that.
//
// Measured on an ESP32-2432S028R rather than assumed, because the detail
// matters:
//
//   - RTS drives EN. Toggling RTS resets the chip.
//   - DTR drives IO0 (boot mode). Pulsing DTR alone does NOT reset it.
//   - The trigger is an EDGE, not a level. A host that opens the port while
//     RTS is already asserted from a previous session produces no edge and
//     no reset, so the signal can be missed.
//
// Which is the other reason the POWER verdict is worded as "consistent with"
// rather than "is": absence of a reset is not absence of a host.
// ---------------------------------------------------------------------------
constexpr uint32_t RTC_MAGIC = 0x50524231;  // "PRB1"

RTC_NOINIT_ATTR uint32_t rtcMagic;
RTC_NOINIT_ATTR uint32_t rtcBootCount;
RTC_NOINIT_ATTR uint32_t rtcLastUptimeMs;

// ---------------------------------------------------------------------------
// Rolling capture
// ---------------------------------------------------------------------------
uint8_t capture[PROBE_CAPTURE_BYTES];
int captureCount = 0;
int captureHead = 0;

uint32_t firstByteAt = 0;
uint32_t lastByteAt = 0;
uint32_t windowStart = 0;
uint32_t windowBytes = 0;
bool agentSeen = false;

// Burst timing. A GPS speaks once a second; a console is silent until you
// type. The gap between bursts identifies a surprising number of devices.
uint32_t lastBurstAt = 0;
uint32_t burstGaps[4] = {0, 0, 0, 0};
uint8_t burstGapCount = 0;
constexpr uint32_t BURST_QUIET_MS = 250;

void pushCapture(uint8_t value) {
  capture[captureHead] = value;
  captureHead = (captureHead + 1) % PROBE_CAPTURE_BYTES;
  if (captureCount < PROBE_CAPTURE_BYTES) ++captureCount;
}

// Copies the ring into a flat buffer, oldest first. Fingerprint matching
// wants contiguous bytes and 512 of them is nothing on this chip.
int flatten(uint8_t* out) {
  int start = (captureCount == PROBE_CAPTURE_BYTES) ? captureHead : 0;
  for (int i = 0; i < captureCount; ++i) {
    out[i] = capture[(start + i) % PROBE_CAPTURE_BYTES];
  }
  return captureCount;
}

bool contains(const uint8_t* data, int length, const char* needle) {
  int n = static_cast<int>(strlen(needle));
  if (n == 0 || n > length) return false;
  for (int i = 0; i <= length - n; ++i) {
    if (memcmp(data + i, needle, n) == 0) return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Fingerprints
//
// Each entry scores `base` for the first hit and `perHit` for every needle
// after it, capped at 100. The needles are chosen to be things that appear in
// the first few hundred bytes of a stream, because that is all we keep.
// ---------------------------------------------------------------------------
struct Fingerprint {
  const char* name;
  uint8_t base;
  uint8_t perHit;
  const char* needles[6];
};

const Fingerprint kFingerprints[] = {
    {"NMEA GNSS RECEIVER", 55, 15, {"$GPGGA", "$GNRMC", "$GPRMC", "$GNGGA", "$GPGSV", nullptr}},
    {"U-BLOX BINARY (UBX)", 60, 20, {"\xb5\x62", nullptr}},
    {"CELLULAR MODEM (AT)", 45, 15, {"AT+", "\r\nOK\r\n", "+CME ERROR", "NO CARRIER", "RING", nullptr}},
    {"U-BOOT BOOTLOADER", 55, 20, {"U-Boot", "Hit any key to stop", "autoboot", "=> ", nullptr}},
    {"LINUX KERNEL CONSOLE", 50, 20, {"Booting Linux", "[    0.000000]", "Kernel command line", "systemd[1]", nullptr}},
    {"UNIX LOGIN PROMPT", 45, 18, {"login:", "Password:", "Last login", "$ ", nullptr}},
    {"CISCO IOS", 55, 20, {"Press RETURN to get started", "%SYS-5-CONFIG_I", "Router>", "Switch#", nullptr}},
    {"MIKROTIK ROUTEROS", 60, 20, {"MikroTik", "RouterOS", nullptr}},
    {"ESP32 / ESP8266 ROM", 50, 18, {"ets Jul 29 2019", "ets Jun  8 2016", "rst:0x", "boot:0x", "waiting for download", nullptr}},
    {"RASPBERRY PI FIRMWARE", 50, 20, {"Raspberry Pi", "bootcode.bin", "start4.elf", nullptr}},
    {"PPP FRAMING", 55, 20, {"\x7e\xff\x7d", nullptr}},
    {"JSON DEVICE", 35, 15, {"{\"", "\":", nullptr}},
    {"NETWORK SYSLOG", 40, 18, {"kernel:", "daemon.info", "<30>", nullptr}},
};
constexpr int FINGERPRINT_COUNT = sizeof(kFingerprints) / sizeof(kFingerprints[0]);

void addGuess(const char* name, uint8_t confidence) {
  if (confidence == 0) return;
  // Insertion sort into a three-deep ranked list.
  for (int i = 0; i < PROBE_MAX_GUESSES; ++i) {
    if (i >= probeReport.guessCount) {
      probeReport.guesses[i] = {name, confidence};
      ++probeReport.guessCount;
      return;
    }
    if (confidence > probeReport.guesses[i].confidence) {
      for (int j = PROBE_MAX_GUESSES - 1; j > i; --j) {
        probeReport.guesses[j] = probeReport.guesses[j - 1];
      }
      probeReport.guesses[i] = {name, confidence};
      if (probeReport.guessCount < PROBE_MAX_GUESSES) ++probeReport.guessCount;
      return;
    }
  }
}

// Validates one NMEA sentence's XOR checksum. A real receiver passes; random
// text that happens to contain "$GP" does not, so this separates a GPS from
// a log file that mentions one.
bool nmeaChecksumOk(const uint8_t* data, int length) {
  for (int i = 0; i < length; ++i) {
    if (data[i] != '$') continue;
    uint8_t sum = 0;
    int j = i + 1;
    while (j < length && data[j] != '*' && data[j] != '\n' && j - i < 90) {
      sum ^= data[j];
      ++j;
    }
    if (j + 2 >= length || data[j] != '*') continue;
    char hex[3] = {static_cast<char>(data[j + 1]), static_cast<char>(data[j + 2]), '\0'};
    if (static_cast<uint8_t>(strtol(hex, nullptr, 16)) == sum) return true;
  }
  return false;
}

const uint32_t kStandardBauds[] = {300,   1200,  2400,   4800,   9600,   19200, 38400,
                                   57600, 76800, 115200, 230400, 460800, 921600};
constexpr int STANDARD_BAUD_COUNT = sizeof(kStandardBauds) / sizeof(kStandardBauds[0]);

// Snaps a measured rate to the nearest standard one, but only when it is
// close enough to be believable. A measurement 40% away from every standard
// rate is noise, and reporting it as "9600" would be a lie.
uint32_t snapBaud(uint32_t measured) {
  uint32_t best = 0;
  uint32_t bestError = 0xFFFFFFFF;
  for (int i = 0; i < STANDARD_BAUD_COUNT; ++i) {
    uint32_t standard = kStandardBauds[i];
    uint32_t error = measured > standard ? measured - standard : standard - measured;
    if (error < bestError) {
      bestError = error;
      best = standard;
    }
  }
  if (best == 0) return 0;
  return (bestError * 100 / best <= 12) ? best : 0;
}

}  // namespace

// ---------------------------------------------------------------------------

void probeBegin() {
  const bool warm = (rtcMagic == RTC_MAGIC);
  const esp_reset_reason_t reason = esp_reset_reason();

  if (!warm) {
    rtcMagic = RTC_MAGIC;
    rtcBootCount = 0;
    rtcLastUptimeMs = 0;
  }
  ++rtcBootCount;

  probeReport.bootCount = rtcBootCount;
  // Power never dropped and the chip still calls it a power-on: that is the
  // EN pin, which on this board is driven by the bridge's DTR/RTS lines.
  probeReport.hostResetSeen = warm && reason == ESP_RST_POWERON;
  probeReport.resetAfterMs = warm ? rtcLastUptimeMs : 0;
  probeReport.openedBaud = 115200;
  windowStart = millis();
}

void probeByte(uint8_t value) {
  const uint32_t now = millis();
  if (firstByteAt == 0) firstByteAt = now;
  if (lastByteAt != 0 && now - lastByteAt > BURST_QUIET_MS) {
    if (lastBurstAt != 0 && burstGapCount < 4) burstGaps[burstGapCount++] = now - lastBurstAt;
    else if (lastBurstAt != 0) {
      for (int i = 0; i < 3; ++i) burstGaps[i] = burstGaps[i + 1];
      burstGaps[3] = now - lastBurstAt;
    }
    lastBurstAt = now;
  }
  if (lastBurstAt == 0) lastBurstAt = now;
  lastByteAt = now;
  ++probeReport.totalBytes;
  ++windowBytes;
  pushCapture(value);
}

void probeLine(const char*, size_t) { ++probeReport.totalLines; }

void probeAgentSeen() { agentSeen = true; }

void probeTick() {
  const uint32_t now = millis();
  rtcLastUptimeMs = now;

  // Throughput over a one-second window.
  if (now - windowStart >= 1000) {
    probeReport.bytesPerSecond = windowBytes * 1000 / (now - windowStart);
    windowBytes = 0;
    windowStart = now;
  }
  probeReport.quietMs = lastByteAt == 0 ? now : now - lastByteAt;

  // Burst periodicity, reported only when the gaps actually agree.
  probeReport.burstPeriodMs = 0;
  if (burstGapCount >= 3) {
    uint32_t total = 0;
    uint32_t low = burstGaps[0];
    uint32_t high = burstGaps[0];
    for (int i = 0; i < burstGapCount; ++i) {
      total += burstGaps[i];
      if (burstGaps[i] < low) low = burstGaps[i];
      if (burstGaps[i] > high) high = burstGaps[i];
    }
    const uint32_t mean = total / burstGapCount;
    if (mean > 0 && (high - low) * 100 / mean <= 25) probeReport.burstPeriodMs = mean;
  }

  uint8_t flat[PROBE_CAPTURE_BYTES];
  const int length = flatten(flat);

  int printable = 0;
  int nulls = 0;
  for (int i = 0; i < length; ++i) {
    const uint8_t c = flat[i];
    if ((c >= 0x20 && c < 0x7F) || c == '\n' || c == '\r' || c == '\t') ++printable;
    if (c == 0x00 || c == 0xFF) ++nulls;
  }
  probeReport.printablePercent = length ? static_cast<uint8_t>(printable * 100 / length) : 0;
  probeReport.nullPercent = length ? static_cast<uint8_t>(nulls * 100 / length) : 0;

  // A stream that is mostly nulls and high bytes is the classic signature of
  // listening at the wrong rate, not of a binary protocol.
  probeReport.baudSuspect =
      length > 32 && probeReport.printablePercent < 40 && probeReport.nullPercent > 25;

  // Tier: the strongest evidence wins. TRAFFIC implies a host too, but it is
  // the more specific finding so it is the one shown.
  if (agentSeen) probeReport.tier = PortTier::AGENT;
  else if (probeReport.totalBytes > 0) probeReport.tier = PortTier::TRAFFIC;
  else if (probeReport.hostResetSeen) probeReport.tier = PortTier::HOST;
  else if (now > 4000) probeReport.tier = PortTier::POWER;
  else probeReport.tier = PortTier::UNKNOWN;

  // Ranked identification.
  probeReport.guessCount = 0;
  if (length < 8) return;

  for (int f = 0; f < FINGERPRINT_COUNT; ++f) {
    const Fingerprint& print = kFingerprints[f];
    int hits = 0;
    for (int n = 0; n < 6 && print.needles[n] != nullptr; ++n) {
      if (contains(flat, length, print.needles[n])) ++hits;
    }
    if (hits == 0) continue;
    int score = print.base + print.perHit * (hits - 1);
    // A valid NMEA checksum turns a text match into near-certainty.
    if (strcmp(print.name, "NMEA GNSS RECEIVER") == 0 && nmeaChecksumOk(flat, length)) score += 30;
    addGuess(print.name, static_cast<uint8_t>(score > 100 ? 100 : score));
  }

  if (probeReport.baudSuspect) addGuess("WRONG BAUD RATE", 70);
  if (probeReport.guessCount == 0) {
    if (probeReport.printablePercent >= 85) addGuess("PLAIN TEXT / DEBUG LOG", 45);
    else if (probeReport.printablePercent < 40) addGuess("UNKNOWN BINARY PROTOCOL", 40);
    else addGuess("UNIDENTIFIED", 25);
  }
}

uint32_t probeAutobaud(uint32_t windowMs) {
  // The UART counts the narrowest high and low pulses on RXD in APB clocks,
  // independently of the divisor it is currently using. That is what makes
  // this work without closing the port or guessing a rate first.
  CLEAR_PERI_REG_MASK(UART_AUTOBAUD_REG(0), UART_AUTOBAUD_EN);
  SET_PERI_REG_MASK(UART_AUTOBAUD_REG(0), UART_AUTOBAUD_EN);

  const uint32_t deadline = millis() + windowMs;
  while (static_cast<int32_t>(deadline - millis()) > 0) delay(20);

  const uint32_t edges = REG_GET_FIELD(UART_RXD_CNT_REG(0), UART_RXD_EDGE_CNT);
  const uint32_t low = REG_GET_FIELD(UART_LOWPULSE_REG(0), UART_LOWPULSE_MIN_CNT);
  const uint32_t high = REG_GET_FIELD(UART_HIGHPULSE_REG(0), UART_HIGHPULSE_MIN_CNT);
  CLEAR_PERI_REG_MASK(UART_AUTOBAUD_REG(0), UART_AUTOBAUD_EN);

  if (edges < 8) return 0;  // too little traffic to measure
  const uint32_t minPulse = low < high ? low : high;
  if (minPulse < 4) return 0;

  const uint32_t measured = getApbFrequency() / minPulse;
  const uint32_t snapped = snapBaud(measured);
  if (snapped == 0) return 0;

  probeReport.detectedBaud = snapped;
  if (snapped != probeReport.openedBaud) {
    Serial.updateBaudRate(snapped);
    probeReport.openedBaud = snapped;
    // The capture so far was framed at the old rate and is now misleading.
    captureCount = 0;
    captureHead = 0;
    probeReport.guessCount = 0;
  }
  return snapped;
}

void probeRestoreBaud() {
  if (probeReport.openedBaud == 115200) return;
  Serial.updateBaudRate(115200);
  probeReport.openedBaud = 115200;
  captureCount = 0;
  captureHead = 0;
}

void probePoke() {
  // Two of the most harmless things that make a silent port answer: a bare
  // carriage return wakes a login or bootloader prompt, and AT wakes a modem.
  Serial.print("\r\n");
  Serial.flush();
  delay(150);
  Serial.print("AT\r\n");
  Serial.flush();
  probeReport.poked = true;
}

int probeRenderLines(char out[PROBE_TEXT_ROWS][PROBE_TEXT_COLS + 1], bool& hexMode) {
  uint8_t flat[PROBE_CAPTURE_BYTES];
  const int length = flatten(flat);
  for (int r = 0; r < PROBE_TEXT_ROWS; ++r) out[r][0] = '\0';
  if (length == 0) {
    hexMode = false;
    return 0;
  }

  hexMode = probeReport.printablePercent < 60;

  if (hexMode) {
    // Eight bytes per row keeps hex and ASCII inside the panel width.
    const int perRow = 8;
    const int rows = PROBE_TEXT_ROWS;
    int start = length - rows * perRow;
    if (start < 0) start = 0;
    int written = 0;
    for (int r = 0; r < rows && start + r * perRow < length; ++r) {
      char* line = out[r];
      int offset = start + r * perRow;
      int n = snprintf(line, PROBE_TEXT_COLS + 1, "%04X ", offset);
      for (int b = 0; b < perRow; ++b) {
        if (offset + b < length) n += snprintf(line + n, PROBE_TEXT_COLS + 1 - n, "%02X ", flat[offset + b]);
        else n += snprintf(line + n, PROBE_TEXT_COLS + 1 - n, "   ");
        if (n >= PROBE_TEXT_COLS) break;
      }
      if (n < PROBE_TEXT_COLS) n += snprintf(line + n, PROBE_TEXT_COLS + 1 - n, " ");
      for (int b = 0; b < perRow && n < PROBE_TEXT_COLS; ++b) {
        const uint8_t c = offset + b < length ? flat[offset + b] : ' ';
        line[n++] = (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '.';
      }
      line[n < PROBE_TEXT_COLS ? n : PROBE_TEXT_COLS] = '\0';
      ++written;
    }
    return written;
  }

  // Text view: the last few lines, with control characters shown as dots so a
  // stray byte cannot scramble the panel.
  int breaks[PROBE_TEXT_ROWS + 1];
  int found = 0;
  for (int i = length - 1; i >= 0 && found <= PROBE_TEXT_ROWS; --i) {
    if (flat[i] == '\n') breaks[found++] = i;
  }
  int start = (found > PROBE_TEXT_ROWS) ? breaks[PROBE_TEXT_ROWS] + 1
              : (found > 0)             ? breaks[found - 1] + 1
                                        : 0;
  int row = 0;
  int column = 0;
  for (int i = start; i < length && row < PROBE_TEXT_ROWS; ++i) {
    const uint8_t c = flat[i];
    if (c == '\n') {
      out[row][column] = '\0';
      ++row;
      column = 0;
      continue;
    }
    if (c == '\r') continue;
    if (column >= PROBE_TEXT_COLS) continue;
    out[row][column++] = (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '.';
  }
  if (row < PROBE_TEXT_ROWS) out[row][column] = '\0';
  return row + (column > 0 ? 1 : 0);
}

const char* probeTierLabel() {
  switch (probeReport.tier) {
    case PortTier::POWER: return "NO DATA OBSERVED";
    case PortTier::HOST: return "HOST PRESENT";
    case PortTier::TRAFFIC: return "TRAFFIC - NOT THE AGENT";
    case PortTier::AGENT: return "AGENT LINK";
    default: return "LISTENING";
  }
}

const char* probeTierDetail() {
  switch (probeReport.tier) {
    case PortTier::POWER:
      // The honest wording. This cannot prove the port is only a charger.
      return "consistent with power only - not proof of it";
    case PortTier::HOST:
      return "the port was opened: a charger cannot do that";
    case PortTier::TRAFFIC:
      return "something is transmitting on this cable";
    case PortTier::AGENT:
      return "the inspector agent is running on the host";
    default:
      return "sampling the line";
  }
}

const char* probeSave() {
  static char path[40];
  if (!sdReady) return nullptr;
  SD.mkdir("/probes");
  snprintf(path, sizeof(path), "/probes/probe-%lu.txt", static_cast<unsigned long>(millis() / 1000));
  File file = SD.open(path, FILE_WRITE);
  if (!file) return nullptr;

  file.printf("CYD port probe\n");
  file.printf("verdict      %s\n", probeTierLabel());
  file.printf("             %s\n", probeTierDetail());
  file.printf("host reset   %s", probeReport.hostResetSeen ? "yes" : "no");
  if (probeReport.hostResetSeen) file.printf(" (after %lu ms up)", static_cast<unsigned long>(probeReport.resetAfterMs));
  file.printf("\nboots        %lu since power applied\n", static_cast<unsigned long>(probeReport.bootCount));
  file.printf("baud         open %lu, detected %lu\n",
              static_cast<unsigned long>(probeReport.openedBaud),
              static_cast<unsigned long>(probeReport.detectedBaud));
  file.printf("bytes        %lu total, %lu B/s, %lu lines\n",
              static_cast<unsigned long>(probeReport.totalBytes),
              static_cast<unsigned long>(probeReport.bytesPerSecond),
              static_cast<unsigned long>(probeReport.totalLines));
  file.printf("shape        %u%% printable, %u%% null/FF, burst %lu ms\n",
              probeReport.printablePercent, probeReport.nullPercent,
              static_cast<unsigned long>(probeReport.burstPeriodMs));
  for (int i = 0; i < probeReport.guessCount; ++i) {
    file.printf("guess %d      %s (%u%%)\n", i + 1, probeReport.guesses[i].name,
                probeReport.guesses[i].confidence);
  }

  uint8_t flat[PROBE_CAPTURE_BYTES];
  const int length = flatten(flat);
  file.printf("\ncapture, %d bytes, oldest first\n", length);
  for (int i = 0; i < length; i += 16) {
    file.printf("%04X  ", i);
    for (int b = 0; b < 16; ++b) {
      if (i + b < length) file.printf("%02X ", flat[i + b]);
      else file.printf("   ");
    }
    file.printf(" ");
    for (int b = 0; b < 16 && i + b < length; ++b) {
      const uint8_t c = flat[i + b];
      file.write((c >= 0x20 && c < 0x7F) ? c : '.');
    }
    file.printf("\n");
  }
  file.close();
  return path;
}
