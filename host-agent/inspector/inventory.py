"""Enumerate everything attached to the host, grouped for a 320x240 screen.

Each group returns a list of records shaped:

    {"name": str, "detail": str, "status": "ok"|"warn"|"error"|"off"|""}

`name` is what the device calls itself, `detail` is the bus/speed/size context,
and `status` lets the CYD colour the row without parsing prose. Nothing here
reads user data: only descriptors, capacities, link states and driver status.

Enumeration is deliberately read-only and non-privileged. Where a detail truly
needs admin (SMART attributes, some Windows storage health), the record says so
rather than silently reporting a healthy device.
"""
from __future__ import annotations

import json
import re
from pathlib import Path
from typing import Any, Callable

import psutil

from .util import (
    IS_DARWIN,
    IS_LINUX,
    IS_WINDOWS,
    clean,
    command,
    dedupe,
    first_line,
    have,
    human_bytes,
    list_dir,
    powershell,
    parse_json_rows,
    read_int,
    read_text,
)

# Order matters: this is the order the CYD lists the groups in.
GROUPS: tuple[str, ...] = (
    "compute",
    "storage",
    "volumes",
    "network",
    "usb",
    "display",
    "audio",
    "input",
    "wireless",
    "bus",
    "serial",
    "power",
    "sensors",
    "peripherals",
)

GROUP_TITLES = {
    "compute": "CPU / GPU / MEMORY",
    "storage": "PHYSICAL DISKS",
    "volumes": "MOUNTED VOLUMES",
    "network": "NETWORK LINKS",
    "usb": "USB DEVICES",
    "display": "DISPLAYS",
    "audio": "AUDIO",
    "input": "INPUT DEVICES",
    "wireless": "BLUETOOTH / RADIO",
    "bus": "I2C / SPI / GPIO",
    "serial": "SERIAL PORTS",
    "power": "BATTERY / POWER",
    "sensors": "SENSORS / FANS",
    "peripherals": "OTHER PERIPHERALS",
}

# Per-group caps so a host with 60 USB endpoints cannot flood the serial link
# or exhaust the ESP32 heap. The agent reports the overflow count instead.
GROUP_LIMIT = 24

_USB_CLASS = {
    "01": "audio", "02": "comms", "03": "HID", "05": "physical", "06": "imaging",
    "07": "printer", "08": "mass storage", "09": "hub", "0a": "CDC data",
    "0b": "smart card", "0d": "content security", "0e": "video", "0f": "healthcare",
    "10": "A/V", "11": "billboard", "dc": "diagnostic", "e0": "wireless",
    "ef": "misc", "fe": "application", "ff": "vendor",
}

# Vendor ids worth naming even when the descriptor string is missing: these are
# the USB-serial bridges a CYD (or any dev board) shows up as.
_USB_SERIAL_VIDS = {
    "1a86": "QinHeng (CH340/CH9102)",
    "10c4": "Silicon Labs (CP210x)",
    "0403": "FTDI",
    "2341": "Arduino",
    "303a": "Espressif",
    "239a": "Adafruit",
    "2e8a": "Raspberry Pi (RP2040)",
    "1b4f": "SparkFun",
}


def _row(name: str, detail: str = "", status: str = "") -> dict[str, str]:
    return {"name": clean(name, 40) or "unnamed", "detail": clean(detail, 40), "status": status}


# --------------------------------------------------------------------------
# Windows: one PowerShell round trip for everything, because each process
# launch costs more than all of the queries put together.
# --------------------------------------------------------------------------

