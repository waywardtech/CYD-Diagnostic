# Portable agents

Two single-file agents for the System Inspector panel that need nothing
installed. They speak the same protocol as the Python agent (see
[`../../protocol.md`](../../protocol.md)) and send `hello` plus a snapshot
about once a second.

| File | For | Run |
| --- | --- | --- |
| `cyd-agent.ps1` | Windows 10 / 11 | `powershell -ExecutionPolicy Bypass -File cyd-agent.ps1` |
| `cyd-agent.sh` | macOS, Linux | `bash cyd-agent.sh` |
| `setup.ps1` | Windows, once | see below |
| `setup.sh` | macOS, Linux, once | see below |

Both accept a port (`COM5`, `/dev/ttyUSB0`) and otherwise find the CYD
themselves. `-Stdout` / `--stdout` prints the records instead of sending them,
and `-Count N` / `--count N` stops after N snapshots, so the agent can be
checked without a CYD attached.

They do not send the device inventory or the diagnostic sweep; the DEV and DGN
screens stay empty with a prompt, as for a v1 agent. They answer `hello`,
`ping` and `sample_interval`, and refuse the rest with `ok: false`.

Both are read-only: they collect CPU, memory, storage, network and disk rates,
temperature where the OS allows it, battery, and the host's name, OS, model and
CPU for the schematic. They never read files, command lines or user data.

## Installing once

The agents above run when you start them. `setup.ps1` and `setup.sh` make that
automatic: they copy the agent into your user folder, start it at login, start
it now, and leave an `uninstall` script beside it. No administrator rights.

You do not normally fetch these yourself. The CYD carries them in its firmware
and serves them from your network, or from its own hotspot when it cannot join
yours (`SET` on the panel), with the exact line to paste, which has the CYD's
address and a six-digit code in it:

```
powershell -NoProfile -ExecutionPolicy Bypass -Command "irm http://<address>/<code>/setup.ps1 | iex"
curl -fsSL http://<address>/<code>/setup.sh | bash
curl -fsSL http://<address>/<code>/i | bash        # headless: picks the script for you
```

The CYD fills its own address and code into `setup.ps1` and `setup.sh` as it
sends them, where they say `@@CYD_BASE@@`. A copy taken straight from this
folder has no address and refuses to run, which is deliberate.

Every build of the firmware regenerates its copy of these four files from this
folder, so edit them here. For testing they take `CYD_BASE` (where to download
from, which also stands in for the address the CYD would fill in), `CYD_DIR`
(where to install), `CYD_DRY_RUN=1` (download only; register and start nothing)
and `CYD_REMOVE=1`; `setup.sh` also takes `CYD_OS`.
Windows installs to `%LOCALAPPDATA%\CYD-Inspector` as a scheduled task (a Run
key if tasks are blocked); macOS to `~/.local/share/cyd-inspector` as a
LaunchAgent; Linux to the same folder as a systemd user service, or an
autostart entry without systemd.

On Windows, most PCs expose no CPU temperature without administrator rights,
so it reads `---`. On macOS it is always `---`, because the only source needs
`sudo`.
