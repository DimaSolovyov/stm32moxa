"""HIL веб-интерфейса (W2): REST API с авторизацией.

Плата должна быть с прошивкой, где MOXA_WEB=ON, и заводским паролем
admin (настройки по умолчанию). Тесты идут в порядке файла: сначала
чтение, потом изменения, в конце logout и reboot (reboot последний:
после него сессии мёртвы и плата заново поднимается).

Без платы всё пропускается (фикстура host).
"""
import socket
import time

import pytest

requests = pytest.importorskip("requests")

from conftest import NPORTS

TIMEOUT = 5.0
WEB_PASS = "admin"


class Web:
    """Обёртка над requests.Session: мутации всегда с
    Content-Type: application/json, как фронт (http.js)."""

    def __init__(self, host):
        self.base = f"http://{host}"
        self.s = requests.Session()

    def get(self, path):
        return self.s.get(self.base + path, timeout=TIMEOUT)

    def post(self, path, body=None):
        return self.mutate("POST", path, body)

    def put(self, path, body):
        return self.mutate("PUT", path, body)

    def mutate(self, method, path, body):
        return self.s.request(method, self.base + path, json=body if body is not None
                              else {}, timeout=TIMEOUT)

    def mutate_raw(self, method, path, data=b"{}", headers=None):
        """Без Content-Type: application/json (проверка CSRF-защиты)."""
        return self.s.request(method, self.base + path, data=data, headers=headers or {},
                              timeout=TIMEOUT)

    @staticmethod
    def login(host, user="admin", password=WEB_PASS):
        r = requests.post(f"http://{host}/api/login",
                          json={"user": user, "pass": password}, timeout=TIMEOUT)
        return r


@pytest.fixture(scope="module")
def auth(host):
    """Логинимся и возвращаем сессию с cookie; выходим в конце модуля.

    Отдельный модуль-сценарий "с авторизацией": тесты внутри идут
    в порядке файла и не логинятся повторно.
    """
    w = Web(host)
    deadline = time.monotonic() + 5
    while True:
        r = Web.login(host)
        if r.status_code == 204:
            break
        assert r.status_code in (401, 429), r.text
        time.sleep(1.1)
    cookie = r.headers.get("Set-Cookie", "")
    assert "sid=" in cookie, r.headers
    # Web.login ходит чужим requests.post: кладём sid в jar сессии.
    name, _, value = cookie.split(";")[0].partition("=")
    w.s.cookies.set(name, value, domain=host, path="/")
    yield w
    # Best effort: после reboot (test_reboot) старое соединение сессии
    # мертво и плата отвечает RST — логиниться всё равно некем.
    try:
        w.post("/api/logout")
    except requests.exceptions.ConnectionError:
        pass


def _error(r):
    return r.json().get("error") if r.headers.get("Content-Type", "").startswith(
        "application/json") else r.text


def _port80(host, timeout=1.0):
    """Открыт ли порт 80 (попробовать TCP-соединение)."""
    try:
        socket.create_connection((host, 80), timeout=timeout).close()
        return True
    except OSError:
        return False


# ---------------------------------------------------------------------
# Без авторизации
# ---------------------------------------------------------------------

def test_static_no_auth(host):
    r = requests.get(f"http://{host}/", timeout=TIMEOUT)
    assert r.status_code == 200
    assert r.headers.get("Content-Encoding") == "gzip"
    assert r.headers.get("Content-Type", "").startswith("text/html")
    assert len(r.content) > 10000  # весь фронт одним файлом


def test_info_requires_auth(host):
    r = requests.get(f"http://{host}/api/info", timeout=TIMEOUT)
    assert r.status_code == 401
    assert _error(r)


def test_login_bad_password_429(host):
    r1 = Web.login(host, password="wrong")
    assert r1.status_code == 401
    assert "sid=" not in r1.headers.get("Set-Cookie", "")
    # Сразу вторая неудача — пауза 1 с (429)
    r2 = Web.login(host, password="wrong")
    assert r2.status_code == 429


# ---------------------------------------------------------------------
# С авторизацией
# ---------------------------------------------------------------------

def test_info(auth):
    r = auth.get("/api/info")
    assert r.status_code == 200, _error(r)
    d = r.json()
    for key in ("fw", "build", "mac", "ip", "uptime_s", "link", "ram", "cpu_pct"):
        assert key in d, key
    assert d["uptime_s"] >= 0
    assert d["link"]["up"] in (True, False)
    assert d["ram"]["used"] > 0 and d["ram"]["total"] > d["ram"]["used"]


