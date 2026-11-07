# CYD System Inspector

**A pocket, USB-powered front panel for computers that have no screen.**

Plug a Cheap Yellow Display (ESP32-2432S028R) into a prepared computer,
Raspberry Pi, or Mac. A small read-only agent on the host streams compact JSON
down the USB serial link. The CYD renders a deliberately blocky 1980s
test-equipment dashboard, enumerates **everything attached to that machine**,
runs a **full system diagnostic**, records the session to microSD, and keeps
logs from every host it visits.

```
┌─ SYSTEM INSPECTOR ───────── LIVE ─┐   DEVICES  →  14 categories, every
│ system disk 97% full              │              peripheral the host can see
│ ┌CPU LOAD┐ ┌MEMORY ┐ ┌DISK USED┐  │   DIAG     →  32 checks, pass/warn/fail
│ │  35%   │ │  63%  │ │   97%   │  │   SELF     →  the CYD's own hardware
│ └────────┘ └───────┘ └─────────┘  │              plus an I2C bus scan
│ 57 devices | 1 warn 1 fail        │   MENU     →  rescan, history, Wi-Fi
└ DEVICES │ DIAG │ SELF │ MENU ─────┘
```

## What it tells you

**It identifies what the host is.** Model, vendor, chassis, CPU, firmware
revision, OS build, whether it is bare metal or a guest, and how long it has
been up.

**It identifies what is connected to the host.** Fourteen categories: GPUs and
DIMMs, physical disks with SMART health, mounted volumes, network links, every
USB peripheral with its vendor:product id, monitors decoded from raw EDID,
audio endpoints, input devices, Bluetooth and Wi-Fi radios, I2C/SPI/GPIO buses
and HAT EEPROMs on an SBC, serial ports, batteries with wear against design
capacity, thermal sensors and fans, printers and cameras. Scans are diffed, so
plugging a stick in makes the panel announce it.

**It diagnoses the host.** Thirty-two checks (a few expand per device)
across CPU and thermals, memory
and ECC, storage health and fill, network, power, security posture (firewall,
disk encryption, Secure Boot, malware protection, SSH exposure) and system
state (failed services, pending reboot, clock sync, log volume, device problem
codes). Each one reports pass, warn, fail, info or **skip with a reason** — a
check that could not run never pretends to have passed.

**It identifies itself.** The SELF screen reports the ESP32's silicon
revision, flash and PSRAM, heap and largest free block, reset reason, microSD
card, link statistics, and scans its own I2C header for attached sensors.

[`DIAGNOSTICS.md`](DIAGNOSTICS.md) lists every group and every check in full,
with platform coverage and what each one needs.

## Try it before you build it

[`simulator/index.html`](simulator/index.html) is the real firmware layout
driven by the real protocol, in a browser, with no hardware. It replays an
NDJSON capture. The bundled one describes an invented Raspberry Pi, because a
capture from a real machine carries its hostname, addresses and attached
hardware. Load your own instead:

```bash
cd host-agent && python system_inspector_agent.py --export my-host.ndjson
```

Serve the folder (`python -m http.server 8777 --directory simulator`) and open
it, then click the panel exactly as you would touch it.

## Important boundary

A standard CYD has a **USB device** port (CH340 or CP210x serial), not a USB
host controller. It can take power from any USB source, but it can only
inspect a machine that is running the agent. That is a feature, not a
workaround: the agent reads real OS-level sensors without the CYD pretending
to be a keyboard or exploiting anything.

## Hardware

- ESP32-2432S028R / ESP32-2432S028 (2.8-inch CYD, 320 × 240)
- microSD card, FAT32 — optional; logging degrades gracefully without one
- A **data-capable** USB cable (the most common cause of "nothing happens")

Default wiring is the micro-USB **ILI9341** board: TFT CS 15, DC 2, SCLK 14,
MOSI 13, MISO 12, backlight 21; touch on 25/32/39/33; microSD on its own bus,
SCLK 18, MISO 19, MOSI 23, CS 5. All of it is in
[`firmware/src/config.h`](firmware/src/config.h).

Several later USB-C boards ship an **ST7789** panel instead. Build those with
`-e cyd_st7789`, which selects the other panel driver and inverts colour.
Check the silk screen before flashing.

The I2C scanner uses **GPIO22 (SDA) and GPIO27 (SCL)**, the P3 expansion
connector. GPIO21 is deliberately avoided: on this board it drives the
backlight.

