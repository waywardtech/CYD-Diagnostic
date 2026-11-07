"""Who is this machine? Model, firmware, chassis, CPU, virtualisation, OS.

Everything here is pseudonymous by design: no serial numbers, no license keys,
no usernames. The host id is a SHA-256 prefix over stable hardware facts,
which is enough to group sessions on the microSD card and nothing more.
"""
from __future__ import annotations

import hashlib
import os
import platform
import socket
import sys
import time
import uuid
from typing import Any

import psutil

from .util import (
    IS_DARWIN,
    IS_LINUX,
    IS_WINDOWS,
    clean,
    command,
    first_line,
    have,
    powershell_json,
    read_first,
    read_text,
)

# Chassis codes from the SMBIOS specification, which Linux exposes directly in
# /sys and Windows reports through Win32_SystemEnclosure.
_CHASSIS = {
    1: "other", 2: "unknown", 3: "desktop", 4: "low-profile desktop", 5: "pizza box",
    6: "mini tower", 7: "tower", 8: "portable", 9: "laptop", 10: "notebook",
    11: "handheld", 12: "docking station", 13: "all-in-one", 14: "subnotebook",
    15: "space-saving", 16: "lunch box", 17: "main server chassis", 18: "expansion chassis",
    19: "sub chassis", 20: "bus expansion chassis", 21: "peripheral chassis",
    22: "raid chassis", 23: "rack mount chassis", 24: "sealed-case pc",
    25: "multi-system chassis", 30: "tablet", 31: "convertible", 32: "detachable",
    33: "iot gateway", 34: "embedded pc", 35: "mini pc", 36: "stick pc",
}

_VM_HINTS = {
    "kvm": "KVM", "qemu": "QEMU", "vmware": "VMware", "virtualbox": "VirtualBox",
    "innotek": "VirtualBox", "xen": "Xen", "bochs": "Bochs",
    "microsoft corporation": "Hyper-V", "parallels": "Parallels", "bhyve": "bhyve",
    "apple virtualization": "Apple Virtualization", "amazon ec2": "Amazon EC2",
    "google compute engine": "Google Compute Engine", "alibaba": "Alibaba Cloud",
    "openstack": "OpenStack",
}


def hostname() -> str:
    try:
        return socket.gethostname() or "unknown-host"
    except OSError:
        return "unknown-host"


def hardware_model() -> str:
    if IS_LINUX:
        model = read_first([
            "/sys/firmware/devicetree/base/model",          # Raspberry Pi / ARM SBCs
            "/sys/class/dmi/id/product_name",
            "/sys/devices/virtual/dmi/id/product_name",
        ])
        return clean(model) or platform.machine()
    if IS_DARWIN:
        friendly = command("sysctl", "-n", "hw.product")
        return clean(friendly or command("sysctl", "-n", "hw.model")) or platform.machine()
    if IS_WINDOWS:
        rows = powershell_json("Get-CimInstance Win32_ComputerSystem | Select-Object Model,Manufacturer")
        if rows:
            return clean(rows[0].get("Model")) or platform.machine()
    return platform.machine()


def hardware_vendor() -> str:
    if IS_LINUX:
        return clean(read_first([
            "/sys/class/dmi/id/sys_vendor",
            "/sys/devices/virtual/dmi/id/sys_vendor",
        ]))
    if IS_DARWIN:
        return "Apple"
    if IS_WINDOWS:
        rows = powershell_json("Get-CimInstance Win32_ComputerSystem | Select-Object Manufacturer")
        if rows:
            return clean(rows[0].get("Manufacturer"))
    return ""