_WINDOWS_SCRIPT = r"""
$ErrorActionPreference = 'SilentlyContinue'
function Try-Query([scriptblock]$Block) { try { & $Block } catch { @() } }
$out = @{}
$out.pnp = Try-Query { Get-CimInstance Win32_PnPEntity |
    Select-Object Name,PNPClass,Status,ConfigManagerErrorCode,PNPDeviceID,Manufacturer }
$out.disks = Try-Query { Get-CimInstance Win32_DiskDrive |
    Select-Object Model,Size,InterfaceType,MediaType,Status,Partitions }
$out.physical = Try-Query { Get-CimInstance -Namespace root/Microsoft/Windows/Storage -ClassName MSFT_PhysicalDisk |
    Select-Object FriendlyName,HealthStatus,OperationalStatus,MediaType,BusType,Size,SpindleSpeed }
$out.reliability = Try-Query { Get-CimInstance -Namespace root/Microsoft/Windows/Storage -ClassName MSFT_StorageReliabilityCounter |
    Select-Object DeviceId,Temperature,Wear,PowerOnHours,ReadErrorsTotal,WriteErrorsTotal }
$out.video = Try-Query { Get-CimInstance Win32_VideoController |
    Select-Object Name,AdapterRAM,DriverVersion,CurrentHorizontalResolution,CurrentVerticalResolution,CurrentRefreshRate,Status }
$out.monitors = Try-Query { Get-CimInstance -Namespace root/wmi -ClassName WmiMonitorID |
    Select-Object ManufacturerName,UserFriendlyName,YearOfManufacture,Active }
$out.net = Try-Query { Get-CimInstance Win32_NetworkAdapter -Filter 'PhysicalAdapter=True' |
    Select-Object Name,MACAddress,Speed,NetEnabled,NetConnectionStatus,AdapterType }
$out.battery = Try-Query { Get-CimInstance Win32_Battery |
    Select-Object Name,EstimatedChargeRemaining,BatteryStatus,DesignVoltage,Chemistry }
$out.portable = Try-Query { Get-CimInstance Win32_PortableBattery |
    Select-Object Name,DesignCapacity,FullChargeCapacity,Chemistry }
$out.sound = Try-Query { Get-CimInstance Win32_SoundDevice | Select-Object Name,Status,Manufacturer }
$out.memory = Try-Query { Get-CimInstance Win32_PhysicalMemory |
    Select-Object BankLabel,Capacity,Speed,Manufacturer,MemoryType,ConfiguredClockSpeed }
$out.cpu = Try-Query { Get-CimInstance Win32_Processor |
    Select-Object Name,NumberOfCores,NumberOfLogicalProcessors,MaxClockSpeed,L3CacheSize,Status }
$out.thermal = Try-Query { Get-CimInstance -Namespace root/wmi -ClassName MSAcpi_ThermalZoneTemperature |
    Select-Object InstanceName,CurrentTemperature,CriticalTripPoint }
$out.fans = Try-Query { Get-CimInstance Win32_Fan | Select-Object Name,Status,DesiredSpeed }
$out.printers = Try-Query { Get-CimInstance Win32_Printer |
    Select-Object Name,PrinterStatus,Default,WorkOffline }
$out | ConvertTo-Json -Compress -Depth 4
"""

_windows_cache: dict[str, Any] | None = None


def windows_bundle(refresh: bool = False) -> dict[str, Any]:
    global _windows_cache
    if _windows_cache is not None and not refresh:
        return _windows_cache
    raw = powershell(_WINDOWS_SCRIPT, timeout=45.0)
    bundle: dict[str, Any] = {}
    try:
        parsed = json.loads(raw) if raw else {}
        if isinstance(parsed, dict):
            bundle = parsed
    except (ValueError, TypeError):
        bundle = {}
    _windows_cache = bundle
    return bundle


def _win_rows(bundle: dict[str, Any], key: str) -> list[dict[str, Any]]:
    value = bundle.get(key)
    if isinstance(value, dict):
        return [value]
    if isinstance(value, list):
        return [row for row in value if isinstance(row, dict)]
    return []


def _win_decode_name(value: Any) -> str:
    """WmiMonitorID returns names as null-padded uint16 arrays."""
    if isinstance(value, list):
        chars = [chr(code) for code in value if isinstance(code, int) and 32 <= code < 127]
        return clean("".join(chars))
    return clean(value)


# --------------------------------------------------------------------------
# macOS: likewise a single system_profiler invocation for every data type.
# --------------------------------------------------------------------------

_DARWIN_TYPES = (
    "SPHardwareDataType", "SPStorageDataType", "SPNVMeDataType", "SPSerialATADataType",
    "SPUSBDataType", "SPDisplaysDataType", "SPAudioDataType", "SPBluetoothDataType",
    "SPCameraDataType", "SPNetworkDataType", "SPPowerDataType", "SPThunderboltDataType",
    "SPMemoryDataType", "SPAirPortDataType",
)

_darwin_cache: dict[str, Any] | None = None


def darwin_bundle(refresh: bool = False) -> dict[str, Any]:
    global _darwin_cache
    if _darwin_cache is not None and not refresh:
        return _darwin_cache
    raw = command("system_profiler", "-json", "-detailLevel", "basic", *_DARWIN_TYPES, timeout=45.0)
    bundle: dict[str, Any] = {}
    try:
        parsed = json.loads(raw) if raw else {}
        if isinstance(parsed, dict):
            bundle = parsed
    except (ValueError, TypeError):
        bundle = {}
    _darwin_cache = bundle
    return bundle


def _darwin_walk(nodes: Any, out: list[dict[str, Any]], depth: int = 0) -> None:
    """system_profiler nests USB/Thunderbolt trees; flatten them."""
    if depth > 8 or not isinstance(nodes, list):
        return
    for node in nodes:
        if not isinstance(node, dict):
            continue
        out.append(node)
        for key in ("_items", "spusb_device_tree", "spthunderbolt_items"):
            if key in node:
                _darwin_walk(node.get(key), out, depth + 1)


# --------------------------------------------------------------------------
# compute: CPU, GPU, memory modules
# --------------------------------------------------------------------------

