#include "selftest.h"

#include <SD.h>
#include <WiFi.h>
#include <Wire.h>
#include <esp_heap_caps.h>
#include <esp_system.h>

#include "model.h"

SelfReport selfReport;

namespace {

struct I2CEntry {
  uint8_t low;
  uint8_t high;
  const char* name;
};

// Common hobbyist I2C parts by address. Addresses are shared between parts, so
// these are explicitly labelled as guesses on screen: the scan proves that
// *something* answers, the name is a hint for what to try first.
const I2CEntry kI2CTable[] = {
    {0x0D, 0x0E, "HMC5883/MAG3110 magnetometer"},
    {0x18, 0x19, "LIS3DH/MMA8451 accelerometer"},
    {0x1A, 0x1A, "WM8731 audio codec"},
    {0x1D, 0x1E, "ADXL345/LSM303 motion"},
    {0x20, 0x22, "PCF8574/MCP23017 GPIO expander"},
    {0x23, 0x23, "BH1750 light sensor"},
    {0x26, 0x27, "MCP23017 / LCD backpack"},
    {0x28, 0x28, "BNO055 orientation"},
    {0x29, 0x29, "VL53L0X range / TCS34725 colour"},
    {0x38, 0x38, "AHT10/AHT20 humidity or FT62xx touch"},
    {0x39, 0x39, "APDS9960 gesture / TSL2561 light"},
    {0x3C, 0x3D, "SSD1306/SH1106 OLED"},
    {0x40, 0x40, "INA219 current / SHT21 humidity"},
    {0x41, 0x45, "INA219/INA226 current monitor"},
    {0x48, 0x4B, "ADS1115 ADC / TMP102 temperature"},
    {0x4C, 0x4F, "MCP9808 temperature"},
    {0x50, 0x57, "AT24Cxx EEPROM (or HAT ID)"},
    {0x58, 0x58, "SGP30 air quality"},
    {0x5A, 0x5A, "MLX90614 IR thermometer / CCS811"},
    {0x5B, 0x5B, "CCS811 air quality"},
    {0x5C, 0x5C, "AM2320 humidity / BH1750 alt"},
    {0x60, 0x60, "MCP4725 DAC / Si1145 light"},
    {0x61, 0x61, "SCD30 CO2"},
    {0x62, 0x62, "SCD4x CO2"},
    {0x68, 0x69, "MPU6050/DS3231/DS1307 clock or IMU"},
    {0x6A, 0x6B, "LSM6DS3/L3GD20 gyro"},
    {0x70, 0x77, "TCA9548A mux / BMP280/BME280 pressure"},
};

void describeResetReason(char* out, size_t size) {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: setField(out, size, "power on"); break;
    case ESP_RST_EXT: setField(out, size, "external reset"); break;
    case ESP_RST_SW: setField(out, size, "software reset"); break;
    case ESP_RST_PANIC: setField(out, size, "panic/exception"); break;
    case ESP_RST_INT_WDT: setField(out, size, "interrupt watchdog"); break;
    case ESP_RST_TASK_WDT: setField(out, size, "task watchdog"); break;
    case ESP_RST_WDT: setField(out, size, "other watchdog"); break;
    case ESP_RST_DEEPSLEEP: setField(out, size, "deep sleep wake"); break;
    case ESP_RST_BROWNOUT: setField(out, size, "brownout"); break;
    case ESP_RST_SDIO: setField(out, size, "SDIO reset"); break;
    default: setField(out, size, "unknown"); break;
  }
}

void describeSdType(char* out, size_t size) {
  switch (SD.cardType()) {
    case CARD_MMC: setField(out, size, "MMC"); break;
    case CARD_SD: setField(out, size, "SDSC"); break;
    case CARD_SDHC: setField(out, size, "SDHC"); break;
    case CARD_NONE: setField(out, size, "none"); break;
    default: setField(out, size, "unknown"); break;
  }
}

}  // namespace

const char* guessI2CDevice(uint8_t address) {
  for (const I2CEntry& entry : kI2CTable) {
    if (address >= entry.low && address <= entry.high) return entry.name;
  }
  return "unknown device";
}

void collectSelfReport() {
  setField(selfReport.chip, sizeof(selfReport.chip), ESP.getChipModel());
  setField(selfReport.sdk, sizeof(selfReport.sdk), ESP.getSdkVersion());
  selfReport.revision = ESP.getChipRevision();
  selfReport.cores = ESP.getChipCores();
  selfReport.cpuMHz = ESP.getCpuFreqMHz();
  selfReport.flashBytes = ESP.getFlashChipSize();
  selfReport.psramBytes = ESP.getPsramSize();
  selfReport.sketchUsed = ESP.getSketchSize();
  selfReport.sketchFree = ESP.getFreeSketchSpace();
  describeResetReason(selfReport.resetReason, sizeof(selfReport.resetReason));

  // The MAC is the ESP32's own hardware address, not the host's; it is shown
  // so the operator can tell two CYDs apart.
  String mac = WiFi.macAddress();
  setField(selfReport.mac, sizeof(selfReport.mac), mac.c_str());

  selfReport.displayOk = true;  // set false by main.cpp if init fails
  refreshSelfReport();
}

void refreshSelfReport() {
  selfReport.heapTotal = ESP.getHeapSize();
  selfReport.heapFree = ESP.getFreeHeap();
  selfReport.heapLargestBlock = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  selfReport.sdPresent = SD.cardType() != CARD_NONE;
  describeSdType(selfReport.sdType, sizeof(selfReport.sdType));
  if (selfReport.sdPresent) {
    selfReport.sdBytes = SD.cardSize();
    selfReport.sdUsedBytes = SD.usedBytes();
  } else {
    selfReport.sdBytes = 0;
    selfReport.sdUsedBytes = 0;
  }
}

void scanI2C() {
  selfReport.i2cCount = 0;
  selfReport.i2cScanned = true;
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, I2C_FREQUENCY);
  for (uint8_t address = 0x08; address <= 0x77; ++address) {
    Wire.beginTransmission(address);
    if (Wire.endTransmission() != 0) continue;
    if (selfReport.i2cCount >= MAX_I2C_FOUND) break;
    I2CDevice& found = selfReport.i2c[selfReport.i2cCount++];
    found.address = address;
    found.guess = guessI2CDevice(address);
  }
}
