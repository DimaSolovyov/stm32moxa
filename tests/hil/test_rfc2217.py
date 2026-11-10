"""RFC2217 через pyserial (rfc2217://HOST:500N) по петле TX-RX. Нужен --host."""
import os
import re
import socket
import time

import pytest

from conftest import tcp_port

serial = pytest.importorskip("serial")

RFC_BASE = 5001


def rfc_url(host, port):
    return f"rfc2217://{host}:{RFC_BASE + port - 1}"


def echo(ser, data, timeout=10.0):
    ser.reset_input_buffer()
    ser.write(data)
    got = bytearray()
    deadline = time.monotonic() + timeout
    while len(got) < len(data) and time.monotonic() < deadline:
        got += ser.read(len(data) - len(got))
    return bytes(got)


@pytest.fixture
def rfc(host, port):
    ser = serial.serial_for_url(rfc_url(host, port), baudrate=115200, timeout=2)
    yield ser
    try:
        ser.baudrate = 115200
        ser.parity = serial.PARITY_NONE
    finally:
        ser.close()


def test_rfc_echo_1k(rfc):
    data = os.urandom(1024)
    assert echo(rfc, data) == data


def test_rfc_baud_change(rfc, port, request):
    rfc.baudrate = 9600
    data = os.urandom(256)
    assert echo(rfc, data, timeout=256 * 10 / 9600 * 3 + 5) == data

    console = None
    if request.config.getoption("--console") and os.path.exists(
            request.config.getoption("--console")):
        console = request.getfixturevalue("console")
    if console is not None:
        row = [l for l in console.run("port list").splitlines()
               if re.match(rf"^{port}\s", l)]
        assert row and row[0].split()[4] == "9600", row

    rfc.baudrate = 115200
    assert echo(rfc, data) == data


def test_rfc_parity_even(rfc):
    rfc.parity = serial.PARITY_EVEN
    data = os.urandom(256)
    assert echo(rfc, data) == data


def test_rfc_iac_transparency(rfc):
    data = b"\xff" * 64 + bytes(range(256)) + b"\xff\xff\x00\xff"
    assert echo(rfc, data) == data


def test_rfc_reset_input_buffer(rfc):
    rfc.write(os.urandom(64))
    time.sleep(0.3)
    rfc.reset_input_buffer()
    time.sleep(0.1)
    assert rfc.in_waiting == 0
    data = os.urandom(32)
    assert echo(rfc, data) == data


def test_rfc_evicts_raw(host, port):
    raw = socket.create_connection((host, tcp_port(port)), timeout=5)
    try:
        time.sleep(0.2)
        ser = serial.serial_for_url(rfc_url(host, port), baudrate=115200, timeout=2)
        try:
            raw.settimeout(2)
            try:
                assert raw.recv(1) == b"", "raw-клиент не закрыт"
            except ConnectionResetError:
                pass
            except socket.timeout:
                pytest.fail("raw-клиент не получил EOF/RST за 2 с")
            data = os.urandom(32)
            assert echo(ser, data) == data
        finally:
            ser.close()
    finally:
        raw.close()
