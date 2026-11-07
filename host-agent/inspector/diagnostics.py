"""A full host diagnostic: a registry of independent, fail-soft checks.

Every check returns one or more records shaped:

    {"id": str, "group": str, "title": str, "status": str, "detail": str,
     "evidence": str}

`status` is one of pass / warn / fail / info / skip. `detail` is short enough
for the CYD (<= 48 chars); `evidence` is the longer terminal-report text and is
stripped before anything goes over the serial link.

Design rules:
  * A check never raises. The runner converts an exception into a skip.
  * A check never needs admin to *run*; if a detail requires it, the check
    reports `skip` with the reason rather than implying a clean result.
  * Nothing reads documents, keys, browser data or command histories.
  * Checks that touch the network are off unless explicitly enabled, which
    keeps the agent's default behaviour entirely local.
"""
from __future__ import annotations

import os
import re
import socket
import time
from pathlib import Path
from typing import Any, Callable, Iterable

import psutil

from . import identity
from .util import (
    IS_DARWIN,
    IS_LINUX,
    IS_WINDOWS,
    clean,
    command,
    command_status,
    first_line,
    have,
    human_bytes,
    human_seconds,
    list_dir,
    powershell,
    powershell_json,
    read_int,
    read_text,
    truthy,
)

PASS, WARN, FAIL, INFO, SKIP = "pass", "warn", "fail", "info", "skip"

GROUP_ORDER = ("cpu", "memory", "storage", "network", "power", "security", "system")

_SEVERITY = {FAIL: 3, WARN: 2, SKIP: 1, INFO: 0, PASS: 0}


class Options:
    """Runtime switches that change what the diagnostic is allowed to do."""

    def __init__(self, net_checks: bool = False, deep: bool = False) -> None:
        self.net_checks = net_checks
        self.deep = deep


def check(ident: str, group: str, title: str, status: str, detail: str = "", evidence: str = "") -> dict[str, str]:
    return {
        "id": ident,
        "group": group,
        "title": clean(title, 34),
        "status": status,
        "detail": clean(detail, 48),
        "evidence": clean(evidence, 400),
    }


# ---------------------------------------------------------------------------
# CPU and thermal
# ---------------------------------------------------------------------------

def check_cpu_load(_: Options) -> dict[str, str]:
    try:
        percent = psutil.cpu_percent(interval=0.6)
        cores = psutil.cpu_count(logical=True) or 1
    except (OSError, RuntimeError) as exc:
        return check("cpu.load", "cpu", "CPU load", SKIP, "unavailable", str(exc))
    load_text = f"{percent:.0f}% across {cores} threads"
    evidence = load_text
    if hasattr(os, "getloadavg"):
        try:
            one, five, fifteen = os.getloadavg()
            evidence = f"{load_text}; loadavg {one:.2f} {five:.2f} {fifteen:.2f}"
            # Sustained load above core count means work is queueing, not just busy.
            if five > cores * 1.5:
                return check("cpu.load", "cpu", "CPU load", WARN,
                             f"loadavg {five:.1f} over {cores} threads", evidence)
        except OSError:
            pass
    status = PASS if percent < 90 else WARN
    return check("cpu.load", "cpu", "CPU load", status, load_text, evidence)


def _temperature_readings() -> list[tuple[str, float, float | None]]:
    out: list[tuple[str, float, float | None]] = []
    try:
        groups = psutil.sensors_temperatures()
    except (AttributeError, OSError, RuntimeError):
        groups = {}
    for chip, readings in groups.items():
        for sensor in readings:
            if sensor.current is None:
                continue
            limit = sensor.critical or sensor.high
            out.append((clean(sensor.label or chip, 24), float(sensor.current), limit))
    if not out and IS_WINDOWS:
        for row in powershell_json(
            "Get-CimInstance -Namespace root/wmi -ClassName MSAcpi_ThermalZoneTemperature "
            "| Select-Object InstanceName,CurrentTemperature,CriticalTripPoint"
        ):
            try:
                celsius = float(row.get("CurrentTemperature")) / 10.0 - 273.15
            except (TypeError, ValueError):
                continue
            limit = None
            try:
                limit = float(row.get("CriticalTripPoint")) / 10.0 - 273.15
            except (TypeError, ValueError):
                limit = None
            out.append((clean(row.get("InstanceName"), 24), celsius, limit))
    return out


def check_cpu_temperature(_: Options) -> dict[str, str]:
    readings = _temperature_readings()
    if not readings:
        reason = "no sensor exposed to this OS"
        if IS_WINDOWS:
            reason = "no ACPI thermal zone; vendor driver needed"
        return check("cpu.temp", "cpu", "CPU temperature", SKIP, reason, reason)
    label, hottest, limit = max(readings, key=lambda row: row[1])
    evidence = "; ".join(f"{name} {value:.1f}C" for name, value, _ in sorted(readings, key=lambda r: -r[1])[:6])
    threshold = limit if limit and limit > 40 else 85.0
    if hottest >= threshold:
        status = FAIL
    elif hottest >= threshold - 12:
        status = WARN
    else:
        status = PASS
    return check("cpu.temp", "cpu", "CPU temperature", status,
                 f"{hottest:.1f}C peak ({label})", evidence)


def check_cpu_throttle(_: Options) -> dict[str, str]:
    if IS_LINUX and have("vcgencmd"):
        raw = first_line(command("vcgencmd", "get_throttled", timeout=5))
        match = re.search(r"0x([0-9a-fA-F]+)", raw)
        if match:
            bits = int(match.group(1), 16)
            now = {0: "under-voltage", 1: "frequency capped", 2: "throttled", 3: "soft temp limit"}
            past = {16: "under-voltage", 17: "frequency capped", 18: "throttled", 19: "soft temp limit"}
            active = [text for bit, text in now.items() if bits & (1 << bit)]
            historic = [text for bit, text in past.items() if bits & (1 << bit)]
            if active:
                return check("cpu.throttle", "cpu", "Throttling", FAIL,
                             "now: " + ", ".join(active), f"get_throttled={raw}")
            if historic:
                return check("cpu.throttle", "cpu", "Throttling", WARN,
                             "since boot: " + ", ".join(historic), f"get_throttled={raw}")
            return check("cpu.throttle", "cpu", "Throttling", PASS, "no throttling since boot", raw)
    if IS_LINUX:
        # Intel/AMD expose a package power-limit counter on recent kernels.
        for node in Path("/sys/devices/system/cpu").glob("cpu*/thermal_throttle/core_throttle_count"):
            count = read_int(node)
            if count:
                return check("cpu.throttle", "cpu", "Throttling", WARN,
                             f"{count} core throttle events", str(node))
        if any(Path("/sys/devices/system/cpu").glob("cpu*/thermal_throttle")):
            return check("cpu.throttle", "cpu", "Throttling", PASS, "no core throttle events")
    freq = None
    try:
        freq = psutil.cpu_freq()
    except (AttributeError, OSError, RuntimeError):
        freq = None
    if freq and freq.max and freq.current:
        ratio = freq.current / freq.max
        detail = f"{freq.current:.0f} of {freq.max:.0f} MHz"
        # A long-idle machine also sits low, so this is information, not a fault.
        return check("cpu.throttle", "cpu", "Clock scaling", INFO, detail,
                     f"current {freq.current:.0f} MHz, min {freq.min:.0f}, max {freq.max:.0f}, ratio {ratio:.2f}")
    return check("cpu.throttle", "cpu", "Throttling", SKIP, "no throttle counters on this host")