def group_compute() -> list[dict[str, str]]:
    from .identity import cpu_model  # local import: avoids a cycle at module load

    rows: list[dict[str, str]] = []
    try:
        logical = psutil.cpu_count(logical=True) or 0
        physical = psutil.cpu_count(logical=False) or 0
        freq = psutil.cpu_freq()
    except (OSError, RuntimeError):
        logical = physical = 0
        freq = None
    core_text = f"{physical}C/{logical}T" if physical and logical else (f"{logical} threads" if logical else "")
    if freq and freq.max:
        core_text = (core_text + f" {freq.max / 1000:.1f}GHz").strip()
    rows.append(_row(cpu_model() or "processor", core_text, "ok"))

    try:
        memory = psutil.virtual_memory()
        rows.append(_row("system memory", f"{human_bytes(memory.total)} total", "ok"))
    except (OSError, RuntimeError):
        pass

    rows.extend(_gpus())
    rows.extend(_memory_modules())
    return rows


def _gpus() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    if IS_LINUX:
        for card in sorted(Path("/sys/class/drm").glob("card[0-9]")):
            device = card / "device"
            name = clean(read_text(device / "product_name"), 40)
            if not name:
                name = _pci_label(device)
            driver = ""
            try:
                driver = clean((device / "driver").resolve().name, 16)
            except (OSError, RuntimeError):
                driver = ""
            if name:
                rows.append(_row(name, ("GPU " + driver).strip(), "ok"))
    elif IS_DARWIN:
        for item in darwin_bundle().get("SPDisplaysDataType") or []:
            if not isinstance(item, dict):
                continue
            name = clean(item.get("sppci_model") or item.get("_name"), 40)
            cores = clean(item.get("sppci_cores") or item.get("spdisplays_vram") or "", 24)
            if name:
                rows.append(_row(name, ("GPU " + cores).strip() if cores else "GPU", "ok"))
    elif IS_WINDOWS:
        for item in _win_rows(windows_bundle(), "video"):
            name = clean(item.get("Name"), 40)
            if not name:
                continue
            width = item.get("CurrentHorizontalResolution")
            height = item.get("CurrentVerticalResolution")
            detail = "GPU"
            if width and height:
                detail = f"GPU {width}x{height}"
                refresh = item.get("CurrentRefreshRate")
                if refresh:
                    detail += f"@{refresh}"
            status = "ok" if str(item.get("Status") or "OK").upper() == "OK" else "warn"
            rows.append(_row(name, detail, status))
    return dedupe(rows)


def _memory_modules() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    if IS_WINDOWS:
        for item in _win_rows(windows_bundle(), "memory"):
            capacity = human_bytes(item.get("Capacity"))
            speed = item.get("ConfiguredClockSpeed") or item.get("Speed")
            bank = clean(item.get("BankLabel"), 16) or "DIMM"
            vendor = clean(item.get("Manufacturer"), 18)
            detail = f"{capacity}" + (f" {speed}MT/s" if speed else "")
            rows.append(_row(f"{bank} {vendor}".strip(), detail, "ok"))
    elif IS_DARWIN:
        for item in darwin_bundle().get("SPMemoryDataType") or []:
            if not isinstance(item, dict):
                continue
            size = clean(item.get("dimm_size") or item.get("SPMemoryDataType"), 16)
            kind = clean(item.get("dimm_type") or "", 16)
            name = clean(item.get("_name"), 24) or "memory"
            if size:
                rows.append(_row(name, f"{size} {kind}".strip(), "ok"))
    return rows[:8]


# --------------------------------------------------------------------------
# storage and volumes
# --------------------------------------------------------------------------

def group_storage() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    if IS_LINUX:
        for block in sorted(Path("/sys/block").iterdir() if Path("/sys/block").exists() else []):
            name = block.name
            if name.startswith(("loop", "ram", "zram", "dm-", "md")):
                continue
            sectors = read_int(block / "size") or 0
            size = human_bytes(sectors * 512)
            model = clean(read_text(block / "device" / "model"), 28)
            vendor = clean(read_text(block / "device" / "vendor"), 12)
            rotational = read_int(block / "queue" / "rotational")
            removable = read_int(block / "removable")
            kind = "HDD" if rotational == 1 else "SSD"
            if name.startswith("nvme"):
                kind = "NVMe"
            if name.startswith("mmcblk"):
                kind = "eMMC/SD"
            if removable == 1:
                kind += " removable"
            label = clean(f"{vendor} {model}".strip() or name, 40)
            rows.append(_row(label, f"{name} {size} {kind}", "ok"))
    elif IS_DARWIN:
        bundle = darwin_bundle()
        for key in ("SPNVMeDataType", "SPSerialATADataType"):
            flat: list[dict[str, Any]] = []
            _darwin_walk(bundle.get(key), flat)
            for item in flat:
                name = clean(item.get("_name"), 36)
                size = clean(item.get("size") or item.get("spnvme_size") or "", 18)
                health = clean(item.get("smart_status") or item.get("spnvme_smart_status") or "", 16)
                if not name or not size:
                    continue
                status = "ok" if health.lower().startswith("verified") else ("warn" if health else "")
                rows.append(_row(name, f"{size} {health}".strip(), status))
    elif IS_WINDOWS:
        bundle = windows_bundle()
        health_by_name: dict[str, dict[str, Any]] = {}
        for item in _win_rows(bundle, "physical"):
            key = clean(item.get("FriendlyName"), 40).lower()
            if key:
                health_by_name[key] = item
        for item in _win_rows(bundle, "disks"):
            model = clean(item.get("Model"), 40)
            if not model:
                continue
            size = human_bytes(item.get("Size"))
            bus = clean(item.get("InterfaceType"), 10)
            physical = health_by_name.get(model.lower(), {})
            health = clean(physical.get("HealthStatus"), 16)
            media = clean(physical.get("MediaType"), 12)
            status = "ok"
            if health and health.lower() != "healthy":
                status = "error" if health.lower() == "unhealthy" else "warn"
            elif str(item.get("Status") or "OK").upper() != "OK":
                status = "warn"
            detail = " ".join(part for part in (size, bus, media or health) if part)
            rows.append(_row(model, detail, status))
    return dedupe(rows)


