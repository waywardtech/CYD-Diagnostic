# System Inspector serial protocol v2

Transport is UTF-8 newline-delimited JSON at 115200 baud over the CYD's USB
serial link. Each line is an independent record, so a capture truncated by a
yanked microSD card loses at most its final line and can still be read with
ordinary text tools.

The host is the main producer. The CYD may send commands upstream on the same
link.

## Rules that will not change

| Rule | Value | Why |
| --- | --- | --- |
| Line budget | **900 bytes** including the newline | The ESP32 parses one record at a time into a fixed heap budget. The firmware's input buffer is 1400 bytes, leaving headroom for a future field. |
| Encoding | UTF-8, no bare `NaN`/`Infinity` | ArduinoJson rejects them; unavailable values are `null`. |
| Unknown fields | Ignored | Both sides must tolerate records from a newer peer. |
| Unknown record types | Ignored | Same. |
| `v` | `2` | Present on every record in both directions. |

A v1 agent still works with v2 firmware: the extra record types simply never
arrive, and the device and diagnostic screens stay empty with a prompt.

## `hello`

Sent once on connect, and again whenever the CYD asks for it. **Receiving a
`hello` resets all firmware state** — samples, inventory and diagnostics — so
a reconnect never shows a mix of two machines.

```json
{"v":2,"type":"hello","host":{"id":"7dc11c0a865af96f","name":"pi4-kitchen","os":"Debian GNU/Linux 12 (bookworm)","os_id":"debian","os_version":"12","kernel":"Linux 6.12.0","platform":"linux","arch":"aarch64","model":"Raspberry Pi 4 Model B Rev 1.5","vendor":"","chassis":"single-board computer","firmware":"","cpu_model":"Cortex-A72","cpu_logical":4,"cpu_physical":4,"mem_total_b":4294967296,"uptime_s":12345,"virtual":"","agent":"0.3.0","privileged":false},"network":{"addresses":["192.168.1.42"]},"caps":["snapshot","inventory","diagnostic","processes","commands","events"]}
```

Required: `id`, `name`, `os`, `platform`, `arch`. `id` must be a stable
**pseudonymous** identifier — the agent uses a SHA-256 prefix over hostname,
model and primary MAC. It must never be a serial number.

`caps` lets the firmware know what to offer before asking for it.

## `snapshot`

Normally once per second.

```json
{"v":2,"type":"snapshot","ts":"2026-11-07T03:12:21Z","metrics":{"cpu_pct":17.4,"cpu_per_core_pct":[13.2,18.1,19.4,18.7],"cpu_freq_mhz":1800,"load_1m":0.42,"mem_pct":41.2,"mem_used_b":2022133760,"mem_total_b":4294967296,"swap_pct":0.0,"disk_pct":53.7,"disk_used_b":32000000000,"disk_total_b":64000000000,"net_rx_bps":1200,"net_tx_bps":800,"disk_read_bps":0,"disk_write_bps":4096,"cpu_temp_c":47.1,"battery_pct":null,"battery_plugged":null,"procs":214},"health":[]}
```

Every metric is optional. `null` means "this host cannot measure it"; a missing
key means "this agent does not implement it". The firmware treats both as *no
reading* and draws `---` rather than zero — an unmeasurable temperature must
never look like a cold CPU.

Rates are bytes per second since the preceding sample. A negative delta
(counter wrap, adapter reset) is reported as `0`.

`health` holds at most four short operator-facing warnings. They drive the
amber banner under the dashboard title.

## `inventory`

One record per device group, paged. The CYD rebuilds a group when it sees
either a new `scan` id or `page: 0`, which makes a scan interrupted by a
reconnect safe.

```json
{"v":2,"type":"inventory","scan":1,"group":"usb","total":9,"overflow":0,"page":0,"pages":2,"items":[{"name":"Generic USB Hub","detail":"8087:8000 USB","status":"ok"}]}
```

