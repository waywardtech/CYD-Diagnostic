"""Fail-soft helpers shared by every collector.

Nothing in this module may raise. A probe that cannot answer returns an empty
value so the caller can degrade to "unavailable" instead of killing the stream.
Every external command is time-bounded; the agent is expected to run
unattended as a service and must never block the 1 Hz telemetry loop.
"""
from __future__ import annotations

import json
import platform
import re
import shutil
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Iterable, Sequence

IS_WINDOWS = platform.system() == "Windows"
IS_DARWIN = platform.system() == "Darwin"
IS_LINUX = platform.system() == "Linux"

# Commands that enumerate hardware can be slow on a cold cache (lsusb on a
# busy Pi, system_profiler on macOS, CIM on Windows). These run on a worker
# thread, so a generous ceiling is safe, but it must exist.
DEFAULT_TIMEOUT = 12.0

_NO_WINDOW = 0
if IS_WINDOWS:  # pragma: no cover - platform specific
    _NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0x08000000)


def utc_now() -> str:
    """RFC3339 UTC second-resolution stamp, stable across Python versions."""
    return datetime.now(timezone.utc).replace(microsecond=0).isoformat().replace("+00:00", "Z")


def have(executable: str) -> bool:
    return shutil.which(executable) is not None


def command(*args: str, timeout: float = DEFAULT_TIMEOUT, want_stderr: bool = False) -> str:
    """Best-effort command output. Returns "" for any failure at all."""
    if not args:
        return ""
    try:
        completed = subprocess.run(
            list(args),
            capture_output=True,
            text=True,
            errors="replace",
            timeout=timeout,
            creationflags=_NO_WINDOW,
        )
    except (OSError, subprocess.SubprocessError, ValueError):
        return ""
    out = (completed.stdout or "").strip()
    if not out and want_stderr:
        out = (completed.stderr or "").strip()
    return out


def command_status(*args: str, timeout: float = DEFAULT_TIMEOUT) -> tuple[int, str]:
    """Exit status plus merged output, for checks where failure is the signal."""
    if not args:
        return (-1, "")
    try:
        completed = subprocess.run(
            list(args),
            capture_output=True,
            text=True,
            errors="replace",
            timeout=timeout,
            creationflags=_NO_WINDOW,
        )
    except (OSError, subprocess.SubprocessError, ValueError):
        return (-1, "")
    merged = ((completed.stdout or "") + (completed.stderr or "")).strip()
    return (completed.returncode, merged)


def powershell(script: str, timeout: float = DEFAULT_TIMEOUT) -> str:
    """Run a PowerShell snippet non-interactively. Windows only."""
    if not IS_WINDOWS:
        return ""
    return command(
        "powershell",
        "-NoProfile",
        "-NonInteractive",
        "-ExecutionPolicy",
        "Bypass",
        "-Command",
        script,
        timeout=timeout,
    )


def powershell_json(script: str, timeout: float = DEFAULT_TIMEOUT) -> list[dict[str, Any]]:
    """Run PowerShell and normalise `ConvertTo-Json` output to a list of dicts.

    PowerShell emits a bare object (not an array) for a single result, and
    nothing at all for an empty result, so both shapes are flattened here.
    """
    raw = powershell(script + " | ConvertTo-Json -Compress -Depth 4", timeout=timeout)
    return parse_json_rows(raw)


def parse_json_rows(raw: str) -> list[dict[str, Any]]:
    if not raw:
        return []
    try:
        parsed = json.loads(raw)
    except (ValueError, TypeError):
        return []
    if isinstance(parsed, dict):
        return [parsed]
    if isinstance(parsed, list):
        return [row for row in parsed if isinstance(row, dict)]
    return []


def read_text(path: str | Path) -> str:
    try:
        return Path(path).read_text(encoding="utf-8", errors="replace").strip("\x00 \t\r\n")
    except (OSError, UnicodeError, ValueError):
        return ""


def read_first(paths: Iterable[str | Path]) -> str:
    for candidate in paths:
        value = read_text(candidate)
        if value:
            return value
    return ""


def read_int(path: str | Path) -> int | None:
    value = read_text(path)
    try:
        return int(value.strip())
    except (TypeError, ValueError):
        return None


def list_dir(path: str | Path) -> list[Path]:
    try:
        return sorted(Path(path).iterdir())
    except OSError:
        return []


def clean(value: Any, limit: int = 64) -> str:
    """Trim a vendor string to something a 320x240 panel can actually show."""
    if value is None:
        return ""
    text = str(value)
    text = text.replace("\x00", " ")
    text = re.sub(r"\s+", " ", text).strip()
    # Vendor padding like "WDC      " or "To Be Filled By O.E.M."
    if text.lower() in {
        "to be filled by o.e.m.",
        "to be filled by o.e.m",
        "default string",
        "system manufacturer",
        "system product name",
        "none",
        "n/a",
        "unknown",
        "not specified",
        "not available",
        "0",
    }:
        return ""
    return text[:limit]


def human_bytes(value: Any) -> str:
    try:
        size = float(value)
    except (TypeError, ValueError):
        return "-"
    if size < 0:
        return "-"
    for unit in ("B", "K", "M", "G", "T", "P"):
        if size < 1024 or unit == "P":
            precision = 0 if (unit == "B" or size >= 100) else 1
            return f"{size:.{precision}f}{unit}"
        size /= 1024.0
    return "-"


def human_seconds(value: Any) -> str:
    try:
        total = int(value)
    except (TypeError, ValueError):
        return "-"
    if total < 0:
        return "-"
    days, rest = divmod(total, 86400)
    hours, rest = divmod(rest, 3600)
    minutes = rest // 60
    if days:
        return f"{days}d {hours}h"
    if hours:
        return f"{hours}h {minutes}m"
    return f"{minutes}m"


def first_line(text: str) -> str:
    for line in text.splitlines():
        line = line.strip()
        if line:
            return line
    return ""


def dedupe(rows: Sequence[Any]) -> list[Any]:
    seen: set[str] = set()
    out: list[Any] = []
    for row in rows:
        key = json.dumps(row, sort_keys=True, default=str)
        if key not in seen:
            seen.add(key)
            out.append(row)
    return out


def truthy(value: Any) -> bool:
    if isinstance(value, bool):
        return value
    return str(value).strip().lower() in {"1", "true", "yes", "on", "enabled", "active"}


def python_report_header() -> str:
    return f"python {sys.version.split()[0]} on {platform.platform()}"
