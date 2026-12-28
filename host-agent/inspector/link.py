"""Serial link: port selection, the send loop, and commands from the CYD.

The telemetry loop owns the serial port. Slow work (device enumeration, the
diagnostic sweep) runs on a worker thread and its paged output is drained a few
records at a time, so a 14-group inventory never delays a 1 Hz snapshot.

The link is bidirectional: the CYD can ask for a fresh scan, a re-send of
`hello` after it reboots, or a different sample interval.
"""
from __future__ import annotations

import json
import queue
import sys
import threading
import time
from dataclasses import dataclass, field
from typing import Any, Callable, Iterable

import serial
from serial.tools import list_ports

from . import diagnostics, identity, inventory, protocol
from .metrics import Collector
from .util import clean, utc_now

AGENT_VERSION = "0.3.0"

CAPABILITIES = ["snapshot", "inventory", "diagnostic", "processes", "commands", "events"]

# USB-serial bridges that a CYD (or any ESP32/Arduino board) presents as.
KNOWN_VIDS = {0x1A86, 0x10C4, 0x0403, 0x2341, 0x303A, 0x239A, 0x2E8A, 0x1B4F}

# Virtual ports that are never a CYD; excluded from auto-detection.
_PORT_DENY = ("bluetooth", "debug-console", "irda", "wlan-debug")


@dataclass
class Settings:
    port: str | None = None
    baud: int = 115200
    interval: float = 1.0
    include_processes: bool = False
    net_checks: bool = False
    deep: bool = False
    inventory_period: float = 300.0
    diagnostic_period: float = 900.0
    watch: bool = False
    quiet: bool = False


@dataclass
class _Job:
    kind: str
    session: _ScanState


@dataclass
class _ScanState:
    counter: int = 0
    pending: set[str] = field(default_factory=set)
    last: dict[str, float] = field(default_factory=dict)
    lock: threading.Lock = field(default_factory=threading.Lock)
    outbox: queue.Queue[dict[str, Any]] = field(default_factory=lambda: queue.Queue(maxsize=400))
    fingerprint: dict[str, set[str]] = field(default_factory=dict)


def candidate_ports() -> list[Any]:
    """Ports that plausibly are a dev board, best first."""
    scored: list[tuple[int, Any]] = []
    try:
        ports = list(list_ports.comports())
    except (OSError, RuntimeError):
        return []
    for port in ports:
        name = (port.device or "").lower()
        description = (port.description or "").lower()
        if any(bad in name or bad in description for bad in _PORT_DENY):
            continue
        score = 0
        if port.vid in KNOWN_VIDS:
            score += 10
        if "usb" in description or "usb" in name:
            score += 3
        if any(chip in description for chip in ("ch340", "ch910", "cp210", "ftdi", "silicon labs", "esp32")):
            score += 5
        if score:
            scored.append((score, port))
    scored.sort(key=lambda row: row[0], reverse=True)
    return [port for _score, port in scored]


def describe_ports() -> list[str]:
    try:
        ports = list(list_ports.comports())
    except (OSError, RuntimeError):
        return []
    preferred = {port.device for port in candidate_ports()[:1]}
    plausible = {port.device for port in candidate_ports()}
    lines: list[str] = []
    for port in ports:
        tag = ""
        if port.device in preferred:
            tag = "  <- best guess"
        elif port.device in plausible:
            tag = "  (possible)"
        vid_pid = ""
        if port.vid and port.pid:
            vid_pid = f" [{port.vid:04x}:{port.pid:04x}]"
        lines.append(f"{port.device:22} {clean(port.description, 40) or 'unknown'}{vid_pid}{tag}")
    return lines


def open_port(name: str | None, baud: int) -> serial.Serial:
    if name and name.lower() != "auto":
        return serial.Serial(name, baudrate=baud, timeout=0, write_timeout=3)
    choices = candidate_ports()
    if not choices:
        raise RuntimeError("No USB serial device found. Plug in the CYD, or pass --port.")
    strong = [port for port in choices if port.vid in KNOWN_VIDS]
    if len(strong) > 1:
        names = ", ".join(port.device for port in strong)
        raise RuntimeError(f"Several dev boards are attached ({names}). Pass --port to choose one.")
    chosen = strong[0] if strong else choices[0]
    if not strong and len(choices) > 1:
        names = ", ".join(port.device for port in choices)
        raise RuntimeError(f"Cannot safely choose a port (candidates: {names}). Pass --port.")
    return serial.Serial(chosen.device, baudrate=baud, timeout=0, write_timeout=3)


def active_addresses() -> list[str]:
    """Bounded list of local addresses; useful for a headless-system handoff."""
    import psutil

    result: list[str] = []
    try:
        interfaces = psutil.net_if_addrs()
    except (OSError, RuntimeError):
        return result
    for _name, entries in interfaces.items():
        for entry in entries:
            family = getattr(entry.family, "name", str(entry.family))
            if family not in {"AF_INET", "AF_INET6"}:
                continue
            address = entry.address.split("%", 1)[0]
            if address.startswith(("127.", "::1", "fe80")):
                continue
            if address not in result:
                result.append(address)
    return result[:8]


