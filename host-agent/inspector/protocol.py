"""Record construction and paging for the NDJSON serial protocol (v2).

The ESP32 parses one line at a time into a fixed heap budget, so a 40-device
inventory cannot travel as a single record. Everything long is therefore paged:
each page is an independently valid JSON line that names its scan, its index
and the total page count, so the firmware can rebuild the set and detect a
scan that was interrupted by a reconnect.

`MAX_LINE_BYTES` is the contract. Keep it comfortably under the firmware's
input buffer so a future field cannot overflow it.
"""
from __future__ import annotations

import json
from typing import Any, Iterable, Iterator

PROTOCOL_VERSION = 2
MAX_LINE_BYTES = 900

# Keys dropped before transmission: useful in the terminal report, far too
# long for a 320x240 screen and a 115200 baud link.
_SERIAL_STRIP = ("evidence",)


def encode(record: dict[str, Any]) -> str:
    """Compact single-line JSON. Non-finite floats become null, not NaN."""
    return json.dumps(record, separators=(",", ":"), allow_nan=False, default=str)


def line_size(record: dict[str, Any]) -> int:
    return len(encode(record).encode("utf-8")) + 1  # + newline


def hello(host: dict[str, Any], addresses: list[str], capabilities: list[str]) -> dict[str, Any]:
    return {
        "v": PROTOCOL_VERSION,
        "type": "hello",
        "host": host,
        "network": {"addresses": addresses[:8]},
        "caps": capabilities,
    }


def snapshot(timestamp: str, payload: dict[str, Any], processes: list[dict[str, Any]] | None = None) -> dict[str, Any]:
    record: dict[str, Any] = {
        "v": PROTOCOL_VERSION,
        "type": "snapshot",
        "ts": timestamp,
        "metrics": payload.get("metrics", {}),
        "health": payload.get("health", []),
    }
    if processes:
        record["processes"] = processes
    return record


def _strip(row: dict[str, Any], keys: Iterable[str] = _SERIAL_STRIP) -> dict[str, Any]:
    return {key: value for key, value in row.items() if key not in keys}


def _page_items(
    items: list[dict[str, Any]],
    envelope: dict[str, Any],
    budget: int = MAX_LINE_BYTES,
) -> list[list[dict[str, Any]]]:
    """Split `items` into the fewest pages that each fit inside `budget`.

    The envelope is measured with a worst-case page count so growing the
    `pages` field from 9 to 10 can never push a page over the limit.
    """
    probe = dict(envelope)
    probe["page"] = 99
    probe["pages"] = 99
    probe["items"] = []
    overhead = line_size(probe)
    pages: list[list[dict[str, Any]]] = []
    current: list[dict[str, Any]] = []
    used = overhead
    for item in items:
        # +1 for the comma that joins this item to the previous one.
        cost = len(encode(item).encode("utf-8")) + 1
        if current and used + cost > budget:
            pages.append(current)
            current = []
            used = overhead
        current.append(item)
        used += cost
    if current or not pages:
        pages.append(current)
    return pages


def inventory_pages(
    scan: int,
    group: str,
    items: list[dict[str, Any]],
    overflow: int = 0,
    budget: int = MAX_LINE_BYTES,
) -> Iterator[dict[str, Any]]:
    envelope = {
        "v": PROTOCOL_VERSION,
        "type": "inventory",
        "scan": scan,
        "group": group,
        "total": len(items),
        "overflow": overflow,
    }
    pages = _page_items([_strip(item) for item in items], envelope, budget)
    for index, page in enumerate(pages):
        record = dict(envelope)
        record["page"] = index
        record["pages"] = len(pages)
        record["items"] = page
        yield record


def diagnostic_pages(
    scan: int,
    checks: list[dict[str, Any]],
    summary: dict[str, Any],
    budget: int = MAX_LINE_BYTES,
) -> Iterator[dict[str, Any]]:
    envelope = {
        "v": PROTOCOL_VERSION,
        "type": "diagnostic",
        "scan": scan,
        "total": len(checks),
        "summary": summary,
    }
    pages = _page_items([_strip(row) for row in checks], envelope, budget)
    for index, page in enumerate(pages):
        record = dict(envelope)
        record["page"] = index
        record["pages"] = len(pages)
        record["checks"] = page
        yield record


def inventory_summary(scan: int, counts: dict[str, int], devices: int) -> dict[str, Any]:
    """A short record the CYD can show before the per-group pages arrive."""
    return {
        "v": PROTOCOL_VERSION,
        "type": "inventory_summary",
        "scan": scan,
        "devices": devices,
        "groups": counts,
    }


def ack(command: str, ok: bool = True, note: str = "") -> dict[str, Any]:
    record: dict[str, Any] = {"v": PROTOCOL_VERSION, "type": "ack", "cmd": command, "ok": ok}
    if note:
        record["note"] = note[:80]
    return record


def validate(record: dict[str, Any], budget: int = MAX_LINE_BYTES) -> None:
    """Raise ValueError when a record would break the firmware's contract."""
    size = line_size(record)
    if size > budget:
        raise ValueError(f"record type={record.get('type')} is {size} bytes, over the {budget} byte limit")
    if "type" not in record:
        raise ValueError("record has no type")
    if record.get("v") != PROTOCOL_VERSION:
        raise ValueError(f"record has version {record.get('v')}, expected {PROTOCOL_VERSION}")