# ---------------------------------------------------------------------------
# Memory
# ---------------------------------------------------------------------------

def check_memory(_: Options) -> dict[str, str]:
    try:
        memory = psutil.virtual_memory()
    except (OSError, RuntimeError) as exc:
        return check("mem.pressure", "memory", "Memory pressure", SKIP, "unavailable", str(exc))
    available = getattr(memory, "available", 0)
    detail = f"{memory.percent:.0f}% used, {human_bytes(available)} free"
    evidence = f"total {human_bytes(memory.total)}, used {human_bytes(memory.used)}, available {human_bytes(available)}"
    if memory.percent >= 95:
        status = FAIL
    elif memory.percent >= 88:
        status = WARN
    else:
        status = PASS
    return check("mem.pressure", "memory", "Memory pressure", status, detail, evidence)


def check_swap(_: Options) -> dict[str, str]:
    try:
        swap = psutil.swap_memory()
    except (OSError, RuntimeError) as exc:
        return check("mem.swap", "memory", "Swap usage", SKIP, "unavailable", str(exc))
    if swap.total == 0:
        return check("mem.swap", "memory", "Swap usage", INFO, "no swap configured")
    detail = f"{swap.percent:.0f}% of {human_bytes(swap.total)}"
    status = PASS if swap.percent < 50 else (WARN if swap.percent < 85 else FAIL)
    return check("mem.swap", "memory", "Swap usage", status, detail,
                 f"{detail}; swapped in {human_bytes(getattr(swap, 'sin', 0))}, out {human_bytes(getattr(swap, 'sout', 0))}")


def check_memory_errors(_: Options) -> dict[str, str]:
    if IS_LINUX:
        controllers = list(Path("/sys/devices/system/edac/mc").glob("mc*")) if Path(
            "/sys/devices/system/edac/mc").exists() else []
        if controllers:
            correctable = sum(read_int(node / "ce_count") or 0 for node in controllers)
            uncorrectable = sum(read_int(node / "ue_count") or 0 for node in controllers)
            evidence = f"{len(controllers)} controllers, ce={correctable}, ue={uncorrectable}"
            if uncorrectable:
                return check("mem.ecc", "memory", "ECC errors", FAIL,
                             f"{uncorrectable} uncorrectable", evidence)
            if correctable:
                return check("mem.ecc", "memory", "ECC errors", WARN,
                             f"{correctable} corrected", evidence)
            return check("mem.ecc", "memory", "ECC errors", PASS, "no ECC errors logged", evidence)
        return check("mem.ecc", "memory", "ECC errors", SKIP, "no EDAC controller (non-ECC memory)")
    if IS_WINDOWS:
        rows = powershell_json(
            "Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-WHEA-Logger'} "
            "-MaxEvents 20 -ErrorAction SilentlyContinue | Select-Object Id,LevelDisplayName,TimeCreated"
        )
        serious = [row for row in rows if str(row.get("LevelDisplayName", "")).lower() in {"error", "critical"}]
        if serious:
            return check("mem.ecc", "memory", "Hardware error events", WARN,
                         f"{len(serious)} WHEA errors logged", f"most recent: {serious[0].get('TimeCreated')}")
        return check("mem.ecc", "memory", "Hardware error events", PASS, "no WHEA hardware errors")
    return check("mem.ecc", "memory", "Hardware error events", SKIP, "not available on this platform")


def check_oom(_: Options) -> dict[str, str]:
    if not IS_LINUX:
        return check("mem.oom", "memory", "Out-of-memory kills", SKIP, "Linux only")
    if have("journalctl"):
        code, output = command_status("journalctl", "-k", "-b", "--no-pager", "-g", "Out of memory", timeout=10)
        if code == 0:
            hits = [line for line in output.splitlines() if "out of memory" in line.lower()]
            if hits:
                return check("mem.oom", "memory", "Out-of-memory kills", WARN,
                             f"{len(hits)} OOM events this boot", clean(hits[-1], 200))
            return check("mem.oom", "memory", "Out-of-memory kills", PASS, "none this boot")
    pressure = read_text("/proc/pressure/memory")
    if pressure:
        return check("mem.oom", "memory", "Memory stall pressure", INFO, clean(first_line(pressure), 48), pressure)
    return check("mem.oom", "memory", "Out-of-memory kills", SKIP, "kernel log not readable")


# ---------------------------------------------------------------------------
# Storage
# ---------------------------------------------------------------------------

def check_disk_fill(_: Options) -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    worst: tuple[float, str, str] | None = None
    readonly: list[str] = []
    try:
        partitions = psutil.disk_partitions(all=False)
    except (OSError, RuntimeError) as exc:
        return [check("disk.fill", "storage", "Disk space", SKIP, "unavailable", str(exc))]
    for part in partitions:
        options = (part.opts or "").split(",")
        if "ro" in options and part.fstype not in {"iso9660", "udf", "squashfs", ""}:
            readonly.append(part.mountpoint)
        try:
            usage = psutil.disk_usage(part.mountpoint)
        except (OSError, PermissionError, RuntimeError):
            continue
        if worst is None or usage.percent > worst[0]:
            worst = (usage.percent, part.mountpoint, human_bytes(usage.free))
    if worst is None:
        rows.append(check("disk.fill", "storage", "Disk space", SKIP, "no readable filesystems"))
    else:
        percent, mount, free = worst
        status = PASS if percent < 85 else (WARN if percent < 95 else FAIL)
        rows.append(check("disk.fill", "storage", "Disk space", status,
                          f"{percent:.0f}% on {clean(mount, 20)}, {free} free",
                          f"worst of {len(partitions)} filesystems: {mount} at {percent:.1f}%, {free} free"))
    if readonly:
        rows.append(check("disk.readonly", "storage", "Read-only mounts", WARN,
                          clean(", ".join(readonly), 48),
                          "a writable filesystem remounted read-only usually means I/O errors"))
    else:
        rows.append(check("disk.readonly", "storage", "Read-only mounts", PASS, "none unexpected"))
    return rows


