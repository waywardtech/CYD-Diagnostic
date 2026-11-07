"""Command line: stream to a CYD, or print/export the same data locally.

The report and export modes exist so the whole collector can be exercised
without any hardware attached, which is also how the test suite runs it.
"""
from __future__ import annotations

import argparse
import json
import os
import sys
from typing import Any, TextIO

from . import diagnostics, identity, inventory, link, protocol
from .metrics import Collector
from .util import human_bytes, human_seconds, utc_now

_MARK = {
    diagnostics.PASS: "PASS",
    diagnostics.WARN: "WARN",
    diagnostics.FAIL: "FAIL",
    diagnostics.INFO: "INFO",
    diagnostics.SKIP: "SKIP",
}

_COLOUR = {
    diagnostics.PASS: "\033[32m",
    diagnostics.WARN: "\033[33m",
    diagnostics.FAIL: "\033[31m",
    diagnostics.INFO: "\033[36m",
    diagnostics.SKIP: "\033[90m",
}
_RESET = "\033[0m"


def _use_colour(stream: TextIO) -> bool:
    if os.environ.get("NO_COLOR"):
        return False
    return bool(getattr(stream, "isatty", lambda: False)())


def _rule(stream: TextIO, title: str) -> None:
    print(f"\n== {title} " + "=" * max(0, 58 - len(title)), file=stream)


def print_report(settings: link.Settings, stream: TextIO | None = None, show_evidence: bool = True) -> int:
    """The full host diagnostic, as text. Mirrors what the CYD displays."""
    stream = stream or sys.stdout
    colour = _use_colour(stream)
    host = identity.host_info(link.AGENT_VERSION)

    print(f"CYD System Inspector {link.AGENT_VERSION} - host report at {utc_now()}", file=stream)

    _rule(stream, "IDENTITY")
    rows = [
        ("Host", host["name"]),
        ("Host id", host["id"]),
        ("Model", host["model"] or "unreported"),
        ("Vendor", host["vendor"] or "unreported"),
        ("Chassis", host["chassis"] or "unreported"),
        ("CPU", host["cpu_model"] or "unreported"),
        ("Cores", f"{host['cpu_physical'] or '?'} physical / {host['cpu_logical'] or '?'} logical"),
        ("Memory", human_bytes(host["mem_total_b"])),
        ("OS", host["os"]),
        ("Kernel", host["kernel"]),
        ("Firmware", host["firmware"] or "unreported"),
        ("Arch", host["arch"]),
        ("Uptime", human_seconds(host["uptime_s"])),
        ("Virtual", host["virtual"] or "bare metal"),
        ("Agent rights", "elevated" if host["privileged"] else "unprivileged"),
    ]
    width = max(len(label) for label, _ in rows)
    for label, value in rows:
        print(f"  {label.ljust(width)}  {value}", file=stream)

    _rule(stream, "LIVE TELEMETRY")
    collector = Collector(settings.include_processes)
    import time

    time.sleep(0.5)
    payload = collector.snapshot()
    metrics = payload["metrics"]
    print(f"  CPU {metrics['cpu_pct']}%   memory {metrics['mem_pct']}%   disk {metrics['disk_pct']}%", file=stream)
    temperature = metrics["cpu_temp_c"]
    print(f"  temperature {temperature if temperature is not None else 'n/a'}   "
          f"net rx {human_bytes(metrics['net_rx_bps'])}/s tx {human_bytes(metrics['net_tx_bps'])}/s", file=stream)
    if payload["health"]:
        print("  health: " + "; ".join(payload["health"]), file=stream)
    if settings.include_processes:
        for row in collector.top_processes():
            print(f"    {row['cpu_pct']:>5.1f}%  {row['name']} ({row['pid']})", file=stream)

    collected = inventory.collect_all(refresh=True)
    total = inventory.total_devices(collected)
    _rule(stream, f"CONNECTED DEVICES ({total} found)")
    for group in inventory.GROUPS:
        entry = collected.get(group) or {"items": [], "overflow": 0}
        items = entry["items"]
        if not items:
            continue
        print(f"\n  {inventory.GROUP_TITLES.get(group, group.upper())}", file=stream)
        for item in items:
            flag = item.get("status") or "-"
            tint = _COLOUR.get({"ok": diagnostics.PASS, "warn": diagnostics.WARN,
                                "error": diagnostics.FAIL}.get(flag, diagnostics.INFO), "") if colour else ""
            end = _RESET if tint else ""
            detail = item.get("detail") or ""
            print(f"    {tint}{flag:<5}{end} {item['name']:<40} {detail}", file=stream)
        if entry["overflow"]:
            print(f"    ... and {entry['overflow']} more (capped for the display)", file=stream)

    results = diagnostics.run_all(diagnostics.Options(settings.net_checks, settings.deep))
    summary = diagnostics.summarise(results)
    _rule(stream, "DIAGNOSTIC CHECKS")
    for group in diagnostics.GROUP_ORDER:
        rows_in_group = [row for row in results if row.get("group") == group]
        if not rows_in_group:
            continue
        print(f"\n  {group.upper()}", file=stream)
        for row in rows_in_group:
            status = row["status"]
            tint = _COLOUR.get(status, "") if colour else ""
            end = _RESET if tint else ""
            print(f"    {tint}{_MARK.get(status, status):<5}{end} {row['title']:<34} {row['detail']}", file=stream)
            if show_evidence and row.get("evidence") and row["evidence"] != row["detail"]:
                print(f"          {row['evidence']}", file=stream)

    _rule(stream, "VERDICT")
    verdict_colour = _COLOUR.get(
        {"pass": diagnostics.PASS, "warn": diagnostics.WARN, "fail": diagnostics.FAIL}[summary["verdict"]], ""
    ) if colour else ""
    end = _RESET if verdict_colour else ""
    print(f"  {verdict_colour}{summary['verdict'].upper()}{end}  health score {summary['score']}/100", file=stream)
    print(f"  {summary['pass']} pass, {summary['warn']} warn, {summary['fail']} fail, "
          f"{summary['info']} info, {summary['skip']} skipped  ({summary['total']} checks)", file=stream)
    print(f"  {total} devices across {sum(1 for entry in collected.values() if entry['items'])} categories",
          file=stream)
    return 2 if summary["verdict"] == "fail" else 0


