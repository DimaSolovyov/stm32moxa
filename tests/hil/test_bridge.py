"""Мост UART <-> TCP: эхо через перемычку TX-RX. Нужен только --host."""
import os
import socket
import time
from concurrent.futures import ThreadPoolExecutor

import pytest

from conftest import tcp_echo, tcp_port

BAUD = 115200
BYTES_PER_S = BAUD / 10  # 8N1: 10 бит на байт


def _timeout(n):
    return n * 10 / BAUD * 3 + 5


def test_echo_small(host, port):
    assert tcp_echo(host, port, b"\x55", timeout=3) == b"\x55"
    data = os.urandom(100)
    assert tcp_echo(host, port, data, timeout=3) == data


def test_echo_64k(host, port):
    data = os.urandom(64 * 1024)
    t0 = time.monotonic()
    got = tcp_echo(host, port, data, timeout=_timeout(len(data)))
    dt = time.monotonic() - t0
    assert len(got) == len(data), f"получено {len(got)} из {len(data)}"
    assert got == data, "данные испорчены"
    rate = len(data) / dt
    print(f"port {port}: {rate:.0f} B/s ({rate / BYTES_PER_S * 100:.0f}% от {BYTES_PER_S:.0f})")
    assert rate >= 0.7 * BYTES_PER_S


def test_all_ports_parallel(host, loop_ports):
    n = 16 * 1024
    payloads = {p: os.urandom(n) for p in loop_ports}
    with ThreadPoolExecutor(max_workers=len(loop_ports)) as ex:
        futs = {p: ex.submit(tcp_echo, host, p, payloads[p], _timeout(n))
                for p in loop_ports}
        results = {p: f.result() for p, f in futs.items()}
    bad = [p for p in loop_ports if results[p] != payloads[p]]
    assert not bad, f"порты с ошибкой: {bad}"


def test_new_client_evicts_old(host, port):
    old = socket.create_connection((host, tcp_port(port)), timeout=5)
    try:
        time.sleep(0.2)
        new = socket.create_connection((host, tcp_port(port)), timeout=5)
        try:
            old.settimeout(2)
            try:
                assert old.recv(1) == b"", "старый клиент не закрыт"
            except ConnectionResetError:
                pass
            except socket.timeout:
                pytest.fail("старый клиент не получил EOF/RST за 2 с")

            data = os.urandom(32)
            assert tcp_echo(host, port, data, timeout=3, sock=new) == data
        finally:
            new.close()
    finally:
        old.close()


def test_reconnect(host, port):
    for i in range(20):
        data = os.urandom(10)
        assert tcp_echo(host, port, data, timeout=3) == data, f"итерация {i}"


def test_binary_transparency(host, port):
    # 0x00, 0xFF, XON/XOFF (0x11/0x13) и 0xFF 0xFF (будущий telnet IAC)
    data = bytes(range(256)) * 4 + b"\xff\xff\x11\x13\x00"
    assert tcp_echo(host, port, data, timeout=_timeout(len(data))) == data
