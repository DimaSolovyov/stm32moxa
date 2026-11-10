"""Общие фикстуры HIL-тестов stm32_moxa.

Без платы всё пропускается (skip): нет --host -> тесты моста, нет консоли ->
тесты shell.
"""
import os
import re
import socket
import threading
import time

import pytest

PROMPT = b"uart:~$ "
ANSI_RE = re.compile(rb"\x1b\[[0-9;?]*[A-Za-z]")
BASE_TCP = 4001
NPORTS = 7


def pytest_addoption(parser):
    g = parser.getgroup("moxa", "stm32_moxa HIL")
    g.addoption("--host", default=os.environ.get("MOXA_HOST"),
                help="IP платы (или env MOXA_HOST)")
    g.addoption("--console", default=os.environ.get("MOXA_CONSOLE", "/dev/ttyACM0"),
                help="консоль shell, ST-LINK VCP (или env MOXA_CONSOLE)")
    g.addoption("--ports", default="1,2",
                help="порты с перемычкой TX-RX, через запятую (1..7)")
    g.addoption("--baud-console", type=int, default=115200,
                help="скорость консоли")


def _parse_ports(s):
    ports = [int(p) for p in s.split(",") if p.strip()]
    for p in ports:
        if not 1 <= p <= NPORTS:
            raise pytest.UsageError(f"--ports: {p} вне 1..{NPORTS}")
    return ports


def pytest_generate_tests(metafunc):
    if "port" in metafunc.fixturenames:
        ports = _parse_ports(metafunc.config.getoption("--ports"))
        metafunc.parametrize("port", ports, ids=[f"p{p}" for p in ports])


def tcp_port(port):
    """Логический порт 1..7 -> TCP-порт моста."""
    return BASE_TCP + port - 1


@pytest.fixture(scope="session")
def loop_ports(pytestconfig):
    return _parse_ports(pytestconfig.getoption("--ports"))


@pytest.fixture(scope="session")
def host(pytestconfig):
    h = pytestconfig.getoption("--host")
    if not h:
        pytest.skip("плата не задана: --host или MOXA_HOST")
    try:
        socket.create_connection((h, BASE_TCP), timeout=2).close()
    except OSError as e:
        pytest.skip(f"плата {h}: TCP {BASE_TCP} не открывается за 2 с ({e})")
    # Даём мосту заметить закрытие пробного соединения
    time.sleep(0.2)
    return h


class Console:
    def __init__(self, ser):
        self.ser = ser

    def run(self, cmd, timeout=3.0):
        """Выполнить команду shell и вернуть её вывод без эха и промпта."""
        self.ser.reset_input_buffer()
        self.ser.write(b"\r\n" + cmd.encode() + b"\r\n")
        buf = b""
        deadline = time.monotonic() + timeout
        # Первый промпт от пустой строки, второй после команды
        while time.monotonic() < deadline:
            buf += self.ser.read(self.ser.in_waiting or 1)
            clean = ANSI_RE.sub(b"", buf)
            idx = clean.find(cmd.encode())
            if idx >= 0 and clean.find(PROMPT, idx) >= 0:
                break
        else:
            raise TimeoutError(f"нет промпта после {cmd!r}: {buf[-200:]!r}")

        clean = ANSI_RE.sub(b"", buf)
        out = clean[clean.find(cmd.encode()) + len(cmd):]
        out = out[:out.find(PROMPT)]
        return out.decode(errors="replace").replace("\r", "").strip("\n")

    def send(self, line, timeout=3.0, quiet=0.4):
        """Отправить строку и вернуть сырой ответ (без анализа эха).

        В отличие от run() не ищет эхо команды в выводе: работает в
        obscure-режиме (ввод эхо-ится звёздочками) и когда промпт
        меняется (logout). Ответ считается полным после `quiet` секунд
        без новых данных.
        """
        self.ser.reset_input_buffer()
        self.ser.write(line.encode() + b"\r\n")
        buf = b""
        deadline = time.monotonic() + timeout
        last = None
        while time.monotonic() < deadline:
            chunk = self.ser.read(self.ser.in_waiting or 1)
            if chunk:
                buf += chunk
                last = time.monotonic()
            elif last is not None and time.monotonic() - last > quiet:
                break
            time.sleep(0.01)
        return ANSI_RE.sub(b"", buf).decode(errors="replace")


@pytest.fixture(scope="session")
def console(pytestconfig):
    serial = pytest.importorskip("serial")
    dev = pytestconfig.getoption("--console")
    if not os.path.exists(dev):
        pytest.skip(f"консоль {dev} не найдена")
    try:
        ser = serial.Serial(dev, pytestconfig.getoption("--baud-console"), timeout=0.1)
    except serial.SerialException as e:
        pytest.skip(f"консоль {dev} не открывается: {e}")
    con = Console(ser)
    # W0.6: после загрузки/ребута консоли заблокированы (root-команда
    # login, промпт login: ): принимается ТОЛЬКО пароль — одна строка без
    # слова login ("login <pass>" = 2 токена => wrong parameter count).
    # Если shell уже открыт, та же строка — просто неизвестная команда,
    # без вреда.
    out = con.send("admin")
    try:
        con.run("", timeout=3)
    except TimeoutError:
        ser.close()
        pytest.skip(f"на {dev} нет промпта shell (ответ на 'admin': "
                    f"{out.strip()!r})")
    yield con
    ser.close()


def tcp_echo(host, port, data, timeout=10.0, sock=None):
    """Отправить data в TCP-порт моста и дождаться того же объёма в ответ.

    port: логический порт 1..7. Если sock передан, используется он.
    Возвращает полученные байты (может быть короче data при таймауте).
    """
    own = sock is None
    if own:
        sock = socket.create_connection((host, tcp_port(port)), timeout=5)
    sock.settimeout(0.2)
    err = []

    def sender():
        try:
            sock.sendall(data)
        except OSError as e:
            err.append(e)

    t = threading.Thread(target=sender, daemon=True)
    t.start()
    got = bytearray()
    deadline = time.monotonic() + timeout
    try:
        while len(got) < len(data) and time.monotonic() < deadline:
            try:
                chunk = sock.recv(65536)
            except socket.timeout:
                continue
            if not chunk:
                break
            got += chunk
        t.join(timeout=1)
    finally:
        if own:
            sock.close()
    if err:
        raise err[0]
    return bytes(got)