def _smartctl_devices() -> list[str]:
    output = command("smartctl", "--scan", timeout=10)
    devices: list[str] = []
    for line in output.splitlines():
        token = line.split("#", 1)[0].strip().split(" ")[0]
        if token.startswith("/dev/"):
            devices.append(token)
    return devices[:8]


def check_disk_health(_: Options) -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    if IS_WINDOWS:
        disks = powershell_json(
            "Get-CimInstance -Namespace root/Microsoft/Windows/Storage -ClassName MSFT_PhysicalDisk "
            "| Select-Object DeviceId,FriendlyName,HealthStatus,OperationalStatus,MediaType"
        )
        if not disks:
            rows.append(check("disk.smart", "storage", "Disk health", SKIP,
                              "storage WMI namespace unavailable"))
            return rows
        bad = [row for row in disks if str(row.get("HealthStatus", "")).lower() not in {"healthy", "0", ""}]
        names = ", ".join(clean(row.get("FriendlyName"), 18) for row in bad)
        if bad:
            rows.append(check("disk.smart", "storage", "Disk health", FAIL,
                              clean(names, 48), f"{len(bad)} of {len(disks)} disks not Healthy"))
        else:
            rows.append(check("disk.smart", "storage", "Disk health", PASS,
                              f"{len(disks)} disk(s) report Healthy",
                              "; ".join(clean(row.get("FriendlyName"), 24) for row in disks)))
        counters = powershell_json(
            "Get-CimInstance -Namespace root/Microsoft/Windows/Storage -ClassName MSFT_StorageReliabilityCounter "
            "| Select-Object DeviceId,Wear,Temperature,PowerOnHours,ReadErrorsTotal,WriteErrorsTotal"
        )
        for row in counters:
            wear = row.get("Wear")
            hours = row.get("PowerOnHours")
            errors = (row.get("ReadErrorsTotal") or 0) or 0
            if wear is None and hours is None:
                continue
            bits = []
            if wear is not None:
                bits.append(f"wear {wear}%")
            if hours:
                bits.append(f"{hours}h powered")
            status = PASS
            try:
                if wear is not None and float(wear) >= 80:
                    status = WARN
            except (TypeError, ValueError):
                pass
            if errors:
                status = WARN
                bits.append(f"{errors} read errors")
            rows.append(check(f"disk.wear.{row.get('DeviceId', '0')}", "storage",
                              f"Disk {row.get('DeviceId', '?')} wear", status,
                              ", ".join(bits) or "no counters", str(row)))
        return rows
    if have("smartctl"):
        devices = _smartctl_devices()
        if not devices:
            rows.append(check("disk.smart", "storage", "Disk SMART", SKIP,
                              "smartctl found no scannable device"))
            return rows
        unhealthy: list[str] = []
        detail_bits: list[str] = []
        for device in devices:
            code, output = command_status("smartctl", "-H", "-A", device, timeout=15)
            lowered = output.lower()
            if "permission" in lowered or "requires" in lowered and not output:
                rows.append(check("disk.smart", "storage", "Disk SMART", SKIP,
                                  "needs root; run the agent with sudo", output[:200]))
                return rows
            passed = "passed" in lowered or "ok" in lowered.split("overall-health")[-1][:40]
            if "failed" in lowered or (code & 0x08):
                unhealthy.append(device)
            temp = re.search(r"Temperature_Celsius.*?(\d+)(?:\s|$)", output)
            hours = re.search(r"Power_On_Hours.*?(\d+)(?:\s|$)", output)
            bits = [device.split("/")[-1]]
            if temp:
                bits.append(temp.group(1) + "C")
            if hours:
                bits.append(hours.group(1) + "h")
            if not passed and not unhealthy:
                bits.append("unknown")
            detail_bits.append(" ".join(bits))
        if unhealthy:
            rows.append(check("disk.smart", "storage", "Disk SMART", FAIL,
                              "failing: " + clean(", ".join(unhealthy), 36), "; ".join(detail_bits)))
        else:
            rows.append(check("disk.smart", "storage", "Disk SMART", PASS,
                              f"{len(devices)} device(s) pass SMART", "; ".join(detail_bits)))
        return rows
    if IS_DARWIN:
        output = command("diskutil", "info", "-all", timeout=20)
        verdicts = re.findall(r"SMART Status:\s*(.+)", output)
        if verdicts:
            bad = [v.strip() for v in verdicts if v.strip().lower() not in {"verified", "not supported"}]
            if bad:
                rows.append(check("disk.smart", "storage", "Disk SMART", FAIL,
                                  clean(", ".join(bad), 48), f"{len(verdicts)} volumes checked"))
            else:
                rows.append(check("disk.smart", "storage", "Disk SMART", PASS,
                                  f"{len(verdicts)} report Verified"))
            return rows
    rows.append(check("disk.smart", "storage", "Disk SMART", SKIP,
                      "install smartmontools for SMART detail"))
    return rows


def check_io_errors(_: Options) -> dict[str, str]:
    if IS_LINUX and have("journalctl"):
        code, output = command_status("journalctl", "-k", "-b", "--no-pager", "-p", "3", timeout=10)
        if code == 0:
            interesting = [line for line in output.splitlines()
                           if re.search(r"i/o error|ata\d+\.00|medium error|reset|bad block|ext4-fs error|xfs", line, re.I)]
            if interesting:
                return check("disk.io", "storage", "Kernel I/O errors", WARN,
                             f"{len(interesting)} storage errors this boot", clean(interesting[-1], 200))
            return check("disk.io", "storage", "Kernel I/O errors", PASS, "none this boot")
    if IS_WINDOWS:
        rows = powershell_json(
            "Get-WinEvent -FilterHashtable @{LogName='System';Level=1,2;StartTime=(Get-Date).AddDays(-7)} "
            "-MaxEvents 200 -ErrorAction SilentlyContinue | Where-Object { $_.ProviderName -match 'disk|Ntfs|storahci|volmgr' } "
            "| Select-Object ProviderName,Id,TimeCreated"
        )
        if rows:
            return check("disk.io", "storage", "Storage error events", WARN,
                         f"{len(rows)} disk errors in 7 days",
                         f"most recent {rows[0].get('ProviderName')} id {rows[0].get('Id')} at {rows[0].get('TimeCreated')}")
        return check("disk.io", "storage", "Storage error events", PASS, "none in the last 7 days")
    return check("disk.io", "storage", "Storage error events", SKIP, "kernel log not readable")