## 1. Flash the CYD

```bash
cd firmware
pio run -e cyd_ili9341 -t upload
pio device monitor -b 115200
```

The first screen shows `WAITING FOR HOST` with a `WAIT` chip in the corner.
That chip is the link state on every screen: `WAIT`, `LIVE`, `STALE` (no
snapshot for 5 s) or `LOST` (12 s). While waiting, the CYD asks the host to
announce itself every 5 seconds, so it recovers on its own if you reset the
display while the agent keeps running.

The common XPT2046 touch controller varies between clones. If taps land offset
or mirrored, adjust the four calibration values in `config.h` and reflash.

## 2. Run the agent

```bash
cd host-agent
python3 -m venv .venv
. .venv/bin/activate                 # Windows: .venv\Scripts\Activate.ps1
pip install -r requirements.txt

python system_inspector_agent.py --self-test     # no hardware needed
python system_inspector_agent.py --report        # the whole diagnostic, as text
python system_inspector_agent.py --list-ports
python system_inspector_agent.py --port auto --watch
```

`--port auto` picks the port only when the choice is unambiguous; it refuses
rather than guessing between two dev boards. `--watch` waits for the CYD and
reconnects when it is unplugged.

### Modes that need no CYD

| Flag | Does |
| --- | --- |
| `--report` | Prints identity, live telemetry, every device and every check to the terminal |
| `--self-test` | Exercises every collector and asserts the protocol line budget |
| `--json` | Machine-readable identity + inventory + checks |
| `--export FILE` | Writes the exact NDJSON the CYD would receive (feeds the simulator) |

### Flags worth knowing

| Flag | Default | Does |
| --- | --- | --- |
| `--include-processes` | off | Adds a top-five process summary: names and PIDs only, never command lines |
| `--net-checks` | off | Allows the one check that sends a DNS query |
| `--deep` | off | Allows slow checks such as pending package updates |
| `--inventory-period` | 300 s | How often devices are re-scanned; `0` disables |
| `--diagnostic-period` | 900 s | How often the diagnostic sweeps; `0` disables |

Install it as a service with the scripts in `host-agent/install` (systemd,
launchd, or a Windows scheduled task).

### Running elevated

Everything runs unprivileged. A few details need more: SMART attributes via
`smartctl`, BitLocker protection state, and the macOS time policy. Run the
agent with `sudo` (or as administrator) if you want those, and the SELF screen
will say `running elevated`. Unprivileged is the safer default and the panel
labels what it skipped.

## Development

```bash
cd host-agent && python -m pytest        # 42 tests, no hardware required
cd firmware   && pio run                 # builds both panel variants
```

The test suite runs the real collectors against the machine running it and
asserts the shape of everything they produce, so a probe that breaks on your
platform fails a test rather than a panel. The protocol tests assert the line
budget end to end: a record that would overflow the firmware's parser cannot
reach a release.

## Logging and privacy

The CYD logs every received record verbatim to
`/sessions/<host-id>_<uptime>.ndjson` on its microSD, so a replayed capture
restores metrics, inventory and diagnostics exactly as they arrived.
`/enrichment.ndjson` holds pending and completed research records.

The agent collects operational telemetry, hardware and OS identity, and device
descriptors. It does **not** read file contents, browser history, credentials,
keystrokes, command history, or environment variables. The host id is a
pseudonymous digest, not a serial number. Network-touching checks are opt-in.
Nothing is uploaded: the data goes down a USB cable to a display on your desk.

`RESEARCH` is the single exception and is never automatic. Tapping it sends
only the reported hardware model to a public documentation endpoint. The
firmware uses HTTPS without certificate pinning, because an ESP32 cannot carry
a trust store — use it on a network you trust. Wi-Fi credentials are stored in
the CYD's own NVS and never leave it.

## Known limits

- The pinout is the common ESP32-2432S028R. Confirm display, touch and microSD
  wiring against your particular board before flashing.
- The ST7789 build target is written from the published wiring for that
  variant; it compiles and selects the right driver, but it has not been run
  on one here. Report back if you have the USB-C board.
- Windows exposes no CPU temperature without a vendor driver, so `cpu.temp`
  reports `skip` on most desktops. That is the OS, not the agent.
- I2C address-to-part names are guesses. Addresses are shared between parts;
  the scan proves something answered and suggests what to try first.
- The research lookup summarises public documentation. It is not, and does not
  claim to be, a vulnerability audit.
