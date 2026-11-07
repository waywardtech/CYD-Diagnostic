"""Collector tests: these run against the real machine running the suite.

They assert the *shape* of what every collector produces, never specific
hardware, so they pass on a Raspberry Pi, a MacBook and a Windows desktop
alike. A collector that raises, returns a malformed row, or overruns the
display's field widths is a bug these tests catch.
"""
from __future__ import annotations

from inspector import diagnostics, identity, inventory, link, metrics, protocol, util

VALID_DEVICE_STATUS = {"ok", "warn", "error", "off", ""}
VALID_CHECK_STATUS = {diagnostics.PASS, diagnostics.WARN, diagnostics.FAIL,
                      diagnostics.INFO, diagnostics.SKIP}


# --------------------------------------------------------------------- util

def test_clean_collapses_whitespace_and_truncates():
    assert util.clean("  Dell   Inc.\n ") == "Dell Inc."
    assert len(util.clean("x" * 200, 40)) == 40
    assert util.clean(None) == ""


def test_clean_drops_vendor_placeholder_strings():
    # SMBIOS fields are routinely left at the factory default.
    for junk in ("To Be Filled By O.E.M.", "Default string", "System Product Name", "None"):
        assert util.clean(junk) == ""


def test_human_bytes_and_seconds():
    assert util.human_bytes(0) == "0B"
    assert util.human_bytes(1536) == "1.5K"
    assert util.human_bytes(None) == "-"
    assert util.human_seconds(90) == "1m"
    assert util.human_seconds(3700) == "1h 1m"
    assert util.human_seconds(200000) == "2d 7h"


def test_parse_json_rows_accepts_object_array_and_junk():
    assert util.parse_json_rows('{"a":1}') == [{"a": 1}]
    assert util.parse_json_rows('[{"a":1},{"b":2}]') == [{"a": 1}, {"b": 2}]
    assert util.parse_json_rows("") == []
    assert util.parse_json_rows("not json") == []
    assert util.parse_json_rows("[1,2,3]") == []


def test_command_never_raises_on_a_missing_binary():
    assert util.command("definitely-not-a-real-binary-xyz") == ""
    assert util.command() == ""


# ----------------------------------------------------------------- identity

def test_host_info_has_every_required_field():
    host = identity.host_info("test")
    for field in ("id", "name", "os", "platform", "arch", "model"):
        assert host.get(field), f"host.{field} must not be empty"
    assert len(host["id"]) == 16
    assert host["agent"] == "test"
    assert isinstance(host["privileged"], bool)


def test_host_id_is_stable_across_calls():
    assert identity.stable_host_id() == identity.stable_host_id()


def test_uptime_is_sane():
    assert 0 <= identity.uptime_seconds() < 60 * 60 * 24 * 365 * 30


# ---------------------------------------------------------------- inventory

def test_every_group_returns_well_formed_rows():
    for group in inventory.GROUPS:
        items, overflow = inventory.collect_group(group)
        assert overflow >= 0
        assert len(items) <= inventory.GROUP_LIMIT
        for item in items:
            assert set(item) == {"name", "detail", "status"}, f"{group}: unexpected keys {set(item)}"
            assert item["name"], f"{group}: row with an empty name"
            assert len(item["name"]) <= 40, f"{group}: name too long for the panel"
            assert len(item["detail"]) <= 40, f"{group}: detail too long for the panel"
            assert item["status"] in VALID_DEVICE_STATUS, f"{group}: bad status {item['status']!r}"


def test_unknown_group_is_empty_not_an_error():
    assert inventory.collect_group("no-such-group") == ([], 0)


def test_collect_all_covers_every_declared_group(collected):
    assert set(collected) == set(inventory.GROUPS)
    assert inventory.total_devices(collected) >= 1
    assert all(group in inventory.GROUP_TITLES for group in inventory.GROUPS)


def test_the_host_finds_at_least_its_own_cpu_and_a_filesystem():
    compute, _ = inventory.collect_group("compute")
    volumes, _ = inventory.collect_group("volumes")
    assert compute, "a host must be able to describe its own processor"
    assert volumes, "a host must have at least one readable filesystem"


def _edid_blob(model_name: bytes) -> bytes:
    blob = bytearray(128)
    blob[0:8] = b"\x00\xff\xff\xff\xff\xff\xff\x00"
    blob[8], blob[9] = 0x10, 0xAC            # "DEL" in PnP five-bit encoding
    blob[54:58] = b"\x00\x00\x00\xfc"        # a model-name descriptor follows
    blob[59:59 + len(model_name)] = model_name
    return bytes(blob)


def test_edid_parser_rejects_junk():
    assert inventory._edid_monitor_name(b"") == ("", "")
    assert inventory._edid_monitor_name(b"\x00" * 128) == ("", "")
    assert inventory._edid_monitor_name(b"\x00" * 60) == ("", "")


def test_edid_parser_reads_the_model_name_descriptor():
    name, _mode = inventory._edid_monitor_name(_edid_blob(b"U2412M\n       "))
    assert name == "U2412M"