# ---------------------------------------------------------------------------
# Network
# ---------------------------------------------------------------------------

def check_network_links(_: Options) -> dict[str, str]:
    try:
        stats = psutil.net_if_stats()
        addresses = psutil.net_if_addrs()
    except (OSError, RuntimeError) as exc:
        return check("net.link", "network", "Network links", SKIP, "unavailable", str(exc))
    usable: list[str] = []
    for name, stat in stats.items():
        if not stat.isup or name.lower().startswith("lo"):
            continue
        for entry in addresses.get(name, []):
            family = getattr(entry.family, "name", str(entry.family))
            if family == "AF_INET" and not entry.address.startswith(("127.", "169.254.")):
                usable.append(f"{name} {entry.address}")
                break
    if not usable:
        return check("net.link", "network", "Network links", WARN,
                     "no routable IPv4 address", "every interface is down, loopback, or link-local only")
    return check("net.link", "network", "Network links", PASS,
                 clean(usable[0], 48) + (f" +{len(usable) - 1}" if len(usable) > 1 else ""),
                 "; ".join(usable))


def check_network_errors(_: Options) -> dict[str, str]:
    try:
        counters = psutil.net_io_counters(pernic=True)
    except (OSError, RuntimeError) as exc:
        return check("net.errors", "network", "Link errors", SKIP, "unavailable", str(exc))
    total_errors = 0
    total_drops = 0
    worst = ""
    for name, counter in counters.items():
        if name.lower().startswith("lo"):
            continue
        errors = counter.errin + counter.errout
        drops = counter.dropin + counter.dropout
        total_errors += errors
        total_drops += drops
        if errors and not worst:
            worst = f"{name}: {errors} errors"
    if total_errors:
        return check("net.errors", "network", "Link errors", WARN,
                     f"{total_errors} errors, {total_drops} drops since boot", worst)
    return check("net.errors", "network", "Link errors", PASS,
                 f"0 errors, {total_drops} drops since boot",
                 "counters are cumulative since boot, so a few drops are normal")


def check_gateway(_: Options) -> dict[str, str]:
    route = ""
    if IS_LINUX:
        for line in read_text("/proc/net/route").splitlines()[1:]:
            fields = line.split()
            if len(fields) > 2 and fields[1] == "00000000":
                packed = bytes.fromhex(fields[2])[::-1]
                route = ".".join(str(byte) for byte in packed) + " via " + fields[0]
                break
    elif IS_DARWIN:
        output = command("route", "-n", "get", "default", timeout=5)
        gateway = re.search(r"gateway:\s*(\S+)", output)
        interface = re.search(r"interface:\s*(\S+)", output)
        if gateway:
            route = gateway.group(1) + (" via " + interface.group(1) if interface else "")
    elif IS_WINDOWS:
        rows = powershell_json(
            "Get-NetRoute -DestinationPrefix '0.0.0.0/0' -ErrorAction SilentlyContinue "
            "| Select-Object NextHop,InterfaceAlias,RouteMetric"
        )
        if rows:
            route = f"{rows[0].get('NextHop')} via {clean(rows[0].get('InterfaceAlias'), 20)}"
    if route:
        return check("net.gateway", "network", "Default route", PASS, clean(route, 48), route)
    return check("net.gateway", "network", "Default route", WARN, "no default gateway",
                 "the host cannot reach anything beyond its own subnet")


def check_dns(options: Options) -> dict[str, str]:
    if not options.net_checks:
        return check("net.dns", "network", "DNS resolution", SKIP,
                     "off by default; enable with --net-checks",
                     "this check sends one DNS query, so it is opt-in")
    probe = "one.one.one.one"
    started = time.monotonic()
    try:
        socket.setdefaulttimeout(4)
        socket.getaddrinfo(probe, 443, proto=socket.IPPROTO_TCP)
    except (OSError, socket.gaierror) as exc:
        return check("net.dns", "network", "DNS resolution", WARN, "lookup failed", f"{probe}: {exc}")
    finally:
        socket.setdefaulttimeout(None)
    elapsed = (time.monotonic() - started) * 1000
    status = PASS if elapsed < 1500 else WARN
    return check("net.dns", "network", "DNS resolution", status, f"{elapsed:.0f} ms for {probe}",
                 f"resolved {probe} in {elapsed:.0f} ms")


def check_listening(_: Options) -> dict[str, str]:
    try:
        connections = psutil.net_connections(kind="inet")
    except (psutil.AccessDenied, OSError, RuntimeError):
        return check("net.listen", "network", "Listening services", SKIP,
                     "needs elevated rights on this OS")
    listening = [conn for conn in connections if conn.status == psutil.CONN_LISTEN]
    public = []
    for conn in listening:
        host = conn.laddr.ip if conn.laddr else ""
        if host in {"0.0.0.0", "::", "*"}:
            public.append(conn.laddr.port)
    detail = f"{len(listening)} listeners, {len(public)} on all interfaces"
    ports = ", ".join(str(port) for port in sorted(set(public))[:12])
    return check("net.listen", "network", "Listening services", INFO, detail,
                 f"all-interface ports: {ports}" if ports else "nothing bound to all interfaces")


# ---------------------------------------------------------------------------
# Power
# ---------------------------------------------------------------------------

def check_power(_: Options) -> dict[str, str]:
    try:
        battery = psutil.sensors_battery()
    except (AttributeError, OSError, RuntimeError):
        battery = None
    if battery is None:
        return check("pwr.state", "power", "Power source", INFO, "no battery; mains powered")
    plugged = battery.power_plugged
    detail = f"{battery.percent:.0f}% " + ("charging/AC" if plugged else "on battery")
    status = PASS
    if not plugged and battery.percent < 15:
        status = WARN
    secs = battery.secsleft
    evidence = detail
    if secs not in (psutil.POWER_TIME_UNLIMITED, psutil.POWER_TIME_UNKNOWN, None):
        evidence = f"{detail}, {human_seconds(secs)} remaining"
    return check("pwr.state", "power", "Power source", status, detail, evidence)


