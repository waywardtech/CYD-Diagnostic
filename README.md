# CYD System Inspector

[![CI](https://github.com/waywardtech/CYD-Diagnostic/actions/workflows/ci.yml/badge.svg)](https://github.com/waywardtech/CYD-Diagnostic/actions/workflows/ci.yml)

**A pocket, USB-powered front panel for computers that have no screen.**

Plug a Cheap Yellow Display (ESP32-2432S028R) into a prepared computer, Libre
Computer board, Raspberry Pi, or Mac. A small read-only agent on the host
streams compact JSON down the USB serial link. The CYD enumerates **everything
attached to that machine**, runs a **full system diagnostic**, records the
session to microSD, and keeps logs from every host it visits — on a panel
modelled on the Discovery's instrument displays in *2001: A Space Odyssey* --
solid blue and purple cards with white ink on black, and the only warm colours
reserved for caution and for things that have actually gone wrong.

```
█SYS█ S Y S T E M                                         LIVE
 pi4-kitchen - Raspberry Pi                              █1/2█
┏━ SCH ━━━━━━━━ 01 ┓ ┏━ CPU ━━━━━━━━ 02 ┓      DEV → 14 categories, every
┃   ╱▔▔▔▔▔▔▔╲      ┃ ┃   3 2 %          ┃           peripheral the host sees
┃  ╱________╱▏     ┃ ┃ ▂▃▄▃▂▃▄▅▄▃▂▃▄    ┃      DGN → 32 checks, pass/warn/fail
┗━ purple ━━━━━━━━━┛ ┗━ blue ━━━━━━━━━━━┛      CYD → the display's own hardware
┏━ MEM ━━━━━━━━ 03 ┓ ┏━ STO ━━━━━━━━ 04 ┓           plus an I2C scan
┃   5 8 %          ┃ ┃   7 1 %          ┃      CMD → rescan, history, Wi-Fi
┃ ▅▅▆▅▅▆▆▅▅▆▅▅▆    ┃ ┃ ▇▇▇▇▇▇▇▇▇▇▇▇▇    ┃
┗━━━━━━━━━━━━━━━━━━┛ ┗━━━━━━━━━━━━━━━━━━┛
 39 DEV 4 WARN 0 FAIL
┌ DEV ┐   ┌ DGN ┐   ┌ CYD ┐   ┌ CMD ┐
```

Four panels to a page, two pages: `1/2` at the right of the second row is the
pager. Seven panels in all, so every metric keeps a tile of its own and the
schematic displaces nothing.

And when there is no agent on the other end, it stops waiting and starts
asking what the cable is plugged into:

```
█ PRB │ P O R T   P R O B E ████████████████████████ ▐LIVE▌
  LISTENING AT 115200 BAUD
█ TRAFFIC - NOT THE AGENT ███████████████████████████████
  something is transmitting on this cable
  252B IN   63 B/s   4 LINES
  BURSTS EVERY 1000ms   100% PRINTABLE
  NMEA GNSS RECEIVER                     ██████████  100%
  ─────────────────────────────────────────────────────
  $GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M
  $GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,23
█▌ BACK ▐█▌ BAUD ▐█▌ POKE ▐█▌ SAVE ▐█
```

A tile is not outlined in its status colour — it *is* its status colour: a
card is blue or purple while all is well, turns amber at caution and brick at
critical, so a panel in trouble reads across a room. [`DESIGN.md`](DESIGN.md) is the full contract: the five drawing
primitives, the measured contrast of every hue, and the fixed pixel bands.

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

**Panel 01 is a schematic, not a meter.** It carries a slowly turning
orthographic wireframe of the machine on the other end of the cable -- a
single-board computer, a tower, a laptop, or an honest featureless box when
the host has not said what it is. The models are a few hundred bytes of
signed vertices, and the projection has no perspective, because the film's
displays have none either. A revolution takes twenty seconds. Tap it and it
opens full size, with the make, model and chassis underneath.

**It identifies what it is plugged into, even with no agent.** The port probe
listens to whatever is on the wire, detects the baud rate in hardware,
fingerprints the stream and tells you what it thinks is on the other end —
a GPS, a bootloader, a Cisco switch, another ESP32, or nothing at all. See
[the port probe](#the-port-probe-prb).

**It identifies itself.** The CYD screen reports the ESP32's silicon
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

The probe has its own picker — "Plug the probe into…" — with eight far ends to
choose from. That is not a set of canned screenshots: the fingerprint table
and the scoring are ported from `firmware/src/probe.cpp`, so the simulator
identifies a stream using the same rules the firmware does. Pick "a GPS
receiver" and watch it validate the NMEA checksum before committing to 100%.


## The port probe (PRB)

Everything above assumes a cooperating host running the agent. This is the
other case: the cable goes *somewhere*, and either nothing answers or
something answers in a language the inspector does not speak.

Tap **CMD → PROBE THIS PORT**, or from the setup screen's **PROBE** button
(below). With no host reporting, the dashboard subtitle offers setup after
four seconds, and the probe is one tap further on:

```
  NO AGENT - TAP SETUP                 (nothing is reporting; see SET)
```

### Scenario one: the hotel "charging" port

You are in a hotel, or an airport, or a conference hall. The socket says it is
power only. You plug the CYD in and look at the verdict bar.

| Verdict | What it means |
| --- | --- |
| 🟩 `NO DATA OBSERVED` | Nothing reached the UART. *Consistent with* power only. |
| 🟥 `HOST PRESENT` | **The port was opened.** A charger cannot do that. |
| 🟧 `TRAFFIC - NOT THE AGENT` | Something is actively transmitting at you. |

`HOST PRESENT` is the interesting one, and it is worth understanding how it is
known, because it is not a guess.

The CH340's handshake lines are wired to this board's auto-reset circuit —
that is why esptool can flash a CYD with no button press. When a computer
*opens* the serial port, its driver asserts those lines and the ESP32 resets.
A charger has no USB host stack and will never do it.

Measured on a real ESP32-2432S028R rather than taken on trust, because the
detail matters: **RTS drives EN** and resets the chip, while **DTR drives
IO0** (boot mode) and pulsing it alone does nothing. And the trigger is an
*edge*, not a level — a host that opens the port while RTS is already
asserted from a previous session produces no edge and no reset. Which is the
other reason the quiet verdict says "consistent with" and not "is".

Detecting that reset is the subtle part. On the ESP32 an EN-pin reset reports
itself as `ESP_RST_POWERON`; the SDK header literally says `ESP_RST_EXT` is
"not applicable for ESP32". So the reset *reason* cannot tell you anything.
What can is **RTC no-init memory**, which survives a reset but not a loss of
power. Boot and find the magic word still in place → power never dropped →
that was the EN pin → *a host opened my port.* The panel shows it with a
timestamp:

```
  PORT OPENED 1240ms AFTER POWER-UP   BOOT 2
```

> **The honest limit, and please read it.** The ESP32 sits behind the CH340
> and can see only the UART side of it. USB enumeration, descriptors, HID
> reports and mass-storage traffic all happen beyond the bridge and are
> **invisible** here. A malicious charger attacking over USB — the actual
> juice-jacking threat — would never touch this UART.
>
> The test is therefore asymmetric, and the firmware says so in those words:
> **it can prove a port is a host. It cannot prove a port is a charger.**
>
> A green `NO DATA OBSERVED` means nothing reached the serial line. It does
> not mean the port is safe. For a real answer you want silicon with native
> USB-OTG that can observe enumeration attempts; this board does not have it.

### Scenario two: the cable maze

Something is plugged into a port and it is not working. Before you can unplug
the right cable you have to know which one it is — and a serial stream almost
always says what it belongs to, if you look at it.

Plug in the CYD, open PRB, and read the ranked identification:

```
  LINUX KERNEL CONSOLE                   ████████░░   80%
  UNIX LOGIN PROMPT                      ████░░░░░░   45%
```

Three buttons do the rest:

| Button | Does | Safe? |
| --- | --- | --- |
| **BAUD** | Hardware autobaud: measures the narrowest pulse on RXD, snaps it to the nearest standard rate, reopens the port there | Passive — reads only |
| **POKE** | Sends `\r`, then `AT` | **Writes bytes.** Opt-in, never automatic |
| **SAVE** | Dumps the verdict, statistics and a hex capture to `/probes/` on the microSD | Local only |

**BAUD** is the one that feels like magic. The ESP32's UART has a hardware
autobaud block — `UART_AUTOBAUD_EN`, with `UART_LOWPULSE_REG` and
`UART_HIGHPULSE_REG` counting the narrowest pulses in APB clocks — and it runs
*independently of the divisor the UART is currently using*. So the port does
not have to be closed, torn down, or guessed at. Press the button, wait about
a second, and a stream that was unreadable garbage at 115200 resolves into a
U-Boot prompt at 9600.

It only reports a rate when the measurement lands within 12% of a standard
baud. A measurement 40% away from every standard rate is noise, and calling
that "9600" would be a lie.

**POKE** is deliberately a button and not a behaviour. A bare carriage return
wakes a login or bootloader prompt and `AT` wakes a modem, which is exactly
what you want in a lab — and exactly what you should not do automatically to a
system you have not identified yet.

### What it can identify

Thirteen fingerprints, each scored on how many of its markers appear in the
captured window, with the top three shown:

| It says | When it sees |
| --- | --- |
| `NMEA GNSS RECEIVER` | `$GPGGA`, `$GNRMC`, `$GPGSV` … **plus a valid XOR checksum**, which is what separates a real receiver from a log file that mentions one |
| `U-BLOX BINARY (UBX)` | The `µb` sync word |
| `CELLULAR MODEM (AT)` | `AT+`, `OK`, `+CME ERROR`, `RING`, `NO CARRIER` |
| `U-BOOT BOOTLOADER` | `U-Boot`, `Hit any key to stop`, `=> ` |
| `LINUX KERNEL CONSOLE` | `Booting Linux`, `[    0.000000]`, `systemd[1]` |
| `UNIX LOGIN PROMPT` | `login:`, `Password:`, `Last login` |
| `CISCO IOS` | `Press RETURN to get started`, `%SYS-5-CONFIG_I`, `Switch#` |
| `MIKROTIK ROUTEROS` | `MikroTik`, `RouterOS` |
| `ESP32 / ESP8266 ROM` | `ets Jul 29 2019`, `rst:0x`, `boot:0x` |
| `RASPBERRY PI FIRMWARE` | `bootcode.bin`, `start4.elf` |
| `PPP FRAMING` | `7E FF 7D` |
| `JSON DEVICE` | `{"` and `":` — possibly our own agent at a version we do not know |
| `NETWORK SYSLOG` | `kernel:`, `daemon.info`, `<30>` |

When nothing matches it says so honestly rather than inventing a device:
`PLAIN TEXT / DEBUG LOG`, `UNKNOWN BINARY PROTOCOL`, or `UNIDENTIFIED`. And
when the stream is mostly nulls and high bytes — the classic signature of
listening at the wrong rate rather than of a binary protocol — it says
`WRONG BAUD RATE` and you press **BAUD**.

### The shape of the traffic, not just its content

Often more diagnostic than any string match:

- **`BURSTS EVERY 1000ms`** — a GPS, almost certainly. Reported only when the
  gaps between bursts agree within 25%, so a bursty console does not get
  labelled periodic.
- **`QUIET 47s`** — present but idle. A console waiting for you to type.
- **`100% PRINTABLE`** — a text protocol. **`12% PRINTABLE, 60% NULL`** — a
  binary one, or the wrong baud rate.

The capture window switches itself between a **text view** and a **hex +
ASCII view** at 60% printable, because a console is unreadable as hex and a
binary protocol is unreadable as text.

### Leaving the probe

An autobaud pass can leave the port at 9600. The agent link only speaks at
115200, so **BACK** restores it. You never have to remember that.

## Important boundary

A standard CYD has a **USB device** port (CH340 or CP210x serial), not a USB
host controller. It can take power from any USB source, but it can only
*inspect* a machine that is running the agent — everything else it learns, it
learns by listening to the serial line (see [the port probe](#the-port-probe-prb)).
That is a feature, not a workaround: the agent reads real OS-level sensors
without the CYD pretending to be a keyboard or exploiting anything, and the
probe never pretends to be anything at all.

**What that means for "plug it in and see".** Nothing on a host machine talks
to the CYD unless something there is sending. USB serial is a wire with no
discovery on it: Windows, macOS and Linux all open a port and then say
nothing. So a machine either runs one of the agents below, or the CYD can
only listen and describe what it hears. There is no way around that on this
hardware, and it is why only one machine ever showed up: it was the one
running the Python agent.

What can be done is make the agent as small a thing as possible, and let the
CYD hand it over. See [no install](#no-install-the-portable-agents) and
[setting up a new computer from the CYD](#setting-up-a-new-computer-from-the-cyd-set).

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

If the CYD is plugged into *this* machine:

```bash
cd firmware
pio run -e cyd_ili9341 -t upload
pio device monitor -b 115200
```

If the CYD is plugged into the machine you want to inspect — a Libre Computer
board, a Pi, a headless server — then that machine has to do the flashing,
because the CYD is a USB device and only its host can talk to it.
`tools/deploy.sh` does the whole round trip over SSH: identify the board, copy
the agent, install it in a virtualenv, write the firmware, and self-test.

```bash
tools/build-image.sh                     # one merged .bin per panel variant
tools/deploy.sh user@host --probe-only   # identify the board, change nothing
tools/deploy.sh user@host                # install and flash
```

`--probe-only` writes nothing; it prints the model, SoC, memory, OS, the serial
ports with their USB vendor:product ids, and whether your account is in
`dialout`. Run it first.

The first screen shows `WAITING FOR HOST` with a `WAIT` window in the header.
That window is the link state on every screen: `WAIT`, `LIVE`, `STALE` (no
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
agent with `sudo` (or as administrator) if you want those, and the CYD screen
will say `running elevated`. Unprivileged is the safer default and the panel
labels what it skipped.

### No install: the portable agents

The Python agent needs Python, `psutil` and `pyserial`. The two files in
[`host-agent/portable`](host-agent/portable) need none of that. Each is one
self-contained script that uses only what the operating system already ships,
needs no administrator rights, writes nothing to disk, and leaves nothing
behind when you close it.

| Machine | Run | Needs |
| --- | --- | --- |
| Windows 10 / 11 | `powershell -ExecutionPolicy Bypass -File cyd-agent.ps1` | Windows PowerShell 5.1 (built in) |
| macOS | `bash cyd-agent.sh` | bash, awk, sysctl, vm_stat (all built in) |
| Linux, Raspberry Pi, Libre | `bash cyd-agent.sh` | bash, awk; membership of `dialout` |

Both find the CYD on their own, send `hello` and a snapshot about once a
second, answer the panel when it asks for `hello` again, and reconnect if the
cable is pulled. Both have `--stdout` / `-Stdout` to print what they would
send, which needs no CYD.

There is no pairing. The only one-time step is the USB-serial driver:

- **Windows** installs the CH340 or CP210x driver from Windows Update the first
  time the board is plugged in. If no new COM port appears in Device Manager,
  install the maker's driver once.
- **macOS** needs nothing for most boards; if no `/dev/cu.usbserial-*` appears,
  install the maker's driver once.
- **Linux** needs your user in the `dialout` group (`uucp` on Arch):
  `sudo usermod -aG dialout "$USER"`, then log out and in.

What they send is the dashboard: CPU, memory, storage, network, disk I/O,
temperature where the OS allows it, battery, and the host's identity for the
schematic. What they do not send is the device inventory or the diagnostic
sweep, so DEV and DGN stay empty with a prompt. Run the Python agent where you
want those.

### Setting up a new computer from the CYD (SET)

The CYD cannot show up as a USB drive and pop an installer open: the ESP32 on
this board has no USB device mode (the cable ends at a CH340 serial chip) and
the microSD slot is not reachable from the USB port. Modern Windows, macOS and
Linux also refuse to run anything from a drive by themselves. What it can do
is carry the agent and its installer inside its own firmware and serve them
over Wi-Fi, with one line pasted on the new computer, once.

1. On the CYD with no agent running, the dashboard says `NO AGENT - TAP SETUP`.
   Tap it (or `CMD -> WI-FI / RESEARCH -> SETUP`).
2. **The CYD first tries the Wi-Fi it has saved.** If that answers within a few
   seconds it serves on your own network: the screen shows the address, the name
   `cyd.local`, a six-digit **code**, and a QR code of the full address. Any
   computer on that network can use it; nothing needs joining, and the computer
   keeps its internet.
3. **If it cannot join** (a different place, no saved network, the router is
   off), it puts up its own hotspot instead: `CYD-INSPECTOR`, with a **key that
   is new every time**, shown with the code and a QR code that joins the
   network from a phone. Join it from the new computer first.
4. Open `http://<address>/<code>` in a browser. The page works out the
   computer's operating system and shows one line to paste, with a link to read
   the script first:

   | Computer | Line |
   | --- | --- |
   | Windows | `powershell -NoProfile -ExecutionPolicy Bypass -Command "irm http://<address>/<code>/setup.ps1 \| iex"` |
   | macOS, Linux, Pi | `curl -fsSL http://<address>/<code>/setup.sh \| bash` |

5. That is all. The script copies the agent into your user folder, has it start
   at login, and starts it. The panel's status line (`PAGE` or `JOINED`,
   `SCRIPT`, `AGENT`) ticks over as it goes, the setup server switches itself
   off when the agent begins talking, and the dashboard goes live.

**Headless machines.** A computer you can only reach by SSH, or that has no
browser, does not need the page. The screen prints the line for it:

```
curl -fsSL http://<address>/<code>/i | bash          # or: wget -qO- ... | bash
```

`/i` picks the right script itself (PowerShell gets `setup.ps1`, everything
else `setup.sh`). Fetching `http://<address>/<code>` with curl, wget or
PowerShell returns the same instructions as plain text instead of a web page,
and `.../setup.sh` and `.../setup.ps1` are there to read before running. The
installer needs no root, installs to the user's own folder, and on Linux asks
for a user systemd service so it also runs on a Pi that nobody logs into. If
`cyd.local` does not resolve (no Avahi/Bonjour), use the IP address on the
screen.

**Choosing a different Wi-Fi.** The page has a "Join a Wi-Fi network instead"
link, and the **WI-FI** button on the setup screen does the other half: from the
saved network it starts the hotspot so a different one can be chosen, and from
the hotspot it tries the saved network again. The Wi-Fi page lists the networks
the CYD can see and takes a password; it is stored on the CYD only, the CYD
joins, and the screen shows the new address (or the hotspot again if it could
not join).

**Finding it without the screen.** On a network the CYD also announces itself
as a UPnP device, so on Windows it appears in Explorer's *Network* folder as
"CYD System Inspector"; double-clicking opens the front door, which asks for the
code. macOS and most Linux file managers do not list a bare web service, so
there use the address, the name or the QR code.

**Later connects need nothing.** The agent is already installed and starts at
login; it finds the CYD when it is plugged in and reconnects after an unplug.
The panel only offers setup when nothing is reporting, so a machine that is set
up never sees it. Opening the setup screen while an agent is talking says so
and offers `START` only to add another computer.

What the installer touches, all in the user's own account and with no
administrator rights:

| | Windows | macOS | Linux |
| --- | --- | --- | --- |
| Agent | `%LOCALAPPDATA%\CYD-Inspector` | `~/.local/share/cyd-inspector` | `~/.local/share/cyd-inspector` |
| Starts at login | a scheduled task (a Run key if tasks are blocked) | a LaunchAgent | a systemd user service (an autostart entry without systemd) |
| Undo | `uninstall.ps1` in that folder | `uninstall.sh` in that folder | `uninstall.sh` in that folder |

The agent itself is the portable one above: read-only, and it sends only down
the USB cable.

**What protects it.** Two different risks, two different answers.

- *A script served over an open network can be swapped by anyone nearby, and
  then you would run it.* So the hotspot is WPA2 with a key generated on the
  board, shown only on its screen, never stored. Being in the room with the
  CYD is what lets a computer join, and the Wi-Fi password typed into the form
  travels encrypted too.
- *On your own network anyone can reach port 80.* So every address carries the
  six-digit code, which is only on the screen: the installer and the Wi-Fi form
  are not served to a request without it, five wrong codes lock it for a
  minute, and the code and key change each time setup starts. The only thing
  served without the code is the UPnP description, which points at the front
  door and holds nothing.

What this does **not** do on a home network: authenticate the CYD to the
computer. The page is plain HTTP, so another device on that network that
answered for `cyd.local` could serve a different script to someone who typed
the name. Use the IP address from the screen (a device would have to take over
that address), or use the hotspot, anywhere you do not trust the network. The
setup server is up only while the setup screen is open, allows nothing but the
four files, the Wi-Fi form and the discovery document, and comes down when you
leave, press `STOP`, or an agent starts talking.

**Limits.** While setup is up the CYD's Wi-Fi radio is in use, so a survey is
cancelled, and in hotspot mode it is off your home Wi-Fi. A computer joined to
the hotspot has no internet until it rejoins its usual network; the agent does
not need it. The two scripts were run in dry runs against a local web server
standing in for the CYD, including the address and code being filled in by
the server and a copy with no address refusing to run; the registration step
(task, LaunchAgent, systemd unit) has not been run on a real Windows, macOS or
Linux machine. The CYD's own server (code check, plain-text path, Wi-Fi list),
its mDNS name and UPnP entry, and the QR code have not been run on a board and
a second computer yet. The simulator shows a placeholder QR pattern that will
not scan.

Machines that cannot run a script (a smart speaker, a games console, a TV, an
old NeXT) have no way to tell a USB-serial board anything. For those the CYD
looks at the network instead of the cable: see the next section.

### Seeing everything else: the network survey (NET)

`CMD -> SURVEY NETWORK -> SCAN`. The CYD uses its own Wi-Fi connection (set up
once from `CMD -> WI-FI`) to list what else is on the local network and guess
what each one is. Nothing is installed on anything.

| Step | How | What it tells you |
| --- | --- | --- |
| ARP | one ARP request per address in the /24 | who is there, and their MAC |
| mDNS | browse twelve Bonjour service types | Macs, Apple TV, Chromecast, Echo, printers, Pis, with their names and models |
| SSDP | UPnP search | televisions, routers, media boxes, from their `SERVER` header |
| NetBIOS | a name query to each host | a Windows PC's own name |
| Ports | a TCP connect to 16 well-known ports | what each one offers: SSH, SMB, RDP, AirPlay, Cast, JetDirect, PlayStation Remote Play, an iPhone's sync port |
| Greetings | the SSH banner, an HTTP `Server:` header, a Chromecast's name | the OS (`Raspbian`, `Ubuntu`) and the name a person gave it |

Each device gets a three-letter type (`RTR PC MAC PHN RPI TV SPK CON PRN MED IOT
NIX ???`) and a detail page with the evidence behind the guess. Tap a row for
that page. Results are appended to `/lan.ndjson` on the microSD card.

What it does **not** do: log in, guess passwords, send anything beyond a connect
and a one-line `HEAD`/`GET`, leave the local /24, or run unless you pressed
SCAN. It refuses any network that is not private address space (`10/8`,
`172.16/12`, `192.168/16`). Nothing is uploaded.

Limits you should expect:

- **Random MACs.** A modern phone or laptop uses a different MAC on every
  network, so the maker is hidden. The panel says "private MAC" rather than
  guessing, and the type falls back on mDNS and open ports.
- **Sleeping devices.** A phone in power save may miss the first ARP; a second
  pass runs, but a device that is truly asleep will not be listed.
- **The vendor table is small.** It is a hand-written subset, not the IEEE
  registry, so a maker is a hint. Extend `kOui` in `firmware/src/lan.cpp`.
- **A NeXTcube is a guess.** Open telnet and RPC with nothing modern on top is
  classed `NIX`; it cannot be told from any other old UNIX host.
- **It takes time.** Expect 20-60 seconds on a busy network; `STOP` ends it
  early and keeps what it found.
- **Not run on a real network yet.** It compiles for both boards and the screens
  were checked in the simulator against invented devices, but the firmware has
  not been flashed and no survey has run on real hardware.

## Development

```bash
cd host-agent && python -m pytest        # 42 tests, no hardware required
cd firmware   && pio run                 # builds both panel variants
# every build first regenerates firmware/src/agent_bundle.gen.cpp from
# host-agent/portable (tools/embed_agents.py), so the CYD always carries the
# agent and installer that are in the tree. The file is not committed.
python -m http.server 8777 --directory simulator   # look at all ten screens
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

The network survey touches only your own local network, only when you press
SCAN, and keeps its results on the CYD's microSD card.

`RESEARCH` is the one thing that leaves the network and is never automatic. Tapping it sends
only the reported hardware model to a public documentation endpoint. The
firmware uses HTTPS without certificate pinning, because an ESP32 cannot carry
a trust store — use it on a network you trust. Wi-Fi credentials are stored in
the CYD's own NVS and never leave it.

## Known limits

- The portable agents were run on Windows 10 and on Linux (a Libre Computer
  board), including against a pseudo-terminal that played the CYD. The macOS
  path was exercised only against recorded sample output of `top`, `vm_stat`,
  `netstat`, `pmset` and `sysctl`, not on a Mac, and the CYD itself was not
  attached to the Windows machine when they were written. Treat both as
  untested on real hardware until you have run them there.
- The network survey is built but untested on a real network (see above), and
  the simulator's device list is invented.
- The setup server (LAN and hotspot modes, the code check, the plain-text path,
  mDNS, UPnP), the QR code and the installers' login-start registration are
  built and checked in pieces (see "Limits" under SET) but have not been run
  together on a board and a second computer.
- If the CYD sends several different commands in the same instant, the
  portable shell agent can drop one of them. The firmware sends one at a time.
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
- The port probe sees the UART, never the USB bus. It can prove a port is a
  host; it cannot prove a port is only a charger, and it cannot see a
  USB-level attack at all. A `NO DATA OBSERVED` verdict is not a clean bill of
  health.
- Fingerprints are evidence, not identification. `CISCO IOS` at 75% means the
  stream contains strings a Cisco switch emits — which a terminal server
  relaying one also does.

## License

[MIT License](LICENSE) © 2026 Daniel Teixeira-Gomes.
