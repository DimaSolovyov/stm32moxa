"""HIL экспорт/импорта конфигурации (W5): GET/PUT /api/config.

Плата должна быть с прошивкой, где MOXA_WEB=ON, и заводским паролем
admin. Идёт до test_web (алфавитный порядок), до reboot.
Часть "net" не импортируем: повторное применение сети на ~0.5 с
рвёт линк, а логика PUT /api/net уже покрыта в test_web.py — здесь
только ports.

Без платы всё пропускается (фикстура host).
"""
import copy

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

    def put(self, path, body):
        return self.s.request("PUT", self.base + path,
                              json=body, timeout=TIMEOUT)


@pytest.fixture(scope="module")
def web(host):
    w = Web(host)
    r = w.s.post(w.base + "/api/login",
                 json={"user": "admin", "pass": WEB_PASS}, timeout=TIMEOUT)
    assert r.status_code == 204, r.text
    return w


def _port(d, n):
    for p in d["ports"]:
        if p["n"] == n:
            return p
    raise AssertionError(f"порт {n} не найден")


def test_config_get(web):
    r = web.get("/api/config")
    assert r.status_code == 200, r.text
    d = r.json()
    assert d["version"] == 1
    assert [p["n"] for p in d["ports"]] == list(range(1, NPORTS + 1))
    for p in d["ports"]:
        assert p["baud"] > 0
        assert p["bits"] in (7, 8)
        assert p["parity"] in ("N", "E", "O")
        assert p["stop"] in ("1", "1.5", "2")
    n = d["net"]
    assert n["mode"] in ("static", "dhcp")
    assert 0 <= n["prefix"] <= 32
    assert n["hostname"]


def test_config_put_roundtrip(web):
    """Импорт экспорта портов как есть: 200, конфигурация не изменилась."""
    d0 = web.get("/api/config").json()
    r = web.put("/api/config", {"version": 1, "ports": d0["ports"]})
    assert r.status_code == 200, r.text
    d1 = r.json()
    assert d1["ports"] == d0["ports"]
    assert d1["net"] == d0["net"]


def test_config_put_change(web):
    """Смена порта 1: импорт применяется, остальные не тронуты.
    В конце возвращаем исходные значения."""
    d0 = web.get("/api/config").json()
    new = dict(_port(d0, 1))
    new.update(baud=19200, bits=7, parity="E", stop="2")

    r = web.put("/api/config", {"version": 1, "ports": [new]})
    assert r.status_code == 200, r.text
    d1 = r.json()
    assert (_port(d1, 1)["baud"], _port(d1, 1)["bits"],
            _port(d1, 1)["parity"], _port(d1, 1)["stop"]) == (19200, 7, "E", "2")
    for n in range(2, NPORTS + 1):
        assert _port(d1, n) == _port(d0, n)

    r = web.put("/api/config", {"version": 1, "ports": d0["ports"]})
    assert r.status_code == 200, r.text
    assert r.json()["ports"] == d0["ports"]


def test_config_put_bad_parity(web):
    d0 = web.get("/api/config").json()
    ports = copy.deepcopy(d0["ports"])
    ports[0]["parity"] = "X"
    r = web.put("/api/config", {"version": 1, "ports": ports})
    assert r.status_code == 400
    assert r.json()["error"]


def test_config_put_bad_version(web):
    r = web.put("/api/config", {"version": 99, "ports": []})
    assert r.status_code == 400
    assert r.json()["error"]


def test_config_put_empty(web):
    r = web.put("/api/config", {"version": 1})
    assert r.status_code == 400
    assert r.json()["error"]