def check_battery_health(_: Options) -> dict[str, str]:
    if IS_LINUX:
        for supply in list_dir("/sys/class/power_supply"):
            if clean(read_text(supply / "type"), 12).lower() != "battery":
                continue
            full = read_int(supply / "energy_full") or read_int(supply / "charge_full")
            design = read_int(supply / "energy_full_design") or read_int(supply / "charge_full_design")
            cycles = read_int(supply / "cycle_count")
            if full and design:
                wear = 100.0 * full / design
                status = PASS if wear >= 80 else (WARN if wear >= 60 else FAIL)
                return check("pwr.health", "power", "Battery health", status,
                             f"{wear:.0f}% of design capacity",
                             f"{supply.name}: full {full}, design {design}, cycles {cycles}")
        return check("pwr.health", "power", "Battery health", SKIP, "no battery reports capacity")
    if IS_DARWIN:
        output = command("system_profiler", "SPPowerDataType", timeout=20)
        condition = re.search(r"Condition:\s*(.+)", output)
        cycles = re.search(r"Cycle Count:\s*(\d+)", output)
        maximum = re.search(r"Maximum Capacity:\s*(\d+)", output)
        if condition:
            text = condition.group(1).strip()
            status = PASS if text.lower() == "normal" else WARN
            detail = text + (f", {maximum.group(1)}% capacity" if maximum else "")
            return check("pwr.health", "power", "Battery health", status, detail,
                         f"condition {text}, cycles {cycles.group(1) if cycles else '?'}")
        return check("pwr.health", "power", "Battery health", SKIP, "no battery present")
    if IS_WINDOWS:
        rows = powershell_json(
            "Get-CimInstance Win32_PortableBattery | Select-Object DesignCapacity,FullChargeCapacity,Name"
        )
        for row in rows:
            design = row.get("DesignCapacity")
            full = row.get("FullChargeCapacity")
            try:
                wear = 100.0 * float(full) / float(design)
            except (TypeError, ValueError, ZeroDivisionError):
                continue
            status = PASS if wear >= 80 else (WARN if wear >= 60 else FAIL)
            return check("pwr.health", "power", "Battery health", status,
                         f"{wear:.0f}% of design capacity",
                         f"design {design}, full charge {full}")
        return check("pwr.health", "power", "Battery health", SKIP,
                     "no portable battery reports capacity")
    return check("pwr.health", "power", "Battery health", SKIP, "not available on this platform")


# ---------------------------------------------------------------------------
# Security posture
# ---------------------------------------------------------------------------

def check_firewall(_: Options) -> dict[str, str]:
    if IS_LINUX:
        if have("ufw"):
            output = command("ufw", "status", timeout=6)
            if "status: active" in output.lower():
                return check("sec.firewall", "security", "Host firewall", PASS, "ufw active", output[:200])
            if output:
                return check("sec.firewall", "security", "Host firewall", WARN, "ufw inactive", output[:200])
        if have("firewall-cmd"):
            state = first_line(command("firewall-cmd", "--state", timeout=6))
            if state:
                return check("sec.firewall", "security", "Host firewall",
                             PASS if state == "running" else WARN, f"firewalld {state}", state)
        if have("nft"):
            output = command("nft", "list", "ruleset", timeout=6)
            if output.strip():
                return check("sec.firewall", "security", "Host firewall", PASS,
                             f"nftables, {len(output.splitlines())} rule lines")
        if have("iptables"):
            code, output = command_status("iptables", "-S", timeout=6)
            if code == 0:
                rules = [line for line in output.splitlines() if line.startswith("-A")]
                status = PASS if rules else WARN
                return check("sec.firewall", "security", "Host firewall", status,
                             f"iptables, {len(rules)} rules", output[:200])
        return check("sec.firewall", "security", "Host firewall", SKIP, "no known firewall tool found")
    if IS_DARWIN:
        output = command("/usr/libexec/ApplicationFirewall/socketfilterfw", "--getglobalstate", timeout=6)
        if output:
            enabled = "enabled" in output.lower()
            return check("sec.firewall", "security", "Host firewall", PASS if enabled else WARN,
                         "application firewall " + ("on" if enabled else "off"), output[:120])
        return check("sec.firewall", "security", "Host firewall", SKIP, "state not readable")
    if IS_WINDOWS:
        rows = powershell_json("Get-NetFirewallProfile | Select-Object Name,Enabled")
        if rows:
            off = [clean(row.get("Name"), 12) for row in rows if not truthy(row.get("Enabled"))]
            if off:
                return check("sec.firewall", "security", "Host firewall", WARN,
                             "off for: " + clean(", ".join(off), 36),
                             "; ".join(f"{row.get('Name')}={row.get('Enabled')}" for row in rows))
            return check("sec.firewall", "security", "Host firewall", PASS,
                         f"on for all {len(rows)} profiles")
        return check("sec.firewall", "security", "Host firewall", SKIP, "firewall cmdlets unavailable")
    return check("sec.firewall", "security", "Host firewall", SKIP, "not available on this platform")


def check_disk_encryption(_: Options) -> dict[str, str]:
    if IS_LINUX:
        if have("lsblk"):
            output = command("lsblk", "-o", "NAME,TYPE,FSTYPE", "-n", timeout=8)
            if re.search(r"crypt|LUKS", output, re.I):
                return check("sec.encryption", "security", "Disk encryption", PASS,
                             "LUKS volume present", output[:200])
            if output:
                return check("sec.encryption", "security", "Disk encryption", WARN,
                             "no encrypted volume found", output[:200])
        return check("sec.encryption", "security", "Disk encryption", SKIP, "lsblk unavailable")
    if IS_DARWIN:
        output = first_line(command("fdesetup", "status", timeout=8))
        if output:
            on = "on" in output.lower() and "off" not in output.lower()
            return check("sec.encryption", "security", "FileVault", PASS if on else WARN, output[:48], output)
        return check("sec.encryption", "security", "FileVault", SKIP, "status not readable")
    if IS_WINDOWS:
        rows = powershell_json(
            "Get-CimInstance -Namespace root/CIMV2/Security/MicrosoftVolumeEncryption "
            "-ClassName Win32_EncryptableVolume -ErrorAction SilentlyContinue "
            "| Select-Object DriveLetter,ProtectionStatus,ConversionStatus"
        )
        if not rows:
            status_text = first_line(powershell(
                "(Get-BitLockerVolume -ErrorAction SilentlyContinue | "
                "Where-Object MountPoint -eq $env:SystemDrive).ProtectionStatus"))
            if status_text:
                protected = status_text.strip() in {"1", "On"}
                return check("sec.encryption", "security", "BitLocker", PASS if protected else WARN,
                             "system drive " + ("protected" if protected else "unprotected"), status_text)
            return check("sec.encryption", "security", "BitLocker", SKIP,
                         "needs admin to read volume protection")
        system_drive = (os.environ.get("SystemDrive") or "C:").rstrip("\\")
        for row in rows:
            letter = clean(row.get("DriveLetter"), 4)
            if letter.upper() != system_drive.upper():
                continue
            protected = str(row.get("ProtectionStatus")) == "1"
            return check("sec.encryption", "security", "BitLocker",
                         PASS if protected else WARN,
                         f"{letter} " + ("protected" if protected else "not protected"), str(row))
        return check("sec.encryption", "security", "BitLocker", WARN,
                     "system drive not encrypted", str(rows[:2]))
    return check("sec.encryption", "security", "Disk encryption", SKIP, "not available on this platform")


