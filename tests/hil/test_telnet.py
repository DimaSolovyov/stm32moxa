"""Telnet-консоль (порт 23) и login на всех консолях (W0.6).

Штатный telnet-бэкенд без пароля, доступ закрыт root-командой
`login`: и UART, и telnet стартуют заблокированными (промпт login: ,
принимается только пароль, без слова login), один успешный логин на
любой консоли разблокирует все до logout/ребута.
После теста пароль admin, консоли заблокированы.
"""
import socket
import time

TELNET_PORT = 23
PROMPT_TELNET = b"telnet:~$ "
PROMPT_LOGIN = b"login: "


def _strip_iac(data):
    """Вычесть telnet-переговоры (IAC ...): клиент простой и не отвечает
    на них, но сервер может слать их в потоке."""
    out = bytearray()
    i = 0
    n = len(data)
    while i < n:
        b = data[i]
        if b == 0xFF and i + 1 < n:
            cmd = data[i + 1]
            if cmd in (0xF8, 0xF9, 0xFB, 0xFC):  # WONT/WILL/DO/DONT + опция
                i += 3
                continue
            if cmd == 0xFD:  # SB ... IAC SE
                j = data.find(b"\xff\xf5", i + 2)
                i = n if j < 0 else j + 2
                continue
            i += 2  # IAC IAC и неизвестное: пропустить пару
            continue
        out.append(b)
        i += 1
    return bytes(out)


class TelnetConsole:
    """Минимальный telnet-клиент: обычный TCP-сокет без переговоров.

    Штатный бэкенд Zephyr ничего не слал при подключении и не эхо-ит
    ввод (мы не шлём DO ECHO), поэтому command() просто собирает вывод
    до следующего промпта. Промпт считаем по количеству, чтобы не
    зависеть от возможного стартового промпта после connect.
    """

    def __init__(self, host, port=TELNET_PORT, timeout=5.0):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.buf = b""

    def close(self):
        self.sock.close()

    def _drain(self, wait=0.2):
        self.sock.settimeout(wait)
        closed = False
        try:
            while True:
                chunk = self.sock.recv(4096)
                if not chunk:
                    closed = True
                    break
                self.buf += chunk
        except (socket.timeout, TimeoutError):
            pass
        self.buf = _strip_iac(self.buf)
        if closed:
            raise OSError("telnet: плата закрыла соединение")

    def command(self, line, timeout=5.0, prompt=PROMPT_TELNET):
        """Отправить строку, дождаться нового промпта, вернуть вывод
        между предыдущим и новым промптом (без обоих)."""
        self._drain(0.3)
        n = self.buf.count(prompt)
        self.sock.sendall(line.encode() + b"\r\n")
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self._drain(0.2)
            if self.buf.count(prompt) > n:
                break
        idx = 0
        for _ in range(n):
            idx = self.buf.find(prompt, idx) + len(prompt)
        out = self.buf[idx:]
        cut = out.find(prompt)
        return out[:cut if cut >= 0 else len(out)]


def test_telnet(host, console):
    t = None
    try:
        # Фикстура залогинилась с UART: консоли открыты. Запираем все.
        console.send("logout")

        # В locked-режиме UART не принимает ничего кроме login: строка
        # уходит в обработчик login как пароль (select-mode), таблица
        # портов не печатается. Проверка по заголовку таблицы: имена
        # портов строчные (usart2, uart7...), заголовок — строчные
        # "Port"/"UART" не встречаются в locked-выводе.
        out = console.send("port list")
        assert "UART" not in out, out

        # Первый telnet-клиент
        t = TelnetConsole(host)

        # Locked: всё кроме login не работает; в locked-режиме вводится
        # только пароль (строка без слова login), промпт login:
        out = t.command("port list", prompt=PROMPT_LOGIN)
        assert b"UART" not in out, out

        out = t.command("wrong", prompt=PROMPT_LOGIN)
        assert b"incorrect password" in out, out

        out = t.command("admin", prompt=PROMPT_TELNET)
        assert b"login ok" in out, out

        out = t.command("port list")
        assert b"UART" in out, out  # заголовок таблицы

        # Один логин по telnet открывает и UART-консоль
        out = console.run("port list")
        assert "UART" in out, out  # заголовок таблицы

        # Второй клиент бэкенд отключает
        s2 = socket.create_connection((host, TELNET_PORT), timeout=3)
        s2.settimeout(1)
        got = b""
        eof = False
        try:
            deadline = time.monotonic() + 4
            while time.monotonic() < deadline:
                try:
                    chunk = s2.recv(4096)
                except (socket.timeout, TimeoutError):
                    continue
                if not chunk:
                    eof = True
                    break
                got += chunk
        finally:
            s2.close()
        assert eof, f"второго клиента надо было закрыть, получено: {got[:64]!r}"

        # Смена пароля, вход с новым, возврат на admin
        out = t.command("passwd admin hil_tmp_123")
        assert b"password changed" in out, out

        t.command("logout", prompt=PROMPT_LOGIN)
        out = t.command("hil_tmp_123", prompt=PROMPT_TELNET)
        assert b"login ok" in out, out

        out = t.command("passwd hil_tmp_123 admin")
        assert b"password changed" in out, out
    finally:
        # Восстановить: пароль admin, консоли заблокированы
        if t is not None:
            try:
                t.command("logout", prompt=PROMPT_LOGIN, timeout=5)
            except OSError:
                pass
            finally:
                t.close()
