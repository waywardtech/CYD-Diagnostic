#pragma once
#include <Arduino.h>

#include "config.h"

// The CYD inspecting itself and whatever is wired to its own expansion header.
// Everything the host agent does for the computer, this does for the display:
// identify the silicon, the storage, the link, and the attached I2C devices.

struct I2CDevice {
  uint8_t address = 0;
  const char* guess = "";  // points at a static table entry, never freed
};

struct SelfReport {
  char chip[24] = "";
  char sdk[24] = "";
  char mac[18] = "";
  char resetReason[24] = "";
  uint8_t revision = 0;
  uint8_t cores = 0;
  uint32_t cpuMHz = 0;
  uint32_t flashBytes = 0;
  uint32_t psramBytes = 0;
  uint32_t heapTotal = 0;
  uint32_t heapFree = 0;
  uint32_t heapLargestBlock = 0;
  uint32_t sketchUsed = 0;
  uint32_t sketchFree = 0;

  bool sdPresent = false;
  char sdType[12] = "";
  uint64_t sdBytes = 0;
  uint64_t sdUsedBytes = 0;

  bool displayOk = false;
  bool touchOk = false;

  I2CDevice i2c[MAX_I2C_FOUND];
  uint8_t i2cCount = 0;
  bool i2cScanned = false;
};

extern SelfReport selfReport;

// Fills in the static facts. Safe to call once at boot.
void collectSelfReport();

// Refreshes the values that move (heap, SD usage).
void refreshSelfReport();

// Probes 0x08..0x77 on the expansion header. Takes about 30 ms and is only
// run when asked, because it drives pins the operator may have wired.
void scanI2C();

// Best-guess part name for an I2C address, or "unknown device".
const char* guessI2CDevice(uint8_t address);