def check_secure_boot(_: Options) -> dict[str, str]:
    if IS_LINUX:
        if have("mokutil"):
            output = first_line(command("mokutil", "--sb-state", timeout=6))
            if output:
                enabled = "enabled" in output.lower()
                return check("sec.secureboot", "security", "Secure Boot",
                             PASS if enabled else INFO, output[:48], output)
        for node in Path("/sys/firmware/efi/efivars").glob("SecureBoot-*"):
            try:
                data = node.read_bytes()
                if len(data) >= 5:
                    enabled = data[4] == 1
                    return check("sec.secureboot", "security", "Secure Boot",
                                 PASS if enabled else INFO,
                                 "enabled" if enabled else "disabled", str(node))
            except OSError:
                continue
        if not Path("/sys/firmware/efi").exists():
            return check("sec.secureboot", "security", "Secure Boot", SKIP, "legacy/non-UEFI boot")
        return check("sec.secureboot", "security", "Secure Boot", SKIP, "state not readable")
    if IS_WINDOWS:
        output = first_line(powershell("try { Confirm-SecureBootUEFI } catch { 'unsupported' }"))
        if output.strip().lower() in {"true", "false"}:
            enabled = output.strip().lower() == "true"
            return check("sec.secureboot", "security", "Secure Boot", PASS if enabled else INFO,
                         "enabled" if enabled else "disabled", output)
        return check("sec.secureboot", "security", "Secure Boot", SKIP, "legacy BIOS or not readable")
    if IS_DARWIN:
        return check("sec.secureboot", "security", "Secure Boot", INFO, "Apple boot policy applies")
    return check("sec.secureboot", "security", "Secure Boot", SKIP, "not available on this platform")


def check_antivirus(_: Options) -> dict[str, str]:
    if not IS_WINDOWS:
        return check("sec.av", "security", "Malware protection", SKIP, "Windows-specific check")
    rows = powershell_json(
        "Get-MpComputerStatus -ErrorAction SilentlyContinue | Select-Object "
        "AMServiceEnabled,RealTimeProtectionEnabled,AntivirusSignatureAge,QuickScanAge"
    )
    if not rows:
        return check("sec.av", "security", "Malware protection", SKIP,
                     "Defender cmdlets unavailable (third-party AV?)")
    row = rows[0]
    realtime = truthy(row.get("RealTimeProtectionEnabled"))
    age = row.get("AntivirusSignatureAge")
    bits = ["real-time on" if realtime else "real-time OFF"]
    try:
        age_days = int(age)
        bits.append(f"signatures {age_days}d old")
    except (TypeError, ValueError):
        age_days = 0
    status = PASS
    if not realtime:
        status = WARN
    elif age_days > 7:
        status = WARN
    evidence = (f"service {'enabled' if truthy(row.get('AMServiceEnabled')) else 'disabled'}, "
                f"last quick scan {row.get('QuickScanAge')} day(s) ago")
    return check("sec.av", "security", "Malware protection", status, ", ".join(bits), evidence)


def check_remote_access(_: Options) -> dict[str, str]:
    """A permissive sshd config is one of the few text files worth reading."""
    if IS_LINUX or IS_DARWIN:
        config = read_text("/etc/ssh/sshd_config")
        if not config:
            return check("sec.ssh", "security", "SSH exposure", SKIP, "no sshd_config readable")
        permit = ""
        password_auth = ""
        for line in config.splitlines():
            stripped = line.strip()
            if stripped.lower().startswith("permitrootlogin"):
                permit = stripped.split(None, 1)[-1].lower()
            elif stripped.lower().startswith("passwordauthentication"):
                password_auth = stripped.split(None, 1)[-1].lower()
        notes = []
        status = PASS
        if permit in {"yes", "prohibit-password"} and permit == "yes":
            notes.append("root login allowed")
            status = WARN
        if password_auth == "yes":
            notes.append("password auth on")
        return check("sec.ssh", "security", "SSH exposure", status,
                     ", ".join(notes) or "root login disabled",
                     f"PermitRootLogin={permit or 'default'}, PasswordAuthentication={password_auth or 'default'}")
    if IS_WINDOWS:
        rows = powershell_json(
            "Get-CimInstance Win32_TerminalServiceSetting -Namespace root/CIMV2/TerminalServices "
            "-ErrorAction SilentlyContinue | Select-Object AllowTSConnections"
        )
        if rows:
            allowed = str(rows[0].get("AllowTSConnections")) == "1"
            return check("sec.ssh", "security", "Remote Desktop", INFO if allowed else PASS,
                         "RDP enabled" if allowed else "RDP disabled",
                         "inbound Remote Desktop is " + ("accepted" if allowed else "refused"))
        return check("sec.ssh", "security", "Remote Desktop", SKIP, "needs admin to read RDP policy")
    return check("sec.ssh", "security", "Remote access", SKIP, "not available on this platform")


def check_updates(options: Options) -> dict[str, str]:
    if not options.deep:
        return check("os.updates", "security", "Pending updates", SKIP,
                     "off by default; enable with --deep",
                     "querying a package manager can be slow and may hit the network")
    if IS_LINUX:
        if have("apt-get"):
            output = command("apt-get", "-s", "-o", "Debug::NoLocking=true", "upgrade", timeout=40)
            upgrades = [line for line in output.splitlines() if line.startswith("Inst ")]
            security = [line for line in upgrades if "security" in line.lower()]
            status = PASS if not upgrades else (WARN if security else INFO)
            return check("os.updates", "security", "Pending updates", status,
                         f"{len(upgrades)} packages, {len(security)} security",
                         "apt-get -s upgrade")
        if have("dnf"):
            code, output = command_status("dnf", "-q", "check-update", timeout=60)
            lines = [line for line in output.splitlines() if line and not line.startswith(" ")]
            return check("os.updates", "security", "Pending updates",
                         INFO if code == 100 else PASS, f"{len(lines)} packages", "dnf check-update")
        return check("os.updates", "security", "Pending updates", SKIP, "no supported package manager")
    if IS_DARWIN:
        output = command("softwareupdate", "-l", timeout=90, want_stderr=True)
        if "no new software" in output.lower():
            return check("os.updates", "security", "Pending updates", PASS, "up to date", output[:200])
        labels = [line for line in output.splitlines() if line.strip().startswith("*")]
        return check("os.updates", "security", "Pending updates", INFO if labels else SKIP,
                     f"{len(labels)} updates offered", output[:200])
    if IS_WINDOWS:
        rows = powershell_json(
            "Get-CimInstance -ClassName Win32_QuickFixEngineering | Sort-Object InstalledOn -Descending "
            "| Select-Object -First 1 HotFixID,InstalledOn"
        )
        if rows:
            return check("os.updates", "security", "Patch level", INFO,
                         f"last hotfix {clean(rows[0].get('HotFixID'), 16)}", str(rows[0]))
        return check("os.updates", "security", "Pending updates", SKIP, "update state not readable")
    return check("os.updates", "security", "Pending updates", SKIP, "not available on this platform")