def firmware_version() -> str:
    """BIOS/UEFI or SBC bootloader version - useful when triaging a sick host."""
    if IS_LINUX:
        vendor = clean(read_text("/sys/class/dmi/id/bios_vendor"), 24)
        version = clean(read_text("/sys/class/dmi/id/bios_version"), 24)
        joined = (vendor + " " + version).strip()
        if joined:
            return clean(joined)
        # Raspberry Pi exposes the bootloader through vcgencmd, not DMI.
        if have("vcgencmd"):
            return clean(first_line(command("vcgencmd", "bootloader_version")), 40)
        return ""
    if IS_DARWIN:
        for line in command("system_profiler", "-detailLevel", "mini", "SPHardwareDataType").splitlines():
            if "Firmware Version" in line or "Boot ROM" in line:
                return clean(line.split(":", 1)[-1], 40)
        return ""
    if IS_WINDOWS:
        rows = powershell_json("Get-CimInstance Win32_BIOS | Select-Object Manufacturer,SMBIOSBIOSVersion")
        if rows:
            vendor = clean(rows[0].get("Manufacturer"), 20)
            version = clean(rows[0].get("SMBIOSBIOSVersion"), 24)
            return clean((vendor + " " + version).strip())
    return ""


def chassis_kind() -> str:
    if IS_LINUX:
        code = read_text("/sys/class/dmi/id/chassis_type")
        try:
            label = _CHASSIS.get(int(code), "")
            if label:
                return label
        except (TypeError, ValueError):
            pass
        if "raspberry pi" in hardware_model().lower():
            return "single-board computer"
        return ""
    if IS_DARWIN:
        model = hardware_model().lower()
        if "book" in model:
            return "laptop"
        if "mac" in model:
            return "desktop"
        return ""
    if IS_WINDOWS:
        rows = powershell_json("Get-CimInstance Win32_SystemEnclosure | Select-Object ChassisTypes")
        if rows:
            types = rows[0].get("ChassisTypes") or []
            if isinstance(types, int):
                types = [types]
            for code in types:
                try:
                    label = _CHASSIS.get(int(code), "")
                except (TypeError, ValueError):
                    continue
                if label:
                    return label
    return ""


def cpu_model() -> str:
    if IS_LINUX:
        for line in read_text("/proc/cpuinfo").splitlines():
            if line.lower().startswith(("model name", "hardware")):
                return clean(line.split(":", 1)[-1])
        # arm64 kernels often omit "model name"; fall back to the SoC compatible.
        compatible = read_text("/sys/firmware/devicetree/base/compatible")
        if compatible:
            return clean(compatible.replace("\x00", ",").split(",")[0])
        return platform.processor() or platform.machine()
    if IS_DARWIN:
        return clean(command("sysctl", "-n", "machdep.cpu.brand_string")) or platform.machine()
    if IS_WINDOWS:
        rows = powershell_json("Get-CimInstance Win32_Processor | Select-Object Name")
        if rows:
            return clean(rows[0].get("Name"))
    return platform.processor() or platform.machine()


def _container_kind() -> str:
    if not IS_LINUX:
        return ""
    if os.path.exists("/.dockerenv"):
        return "Docker"
    env_container = os.environ.get("container")
    if env_container:
        return clean(env_container, 20)
    cgroup = read_text("/proc/1/cgroup").lower()
    for needle, label in (("docker", "Docker"), ("containerd", "containerd"),
                          ("lxc", "LXC"), ("kubepods", "Kubernetes")):
        if needle in cgroup:
            return label
    if "microsoft" in read_text("/proc/version").lower():
        return "WSL"
    return ""


def virtualisation() -> str:
    """A hypervisor/container name, or "" when this looks like bare metal."""
    container = _container_kind()
    if container:
        return container
    haystack = ""
    if IS_LINUX:
        if have("systemd-detect-virt"):
            detected = first_line(command("systemd-detect-virt", timeout=4))
            if detected and detected != "none":
                return detected
        haystack = " ".join([
            read_text("/sys/class/dmi/id/sys_vendor"),
            read_text("/sys/class/dmi/id/product_name"),
            read_text("/sys/hypervisor/type"),
        ]).lower()
    elif IS_DARWIN:
        if command("sysctl", "-n", "kern.hv_vmm_present").strip() == "1":
            return "Apple Virtualization"
        haystack = hardware_model().lower()
    elif IS_WINDOWS:
        rows = powershell_json("Get-CimInstance Win32_ComputerSystem | Select-Object Manufacturer,Model")
        if not rows:
            return ""
        # HypervisorPresent is deliberately ignored: it is also true on a host
        # that merely runs Hyper-V or WSL2, so it is not evidence of a guest.
        haystack = (str(rows[0].get("Manufacturer") or "") + " " + str(rows[0].get("Model") or "")).lower()
    for needle, label in _VM_HINTS.items():
        if needle in haystack:
            return label
    return ""


