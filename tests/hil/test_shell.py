"""Команды shell port ... через консоль ST-LINK VCP."""
import os
import re

import pytest

from conftest import BASE_TCP, NPORTS, tcp_echo

IRQ_PORT = 5  # UART8 без DMA


def _rows(text):
    """Строки port list: [Port, UART, Mode, State, Baud, Fmt, TCP raw/rfc, Client...]."""
    return [l.split() for l in text.splitlines() if re.match(r"^\d+\s", l)]


def _stat(text, name):
    m = re.search(rf"^\s*{name}\s+(\d+)", text, re.M)
    assert m, f"{name} не найден в:\n{text}"
    return int(m.group(1))


def test_port_list(console):
    rows = _rows(console.run("port list"))
    assert len(rows) == NPORTS, rows
    for r in rows:
        n = int(r[0])
        assert r[2] == ("IRQ" if n == IRQ_PORT else "DMA"), r
        assert r[3] == "open", r
        assert r[6] == f"{BASE_TCP + n - 1}/{BASE_TCP + 1000 + n - 1}", r


def test_port_test_loop(console, port):
    out = console.run(f"port test {port}", timeout=5)
    assert "OK, 256 bytes" in out, out


def test_port_stats_reset(console, port):
    console.run(f"port stats {port} reset")
    out = console.run(f"port stats {port}")
    assert _stat(out, "rx_bytes") == 0, out


@pytest.mark.parametrize("baud", [9600, 57600, 230400, 921600])
def test_baud_change(console, host, port, baud):
    try:
        out = console.run(f"port set {port} baud {baud}")
        assert "failed" not in out, out
        data = os.urandom(1024)
        got = tcp_echo(host, port, data, timeout=1024 * 10 / baud * 3 + 5)
        assert got == data, f"{baud}: получено {len(got)} из {len(data)}"
    finally:
        console.run(f"port set {port} baud 115200")


@pytest.mark.parametrize("fmt", ["8E1", "7N1"])
def test_format_change(console, host, port, fmt):
    try:
        out = console.run(f"port set {port} format {fmt}")
        assert "bad format" not in out and "failed" not in out, out
        raw = os.urandom(512)
        data = bytes(b & 0x7F for b in raw) if fmt[0] == "7" else raw
        assert tcp_echo(host, port, data, timeout=10) == data
    finally:
        console.run(f"port set {port} format 8N1")


def test_bad_args(console):
    out = console.run("port set 9 baud 9600")
    assert "port must be" in out, out
    out = console.run("port set 1 format 9X9")
    assert "bad format" in out, out