def group_volumes() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    try:
        partitions = psutil.disk_partitions(all=False)
    except (OSError, RuntimeError):
        return rows
    for part in partitions:
        try:
            usage = psutil.disk_usage(part.mountpoint)
        except (OSError, PermissionError, RuntimeError):
            # An empty optical drive or a locked BitLocker volume: still report it.
            rows.append(_row(part.mountpoint or part.device, clean(part.fstype, 12) or "not ready", "warn"))
            continue
        ratio = usage.percent
        status = "ok" if ratio < 85 else ("warn" if ratio < 95 else "error")
        options = part.opts or ""
        flags = "ro" if "ro" in options.split(",") else ""
        detail = f"{ratio:.0f}% of {human_bytes(usage.total)} {clean(part.fstype, 8)} {flags}".strip()
        rows.append(_row(part.mountpoint or part.device, detail, status))
    return rows


# --------------------------------------------------------------------------
# network
# --------------------------------------------------------------------------

def group_network() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    try:
        addresses = psutil.net_if_addrs()
        stats = psutil.net_if_stats()
    except (OSError, RuntimeError):
        return rows
    for name, entries in sorted(addresses.items()):
        stat = stats.get(name)
        ipv4 = ""
        mac = ""
        for entry in entries:
            family = getattr(entry.family, "name", str(entry.family))
            if family == "AF_INET" and not ipv4:
                ipv4 = entry.address
            elif family in {"AF_LINK", "AF_PACKET"} and not mac:
                mac = entry.address
        up = bool(stat and stat.isup)
        speed = stat.speed if stat and stat.speed else 0
        loopback = ipv4.startswith("127.") or name.lower().startswith("lo")
        bits = []
        if ipv4:
            bits.append(ipv4)
        elif up:
            bits.append("no IPv4")
        if loopback:
            bits.append("loopback")
        elif speed:
            bits.append(f"{speed}Mb")
        if mac and not ipv4:
            bits.append(mac)
        status = "ok" if up else "off"
        if up and not ipv4 and not loopback:
            status = "warn"
        rows.append(_row(name, " ".join(bits) or ("up" if up else "down"), status))
    return rows


# --------------------------------------------------------------------------
# usb
# --------------------------------------------------------------------------

def group_usb() -> list[dict[str, str]]:
    if IS_LINUX:
        return _usb_linux()
    if IS_DARWIN:
        return _usb_darwin()
    if IS_WINDOWS:
        return _usb_windows()
    return []


def _usb_linux() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    base = Path("/sys/bus/usb/devices")
    for entry in sorted(base.iterdir() if base.exists() else []):
        if not re.match(r"^\d+-[\d.]+$", entry.name):
            continue  # skip root hubs (usbN) and interface nodes (N-N:1.0)
        vid = clean(read_text(entry / "idVendor"), 4).lower()
        pid = clean(read_text(entry / "idProduct"), 4).lower()
        product = clean(read_text(entry / "product"), 36)
        vendor = clean(read_text(entry / "manufacturer"), 24)
        if not product:
            product = _USB_SERIAL_VIDS.get(vid, "") or f"USB device {vid}:{pid}"
        device_class = clean(read_text(entry / "bDeviceClass"), 2).lower()
        speed = clean(read_text(entry / "speed"), 8)
        kind = _USB_CLASS.get(device_class, "")
        label = product if vendor.lower() in product.lower() else clean(f"{vendor} {product}".strip(), 40)
        detail_parts = [f"{vid}:{pid}"]
        if speed:
            detail_parts.append(f"{speed}Mb")
        if kind:
            detail_parts.append(kind)
        rows.append(_row(label, " ".join(detail_parts), "ok"))
    return rows


