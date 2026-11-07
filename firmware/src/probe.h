#pragma once
#include <Arduino.h>
#include <stdint.h>

#include "config.h"

// ---------------------------------------------------------------------------
// Port probe: what is on the other end of this cable?
//
// The inspector's normal job assumes a cooperating host running the agent.
// This is the other case -- the cable goes somewhere and either nothing
// answers or something answers in a language we do not speak. Two situations
// motivate it:
//
//   1. A port that is supposed to be power only. A charger has no USB host
//      stack: it will never enumerate the CH340, never open the port and
//      never send a byte. So anything we observe on the UART is evidence the
//      port is a computer.
//
//   2. A cable maze in which something is plugged in and not working. Before
//      you can unplug the right cable you have to know which one it is, and a
//      serial stream usually says what it belongs to if you look at it.
//
// HONEST LIMIT, and it matters for (1): the ESP32 sits behind a CH340 and can
// only see the UART side of it. USB enumeration, descriptors, HID reports and
// mass-storage traffic all happen beyond the bridge and are invisible here. A
// malicious charger attacking over USB would never touch this UART. The test
// is therefore asymmetric and the UI says so in those words:
//
//      it can prove a port is a host. It cannot prove a port is a charger.
// ---------------------------------------------------------------------------

// What we are willing to claim about the far end.
enum class PortTier : uint8_t {
  UNKNOWN,   // too early to say
  POWER,     // no reset, no bytes: consistent with a charger, not proof of one
  HOST,      // something opened the port -- only a computer does that
  TRAFFIC,   // bytes are arriving, but not our protocol
  AGENT,     // our own agent; the probe has nothing to add
};

// One entry in the ranked identification list.
struct ProbeGuess {
  const char* name;
  uint8_t confidence;  // 0-100
};

constexpr int PROBE_CAPTURE_BYTES = 512;  // the rolling window we analyse
constexpr int PROBE_MAX_GUESSES = 3;
constexpr int PROBE_TEXT_COLS = 50;  // characters per line in the text view
constexpr int PROBE_TEXT_ROWS = 7;

struct ProbeReport {
  PortTier tier = PortTier::UNKNOWN;

  // Evidence for the tier, in the operator's terms.
  bool hostResetSeen = false;   // the port was opened: DTR/RTS reset us
  uint32_t resetAfterMs = 0;    // how long we had been up when that happened
  uint32_t bootCount = 0;       // resets since power was last removed

  // Traffic shape.
  uint32_t totalBytes = 0;
  uint32_t totalLines = 0;
  uint32_t bytesPerSecond = 0;
  uint32_t quietMs = 0;         // since the last byte
  uint32_t burstPeriodMs = 0;   // gap between bursts, 0 when not periodic
  uint8_t printablePercent = 0;
  uint8_t nullPercent = 0;

  // Framing.
  uint32_t detectedBaud = 0;    // 0 until an autobaud pass succeeds
  uint32_t openedBaud = 115200; // what the UART is currently set to
  bool baudSuspect = false;     // framing looks wrong for the current rate

  ProbeGuess guesses[PROBE_MAX_GUESSES];
  uint8_t guessCount = 0;

  bool poked = false;           // an active probe has been sent
};

extern ProbeReport probeReport;

// Called once in setup(), before Serial.begin(). Reads the RTC no-init block
// that tells us whether we were reset without losing power, which is the only
// way this chip can tell "a host opened my port" from "I was just plugged in":
// on the ESP32 an EN-pin reset reports itself as ESP_RST_POWERON, so the reset
// reason alone cannot distinguish the two.
void probeBegin();

// Every received byte, before any protocol parsing.
void probeByte(uint8_t value);
// Every complete line, so the fingerprints can match on line starts.
void probeLine(const char* line, size_t length);
// Our protocol was recognised; the probe stands down.
void probeAgentSeen();

// Recomputes statistics, the tier and the ranked guesses. Cheap; call at the
// display's refresh rate rather than per byte.
void probeTick();

// Runs the UART's hardware autobaud detector over the live stream and, when
// it settles on a standard rate, reopens the port there. The ESP32's UART
// counts minimum pulse widths on RXD independently of its own divisor, so
// this works without tearing the port down or guessing.
// Returns the detected rate, or 0 if nothing conclusive arrived.
uint32_t probeAutobaud(uint32_t windowMs = 1200);

// Puts the port back to 115200 so the agent link works again. Called when
// the probe screen is left: an autobaud pass may have moved it.
void probeRestoreBaud();

// Sends a carriage return and then "AT", and watches for a reply. Deliberately
// NOT automatic: this writes bytes into a system we have not identified yet,
// which is fine in a lab and rude anywhere else.
void probePoke();

// The capture, rendered for the screen. Text view when the stream is mostly
// printable, hex when it is not; `hexMode` reports which was chosen.
int probeRenderLines(char out[PROBE_TEXT_ROWS][PROBE_TEXT_COLS + 1], bool& hexMode);

// A one-line verdict and the sentence under it.
const char* probeTierLabel();
const char* probeTierDetail();

// Writes the capture and the analysis to microSD. Returns the file name, or
// nullptr when there is no card.
const char* probeSave();
