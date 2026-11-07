#!/usr/bin/env python3
"""System Inspector host agent - entry point.

Safe, read-only host telemetry, device inventory and system diagnostics for a
CYD (Cheap Yellow Display) front panel.

It never reads document contents, browser history, credentials or keystrokes.
By default it emits operational measurements, hardware/OS identity and device
descriptors only. The process summary and all network-touching checks are
opt-in at the command line.

Run with --report for the same information in this terminal, or --self-test to
verify every collector without a CYD attached.
"""
from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from inspector.cli import main  # noqa: E402  (path shim must run first)

if __name__ == "__main__":
    raise SystemExit(main())
