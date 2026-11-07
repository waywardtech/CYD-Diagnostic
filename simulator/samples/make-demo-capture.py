#!/usr/bin/env python3
"""Build the simulator's bundled demo capture.

The demo host is invented. A capture taken from a real machine carries its
hostname, LAN addresses, printer names and attached storage, which is not
something to commit to a public repository -- so the shipped sample describes
a fictional Raspberry Pi instead.

It is still built through `inspector.protocol`, so the paging, field names and
line budget are exactly what the firmware will receive. Run it after changing
the protocol:

    python simulator/samples/make-demo-capture.py
"""
from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "host-agent"))

from inspector import diagnostics, protocol  # noqa: E402

OUTPUT = Path(__file__).resolve().parent / "capture-demo-pi.ndjson"

HOST = {
    "id": "demo000000000001",
    "name": "pi4-kitchen",
    "os": "Debian GNU/Linux 12 (bookworm)",
    "os_id": "debian",
    "os_version": "12",
    "kernel": "Linux 6.6.51",
    "platform": "linux",
    "arch": "aarch64",
    "model": "Raspberry Pi 4 Model B Rev 1.5",
    "vendor": "Raspberry Pi Foundation",
    "chassis": "single-board computer",
    "firmware": "bootloader 2024-05-17",
    "cpu_model": "Cortex-A72",
    "cpu_logical": 4,
    "cpu_physical": 4,
    "uptime_s": 734400,
    "virtual": "",
    "agent": "0.3.0",
    "privileged": True,
    "mem_total_b": 4294967296,
}

METRICS = {
    "cpu_pct": 23.4,
    "cpu_per_core_pct": [31.2, 18.1, 24.4, 19.7],
    "cpu_freq_mhz": 1800,
    "load_1m": 0.97,
    "mem_pct": 58.3,
    "mem_used_b": 2503999488,
    "mem_total_b": 4294967296,
    "swap_pct": 4.0,
    "disk_pct": 71.2,
    "disk_used_b": 44000000000,
    "disk_total_b": 61000000000,
    "net_rx_bps": 184320,
    "net_tx_bps": 96256,
    "disk_read_bps": 0,
    "disk_write_bps": 143360,
    "cpu_temp_c": 62.4,
    "battery_pct": None,
    "battery_plugged": None,
    "procs": 187,
}

INVENTORY: dict[str, list[tuple[str, str, str]]] = {
    "compute": [
        ("Cortex-A72", "4C/4T 1.8GHz", "ok"),
        ("system memory", "4.0G total", "ok"),
        ("V3D 4.2", "GPU v3d", "ok"),
    ],
    "storage": [
        ("SanDisk SC32G", "mmcblk0 29G eMMC/SD", "ok"),
        ("Samsung PSSD T7", "sda 932G SSD removable", "ok"),
    ],
    "volumes": [
        ("/", "71% of 57G ext4", "ok"),
        ("/boot/firmware", "38% of 510M vfat", "ok"),
        ("/srv/media", "91% of 916G ext4", "warn"),
    ],
    "network": [
        ("eth0", "192.168.1.42 1000Mb", "ok"),
        ("wlan0", "192.168.1.43 up", "ok"),
        ("lo", "127.0.0.1 loopback", "ok"),
        ("docker0", "172.17.0.1 up", "ok"),
    ],
    "usb": [
        ("Samsung PSSD T7", "04e8:4001 5000Mb mass storage", "ok"),
        ("USB2.0 Hub", "2109:2817 480Mb hub", "ok"),
        ("Logitech USB Receiver", "046d:c52b 12Mb HID", "ok"),
        ("QinHeng CH340 serial", "1a86:7523 12Mb vendor", "ok"),
        ("RTL2838UHIDIR", "0bda:2838 480Mb vendor", "ok"),
    ],
    "display": [
        ("U2412M", "HDMI-A-1 1920x1200 enabled", "ok"),
        ("HDMI-A-2", "disconnected", "off"),
    ],
    "audio": [
        ("bcm2835 HDMI 1", "card 0", "ok"),
        ("bcm2835 Headphones", "card 1", "ok"),
    ],
    "input": [
        ("Logitech K380 Keyboard", "keyboard", "ok"),
        ("Logitech M337 Mouse", "mouse", "ok"),
        ("vc4-hdmi", "input", "ok"),
    ],
    "wireless": [
        ("hci0", "bluetooth adapter", "ok"),
        ("WH-1000XM4", "paired 38:18:4C:11:22:33", "ok"),
        ("wlan0", "wi-fi up", "ok"),
    ],
    "bus": [
        ("i2c-1", "I2C bus", "ok"),
        ("spidev0.0", "SPI bus", "ok"),
        ("28-0000061f1234", "1-Wire device", "ok"),
        ("gpiochip0", "GPIO pinctrl-bcm2711", "ok"),
        ("Sense HAT", "HAT Raspberry Pi", "ok"),
    ],
    "serial": [
        ("USB Serial", "/dev/ttyUSB0 1a86:7523 dev board", "ok"),
        ("ttyAMA0", "/dev/ttyAMA0", "ok"),
    ],
    "power": [
        ("rpi-poe", "supply", "ok"),
    ],
    "sensors": [
        ("cpu_thermal", "62.4C / 85C max", "ok"),
        ("rp1_adc", "48.1C", "ok"),
    ],
    "peripherals": [
        ("Broadcom BCM2711 PCIe", "0000:01:00.0", "ok"),
        ("VIA VL805 USB 3.0 Host", "0000:01:00.0", "ok"),
    ],
}