def test_ports_shape(auth):
    r = auth.get("/api/ports")
    assert r.status_code == 200, _error(r)
    ports = r.json()
    assert len(ports) == NPORTS
    for p in ports:
        assert p["n"] in range(1, NPORTS + 1)
        assert p["uart"].startswith(("usart", "lpuart", "uart"))
        assert isinstance(p["dma"], bool)
        assert p["cfg"]["baud"] > 0
        assert p["cfg"]["bits"] in (7, 8)
        assert p["cfg"]["parity"] in ("N", "E", "O")
        assert p["cfg"]["stop"] in ("1", "1.5", "2")
        assert p["raw_port"] == 4000 + p["n"]
        assert p["rfc_port"] == 5000 + p["n"]
        assert p["client"] is None or set(p["client"]) == {"ip", "port", "mode"}
        if "active" in p:
            assert p["active"]["baud"] > 0
            assert p["active"]["bits"] in (7, 8)
            assert p["active"]["parity"] in ("N", "E", "O")
            assert p["active"]["stop"] in ("1", "1.5", "2")
        assert set(p["stats"]) == {"rx", "tx", "rx_dropped", "overrun",
                                   "parity", "framing", "breaks"}


def test_port_put_bad_parity(auth):
    r = auth.put("/api/ports/1", {"baud": 9600, "bits": 8, "parity": "X", "stop": "1"})
    assert r.status_code == 400
    assert _error(r)


def test_port_put_same(auth):
    """PUT тем же, что уже стоит: 200 и состояние без изменений."""
    p1 = next(p for p in auth.get("/api/ports").json() if p["n"] == 1)
    cfg = p1["cfg"]
    body = {"baud": cfg["baud"], "bits": cfg["bits"], "parity": cfg["parity"],
            "stop": cfg["stop"]}
    r = auth.put("/api/ports/1", body)
    assert r.status_code == 200, _error(r)
    d = r.json()
    assert d["n"] == 1
    assert d["cfg"] == cfg
    assert d["raw_port"] == 4001 and d["rfc_port"] == 5001


def test_mutating_requires_json_ct(auth):
    r = auth.mutate_raw("POST", "/api/ports/1/kick")
    assert r.status_code == 400
    assert _error(r)


def test_kick(host, auth):
    """Клиент на порту отключается после kick."""
    s = socket.create_connection((host, 4001), timeout=5)
    try:
        r = auth.post("/api/ports/1/kick")
        assert r.status_code == 204, _error(r)
        s.settimeout(3)
        try:
            assert s.recv(1024) == b""  # сервер закрыл
        except (ConnectionResetError, OSError):
            pass  # RST вместо FIN — тоже отключение
    finally:
        s.close()
    time.sleep(0.3)  # поток порта заметил закрытие


def test_reset_stats(auth):
    r = auth.post("/api/ports/1/reset-stats")
    assert r.status_code == 204, _error(r)
    p1 = next(p for p in auth.get("/api/ports").json() if p["n"] == 1)
    assert p1["stats"]["rx"] == 0  # без клиента RX не растёт


def _rfc_set_baud(sock, baud):
    """SET-BAUDRATE (RFC 2217, сек. 4.5.1): IAC SB 44 1 <baud, 4 B BE> IAC SE.

    Коды команд клиента — 0..13; +100 (CPO_SERVER_OFFSET) — только у
    сервера. Ответ сервера: эхо опции с кодом 101 и применённым значением.
    """
    sock.sendall(bytes([0xFF, 0xFA, 44, 1,
                        (baud >> 24) & 0xFF, (baud >> 16) & 0xFF,
                        (baud >> 8) & 0xFF, baud & 0xFF,
                        0xFF, 0xF0]))


def _wait_port(auth, n, pred, timeout=2.0, what=""):
    """Порти /api/ports, пока предикат для порта n не станет истинным."""
    deadline = time.monotonic() + timeout
    while True:
        p = next(x for x in auth.get("/api/ports").json() if x["n"] == n)
        if pred(p):
            return p
        assert time.monotonic() < deadline, f"порт {n}: {what}"
        time.sleep(0.2)