def _usb_darwin() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    flat: list[dict[str, Any]] = []
    _darwin_walk(darwin_bundle().get("SPUSBDataType"), flat)
    for item in flat:
        name = clean(item.get("_name"), 40)
        vendor = clean(item.get("manufacturer"), 24)
        if not name or "bus" in name.lower() and item.get("host_controller"):
            continue
        speed = clean(item.get("device_speed", "").replace("_speed", "").replace("speed_", ""), 16)
        vid = clean(item.get("vendor_id"), 12)
        label = name if vendor.lower() in name.lower() else clean(f"{vendor} {name}".strip(), 40)
        rows.append(_row(label, " ".join(part for part in (vid, speed) if part), "ok"))
    return dedupe(rows)


def _usb_windows() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    for item in _win_rows(windows_bundle(), "pnp"):
        device_id = str(item.get("PNPDeviceID") or "")
        if not device_id.upper().startswith("USB"):
            continue
        name = clean(item.get("Name"), 40)
        if not name:
            continue
        vid_pid = ""
        match = re.search(r"VID_([0-9A-Fa-f]{4})&PID_([0-9A-Fa-f]{4})", device_id)
        if match:
            vid_pid = f"{match.group(1).lower()}:{match.group(2).lower()}"
        error_code = item.get("ConfigManagerErrorCode")
        status = "ok"
        if error_code not in (0, None, "0"):
            status = "error"
        elif str(item.get("Status") or "OK").upper() != "OK":
            status = "warn"
        klass = clean(item.get("PNPClass"), 16)
        rows.append(_row(name, " ".join(part for part in (vid_pid, klass) if part), status))
    return dedupe(rows)


# --------------------------------------------------------------------------
# display
# --------------------------------------------------------------------------

def _edid_monitor_name(blob: bytes) -> tuple[str, str]:
    """Pull the model-name descriptor and preferred timing out of raw EDID."""
    if len(blob) < 128 or blob[:8] != b"\x00\xff\xff\xff\xff\xff\xff\x00":
        return ("", "")
    name = ""
    for offset in range(54, 126, 18):
        block = blob[offset:offset + 18]
        if len(block) == 18 and block[0:3] == b"\x00\x00\x00" and block[3] == 0xFC:
            # Clean before accepting it: a padded-but-blank name descriptor is
            # common, and must still fall through to the manufacturer code.
            candidate = clean(block[5:18].decode("ascii", "replace").split("\n")[0], 32)
            if candidate:
                name = candidate
                break
    width = blob[56] | ((blob[58] >> 4) << 8)
    height = blob[59] | ((blob[61] >> 4) << 8)
    mode = f"{width}x{height}" if width and height else ""
    if not name:
        # Fall back to the three-letter PnP manufacturer code.
        raw = (blob[8] << 8) | blob[9]
        letters = "".join(chr(((raw >> shift) & 0x1F) + 64) for shift in (10, 5, 0))
        if letters.isalpha():
            name = letters
    return (clean(name, 32), mode)


def group_display() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    if IS_LINUX:
        for connector in sorted(Path("/sys/class/drm").glob("card*-*")):
            state = clean(read_text(connector / "status"), 12)
            port = clean(connector.name.split("-", 1)[-1], 20)
            if state != "connected":
                rows.append(_row(port, "disconnected", "off"))
                continue
            name, mode = ("", "")
            try:
                blob = (connector / "edid").read_bytes()
                name, mode = _edid_monitor_name(blob)
            except OSError:
                pass
            enabled = clean(read_text(connector / "enabled"), 10)
            detail = " ".join(part for part in (port, mode, enabled) if part)
            rows.append(_row(name or port, detail, "ok"))
    elif IS_DARWIN:
        for adapter in darwin_bundle().get("SPDisplaysDataType") or []:
            if not isinstance(adapter, dict):
                continue
            for screen in adapter.get("spdisplays_ndrvs") or []:
                if not isinstance(screen, dict):
                    continue
                name = clean(screen.get("_name"), 36)
                mode = clean(screen.get("_spdisplays_resolution") or screen.get("spdisplays_resolution"), 24)
                main = "main" if screen.get("spdisplays_main") else ""
                rows.append(_row(name or "display", " ".join(part for part in (mode, main) if part), "ok"))
    elif IS_WINDOWS:
        bundle = windows_bundle()
        for item in _win_rows(bundle, "monitors"):
            name = _win_decode_name(item.get("UserFriendlyName"))
            vendor = _win_decode_name(item.get("ManufacturerName"))
            year = item.get("YearOfManufacture")
            active = item.get("Active")
            detail = " ".join(part for part in (vendor, str(year) if year else "") if part)
            rows.append(_row(name or vendor or "display", detail, "ok" if active in (True, None) else "off"))
        if not rows:
            for item in _win_rows(bundle, "video"):
                width = item.get("CurrentHorizontalResolution")
                height = item.get("CurrentVerticalResolution")
                if width and height:
                    rows.append(_row(clean(item.get("Name"), 40), f"{width}x{height}", "ok"))
    return dedupe(rows)


# --------------------------------------------------------------------------
# audio, input, wireless, peripherals
# --------------------------------------------------------------------------

