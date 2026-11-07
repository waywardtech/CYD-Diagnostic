#!/usr/bin/env bash
# Build one flashable image per panel variant.
#
# PlatformIO emits the bootloader, the partition table and the application as
# three separate files at three offsets. A remote host flashing over SSH should
# not have to know those offsets, so they are merged here into a single image
# written at 0x0.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ESPTOOL="${ESPTOOL:-$HOME/.platformio/packages/tool-esptoolpy/esptool.py}"
BOOT_APP0="${BOOT_APP0:-$HOME/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin}"

[ -f "$ESPTOOL" ] || { echo "esptool.py not found at $ESPTOOL (set ESPTOOL=)" >&2; exit 1; }
[ -f "$BOOT_APP0" ] || { echo "boot_app0.bin not found at $BOOT_APP0 (set BOOT_APP0=)" >&2; exit 1; }

mkdir -p "$ROOT/dist"
cd "$ROOT/firmware"

for env in cyd_ili9341 cyd_st7789; do
  echo "== $env"
  python -m platformio run -e "$env"
  build=".pio/build/$env"
  python "$ESPTOOL" --chip esp32 merge_bin \
    -o "$ROOT/dist/$env-merged.bin" \
    --flash_mode dio --flash_freq 40m --flash_size 4MB \
    0x1000  "$build/bootloader.bin" \
    0x8000  "$build/partitions.bin" \
    0xe000  "$BOOT_APP0" \
    0x10000 "$build/firmware.bin"
done

ls -l "$ROOT/dist"