def export_records(settings: link.Settings, destination: str) -> int:
    """Write exactly what the CYD would receive, as NDJSON.

    This is the file the browser simulator loads, so the simulator shows real
    data from a real machine rather than a synthetic approximation.
    """
    records = link.all_records(settings)
    oversize = 0
    for record in records:
        try:
            protocol.validate(record)
        except ValueError:
            oversize += 1
    text = "\n".join(protocol.encode(record) for record in records) + "\n"
    if destination == "-":
        sys.stdout.write(text)
    else:
        with open(destination, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(text)
        print(f"Wrote {len(records)} records ({len(text)} bytes) to {destination}", file=sys.stderr)
    if oversize:
        print(f"warning: {oversize} record(s) exceed the {protocol.MAX_LINE_BYTES} byte line budget",
              file=sys.stderr)
        return 1
    return 0


def print_inventory_json(settings: link.Settings) -> int:
    payload: dict[str, Any] = {
        "host": identity.host_info(link.AGENT_VERSION),
        "inventory": inventory.collect_all(refresh=True),
        "diagnostics": diagnostics.run_all(diagnostics.Options(settings.net_checks, settings.deep)),
    }
    payload["summary"] = diagnostics.summarise(payload["diagnostics"])
    json.dump(payload, sys.stdout, indent=2, default=str)
    sys.stdout.write("\n")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="system_inspector_agent",
        description="Stream host telemetry, device inventory and a full diagnostic to a CYD System Inspector.",
        epilog="With no --port, use --report to see the same data in this terminal.",
    )
    parser.add_argument("--port", help="CYD serial port, or 'auto' to pick the obvious candidate")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--interval", type=float, default=1.0, help="Seconds between snapshots (default: 1)")
    parser.add_argument("--watch", action="store_true", help="Retry when the CYD is unplugged or not yet present")
    parser.add_argument("--include-processes", action="store_true",
                        help="Include an opt-in top-five process summary (names and PIDs only)")
    parser.add_argument("--net-checks", action="store_true",
                        help="Allow diagnostics that send a DNS query (off by default)")
    parser.add_argument("--deep", action="store_true",
                        help="Allow slow checks such as pending package updates")
    parser.add_argument("--inventory-period", type=float, default=300.0,
                        help="Seconds between device re-scans; 0 disables (default: 300)")
    parser.add_argument("--diagnostic-period", type=float, default=900.0,
                        help="Seconds between diagnostic sweeps; 0 disables (default: 900)")
    parser.add_argument("--quiet", action="store_true", help="Suppress the connection banner")

    modes = parser.add_argument_group("local modes (no CYD required)")
    modes.add_argument("--list-ports", action="store_true", help="Show serial ports and the best CYD guess")
    modes.add_argument("--report", action="store_true", help="Print the full host diagnostic as text")
    modes.add_argument("--json", action="store_true", help="Print identity, inventory and checks as JSON")
    modes.add_argument("--export", metavar="FILE",
                       help="Write the exact NDJSON the CYD would receive ('-' for stdout)")
    modes.add_argument("--self-test", action="store_true",
                       help="Verify every collector and the protocol line budget")
    return parser