def os_identity() -> tuple[str, str, str]:
    """(os_id, os_version, pretty_name)."""
    if IS_LINUX:
        data: dict[str, str] = {}
        for line in read_text("/etc/os-release").splitlines():
            if "=" in line:
                key, value = line.split("=", 1)
                data[key.strip()] = value.strip().strip('"')
        return (
            data.get("ID", "linux"),
            data.get("VERSION_ID", platform.release()),
            clean(data.get("PRETTY_NAME", "Linux " + platform.release())),
        )
    if IS_DARWIN:
        version = command("sw_vers", "-productVersion") or platform.mac_ver()[0]
        name = command("sw_vers", "-productName") or "macOS"
        build = command("sw_vers", "-buildVersion")
        pretty = name + " " + version + ((" (" + build + ")") if build else "")
        return ("macos", version, clean(pretty))
    if IS_WINDOWS:
        rows = powershell_json("Get-CimInstance Win32_OperatingSystem | Select-Object Caption,Version,BuildNumber")
        if rows:
            row = rows[0]
            version = clean(row.get("Version"), 24)
            build = clean(row.get("BuildNumber"), 12)
            caption = clean(row.get("Caption"), 48) or ("Windows " + platform.release())
            pretty = caption + ((" build " + build) if build else "")
            return ("windows", version or platform.version(), clean(pretty))
        return ("windows", platform.version(), "Windows " + platform.release())
    return (platform.system().lower() or "unknown", platform.release(), platform.platform())


def kernel_version() -> str:
    return clean(platform.system() + " " + platform.release(), 48)


def stable_host_id() -> str:
    """Deterministic pseudonymous id: hostname + model + primary MAC digest."""
    raw = hostname() + "|" + hardware_model() + "|" + str(uuid.getnode())
    return hashlib.sha256(raw.encode("utf-8", "replace")).hexdigest()[:16]


def boot_time() -> float:
    try:
        return float(psutil.boot_time())
    except (OSError, RuntimeError, ValueError):
        return time.time()


def uptime_seconds() -> int:
    return max(0, int(time.time() - boot_time()))


def is_privileged() -> bool:
    """Several diagnostics (SMART, firewall detail) need admin; say so plainly."""
    if IS_WINDOWS:  # pragma: no cover - platform specific
        try:
            import ctypes

            return bool(ctypes.windll.shell32.IsUserAnAdmin())
        except (AttributeError, OSError):
            return False
    try:
        return os.geteuid() == 0
    except AttributeError:
        return False


def host_info(agent_version: str) -> dict[str, Any]:
    """The `hello` payload. Keys are stable; values may be "" or None."""
    os_id, os_version, os_pretty = os_identity()
    try:
        logical = psutil.cpu_count(logical=True)
        physical = psutil.cpu_count(logical=False)
    except (OSError, RuntimeError):
        logical = physical = None
    info: dict[str, Any] = {
        "id": stable_host_id(),
        "name": hostname(),
        "os": os_pretty,
        "os_id": os_id,
        "os_version": os_version,
        "kernel": kernel_version(),
        "platform": sys.platform,
        "arch": platform.machine(),
        "model": hardware_model(),
        "vendor": hardware_vendor(),
        "chassis": chassis_kind(),
        "firmware": firmware_version(),
        "cpu_model": cpu_model(),
        "cpu_logical": logical,
        "cpu_physical": physical,
        "uptime_s": uptime_seconds(),
        "virtual": virtualisation(),
        "agent": agent_version,
        "privileged": is_privileged(),
    }
    try:
        info["mem_total_b"] = psutil.virtual_memory().total
    except (OSError, RuntimeError):
        info["mem_total_b"] = None
    return info
