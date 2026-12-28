"""No device or network needed for connection lifecycle tests."""
from unittest.mock import MagicMock

from inspector import link


def make_agent(monkeypatch):
    monkeypatch.setattr(link, 'Collector', MagicMock())
    return link.Agent(link.Settings(watch=True, quiet=True), log=lambda _: None)


def test_startup_does_not_schedule_duplicate_scans(monkeypatch):
    agent = make_agent(monkeypatch)
    port = MagicMock()
    port.in_waiting = 0
    monkeypatch.setattr(link, 'open_port', lambda *_: port)
    monkeypatch.setattr(agent, '_start_worker', lambda: None)
    monkeypatch.setattr(agent, '_send_hello', lambda _: None)
    monkeypatch.setattr(link.time, 'monotonic', lambda: 10000)
    monkeypatch.setattr(link.time, 'sleep', lambda delay: agent.stop() if delay < 0.4 else None)
    monkeypatch.setattr(link.protocol, 'snapshot', lambda *_: {})
    agent._rx.extend(b'partial')
    agent.stream_once()
    assert agent._jobs.qsize() == 2
    assert not agent._rx


def test_repeated_buttons_queue_at_most_one_scan_of_each_kind(monkeypatch):
    agent = make_agent(monkeypatch)
    port = MagicMock()
    for _ in range(20):
        for cmd in ('inventory', 'diagnose'):
            agent._handle_command(port, {'cmd': cmd})
    assert port.write.call_count == 40
    assert agent._jobs.qsize() == 2


def test_watch_stop_prevents_another_connection(monkeypatch):
    agent = make_agent(monkeypatch)
    stream = MagicMock(side_effect=[OSError('unplugged'), 0])

    def connect():
        agent.stop()
        return stream()

    monkeypatch.setattr(agent, 'stream_once', connect)
    monkeypatch.setattr(link.time, 'sleep', lambda _: None)
    assert agent.run() == 0
    assert stream.call_count == 1


def test_old_session_scan_cannot_reach_reconnected_device(monkeypatch):
    agent = make_agent(monkeypatch)
    old = agent._scan
    agent._scan = link._ScanState()
    agent._emit(old, link.protocol.ack('ping'))
    assert old.outbox.qsize() == 1
    assert agent._scan.outbox.empty()


def test_failed_scan_releases_pending_and_respects_period(monkeypatch):
    agent = make_agent(monkeypatch)

    def fail(session):
        agent._request_scan('inventory')
        agent.stop()
        raise RuntimeError('collector unavailable')

    monkeypatch.setattr(agent, '_run_inventory', fail)
    agent._request_scan('inventory')
    agent._worker_loop()
    assert not agent._scan.pending and agent._jobs.empty()
    last = agent._scan.last['inventory']
    agent._schedule_periodic(last + 1)
    assert agent._jobs.empty()
    agent._schedule_periodic(last + agent.settings.inventory_period + 1)
    assert agent._jobs.qsize() == 1