def settings_from(args: argparse.Namespace) -> link.Settings:
    return link.Settings(
        port=args.port,
        baud=args.baud,
        interval=args.interval,
        include_processes=args.include_processes,
        net_checks=args.net_checks,
        deep=args.deep,
        inventory_period=args.inventory_period,
        diagnostic_period=args.diagnostic_period,
        watch=args.watch,
        quiet=args.quiet,
    )


def self_test(settings: link.Settings) -> int:
    """Exercise every collector and assert the protocol contract holds."""
    failures: list[str] = []
    print(f"CYD System Inspector {link.AGENT_VERSION} self-test", file=sys.stdout)

    host = identity.host_info(link.AGENT_VERSION)
    for required in ("id", "name", "os", "platform", "arch"):
        if not host.get(required):
            failures.append(f"host.{required} is empty")
    print(f"  identity           {len(host)} fields, id {host['id']}")

    for group in inventory.GROUPS:
        items, overflow = inventory.collect_group(group)
        for item in items:
            if not isinstance(item.get("name"), str) or not item["name"]:
                failures.append(f"inventory[{group}] produced a nameless row")
                break
            if item.get("status") not in {"ok", "warn", "error", "off", ""}:
                failures.append(f"inventory[{group}] bad status {item.get('status')!r}")
                break
        print(f"  inventory.{group:<12} {len(items)} item(s)" + (f" +{overflow} capped" if overflow else ""))

    results = diagnostics.run_all(diagnostics.Options(settings.net_checks, settings.deep))
    valid_status = {diagnostics.PASS, diagnostics.WARN, diagnostics.FAIL, diagnostics.INFO, diagnostics.SKIP}
    seen_ids: set[str] = set()
    for row in results:
        if row["status"] not in valid_status:
            failures.append(f"check {row['id']} has status {row['status']!r}")
        if row["id"] in seen_ids:
            failures.append(f"duplicate check id {row['id']}")
        seen_ids.add(row["id"])
        if row["id"].startswith("error."):
            failures.append(f"check raised: {row['id']} - {row['evidence']}")
    summary = diagnostics.summarise(results)
    print(f"  diagnostics        {summary['total']} checks, verdict {summary['verdict']}, score {summary['score']}")

    records = link.all_records(settings)
    oversize = [record for record in records if protocol.line_size(record) > protocol.MAX_LINE_BYTES]
    for record in oversize:
        failures.append(f"{record.get('type')} page is {protocol.line_size(record)} bytes "
                        f"(limit {protocol.MAX_LINE_BYTES})")
    largest = max((protocol.line_size(record) for record in records), default=0)
    print(f"  protocol           {len(records)} records, largest {largest} B "
          f"(limit {protocol.MAX_LINE_BYTES} B)")

    ports = link.describe_ports()
    print(f"  serial             {len(ports)} port(s) visible")

    if failures:
        print("\nFAILED:", file=sys.stderr)
        for failure in failures:
            print(f"  - {failure}", file=sys.stderr)
        return 1
    print("\nAll collectors answered and every record fits the line budget.")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.interval < 0.25:
        parser.error("--interval must be at least 0.25 seconds")
    settings = settings_from(args)

    try:
        if args.list_ports:
            lines = link.describe_ports()
            if not lines:
                print("No serial ports found.")
                return 1
            for line in lines:
                print(line)
            return 0
        if args.self_test:
            return self_test(settings)
        if args.report:
            return print_report(settings)
        if args.json:
            return print_inventory_json(settings)
        if args.export:
            return export_records(settings, args.export)
        if not args.port:
            parser.error("give --port (or 'auto') to stream to a CYD, or use --report / --export / --self-test")
        agent = link.Agent(settings)
        try:
            return agent.run()
        finally:
            agent.stop()
    except KeyboardInterrupt:
        return 0
    except Exception as exc:  # noqa: BLE001 - the CLI reports, it does not traceback
        print(f"System Inspector: {exc}", file=sys.stderr)
        return 2
