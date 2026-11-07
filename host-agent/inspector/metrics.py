"""The 1 Hz telemetry sampler.

This is the only hot path in the agent: it must be cheap, allocation-light and
never block. Anything that forks a process or walks a device tree belongs in
`inventory` or `diagnostics`, which run on a worker thread instead.
"""
from __future__ import annotations

import os
import platform
import time
from typing import Any

import psutil

from .util import IS_WINDOWS


def primary_filesystem() -> str:
    """The system volume, not a removable one. Works on Windows too."""
    if IS_WINDOWS:
        return (os.environ.get("SystemDrive") or "C:") + "\\"
    return "/"


def cpu_temperature() -> float | None:
    """Hottest sensor the OS will admit to, or None when nothing is exposed."""
    try:
        readings = psutil.sensors_temperatures(fahrenheit=False)
    except (AttributeError, OSError, RuntimeError):
        return None
    # Prefer a package/CPU sensor over, say, an NVMe controller running hot.
    preferred: list[float] = []
    others: list[float] = []
    for chip, sensors in readings.items():
        for sensor in sensors:
            if sensor.current is None:
                continue
            label = f"{chip} {sensor.label or ''}".lower()
            target = preferred if any(
                needle in label for needle in ("cpu", "package", "core", "soc", "k10temp", "coretemp", "tctl")
            ) else others
            target.append(float(sensor.current))
    pool = preferred or others
    return round(max(pool), 1) if pool else None