def group_audio() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    if IS_LINUX:
        for line in read_text("/proc/asound/cards").splitlines():
            match = re.match(r"\s*(\d+)\s+\[([^\]]+)\]:\s*(.*)", line)
            if match:
                rows.append(_row(clean(match.group(3), 40) or match.group(2).strip(),
                                 f"card {match.group(1)}", "ok"))
    elif IS_DARWIN:
        flat: list[dict[str, Any]] = []
        _darwin_walk(darwin_bundle().get("SPAudioDataType"), flat)
        for item in flat:
            name = clean(item.get("_name"), 40)
            if name and name.lower() != "devices":
                inputs = item.get("coreaudio_device_input")
                outputs = item.get("coreaudio_device_output")
                detail = " ".join(part for part in (
                    f"in {inputs}" if inputs else "", f"out {outputs}" if outputs else "") if part)
                rows.append(_row(name, detail, "ok"))
    elif IS_WINDOWS:
        for item in _win_rows(windows_bundle(), "sound"):
            name = clean(item.get("Name"), 40)
            if name:
                ok = str(item.get("Status") or "OK").upper() == "OK"
                rows.append(_row(name, clean(item.get("Manufacturer"), 24), "ok" if ok else "warn"))
    return dedupe(rows)


def group_input() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    if IS_LINUX:
        name = ""
        for line in read_text("/proc/bus/input/devices").splitlines():
            if line.startswith("N: Name="):
                name = clean(line.split("=", 1)[-1].strip().strip('"'), 40)
            elif line.startswith("H: Handlers=") and name:
                handlers = line.split("=", 1)[-1]
                kind = "keyboard" if "kbd" in handlers else ("mouse" if "mouse" in handlers else "input")
                rows.append(_row(name, kind, "ok"))
                name = ""
    elif IS_DARWIN:
        flat: list[dict[str, Any]] = []
        _darwin_walk(darwin_bundle().get("SPUSBDataType"), flat)
        for item in flat:
            name = clean(item.get("_name"), 40)
            if name and re.search(r"keyboard|mouse|trackpad|touch|tablet|controller", name, re.I):
                rows.append(_row(name, "HID", "ok"))
        rows.extend(_row(clean(item, 40), "built-in", "ok") for item in ("Apple Internal Keyboard / Trackpad",)
                    if not rows)
    elif IS_WINDOWS:
        for item in _win_rows(windows_bundle(), "pnp"):
            klass = clean(item.get("PNPClass"), 16)
            if klass not in {"Keyboard", "Mouse", "HIDClass"}:
                continue
            name = clean(item.get("Name"), 40)
            if not name:
                continue
            ok = item.get("ConfigManagerErrorCode") in (0, None, "0")
            rows.append(_row(name, klass, "ok" if ok else "error"))
    return dedupe(rows)[:GROUP_LIMIT]


def group_wireless() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    if IS_LINUX:
        for adapter in sorted(Path("/sys/class/bluetooth").iterdir() if Path("/sys/class/bluetooth").exists() else []):
            rows.append(_row(adapter.name, "bluetooth adapter", "ok"))
        if have("bluetoothctl"):
            for line in command("bluetoothctl", "devices", timeout=6).splitlines():
                parts = line.split(None, 2)
                if len(parts) == 3 and parts[0] == "Device":
                    rows.append(_row(clean(parts[2], 36), "paired " + clean(parts[1], 20), "ok"))
        for wifi in sorted(Path("/sys/class/net").glob("*")):
            if (wifi / "wireless").exists() or (wifi / "phy80211").exists():
                state = clean(read_text(wifi / "operstate"), 10)
                rows.append(_row(wifi.name, "wi-fi " + state, "ok" if state == "up" else "off"))
    elif IS_DARWIN:
        flat: list[dict[str, Any]] = []
        _darwin_walk(darwin_bundle().get("SPBluetoothDataType"), flat)
        for item in flat:
            name = clean(item.get("_name"), 40)
            if name and name not in {"device_connected", "device_not_connected"}:
                rows.append(_row(name, "bluetooth", "ok"))
        for item in darwin_bundle().get("SPAirPortDataType") or []:
            if isinstance(item, dict):
                rows.append(_row(clean(item.get("_name"), 40) or "Wi-Fi", "wi-fi", "ok"))
    elif IS_WINDOWS:
        for item in _win_rows(windows_bundle(), "pnp"):
            klass = clean(item.get("PNPClass"), 20)
            if klass not in {"Bluetooth", "Net"}:
                continue
            name = clean(item.get("Name"), 40)
            if not name or klass == "Net" and not re.search(r"wi-?fi|wireless|802\.11", name, re.I):
                continue
            ok = item.get("ConfigManagerErrorCode") in (0, None, "0")
            rows.append(_row(name, klass.lower(), "ok" if ok else "error"))
    return dedupe(rows)[:GROUP_LIMIT]