CHECKS: list[tuple[str, str, str, str, str]] = [
    ("cpu.load", "cpu", "CPU load", "pass", "23% across 4 threads"),
    ("cpu.temp", "cpu", "CPU temperature", "pass", "62.4C peak (cpu_thermal)"),
    ("cpu.throttle", "cpu", "Throttling", "warn", "since boot: under-voltage"),
    ("mem.pressure", "memory", "Memory pressure", "pass", "58% used, 1.6G free"),
    ("mem.swap", "memory", "Swap usage", "pass", "4% of 200M"),
    ("mem.ecc", "memory", "ECC errors", "skip", "no EDAC controller (non-ECC memory)"),
    ("mem.oom", "memory", "Out-of-memory kills", "pass", "none this boot"),
    ("disk.fill", "storage", "Disk space", "warn", "91% on /srv/media, 78G free"),
    ("disk.readonly", "storage", "Read-only mounts", "pass", "none unexpected"),
    ("disk.smart", "storage", "Disk SMART", "pass", "1 device(s) pass SMART"),
    ("disk.io", "storage", "Kernel I/O errors", "pass", "none this boot"),
    ("net.link", "network", "Network links", "pass", "eth0 192.168.1.42 +1"),
    ("net.errors", "network", "Link errors", "pass", "0 errors, 12 drops since boot"),
    ("net.gateway", "network", "Default route", "pass", "192.168.1.1 via eth0"),
    ("net.dns", "network", "DNS resolution", "skip", "off by default; enable with --net-checks"),
    ("net.listen", "network", "Listening services", "info", "11 listeners, 6 on all interfaces"),
    ("pwr.state", "power", "Power source", "info", "no battery; mains powered"),
    ("pwr.health", "power", "Battery health", "skip", "no battery reports capacity"),
    ("sec.firewall", "security", "Host firewall", "pass", "ufw active"),
    ("sec.encryption", "security", "Disk encryption", "warn", "no encrypted volume found"),
    ("sec.secureboot", "security", "Secure Boot", "skip", "legacy/non-UEFI boot"),
    ("sec.av", "security", "Malware protection", "skip", "Windows-specific check"),
    ("sec.ssh", "security", "SSH exposure", "warn", "password auth on"),
    ("os.updates", "security", "Pending updates", "skip", "off by default; enable with --deep"),
    ("sys.uptime", "system", "Uptime", "pass", "8d 12h since boot"),
    ("sys.reboot", "system", "Reboot pending", "pass", "no reboot flag set"),
    ("sys.time", "system", "Clock sync", "pass", "NTP synchronised"),
    ("sys.services", "system", "Failed services", "pass", "no failed systemd units"),
    ("sys.procs", "system", "Process table", "pass", "187 processes, 0 zombie"),
    ("sys.logs", "system", "Error log volume", "info", "3 error entries this boot"),
    ("sys.devices", "system", "Driver/firmware errors", "pass", "no driver load failures"),
    ("sys.virtual", "system", "Virtualisation", "pass", "bare metal"),
    ("sys.privilege", "system", "Agent privileges", "info", "running elevated"),
]


def build() -> list[dict]:
    records: list[dict] = [
        protocol.hello(HOST, ["192.168.1.42", "192.168.1.43"],
                       ["snapshot", "inventory", "diagnostic", "processes", "commands", "events"]),
        protocol.snapshot("2026-11-07T03:12:21Z", {"metrics": METRICS, "health": []}),
    ]
    inventory = {
        group: [{"name": name, "detail": detail, "status": status}
                for name, detail, status in rows]
        for group, rows in INVENTORY.items()
    }
    records.append(protocol.inventory_summary(
        1, {group: len(rows) for group, rows in inventory.items()},
        sum(len(rows) for rows in inventory.values())))
    for group, rows in inventory.items():
        records.extend(protocol.inventory_pages(1, group, rows))

    checks = [{"id": ident, "group": group, "title": title, "status": status, "detail": detail}
              for ident, group, title, status, detail in CHECKS]
    records.extend(protocol.diagnostic_pages(2, checks, diagnostics.summarise(checks)))
    return records


def main() -> int:
    records = build()
    for record in records:
        protocol.validate(record)  # the demo must obey the same line budget
    OUTPUT.write_text("\n".join(protocol.encode(r) for r in records) + "\n",
                      encoding="utf-8", newline="\n")
    largest = max(protocol.line_size(record) for record in records)
    print(f"wrote {len(records)} records to {OUTPUT.name}, largest line {largest} B")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
