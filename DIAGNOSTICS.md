# What the inspector actually looks at

Two separate sweeps run against the host: an **inventory** of everything
attached to it, and a **diagnostic** of how well it is running. This document
lists both in full, with their platform coverage and what each one needs.

Honesty rule for everything below: a check that cannot run reports `skip` with
the reason. It never reports `pass`. "No thermal sensor exposed to this OS" and
"the CPU is cool" are different answers and the panel shows them differently.

---

## Part 1 — Device inventory

Fourteen groups, re-scanned every five minutes by default (`--inventory-period`),
on demand from the CYD's **RESCAN** button, and diffed between scans to produce
attach/detach events.

| Group | What it finds | Linux | macOS | Windows |
| --- | --- | --- | --- | --- |
| `compute` | CPU model and topology, total RAM, every GPU, DIMM slots with size and speed | `/proc/cpuinfo`, `/sys/class/drm` | `system_profiler` | CIM `Win32_Processor`, `Win32_VideoController`, `Win32_PhysicalMemory` |
| `storage` | Physical disks: model, capacity, bus, rotational/SSD/NVMe/eMMC, removable | `/sys/block` | `SPNVMeDataType`, `SPSerialATADataType` | `Win32_DiskDrive` + `MSFT_PhysicalDisk` health |
| `volumes` | Every mounted filesystem with fill percentage and type | psutil | psutil | psutil |
| `network` | Interfaces with IPv4, MAC, link speed and up/down state | psutil | psutil | psutil |
| `usb` | Every USB peripheral with vendor:product, speed and class | `/sys/bus/usb/devices` descriptors | `SPUSBDataType` tree | `Win32_PnPEntity` filtered to `USB\` |
| `display` | Connected monitors, decoded from raw EDID where available | `/sys/class/drm/*/edid` | `SPDisplaysDataType` | `WmiMonitorID` |
| `audio` | Sound cards and endpoints | `/proc/asound/cards` | `SPAudioDataType` | `Win32_SoundDevice` |
| `input` | Keyboards, mice, trackpads, HID devices | `/proc/bus/input/devices` | USB tree | PnP classes `Keyboard`/`Mouse`/`HIDClass` |
| `wireless` | Bluetooth adapters and paired devices, Wi-Fi radios | `/sys/class/bluetooth`, `bluetoothctl` | `SPBluetoothDataType`, `SPAirPortDataType` | PnP class `Bluetooth` |
| `bus` | I2C, SPI, 1-Wire, GPIO chips, HAT EEPROM, V4L capture devices | `/dev/i2c-*`, `/dev/spidev*`, `/sys/bus/w1`, `/proc/device-tree/hat` | — | — |
| `serial` | Serial ports, including the CYD's own USB-serial bridge | pyserial | pyserial | pyserial |
| `power` | Batteries with charge and wear against design capacity, AC state | `/sys/class/power_supply` | `SPPowerDataType` | `Win32_PortableBattery` |
| `sensors` | Temperature sensors and fans with their limits | psutil / hwmon | psutil | ACPI thermal zones |
| `peripherals` | Printers, cameras, card readers, anything else attached | `lspci` | `SPCameraDataType` | PnP classes `Camera`/`Image`/`SmartCardReader`/`Biometric` |

Each row carries a status the panel colours directly: `ok`, `warn`, `error`
(a device reporting a problem code), `off` (present but down), or blank.

### Caps

Twenty-four rows per group leave the agent; sixteen are stored on the CYD. Both
limits report the number dropped rather than hiding it, so a machine with 60
USB endpoints shows "16 shown, 44 more on the host" instead of a quietly
truncated list.

---

## Part 2 — Diagnostic checks

Thirty-two checks across seven groups, swept every fifteen minutes by default
(`--diagnostic-period`) and on demand from the CYD. A few expand into more than
one row — `disk.fill` also reports read-only mounts, and disk wear is reported
per device — so a typical host shows a little over thirty.

### CPU

| id | Checks | Warn / fail when |
| --- | --- | --- |
| `cpu.load` | Instant CPU percentage and, where available, 1/5/15-minute load average | 5-minute load above 1.5× thread count, or CPU pegged above 90% |
| `cpu.temp` | Hottest sensor against its own critical trip point, falling back to 85 °C | Within 12 °C of the limit / at or above it |
| `cpu.throttle` | Raspberry Pi `vcgencmd get_throttled` bits (under-voltage, frequency cap, soft temp limit), x86 core throttle counters, otherwise reports clock scaling | Throttled since boot / throttling right now |

The Pi under-voltage bit is the single most useful check in this list: it is
the usual cause of an SBC that "randomly" corrupts its SD card.

### Memory

| id | Checks | Warn / fail when |
| --- | --- | --- |
| `mem.pressure` | Used percentage and bytes actually available | 88% / 95% |
| `mem.swap` | Swap fill plus lifetime swap-in and swap-out | 50% / 85% |
| `mem.ecc` | EDAC correctable and uncorrectable counters; WHEA hardware error events on Windows | Any corrected error / any uncorrectable error |
| `mem.oom` | Kernel OOM kills this boot, or PSI memory stall pressure | Any OOM event |

### Storage

| id | Checks | Warn / fail when |
| --- | --- | --- |
| `disk.fill` | The fullest mounted filesystem | 85% / 95% |
| `disk.readonly` | A writable filesystem that has been remounted read-only — the classic symptom of a dying disk | Any |
| `disk.smart` | SMART overall health via `smartctl`, `MSFT_PhysicalDisk` health, or `diskutil` | A device reports not-healthy / failing |
| `disk.wear.*` | SSD wear percentage, power-on hours and error counters (Windows reliability counters) | Wear ≥ 80%, or any read errors |
| `disk.io` | Kernel I/O errors this boot, or disk/Ntfs/storahci error events in the last 7 days | Any |

### Network

| id | Checks | Notes |
| --- | --- | --- |
| `net.link` | At least one interface up with a routable IPv4 address | Link-local `169.254.x` does not count |
| `net.errors` | Cumulative interface errors and drops | Errors warn; a few drops are normal and say so |
| `net.gateway` | A default route exists and where it points | |
| `net.dns` | One DNS lookup, timed | **Opt-in**: `--net-checks`. Off by default so the agent is entirely local. |
| `net.listen` | How many sockets listen, and how many on all interfaces | Informational, with the port list in the terminal report |

### Power

| id | Checks |
| --- | --- |
| `pwr.state` | On AC or on battery, charge percentage, estimated runtime |
| `pwr.health` | Full-charge capacity against design capacity; cycle count and condition on macOS. Warns below 80% of design, fails below 60% |

### Security

These describe posture. They are read-only and none of them changes a setting.

| id | Checks | Needs admin? |
| --- | --- | --- |
| `sec.firewall` | ufw / firewalld / nftables / iptables, macOS application firewall, all three Windows profiles | No |
| `sec.encryption` | LUKS volumes, FileVault, BitLocker on the system drive | BitLocker detail does |
| `sec.secureboot` | Secure Boot state via mokutil, EFI variables, or `Confirm-SecureBootUEFI` | No |
| `sec.av` | Defender real-time protection and signature age | No |
| `sec.ssh` | `PermitRootLogin` and `PasswordAuthentication` in `sshd_config`; RDP policy on Windows | RDP policy does |
| `os.updates` | Pending package updates | **Opt-in**: `--deep`, because it is slow and may hit the network |

`sshd_config` is the only configuration file the agent parses, and it reads
exactly two directives from it.

### System

| id | Checks |
| --- | --- |
| `sys.uptime` | Time since boot; warns past 180 days, because very long uptimes mean deferred kernel fixes |
| `sys.reboot` | A pending-reboot flag (`/run/reboot-required`, Windows servicing keys) |
| `sys.time` | NTP synchronisation state and source |
| `sys.services` | Failed systemd units, launchd jobs with a non-zero status, or automatic Windows services stopped with an error |
| `sys.procs` | Process count and zombies |
| `sys.logs` | Error-priority log volume this boot (Linux) or in 24 h (Windows) |
| `sys.devices` | Devices reporting a problem code, or driver/firmware load failures in the kernel log |
| `sys.virtual` | Whether this is a VM or container, which explains missing sensors and SMART |
| `sys.privilege` | Whether the agent is elevated, so the panel can say why something was skipped |

---

## Part 3 — What the CYD checks about itself

The **CYD** screen is the same idea pointed at the display. No host required.

- ESP32 model, silicon revision, core count and clock
- Flash and PSRAM size; sketch space used and free
- Free heap, total heap and the largest contiguous block — the number that
  actually predicts an allocation failure
- MAC address and SDK version
- Reason for the last reset (power-on, panic, brownout, watchdog). A brownout
  here usually means an underpowered USB supply.
- microSD presence, card type, capacity and bytes used
- Link statistics: state, protocol version, snapshots received, lines parsed,
  lines rejected, total bytes
- **I2C scan** of the expansion header (GPIO22/SDA, GPIO27/SCL on the P3
  connector), probing 0x08–0x77 and naming the likely part for each address
  that answers

The I2C name is explicitly a guess. Addresses are shared between parts — 0x76
is a BME280 or a TCA9548A mux — so the scan proves something answered and
suggests what to try first.

---

## Part 4 — What the probe can tell without a host

The **PRB** screen answers a different question: not "how is this machine
doing" but "what is this cable connected to". It needs no agent and no
cooperation from the far end.

| Finding | Evidence |
| --- | --- |
| `NO DATA OBSERVED` | No reset, no bytes. Consistent with power only, and explicitly not proof of it. |
| `HOST PRESENT` | The serial port was opened, which asserts DTR/RTS and resets this board. Detected through RTC no-init memory, because on the ESP32 an EN-pin reset reports itself as a power-on. |
| `TRAFFIC - NOT THE AGENT` | Bytes are arriving that are not our protocol. |

It detects the baud rate using the UART's hardware autobaud block, scores the
captured window against thirteen device fingerprints, and reports the top
three with confidence. Traffic *shape* — burst periodicity, printable ratio,
null density — is reported alongside, and is often the more useful half.

The full list of fingerprints and the two buttons that are not passive are
documented in the README under "The port probe".

**Boundary:** the ESP32 sees the UART, never the USB bus. USB enumeration,
HID reports and mass-storage traffic are invisible to it, so the probe cannot
detect a USB-level attack.

---

## Privacy boundary

The port probe is entirely local: it listens to the serial line and writes to
the microSD card. It transmits nothing except when you press POKE, which
sends exactly two things -- a carriage return and the three bytes `AT`.

The agent collects operational measurements, hardware and OS identity, and
device descriptors. It does not read document contents, browser history,
credentials, keystrokes, command history, or environment variables. The host id
is pseudonymous. Process names are opt-in and never include command lines. The
only checks that touch the network are opt-in and named above. Nothing is
uploaded anywhere: the data goes down a USB cable to a display on your desk.