| Field | Meaning |
| --- | --- |
| `group` | One of the 14 keys below. An unknown group is ignored. |
| `scan` | Monotonic id shared by every page of one sweep. |
| `page` / `pages` | 0-based page index and total. |
| `total` | Items in the whole group, across all pages. |
| `overflow` | Items the agent found but did not send (per-group cap is 24). |
| `items[].name` | ≤ 40 chars, the device's own description. |
| `items[].detail` | ≤ 40 chars of bus/size/speed context. |
| `items[].status` | `ok`, `warn`, `error`, `off`, or `""`. |

Groups, in display order: `compute`, `storage`, `volumes`, `network`, `usb`,
`display`, `audio`, `input`, `wireless`, `bus`, `serial`, `power`, `sensors`,
`peripherals`.

The firmware stores 16 rows per group and folds the rest into its own overflow
count, so the screen always states how many devices it is not showing.

## `inventory_summary`

Sent before the pages so the CYD can show a total immediately.

```json
{"v":2,"type":"inventory_summary","scan":1,"devices":57,"groups":{"usb":9,"storage":4}}
```

## `diagnostic`

The full check sweep, paged the same way. `summary` repeats on every page so a
dropped first page does not cost the verdict.

```json
{"v":2,"type":"diagnostic","scan":2,"total":33,"summary":{"verdict":"fail","score":93,"pass":19,"warn":1,"fail":1,"info":5,"skip":7,"total":33},"page":0,"pages":6,"checks":[{"id":"disk.fill","group":"storage","title":"Disk space","status":"fail","detail":"100% on N:\\, 3.6M free"}]}
```

| Field | Meaning |
| --- | --- |
| `status` | `pass`, `warn`, `fail`, `info`, or `skip`. |
| `group` | `cpu`, `memory`, `storage`, `network`, `power`, `security`, `system`. |
| `title` | ≤ 34 chars. |
| `detail` | ≤ 48 chars. |
| `verdict` | `fail` if any check failed, else `warn` if any warned, else `pass`. |
| `score` | `100 * (pass + 0.5 * warn) / (pass + warn + fail)`; `info` and `skip` are not graded. |

A check's longer `evidence` string exists in the agent's own report output but
is **stripped before transmission** — it is terminal detail, not panel detail.

## `event`

Hotplug notices, derived by diffing consecutive inventory scans.

```json
{"v":2,"type":"event","kind":"attach","group":"usb","name":"SanDisk Ultra USB 3.0","ts":"2026-11-07T03:14:02Z"}
```

`kind` is `attach` or `detach`. At most twelve per scan.

## `ack`

The agent's reply to a command.

```json
{"v":2,"type":"ack","cmd":"inventory","ok":true}
```

## Commands (CYD to host)

The CYD sends these as single JSON lines. An agent must ignore a command it
does not recognise and reply with `ok: false`.

| Command | Effect |
| --- | --- |
| `{"v":2,"cmd":"hello"}` | Re-send `hello`. The firmware sends this at boot and every 5 s until a host answers, which is how it recovers after the CYD resets but the host agent keeps running. |
| `{"v":2,"cmd":"inventory"}` | Run a device scan now. |
| `{"v":2,"cmd":"diagnose"}` | Run the diagnostic sweep now. |
| `{"v":2,"cmd":"sample_interval","seconds":5}` | Change the snapshot rate (clamped to 0.25–60 s). |
| `{"v":2,"cmd":"processes","on":true}` | Turn the top-process summary on or off. |
| `{"v":2,"cmd":"ping"}` | Liveness probe; `ack` only. |

## Optional process summary

Only present when the agent was started with `--include-processes`, or after a
`processes` command. At most five rows of `{pid, name, cpu_pct}`. Command lines
are never collected: they routinely contain paths and tokens.

```json
{"v":2,"type":"snapshot","ts":"...","metrics":{},"health":[],"processes":[{"pid":1180,"name":"chrome","cpu_pct":12.4}]}
```

## Scheduling on the wire

The agent runs scans on a worker thread and drains at most three queued pages
per 100 ms tick, so a 14-group inventory never delays a snapshot. At 115200
baud a 900-byte line takes about 78 ms, which is the reason for that budget.