def test_edid_parser_falls_back_to_the_manufacturer_code():
    # A name descriptor that is present but blank must not mask the vendor id.
    name, _mode = inventory._edid_monitor_name(_edid_blob(b"\x00" * 13))
    assert name == "DEL"


# ------------------------------------------------------------------ metrics

def test_snapshot_shape_and_required_metrics():
    collector = metrics.Collector()
    payload = collector.snapshot()
    assert set(payload) == {"metrics", "health"}
    values = payload["metrics"]
    for field in ("cpu_pct", "mem_pct", "disk_pct", "net_rx_bps", "net_tx_bps", "cpu_temp_c"):
        assert field in values, f"snapshot is missing {field}"
    assert isinstance(payload["health"], list)
    assert len(payload["health"]) <= 4


def test_rates_are_never_negative_across_two_samples():
    collector = metrics.Collector()
    collector.snapshot()
    values = collector.snapshot()["metrics"]
    for field in ("net_rx_bps", "net_tx_bps", "disk_read_bps", "disk_write_bps"):
        rate = values[field]
        assert rate is None or rate >= 0, f"{field} went negative"


def test_snapshot_is_json_serialisable_without_nan():
    collector = metrics.Collector()
    record = protocol.snapshot("2026-01-01T00:00:00Z", collector.snapshot())
    protocol.encode(record)  # raises on NaN/Infinity


def test_process_summary_reports_named_processes():
    collector = metrics.Collector(include_processes=True)
    rows = collector.top_processes()
    assert rows, "the host must have at least one visible process"
    assert len(rows) <= 5
    for row in rows:
        assert set(row) == {"pid", "name", "cpu_pct"}
        assert row["name"]
        assert row["cpu_pct"] >= 0


# -------------------------------------------------------------- diagnostics

def test_every_check_returns_a_valid_record(sweep):
    results = sweep
    assert len(results) >= 20, "the diagnostic sweep lost checks"
    seen: set[str] = set()
    for row in results:
        assert set(row) == {"id", "group", "title", "status", "detail", "evidence"}
        assert row["status"] in VALID_CHECK_STATUS
        assert row["group"] in diagnostics.GROUP_ORDER
        assert row["title"] and len(row["title"]) <= 34
        assert len(row["detail"]) <= 48
        assert row["id"] not in seen, f"duplicate check id {row['id']}"
        seen.add(row["id"])


def test_no_check_raised_an_exception(sweep):
    broken = [row for row in sweep if row["id"].startswith("error.")]
    assert not broken, f"checks raised: {[(row['id'], row['evidence']) for row in broken]}"


def test_network_checks_are_opt_in(sweep_by_id):
    default = sweep_by_id
    assert default["net.dns"]["status"] == diagnostics.SKIP
    assert "--net-checks" in default["net.dns"]["detail"]


def test_slow_update_check_is_opt_in(sweep_by_id):
    default = sweep_by_id
    assert default["os.updates"]["status"] == diagnostics.SKIP


def test_summarise_arithmetic():
    rows = [
        {"status": diagnostics.PASS}, {"status": diagnostics.PASS},
        {"status": diagnostics.WARN}, {"status": diagnostics.FAIL},
        {"status": diagnostics.INFO}, {"status": diagnostics.SKIP},
    ]
    summary = diagnostics.summarise(rows)
    assert summary["pass"] == 2 and summary["warn"] == 1 and summary["fail"] == 1
    assert summary["total"] == 6
    assert summary["verdict"] == "fail"
    # score counts graded checks only: (2 + 0.5) / 4 = 62.5, rounded to even
    assert summary["score"] == 62


def test_summarise_verdict_ladder():
    assert diagnostics.summarise([{"status": diagnostics.PASS}])["verdict"] == "pass"
    assert diagnostics.summarise([{"status": diagnostics.WARN}])["verdict"] == "warn"
    assert diagnostics.summarise([{"status": diagnostics.FAIL},
                                  {"status": diagnostics.PASS}])["verdict"] == "fail"
    assert diagnostics.summarise([])["verdict"] == "pass"
    assert diagnostics.summarise([])["score"] == 0


def test_check_builder_truncates_to_display_widths():
    row = diagnostics.check("a.b", "cpu", "T" * 90, diagnostics.PASS, "d" * 90, "e" * 900)
    assert len(row["title"]) == 34
    assert len(row["detail"]) == 48
    assert len(row["evidence"]) == 400


# --------------------------------------------------------------------- link

def test_port_description_never_raises():
    assert isinstance(link.describe_ports(), list)


def test_candidate_ports_excludes_virtual_bluetooth_ports():
    for port in link.candidate_ports():
        assert "bluetooth" not in (port.device or "").lower()


def test_all_records_fit_the_line_budget_end_to_end(records):
    """The real integration test: a real host, paged, every line legal."""
    kinds = {record["type"] for record in records}
    assert {"hello", "snapshot", "inventory_summary", "inventory", "diagnostic"} <= kinds
    for record in records:
        protocol.validate(record)
