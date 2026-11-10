# Portable agents

Two single-file agents for the System Inspector panel that need nothing
installed. They speak the same protocol as the Python agent (see
[`../../protocol.md`](../../protocol.md)) and send `hello` plus a snapshot
about once a second.

| File | For | Run |
| --- | --- | --- |
| `cyd-agent.ps1` | Windows 10 / 11 | `powershell -ExecutionPolicy Bypass -File cyd-agent.ps1` |
| `cyd-agent.sh` | macOS, Linux | `bash cyd-agent.sh` |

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

On Windows, most PCs expose no CPU temperature without administrator rights,
so it reads `---`. On macOS it is always `---`, because the only source needs
`sudo`.