def group_bus() -> list[dict[str, str]]:
    """Low-level buses: what an SBC actually has wired to it."""
    rows: list[dict[str, str]] = []
    if IS_LINUX:
        for node in sorted(Path("/dev").glob("i2c-*")):
            rows.append(_row(node.name, "I2C bus", "ok"))
        for node in sorted(Path("/dev").glob("spidev*")):
            rows.append(_row(node.name, "SPI bus", "ok"))
        w1 = Path("/sys/bus/w1/devices")
        for node in list_dir(w1):
            if node.name != "w1_bus_master1":
                rows.append(_row(node.name, "1-Wire device", "ok"))
        for chip in sorted(Path("/dev").glob("gpiochip*")):
            label = clean(read_text(Path("/sys/class/gpio") / chip.name / "label"), 24)
            rows.append(_row(chip.name, ("GPIO " + label).strip(), "ok"))
        hat = Path("/proc/device-tree/hat")
        if hat.exists():
            product = clean(read_text(hat / "product"), 36)
            vendor = clean(read_text(hat / "vendor"), 24)
            if product:
                rows.append(_row(product, ("HAT " + vendor).strip(), "ok"))
        for node in sorted(Path("/dev").glob("video*")):
            name = clean(read_text(Path("/sys/class/video4linux") / node.name / "name"), 36)
            rows.append(_row(name or node.name, "video capture", "ok"))
    return rows[:GROUP_LIMIT]


def group_serial() -> list[dict[str, str]]:
    """Serial ports, including the CYD's own USB-serial bridge."""
    rows: list[dict[str, str]] = []
    try:
        from serial.tools import list_ports
    except ImportError:
        return rows
    try:
        ports = list(list_ports.comports())
    except (OSError, RuntimeError):
        return rows
    for port in ports:
        vid = f"{port.vid:04x}" if port.vid else ""
        pid = f"{port.pid:04x}" if port.pid else ""
        bridge = _USB_SERIAL_VIDS.get(vid, "")
        description = clean(port.description, 36) or port.device
        detail_parts = [port.device]
        if vid and pid:
            detail_parts.append(f"{vid}:{pid}")
        if bridge:
            detail_parts.append("dev board")
        rows.append(_row(description, " ".join(detail_parts), "ok"))
    return rows


def group_power() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    try:
        battery = psutil.sensors_battery()
    except (AttributeError, OSError, RuntimeError):
        battery = None
    if battery is not None:
        plugged = "on AC" if battery.power_plugged else "on battery"
        remaining = ""
        if battery.secsleft not in (psutil.POWER_TIME_UNLIMITED, psutil.POWER_TIME_UNKNOWN, None):
            remaining = f"{max(0, int(battery.secsleft)) // 60}m left"
        status = "ok" if battery.percent > 25 or battery.power_plugged else "warn"
        rows.append(_row("battery", f"{battery.percent:.0f}% {plugged} {remaining}".strip(), status))
    if IS_LINUX:
        for supply in list_dir("/sys/class/power_supply"):
            kind = clean(read_text(supply / "type"), 12)
            health = clean(read_text(supply / "health"), 16)
            full = read_int(supply / "energy_full") or read_int(supply / "charge_full")
            design = read_int(supply / "energy_full_design") or read_int(supply / "charge_full_design")
            detail = kind or "supply"
            status = "ok"
            if full and design:
                wear = 100.0 * full / design
                detail = f"{kind} health {wear:.0f}%"
                status = "ok" if wear >= 80 else "warn"
            elif health:
                detail = f"{kind} {health}"
                status = "ok" if health.lower() == "good" else "warn"
            rows.append(_row(supply.name, detail, status))
    elif IS_WINDOWS:
        bundle = windows_bundle()
        for item in _win_rows(bundle, "portable"):
            design = item.get("DesignCapacity")
            full = item.get("FullChargeCapacity")
            name = clean(item.get("Name"), 36) or "battery pack"
            if design and full:
                try:
                    wear = 100.0 * float(full) / float(design)
                except (TypeError, ValueError, ZeroDivisionError):
                    continue
                rows.append(_row(name, f"health {wear:.0f}% of design", "ok" if wear >= 80 else "warn"))
        for item in _win_rows(bundle, "battery"):
            name = clean(item.get("Name"), 36)
            charge = item.get("EstimatedChargeRemaining")
            if name and charge is not None:
                rows.append(_row(name, f"{charge}% charge", "ok"))
    elif IS_DARWIN:
        for item in darwin_bundle().get("SPPowerDataType") or []:
            if not isinstance(item, dict):
                continue
            health = item.get("sppower_battery_health_info")
            if isinstance(health, dict):
                cycles = health.get("sppower_battery_cycle_count")
                condition = clean(health.get("sppower_battery_health"), 16)
                rows.append(_row("battery health", f"{condition} {cycles} cycles".strip(),
                                 "ok" if condition.lower() == "good" else "warn"))
    return dedupe(rows)


