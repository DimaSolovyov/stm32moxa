"""HIL WebSocket /ws (W4): живые счётчики и монитор порта.

Плата — прошивка с MOXA_WEB=ON и заводским паролем admin. Проверяются
только TX-отводы монитора (send и raw-клиент на 4001); RX-отвод на линии
нуждает в перемычке и проверяется вручную.

Без платы всё пропускается (фикстура host), без websocket-client — тоже.
"""
import base64
import json
import socket
import time

import pytest

requests = pytest.importorskip("requests")
websocket = pytest.importorskip("websocket")

from conftest import NPORTS, tcp_port

TIMEOUT = 5.0
WEB_PASS = "admin"


def _login_sid(host):
    """Логин, вернуть строку cookie "sid=..." (до ";")."""
    r = requests.post(f"http://{host}/api/login",
                      json={"user": "admin", "pass": WEB_PASS}, timeout=TIMEOUT)
    assert r.status_code == 204, r.text
    cookie = r.headers.get("Set-Cookie", "")
    assert "sid=" in cookie, cookie
    return cookie.split(";")[0]


def _connect(host, sid=None):
    header = [f"Cookie: {sid}"] if sid else []
    return websocket.create_connection(f"ws://{host}/ws",
                                       header=header, timeout=TIMEOUT)


@pytest.fixture(scope="module")
def sid(host):
    return _login_sid(host)


def _recv_monitor_frame(w, timeout=5.0):
    """Дождаться бинарного кадра монитора, пропуская текст (stats)."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        data = w.recv()
        if isinstance(data, (bytes, bytearray)):
            return bytes(data)
    return None


def _mon_frame(w, send_fn, attempts=3, timeout=4.0):
    """Повторять отправку/ожидание бинарного кадра: при высокой загрузке
    (сразу после ребута) первый пакет может попасть в отвод с опозданием."""
    frame = None
    for _ in range(attempts):
        send_fn()
        try:
            frame = _recv_monitor_frame(w, timeout=timeout)
        except websocket.WebSocketTimeoutException:
            continue
        except websocket.WebSocketException:
            break  # сервер закрыл соединение
        if frame is not None:
            break
    return frame


# ---------------------------------------------------------------------
# Авторизация
# ---------------------------------------------------------------------

def test_ws_unauth_closes(host):
    """Без cookie: 101 уходит (рукопожатие до колбэка), затем сервер
    шлёт CLOSE-кадр и закрывает сокет.

    В websocket-client >= 1.8 recv() на CLOSE-кадре возвращает ""
    (не бросает), поэтому opcode проверяем через recv_data().
    """
    w = _connect(host)
    try:
        w.settimeout(TIMEOUT)
        opcode, data = w.recv_data()
        assert opcode == websocket.ABNF.OPCODE_CLOSE, (opcode, data)
        # Сокет сервер закрыл: следующее чтение бросает
        with pytest.raises((websocket.WebSocketConnectionClosedException,
                            websocket.WebSocketTimeoutException, OSError)):
            w.recv()
    finally:
        w.close()


# ---------------------------------------------------------------------
# С авторизацией
# ---------------------------------------------------------------------

def test_ws_stats(host, sid):
    """Первый кадр — stats: uptime и 7 записей [rx, tx, client, err]."""
    w = _connect(host, sid)
    try:
        w.settimeout(TIMEOUT)
        stats = None
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline and stats is None:
            data = w.recv()
            if isinstance(data, str):
                d = json.loads(data)
                if d.get("t") == "stats":
                    stats = d
        assert stats is not None, "stats-кадра нет за 3 с"
        assert stats["up"] >= 0
        assert len(stats["p"]) == NPORTS
        for e in stats["p"]:
            assert len(e) == 4
            assert e[2] in (0, 1, 2)  # 0 нет клиента, 1 raw, 2 rfc
    finally:
        w.close()


def test_ws_mon_send(host, sid):
    """Подписка + "send" в порт 1: TX-отвод отдаёт бинарный кадр
    [n=1][dir=TX][ms LE][данные]."""
    w = _connect(host, sid)
    try:
        w.settimeout(2.0)  # чтобы один recv не съедал всё окно ожидания
        w.send(json.dumps({"t": "mon", "n": 1}))
        time.sleep(0.3)  # серверу время подписаться
        payload = b"moxa-ws-test"
        frame = _mon_frame(w, lambda: w.send(json.dumps(
            {"t": "send", "n": 1, "b64": base64.b64encode(payload).decode()})))
        assert frame is not None, "бинарного кадра монитора нет за 12 с"
        assert frame[0] == 1  # порт 1
        assert frame[1] == 1  # TX
        assert frame[6:] == payload
    finally:
        w.close()


def test_ws_mon_tx_from_tcp(host, sid):
    """Raw-клиент на 4001 шлёт байты: мост пишет их в UART, TX-отвод
    отдаёт кадр с теми же данными.

    Ищем кадр именно dir=TX с нужными данными, а не «первый бинарный»:
    при перемычке loopback RX-эхо тех же байтов приходит следом, а сразу
    после ребута подписка на монитор может обработаться с опозданием —
    тогда первый кадр, который успел поймать отвод, оказывается RX."""
    w = _connect(host, sid)
    tcp = socket.create_connection((host, tcp_port(1)), timeout=5)
    try:
        w.settimeout(2.0)
        w.send(json.dumps({"t": "mon", "n": 1}))
        time.sleep(0.3)  # серверу время подписаться
        payload = b"tcp-tx-probe"
        frame = None
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline and frame is None:
            tcp.sendall(payload)
            end = time.monotonic() + 3
            while time.monotonic() < end:
                try:
                    d = w.recv()
                except websocket.WebSocketTimeoutException:
                    continue
                if (isinstance(d, (bytes, bytearray)) and d[1] == 1
                        and d[6:] == payload):
                    frame = d
                    break
        assert frame is not None, "TX-кадра с данными нет за 12 с"
        assert frame[0] == 1  # порт 1
    finally:
        tcp.close()
        w.close()