class Agent:
    """Owns the serial port, the sampler, and the background scan worker."""

    def __init__(self, settings: Settings, log: Callable[[str], None] | None = None) -> None:
        self.settings = settings
        self.log = log or (lambda message: print(message, file=sys.stderr))
        self.collector = Collector(settings.include_processes)
        self.options = diagnostics.Options(net_checks=settings.net_checks, deep=settings.deep)
        self._jobs: queue.Queue[_Job] = queue.Queue()
        self._stop = threading.Event()
        self._scan = _ScanState()
        self._worker: threading.Thread | None = None
        self._rx = bytearray()

    # -- worker ------------------------------------------------------------

    def _start_worker(self) -> None:
        if self._worker and self._worker.is_alive():
            return
        self._worker = threading.Thread(target=self._worker_loop, name="inspector-scan", daemon=True)
        self._worker.start()

    def _request_scan(self, kind: str, *, due_before: float | None = None) -> None:
        session = self._scan
        with session.lock:
            if due_before is not None and session.last.get(kind, float("inf")) > due_before:
                return
            if kind not in session.pending:
                session.pending.add(kind)
                self._jobs.put(_Job(kind, session))

    def _worker_loop(self) -> None:
        while not self._stop.is_set():
            try:
                job = self._jobs.get(timeout=0.5)
            except queue.Empty:
                continue
            try:
                if job.session is not self._scan:
                    continue
                if job.kind == "inventory":
                    self._run_inventory(job.session)
                elif job.kind == "diagnostic":
                    self._run_diagnostic(job.session)
            except Exception as exc:  # noqa: BLE001 - a scan must not kill the agent
                self.log(f"scan '{job.kind}' failed: {type(exc).__name__}: {exc}")
            finally:
                with job.session.lock:
                    job.session.last[job.kind] = time.monotonic()
                    job.session.pending.discard(job.kind)
                self._jobs.task_done()

    def _emit(self, session: _ScanState, record: dict[str, Any]) -> None:
        try:
            protocol.validate(record)
        except ValueError as exc:
            self.log(f"dropping malformed record: {exc}")
            return
        try:
            session.outbox.put_nowait(record)
        except queue.Full:
            # The CYD is not draining (unplugged mid-scan). Drop the oldest.
            try:
                session.outbox.get_nowait()
                session.outbox.put_nowait(record)
            except (queue.Empty, queue.Full):
                pass

    def _run_inventory(self, session: _ScanState) -> None:
        session.counter += 1
        scan = session.counter
        collected = inventory.collect_all(refresh=True)
        counts = {group: len(entry["items"]) for group, entry in collected.items() if entry["items"]}
        self._emit(session, protocol.inventory_summary(scan, counts, inventory.total_devices(collected)))
        changes = self._diff_inventory(session, collected)
        for group in inventory.GROUPS:
            entry = collected.get(group) or {"items": [], "overflow": 0}
            if not entry["items"]:
                continue
            for page in protocol.inventory_pages(scan, group, entry["items"], entry["overflow"]):
                self._emit(session, page)
        for change in changes[:12]:
            self._emit(session, change)

    def _diff_inventory(self, session: _ScanState, collected: dict[str, Any]) -> list[dict[str, Any]]:
        """Report hotplug events so the CYD can announce what just appeared."""
        events: list[dict[str, Any]] = []
        fresh: dict[str, set[str]] = {
            group: {row["name"] for row in entry["items"]}
            for group, entry in collected.items()
        }
        if session.fingerprint:
            for group, names in fresh.items():
                previous = session.fingerprint.get(group, set())
                for name in sorted(names - previous):
                    events.append({"v": protocol.PROTOCOL_VERSION, "type": "event", "kind": "attach",
                                   "group": group, "name": name, "ts": utc_now()})
                for name in sorted(previous - names):
                    events.append({"v": protocol.PROTOCOL_VERSION, "type": "event", "kind": "detach",
                                   "group": group, "name": name, "ts": utc_now()})
        session.fingerprint = fresh
        return events

    def _run_diagnostic(self, session: _ScanState) -> None:
        session.counter += 1
        results = diagnostics.run_all(self.options)
        summary = diagnostics.summarise(results)
        for page in protocol.diagnostic_pages(session.counter, results, summary):
            self._emit(session, page)

    # -- serial ------------------------------------------------------------

    def _send(self, port: serial.Serial, record: dict[str, Any]) -> None:
        port.write((protocol.encode(record) + "\n").encode("utf-8"))

    def _send_hello(self, port: serial.Serial) -> None:
        self._send(port, protocol.hello(
            identity.host_info(AGENT_VERSION), active_addresses(), CAPABILITIES))

    def _read_commands(self, port: serial.Serial) -> list[dict[str, Any]]:
        """Non-blocking read of whole lines the CYD has sent us."""
        try:
            waiting = port.in_waiting
            if waiting:
                self._rx.extend(port.read(waiting))
        except (OSError, serial.SerialException):
            raise
        commands: list[dict[str, Any]] = []
        while b"\n" in self._rx:
            raw, _, rest = bytes(self._rx).partition(b"\n")
            self._rx = bytearray(rest)
            text = raw.decode("utf-8", "replace").strip()
            if not text or not text.startswith("{"):
                continue
            try:
                parsed = json.loads(text)
            except ValueError:
                continue
            if isinstance(parsed, dict) and parsed.get("cmd"):
                commands.append(parsed)
        if len(self._rx) > 4096:  # a device spewing noise must not grow the buffer
            self._rx.clear()
        return commands

    def _handle_command(self, port: serial.Serial, message: dict[str, Any]) -> None:
        name = str(message.get("cmd"))
        if name == "hello":
            self._send_hello(port)
            self._send(port, protocol.ack(name))
            return
        if name == "inventory":
            self._request_scan("inventory")
        elif name == "diagnose":
            self._request_scan("diagnostic")
        elif name == "sample_interval":
            try:
                seconds = float(message.get("seconds", self.settings.interval))
            except (TypeError, ValueError):
                self._send(port, protocol.ack(name, False, "bad interval"))
                return
            self.settings.interval = min(60.0, max(0.25, seconds))
        elif name == "processes":
            self.settings.include_processes = bool(message.get("on", True))
            self.collector.include_processes = self.settings.include_processes
        elif name == "ping":
            pass
        else:
            self._send(port, protocol.ack(name, False, "unknown command"))
            return
        self._send(port, protocol.ack(name))

    # -- main loop ---------------------------------------------------------

    def stream_once(self) -> int:
        self._start_worker()
        with open_port(self.settings.port, self.settings.baud) as port:
            if not self.settings.quiet:
                self.log(f"System Inspector {AGENT_VERSION}: connected to {port.port} at {self.settings.baud} baud.")
            # The CYD resets when the port opens; give its boot screen a moment
            # so the hello is not lost in the bootloader banner.
            time.sleep(0.4)
            # In-flight scans retain their old outbox. Never mix pages or
            # partial commands from a previous connection with this one.
            self._scan = _ScanState()
            self._rx.clear()
            port.reset_input_buffer()
            self._send_hello(port)
            self._request_scan("inventory")
            self._request_scan("diagnostic")
            next_sample = time.monotonic()
            while not self._stop.is_set():
                now = time.monotonic()
                for message in self._read_commands(port):
                    self._handle_command(port, message)
                if now >= next_sample:
                    payload = self.collector.snapshot()
                    processes = self.collector.top_processes() if self.settings.include_processes else None
                    self._send(port, protocol.snapshot(utc_now(), payload, processes))
                    next_sample = now + self.settings.interval
                self._drain(port, budget=3)
                self._schedule_periodic(now)
                sleep_for = min(0.1, max(0.0, next_sample - time.monotonic()))
                time.sleep(sleep_for)
        return 0

    def _drain(self, port: serial.Serial, budget: int) -> None:
        """Push at most `budget` queued scan pages per tick.

        At 115200 baud a 900-byte line takes about 78 ms, so three per 100 ms
        tick keeps the link busy without ever delaying the next snapshot.
        """
        for _ in range(budget):
            try:
                record = self._scan.outbox.get_nowait()
            except queue.Empty:
                return
            self._send(port, record)

    def _schedule_periodic(self, now: float) -> None:
        for kind, period in (("inventory", self.settings.inventory_period),
                             ("diagnostic", self.settings.diagnostic_period)):
            if period > 0:
                self._request_scan(kind, due_before=now - period)

    def run(self) -> int:
        """Run once, or reconnect forever when --watch is set."""
        while not self._stop.is_set():
            try:
                return self.stream_once()
            except (serial.SerialException, OSError, RuntimeError) as exc:
                if not self.settings.watch:
                    raise
                self.log(f"System Inspector: waiting for CYD ({exc})")
                self._stop.wait(3)
        return 0

    def stop(self) -> None:
        self._stop.set()


def all_records(settings: Settings) -> list[dict[str, Any]]:
    """Every record the agent would send, built offline for tests and reports."""
    collected = inventory.collect_all(refresh=True)
    results = diagnostics.run_all(diagnostics.Options(settings.net_checks, settings.deep))
    collector = Collector(settings.include_processes)
    time.sleep(0.3)  # let the rate counters accumulate one real interval
    records: list[dict[str, Any]] = [
        protocol.hello(identity.host_info(AGENT_VERSION), active_addresses(), CAPABILITIES),
        protocol.snapshot(utc_now(), collector.snapshot(),
                          collector.top_processes() if settings.include_processes else None),
        protocol.inventory_summary(1, {group: len(entry["items"]) for group, entry in collected.items()},
                                   inventory.total_devices(collected)),
    ]
    for group in inventory.GROUPS:
        entry = collected.get(group) or {"items": [], "overflow": 0}
        if entry["items"]:
            records.extend(protocol.inventory_pages(1, group, entry["items"], entry["overflow"]))
    records.extend(protocol.diagnostic_pages(2, results, diagnostics.summarise(results)))
    return records