def group_sensors() -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    try:
        temperatures = psutil.sensors_temperatures()
    except (AttributeError, OSError, RuntimeError):
        temperatures = {}
    for chip, readings in sorted(temperatures.items()):
        for sensor in readings:
            if sensor.current is None:
                continue
            label = clean(sensor.label or chip, 32)
            high = sensor.high or sensor.critical
            status = "ok"
            if high and sensor.current >= high:
                status = "error"
            elif high and sensor.current >= high * 0.9:
                status = "warn"
            detail = f"{sensor.current:.1f}C" + (f" / {high:.0f}C max" if high else "")
            rows.append(_row(label, detail, status))
    try:
        fans = psutil.sensors_fans()
    except (AttributeError, OSError, RuntimeError):
        fans = {}
    for chip, readings in sorted(fans.items()):
        for fan in readings:
            label = clean(fan.label or chip, 32)
            rows.append(_row(label, f"{fan.current} rpm", "ok" if fan.current else "warn"))
    if IS_WINDOWS and not rows:
        for item in _win_rows(windows_bundle(), "thermal"):
            raw = item.get("CurrentTemperature")
            try:
                celsius = (float(raw) / 10.0) - 273.15
            except (TypeError, ValueError):
                continue
            name = clean(item.get("InstanceName"), 32) or "thermal zone"
            rows.append(_row(name, f"{celsius:.1f}C", "ok" if celsius < 80 else "warn"))
    return rows[:GROUP_LIMIT]


def group_peripherals() -> list[dict[str, str]]:
    """Anything attached that did not fit a more specific group."""
    rows: list[dict[str, str]] = []
    if IS_WINDOWS:
        for item in _win_rows(windows_bundle(), "printers"):
            name = clean(item.get("Name"), 40)
            if not name:
                continue
            offline = item.get("WorkOffline")
            rows.append(_row(name, "printer" + (" (default)" if item.get("Default") else ""),
                             "warn" if offline else "ok"))
        for item in _win_rows(windows_bundle(), "pnp"):
            klass = clean(item.get("PNPClass"), 20)
            # MEDIA is deliberately excluded: group_audio already reports it.
            if klass not in {"Camera", "Image", "SmartCardReader", "Biometric"}:
                continue
            name = clean(item.get("Name"), 40)
            if name:
                rows.append(_row(name, klass.lower(), "ok"))
    elif IS_DARWIN:
        flat: list[dict[str, Any]] = []
        _darwin_walk(darwin_bundle().get("SPCameraDataType"), flat)
        for item in flat:
            name = clean(item.get("_name"), 40)
            if name:
                rows.append(_row(name, "camera", "ok"))
        _darwin_walk(darwin_bundle().get("SPThunderboltDataType"), flat)
    elif IS_LINUX:
        if have("lspci"):
            for line in command("lspci", timeout=8).splitlines()[:GROUP_LIMIT]:
                if ":" in line:
                    slot, _, rest = line.partition(" ")
                    rows.append(_row(clean(rest, 40), clean(slot, 12), "ok"))
    return dedupe(rows)[:GROUP_LIMIT]


def _pci_label(device_path: Path) -> str:
    vendor = clean(read_text(device_path / "vendor"), 8)
    device = clean(read_text(device_path / "device"), 8)
    if vendor or device:
        return f"PCI {vendor}:{device}".replace("0x", "")
    return ""


# --------------------------------------------------------------------------
# public API
# --------------------------------------------------------------------------

_COLLECTORS: dict[str, Callable[[], list[dict[str, str]]]] = {
    "compute": group_compute,
    "storage": group_storage,
    "volumes": group_volumes,
    "network": group_network,
    "usb": group_usb,
    "display": group_display,
    "audio": group_audio,
    "input": group_input,
    "wireless": group_wireless,
    "bus": group_bus,
    "serial": group_serial,
    "power": group_power,
    "sensors": group_sensors,
    "peripherals": group_peripherals,
}


def collect_group(group: str) -> tuple[list[dict[str, str]], int]:
    """Return (capped rows, number dropped by the cap)."""
    collector = _COLLECTORS.get(group)
    if collector is None:
        return ([], 0)
    try:
        rows = collector() or []
    except Exception:  # noqa: BLE001 - a probe must never take the agent down
        return ([], 0)
    rows = [row for row in rows if row.get("name")]
    overflow = max(0, len(rows) - GROUP_LIMIT)
    return (rows[:GROUP_LIMIT], overflow)


def collect_all(refresh: bool = True) -> dict[str, Any]:
    """Full inventory as {group: {"items": [...], "overflow": int}}."""
    if refresh:
        if IS_WINDOWS:
            windows_bundle(refresh=True)
        elif IS_DARWIN:
            darwin_bundle(refresh=True)
    result: dict[str, Any] = {}
    for group in GROUPS:
        rows, overflow = collect_group(group)
        result[group] = {"items": rows, "overflow": overflow}
    return result


def total_devices(inventory: dict[str, Any]) -> int:
    return sum(len(entry.get("items", [])) for entry in inventory.values() if isinstance(entry, dict))