# ---------------------------------------------------------------------------
# System
# ---------------------------------------------------------------------------

def check_uptime(_: Options) -> dict[str, str]:
    seconds = identity.uptime_seconds()
    days = seconds / 86400.0
    status = PASS
    if days > 180:
        status = WARN
    detail = f"{human_seconds(seconds)} since boot"
    return check("sys.uptime", "system", "Uptime", status, detail,
                 detail + ("; very long uptimes delay kernel and firmware fixes" if days > 180 else ""))


def check_reboot_pending(_: Options) -> dict[str, str]:
    if IS_LINUX:
        if Path("/var/run/reboot-required").exists() or Path("/run/reboot-required").exists():
            packages = read_text("/var/run/reboot-required.pkgs") or read_text("/run/reboot-required.pkgs")
            count = len(packages.splitlines()) if packages else 0
            return check("sys.reboot", "system", "Reboot pending", WARN,
                         f"reboot required ({count} packages)", packages[:200])
        return check("sys.reboot", "system", "Reboot pending", PASS, "no reboot flag set")
    if IS_WINDOWS:
        script = (
            "$keys = @("
            "'HKLM:/SOFTWARE/Microsoft/Windows/CurrentVersion/Component Based Servicing/RebootPending',"
            "'HKLM:/SOFTWARE/Microsoft/Windows/CurrentVersion/WindowsUpdate/Auto Update/RebootRequired'"
            "); ($keys | Where-Object { Test-Path $_ }).Count"
        )
        output = first_line(powershell(script))
        try:
            pending = int(output)
        except (TypeError, ValueError):
            return check("sys.reboot", "system", "Reboot pending", SKIP, "registry not readable")
        if pending:
            return check("sys.reboot", "system", "Reboot pending", WARN,
                         f"{pending} servicing flags set", "Component Based Servicing / Windows Update")
        return check("sys.reboot", "system", "Reboot pending", PASS, "no servicing flags set")
    return check("sys.reboot", "system", "Reboot pending", SKIP, "not available on this platform")


def check_time_sync(_: Options) -> dict[str, str]:
    if IS_LINUX:
        if have("timedatectl"):
            output = command("timedatectl", "show", timeout=6) or command("timedatectl", timeout=6)
            synced = re.search(r"NTPSynchronized=(\w+)", output) or re.search(r"synchronized:\s*(\w+)", output)
            if synced:
                ok = synced.group(1).lower() in {"yes", "true"}
                return check("sys.time", "system", "Clock sync", PASS if ok else WARN,
                             "NTP synchronised" if ok else "clock not synchronised", output[:200])
        return check("sys.time", "system", "Clock sync", SKIP, "timedatectl unavailable")
    if IS_DARWIN:
        output = command("systemsetup", "-getusingnetworktime", timeout=8)
        if output:
            on = "on" in output.lower()
            return check("sys.time", "system", "Clock sync", PASS if on else WARN, output[:48], output)
        return check("sys.time", "system", "Clock sync", SKIP, "needs admin to read time policy")
    if IS_WINDOWS:
        code, output = command_status("w32tm", "/query", "/status", timeout=10)
        if code == 0 and output:
            source = re.search(r"Source:\s*(.+)", output)
            stratum = re.search(r"Stratum:\s*(\d+)", output)
            offset = re.search(r"(?:Phase Offset|Root Dispersion):\s*(\S+)", output)
            evidence = "source " + clean(source.group(1) if source else "unknown", 40)
            if stratum:
                evidence += f", stratum {stratum.group(1)}"
            if offset:
                evidence += f", dispersion {clean(offset.group(1), 16)}"
            return check("sys.time", "system", "Clock sync", PASS,
                         clean(source.group(1) if source else "synchronised", 40), evidence)
        return check("sys.time", "system", "Clock sync", WARN, "w32tm reports no sync", output[:200])
    return check("sys.time", "system", "Clock sync", SKIP, "not available on this platform")


def check_services(_: Options) -> dict[str, str]:
    if IS_LINUX and have("systemctl"):
        output = command("systemctl", "--failed", "--no-legend", "--plain", "--no-pager", timeout=10)
        failed = [line.split()[0] for line in output.splitlines() if line.strip()]
        if failed:
            return check("sys.services", "system", "Failed services", WARN,
                         clean(", ".join(failed[:3]), 48), f"{len(failed)} failed units: " + ", ".join(failed[:12]))
        return check("sys.services", "system", "Failed services", PASS, "no failed systemd units")
    if IS_WINDOWS:
        rows = powershell_json(
            "Get-CimInstance Win32_Service -Filter \"StartMode='Auto' AND State='Stopped'\" "
            "| Select-Object Name,DisplayName,ExitCode"
        )
        broken = [row for row in rows if str(row.get("ExitCode") or "0") not in {"0", "1077"}]
        if broken:
            names = ", ".join(clean(row.get("Name"), 14) for row in broken[:3])
            return check("sys.services", "system", "Failed services", WARN,
                         clean(names, 48), f"{len(broken)} automatic services stopped with an error")
        return check("sys.services", "system", "Failed services", PASS,
                     f"{len(rows)} auto services idle, none failed")
    if IS_DARWIN:
        output = command("launchctl", "list", timeout=10)
        failed = []
        for line in output.splitlines()[1:]:
            fields = line.split(None, 2)
            if len(fields) == 3 and fields[1] not in {"0", "-"}:
                failed.append(fields[2])
        if failed:
            return check("sys.services", "system", "Failed agents", WARN,
                         clean(", ".join(failed[:2]), 48), f"{len(failed)} launchd jobs with non-zero status")
        return check("sys.services", "system", "Failed agents", PASS, "no launchd job reports an error")
    return check("sys.services", "system", "Failed services", SKIP, "no service manager found")