class Collector:
    """Builds one `snapshot` record per call to `snapshot()`."""

    def __init__(self, include_processes: bool = False) -> None:
        self.include_processes = include_processes
        self._processes: dict[int, psutil.Process] = {}
        self._previous_net = self._net_counters()
        self._previous_disk = self._disk_counters()
        self._previous_at = time.monotonic()
        self._filesystem = primary_filesystem()
        # Prime the interval-free CPU percentage so the first sample is real.
        try:
            psutil.cpu_percent(interval=None)
            psutil.cpu_percent(interval=None, percpu=True)
        except (OSError, RuntimeError):
            pass
        if include_processes:
            self._refresh_process_table()

    @staticmethod
    def _net_counters() -> Any:
        try:
            return psutil.net_io_counters()
        except (OSError, RuntimeError):
            return None

    @staticmethod
    def _disk_counters() -> Any:
        try:
            return psutil.disk_io_counters()
        except (OSError, RuntimeError, NotImplementedError):
            return None

    def _refresh_process_table(self) -> None:
        """Keep Process objects alive between samples.

        psutil measures CPU percentage as a delta against the previous call on
        the *same* object, so a freshly created Process always reports 0.0.
        Caching the objects is what makes the process list meaningful.
        """
        seen: set[int] = set()
        try:
            for process in psutil.process_iter(["pid"]):
                pid = process.info.get("pid")
                if pid is None:
                    continue
                seen.add(pid)
                if pid not in self._processes:
                    self._processes[pid] = process
                    try:
                        process.cpu_percent(interval=None)  # prime the baseline
                    except (psutil.Error, OSError):
                        self._processes.pop(pid, None)
        except (psutil.Error, OSError, RuntimeError):
            return
        for pid in list(self._processes):
            if pid not in seen:
                self._processes.pop(pid, None)

    def top_processes(self, limit: int = 5) -> list[dict[str, Any]]:
        """Highest-CPU processes: pid, name and percentage only.

        Command lines are deliberately not collected: they routinely contain
        file paths, tokens and hostnames that have no business on a display.
        """
        self._refresh_process_table()
        rows: list[dict[str, Any]] = []
        cores = psutil.cpu_count(logical=True) or 1
        for pid, process in list(self._processes.items()):
            try:
                percent = process.cpu_percent(interval=None)
                name = process.name() or "?"
            except (psutil.NoSuchProcess, psutil.AccessDenied, OSError):
                self._processes.pop(pid, None)
                continue
            rows.append({"pid": pid, "name": name[:20], "cpu_pct": round(percent / cores, 1)})
        rows.sort(key=lambda row: row["cpu_pct"], reverse=True)
        return rows[:limit]

    def snapshot(self) -> dict[str, Any]:
        now = time.monotonic()
        elapsed = max(now - self._previous_at, 0.001)
        net = self._net_counters()
        disk_io = self._disk_counters()

        try:
            memory = psutil.virtual_memory()
            swap = psutil.swap_memory()
        except (OSError, RuntimeError):
            memory = swap = None
        try:
            disk = psutil.disk_usage(self._filesystem)
        except (OSError, PermissionError, RuntimeError):
            disk = None
        try:
            freq = psutil.cpu_freq()
        except (AttributeError, OSError, RuntimeError):
            freq = None
        try:
            battery = psutil.sensors_battery()
        except (AttributeError, OSError, RuntimeError):
            battery = None
        try:
            cpu_pct = round(psutil.cpu_percent(interval=None), 1)
            per_core = [round(value, 1) for value in psutil.cpu_percent(interval=None, percpu=True)]
        except (OSError, RuntimeError):
            cpu_pct, per_core = 0.0, []

        load_1m = None
        if hasattr(os, "getloadavg"):
            try:
                load_1m = round(os.getloadavg()[0], 2)
            except OSError:
                load_1m = None

        metrics: dict[str, Any] = {
            "cpu_pct": cpu_pct,
            "cpu_per_core_pct": per_core[:16],
            "cpu_freq_mhz": round(freq.current) if freq and freq.current else None,
            "load_1m": load_1m,
            "mem_pct": round(memory.percent, 1) if memory else None,
            "mem_used_b": memory.used if memory else None,
            "mem_total_b": memory.total if memory else None,
            "swap_pct": round(swap.percent, 1) if swap else None,
            "disk_pct": round(disk.percent, 1) if disk else None,
            "disk_used_b": disk.used if disk else None,
            "disk_total_b": disk.total if disk else None,
            "net_rx_bps": self._rate(net, self._previous_net, "bytes_recv", elapsed),
            "net_tx_bps": self._rate(net, self._previous_net, "bytes_sent", elapsed),
            "disk_read_bps": self._rate(disk_io, self._previous_disk, "read_bytes", elapsed),
            "disk_write_bps": self._rate(disk_io, self._previous_disk, "write_bytes", elapsed),
            "cpu_temp_c": cpu_temperature(),
            "battery_pct": round(battery.percent, 1) if battery else None,
            "battery_plugged": bool(battery.power_plugged) if battery else None,
            "procs": self._process_count(),
        }

        health = self._health(metrics, disk, memory)
        if net is not None:
            self._previous_net = net
        if disk_io is not None:
            self._previous_disk = disk_io
        self._previous_at = now
        return {"metrics": metrics, "health": health}

    @staticmethod
    def _rate(current: Any, previous: Any, field: str, elapsed: float) -> int | None:
        if current is None or previous is None:
            return None
        try:
            delta = getattr(current, field) - getattr(previous, field)
        except (AttributeError, TypeError):
            return None
        if delta < 0:  # counter wrapped or the adapter was reset
            return 0
        return int(round(delta / elapsed))

    @staticmethod
    def _process_count() -> int | None:
        try:
            return len(psutil.pids())
        except (OSError, RuntimeError):
            return None

    @staticmethod
    def _health(metrics: dict[str, Any], disk: Any, memory: Any) -> list[str]:
        """Short operator-facing warnings. These drive the CYD's banner."""
        health: list[str] = []
        if disk is not None and disk.percent >= 90:
            health.append(f"system disk {disk.percent:.0f}% full")
        temperature = metrics.get("cpu_temp_c")
        if temperature is not None and temperature >= 80:
            health.append(f"CPU {temperature:.0f}C")
        if memory is not None and memory.percent >= 90:
            health.append(f"memory {memory.percent:.0f}% used")
        swap_pct = metrics.get("swap_pct")
        if swap_pct is not None and swap_pct >= 80:
            health.append(f"swap {swap_pct:.0f}% used")
        battery_pct = metrics.get("battery_pct")
        if battery_pct is not None and battery_pct <= 10 and not metrics.get("battery_plugged"):
            health.append(f"battery {battery_pct:.0f}%")
        return health[:4]
