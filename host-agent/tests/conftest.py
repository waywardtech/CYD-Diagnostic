"""Shared fixtures.

A full diagnostic sweep shells out to the OS a few dozen times, so it is run
once per session and shared. Tests that need a *fresh* sweep should call
`diagnostics.run_all` directly.
"""
from __future__ import annotations

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from inspector import diagnostics, inventory, link  # noqa: E402


@pytest.fixture(scope="session")
def sweep() -> list[dict[str, str]]:
    return diagnostics.run_all(diagnostics.Options())


@pytest.fixture(scope="session")
def sweep_by_id(sweep: list[dict[str, str]]) -> dict[str, dict[str, str]]:
    return {row["id"]: row for row in sweep}


@pytest.fixture(scope="session")
def collected() -> dict[str, object]:
    return inventory.collect_all(refresh=True)


@pytest.fixture(scope="session")
def records() -> list[dict[str, object]]:
    return link.all_records(link.Settings())
