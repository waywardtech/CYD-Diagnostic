"""The protocol is a contract with the firmware, so it gets the strictest tests."""
from __future__ import annotations

import json
import math

import pytest

from inspector import protocol


def _items(count: int, text: str = "device") -> list[dict[str, str]]:
    return [{"name": f"{text}-{index:02d}", "detail": "x" * 20, "status": "ok"} for index in range(count)]


def test_encode_is_single_line_and_compact():
    encoded = protocol.encode({"type": "snapshot", "metrics": {"cpu_pct": 1.5}})
    assert "\n" not in encoded
    assert ", " not in encoded
    assert json.loads(encoded)["metrics"]["cpu_pct"] == 1.5


def test_encode_refuses_non_finite_numbers():
    # ArduinoJson cannot parse bare NaN/Infinity, so these must never ship.
    for value in (math.nan, math.inf, -math.inf):
        with pytest.raises(ValueError):
            protocol.encode({"type": "snapshot", "metrics": {"cpu_pct": value}})


def test_every_inventory_page_fits_the_line_budget():
    pages = list(protocol.inventory_pages(7, "usb", _items(60)))
    assert pages, "paging must always produce at least one page"
    for page in pages:
        assert protocol.line_size(page) <= protocol.MAX_LINE_BYTES


def test_inventory_pages_preserve_every_item_in_order():
    items = _items(45)
    pages = list(protocol.inventory_pages(1, "usb", items))
    rebuilt = [item for page in pages for item in page["items"]]
    assert rebuilt == items


def test_inventory_page_metadata_is_consistent():
    pages = list(protocol.inventory_pages(3, "network", _items(30), overflow=4))
    total_pages = len(pages)
    for index, page in enumerate(pages):
        assert page["page"] == index
        assert page["pages"] == total_pages
        assert page["scan"] == 3
        assert page["group"] == "network"
        assert page["total"] == 30
        assert page["overflow"] == 4
        assert page["v"] == protocol.PROTOCOL_VERSION


def test_empty_group_still_yields_one_page():
    pages = list(protocol.inventory_pages(1, "bus", []))
    assert len(pages) == 1
    assert pages[0]["items"] == []
    assert pages[0]["total"] == 0


def test_a_single_oversized_item_lands_on_its_own_page():
    # The pager cannot split one item; it must not silently drop it either.
    items = [{"name": "a" * 40, "detail": "b" * 40, "status": "ok"}, {"name": "small", "detail": "", "status": "ok"}]
    pages = list(protocol.inventory_pages(1, "usb", items, budget=200))
    rebuilt = [item for page in pages for item in page["items"]]
    assert rebuilt == items


def test_diagnostic_pages_strip_evidence_but_keep_detail():
    checks = [{"id": "x.y", "group": "cpu", "title": "T", "status": "pass",
               "detail": "short", "evidence": "a very long explanation " * 5}]
    pages = list(protocol.diagnostic_pages(2, checks, {"verdict": "pass", "score": 100}))
    assert len(pages) == 1
    shipped = pages[0]["checks"][0]
    assert "evidence" not in shipped
    assert shipped["detail"] == "short"
    assert pages[0]["summary"]["score"] == 100


def test_diagnostic_pages_fit_the_budget_with_many_checks():
    checks = [{"id": f"grp.check{index}", "group": "system", "title": "A fairly long check title here",
               "status": "warn", "detail": "d" * 48, "evidence": "e" * 300} for index in range(40)]
    pages = list(protocol.diagnostic_pages(5, checks, {"verdict": "warn", "score": 50, "pass": 1}))
    rebuilt = [row for page in pages for row in page["checks"]]
    assert len(rebuilt) == 40
    for page in pages:
        assert protocol.line_size(page) <= protocol.MAX_LINE_BYTES


def test_validate_rejects_oversize_and_wrong_version():
    with pytest.raises(ValueError):
        protocol.validate({"v": protocol.PROTOCOL_VERSION, "type": "x", "blob": "y" * 2000})
    with pytest.raises(ValueError):
        protocol.validate({"v": 1, "type": "snapshot"})
    with pytest.raises(ValueError):
        protocol.validate({"v": protocol.PROTOCOL_VERSION})


def test_hello_and_snapshot_shapes():
    hello = protocol.hello({"id": "abc", "name": "host"}, ["192.168.1.2"], ["snapshot"])
    assert hello["type"] == "hello"
    assert hello["network"]["addresses"] == ["192.168.1.2"]
    snapshot = protocol.snapshot("2026-01-01T00:00:00Z", {"metrics": {"cpu_pct": 2}, "health": ["hot"]})
    assert snapshot["type"] == "snapshot"
    assert snapshot["health"] == ["hot"]
    assert "processes" not in snapshot


def test_hello_caps_address_list():
    hello = protocol.hello({}, [f"10.0.0.{index}" for index in range(20)], [])
    assert len(hello["network"]["addresses"]) == 8


def test_ack_shape():
    assert protocol.ack("inventory") == {"v": protocol.PROTOCOL_VERSION, "type": "ack",
                                         "cmd": "inventory", "ok": True}
    assert protocol.ack("nope", False, "unknown command")["note"] == "unknown command"