def test_rfc_live_baud_and_restore(host, auth):
    """RFC2217-клиент меняет скорость на лету: /api/ports отдаёт active
    (фактическое), cfg (сохранённое) не меняется; после отключения клиента
    порт сам возвращается к сохранённому (active пропадает)."""
    p2 = next(p for p in auth.get("/api/ports").json() if p["n"] == 2)
    if p2["client"] is not None:  # защита от мусора после упавшего прогона
        auth.post("/api/ports/2/kick")
        time.sleep(0.3)
        p2 = next(p for p in auth.get("/api/ports").json() if p["n"] == 2)
    assert p2["client"] is None and "active" not in p2
    saved = dict(p2["cfg"])

    NEW_BAUD = 19200
    # Эхо сервера: IAC SB 44 101 <применённое значение> IAC SE
    ack = (b"\xff\xfa\x2c\x65"
           + NEW_BAUD.to_bytes(4, "big")
           + b"\xff\xf0")

    s = socket.create_connection((host, 5002), timeout=5)
    try:
        _rfc_set_baud(s, NEW_BAUD)
        s.settimeout(2.0)
        buf = b""
        while ack not in buf:
            chunk = s.recv(256)
            assert chunk, "сервер закрыл соединение без ответа на SET-BAUDRATE"
            buf += chunk
        # Фактическая скорость поменялась, сохранённая — нет
        p2 = _wait_port(auth, 2, lambda p: p.get("active") is not None,
                        what="active не появилось после SET-BAUDRATE")
        assert p2["active"]["baud"] == NEW_BAUD
        assert {k: p2["active"][k] for k in ("bits", "parity", "stop")} == \
               {k: saved[k] for k in ("bits", "parity", "stop")}
        assert p2["cfg"] == saved
    finally:
        s.close()

    # Клиент отключился: порт сам вернулся к сохранённому (до 2 с)
    p2 = _wait_port(auth, 2, lambda p: "active" not in p,
                    what="автосброс к сохранённому не сработал за 2 с")
    assert p2["cfg"] == saved


def test_net_get(auth):
    r = auth.get("/api/net")
    assert r.status_code == 200, _error(r)
    d = r.json()
    for key in ("mode", "ip", "prefix", "gw", "dns", "hostname", "web_port",
                "current"):
        assert key in d, key
    assert d["web_port"] == 80
    assert d["current"]["source"] in ("static", "dhcp")
    assert d["current"]["state"] in ("requesting", "bound")


def test_net_put_same(auth):
    """PUT тем же, что сохранено: 200, сохранённые поля не изменились."""
    d = auth.get("/api/net").json()
    body = {k: d[k] for k in ("mode", "ip", "prefix", "gw", "dns", "hostname")}
    r = auth.put("/api/net", body)
    assert r.status_code == 200, _error(r)
    d2 = r.json()
    for k in ("mode", "ip", "prefix", "gw", "dns", "hostname"):
        assert d2[k] == body[k]
    time.sleep(0.8)  # k_work 500 ms: дали сети переподняться
    r2 = auth.get("/api/net")
    assert r2.status_code == 200, _error(r2)


def test_logout(host, auth):
    r = auth.post("/api/logout")
    assert r.status_code == 204, _error(r)
    r2 = requests.get(f"http://{host}/api/info", timeout=TIMEOUT)
    assert r2.status_code == 401


def test_reboot(host, auth):
    """Reboot: 202, плата реально уходит и возвращается, cookie, созданная
    до ребута, мертва (сессии в RAM). Последний тест модуля: после него
    плата ребутится и консоль снова заблокирована.

    test_logout выше завершил сессию auth: логинимся заново и проверяем
    смерть именно этого нового sid.
    """
    r = Web.login(host)
    assert r.status_code == 204, _error(r)
    cookie = r.headers.get("Set-Cookie", "")
    assert "sid=" in cookie, r.headers
    name, _, new_sid = cookie.split(";")[0].partition("=")

    w = Web(host)
    w.s.cookies.set(name, new_sid, domain=host, path="/")

    r = w.post("/api/system/reboot")
    assert r.status_code == 202, _error(r)

    # Ребут отложен на 0.5 с: первые пробы ещё могут попасть в живую
    # систему, поэтому ждём, пока порт 80 реально закроется
    deadline = time.monotonic() + 15
    down = False
    while time.monotonic() < deadline:
        if not _port80(host):
            down = True
            break
        time.sleep(0.2)
    assert down, "плата не ушла в ребут за 15 с"

    # Ждём, пока порт 80 снова откроется (до 60 с)
    deadline = time.monotonic() + 60
    up = False
    while time.monotonic() < deadline:
        if _port80(host):
            up = True
            break
        time.sleep(1)
    assert up, "порт 80 не открылся после reboot за 60 с"

    # Сессий после ребута нет: cookie, созданная до ребута, не работает
    r = requests.get(f"http://{host}/api/info", timeout=TIMEOUT,
                     headers={"Cookie": f"{name}={new_sid}"})
    assert r.status_code == 401, r.text