def check_processes(_: Options) -> dict[str, str]:
    zombies = 0
    total = 0
    try:
        for process in psutil.process_iter(["status"]):
            total += 1
            if process.info.get("status") == psutil.STATUS_ZOMBIE:
                zombies += 1
    except (psutil.Error, OSError, RuntimeError) as exc:
        return check("sys.procs", "system", "Process table", SKIP, "unavailable", str(exc))
    status = PASS
    if zombies > 10:
        status = WARN
    return check("sys.procs", "system", "Process table", status,
                 f"{total} processes, {zombies} zombie", f"{total} processes, {zombies} zombies")


def check_logs(_: Options) -> dict[str, str]:
    if IS_LINUX and have("journalctl"):
        output = command("journalctl", "-p", "3", "-b", "--no-pager", "-q", timeout=12)
        lines = [line for line in output.splitlines() if line.strip()]
        if len(lines) > 50:
            return check("sys.logs", "system", "Error log volume", WARN,
                         f"{len(lines)} priority<=3 entries this boot", clean(lines[-1], 200))
        if lines:
            return check("sys.logs", "system", "Error log volume", INFO,
                         f"{len(lines)} error entries this boot", clean(lines[-1], 200))
        return check("sys.logs", "system", "Error log volume", PASS, "no errors logged this boot")
    if IS_WINDOWS:
        rows = powershell_json(
            "Get-WinEvent -FilterHashtable @{LogName='System';Level=1,2;StartTime=(Get-Date).AddDays(-1)} "
            "-MaxEvents 100 -ErrorAction SilentlyContinue | Select-Object ProviderName,Id"
        )
        if len(rows) > 25:
            return check("sys.logs", "system", "Error log volume", WARN,
                         f"{len(rows)} errors in 24h",
                         "top provider: " + clean(rows[0].get("ProviderName"), 32))
        if rows:
            return check("sys.logs", "system", "Error log volume", INFO,
                         f"{len(rows)} errors in 24h",
                         "top provider: " + clean(rows[0].get("ProviderName"), 32))
        return check("sys.logs", "system", "Error log volume", PASS, "no critical events in 24h")
    return check("sys.logs", "system", "Error log volume", SKIP, "system log not queryable")


def check_device_errors(_: Options) -> dict[str, str]:
    if IS_WINDOWS:
        rows = powershell_json(
            "Get-CimInstance Win32_PnPEntity -Filter 'ConfigManagerErrorCode <> 0' "
            "| Select-Object Name,ConfigManagerErrorCode,PNPClass"
        )
        if rows:
            names = ", ".join(clean(row.get("Name"), 16) for row in rows[:3])
            return check("sys.devices", "system", "Device manager errors", WARN,
                         clean(names, 48), f"{len(rows)} devices report a problem code")
        return check("sys.devices", "system", "Device manager errors", PASS, "no device problem codes")
    if IS_LINUX and have("journalctl"):
        output = command("journalctl", "-k", "-b", "--no-pager", "-q", timeout=12)
        hits = [line for line in output.splitlines()
                if re.search(r"firmware.*(fail|missing)|failed to load|probe.*fail", line, re.I)]
        if hits:
            return check("sys.devices", "system", "Driver/firmware errors", WARN,
                         f"{len(hits)} driver complaints this boot", clean(hits[-1], 200))
        return check("sys.devices", "system", "Driver/firmware errors", PASS, "no driver load failures")
    return check("sys.devices", "system", "Device errors", SKIP, "not available on this platform")


def check_virtualisation(_: Options) -> dict[str, str]:
    kind = identity.virtualisation()
    if kind:
        return check("sys.virtual", "system", "Virtualisation", INFO, f"guest of {kind}",
                     "some sensors and SMART data are not visible inside a guest")
    return check("sys.virtual", "system", "Virtualisation", PASS, "bare metal")


def check_privileges(_: Options) -> dict[str, str]:
    if identity.is_privileged():
        return check("sys.privilege", "system", "Agent privileges", INFO, "running elevated",
                     "SMART and firewall detail are fully readable")
    return check("sys.privilege", "system", "Agent privileges", INFO, "running unprivileged",
                 "some checks report skip; this is the safer default")


# ---------------------------------------------------------------------------
# Registry and runner
# ---------------------------------------------------------------------------

CHECKS: tuple[Callable[[Options], Any], ...] = (
    check_cpu_load,
    check_cpu_temperature,
    check_cpu_throttle,
    check_memory,
    check_swap,
    check_memory_errors,
    check_oom,
    check_disk_fill,
    check_disk_health,
    check_io_errors,
    check_network_links,
    check_network_errors,
    check_gateway,
    check_dns,
    check_listening,
    check_power,
    check_battery_health,
    check_firewall,
    check_disk_encryption,
    check_secure_boot,
    check_antivirus,
    check_remote_access,
    check_updates,
    check_uptime,
    check_reboot_pending,
    check_time_sync,
    check_services,
    check_processes,
    check_logs,
    check_device_errors,
    check_virtualisation,
    check_privileges,
)


def run_all(options: Options | None = None) -> list[dict[str, str]]:
    """Run every check. A broken check becomes a skip, never an exception."""
    options = options or Options()
    results: list[dict[str, str]] = []
    for function in CHECKS:
        name = getattr(function, "__name__", "check")
        try:
            produced = function(options)
        except Exception as exc:  # noqa: BLE001 - isolation is the whole point
            results.append(check(f"error.{name}", "system", name.replace("check_", ""), SKIP,
                                 "check raised an error", f"{type(exc).__name__}: {exc}"))
            continue
        if produced is None:
            continue
        if isinstance(produced, dict):
            results.append(produced)
        elif isinstance(produced, Iterable):
            results.extend(row for row in produced if isinstance(row, dict))
    order = {group: index for index, group in enumerate(GROUP_ORDER)}
    results.sort(key=lambda row: (order.get(row.get("group", ""), 99), -_SEVERITY.get(row.get("status", ""), 0)))
    return results


def summarise(results: list[dict[str, str]]) -> dict[str, Any]:
    counts = {PASS: 0, WARN: 0, FAIL: 0, INFO: 0, SKIP: 0}
    for row in results:
        counts[row.get("status", INFO)] = counts.get(row.get("status", INFO), 0) + 1
    if counts[FAIL]:
        verdict = "fail"
    elif counts[WARN]:
        verdict = "warn"
    else:
        verdict = "pass"
    graded = counts[PASS] + counts[WARN] + counts[FAIL]
    score = int(round(100.0 * (counts[PASS] + 0.5 * counts[WARN]) / graded)) if graded else 0
    return {
        "verdict": verdict,
        "score": score,
        "pass": counts[PASS],
        "warn": counts[WARN],
        "fail": counts[FAIL],
        "info": counts[INFO],
        "skip": counts[SKIP],
        "total": len(results),
    }
