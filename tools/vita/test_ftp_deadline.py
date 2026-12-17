#!/usr/bin/env python3
"""Controlled slow-server test for the Vita runner's FTP deadline.

A local fake FTP server drips a multi-line greeting, a multi-line command
reply and an NLST listing one fragment at a time, each fragment well inside
the per-recv timeout.  Every operation must still fail at the absolute
deadline (plus a small scheduling margin), not after the sum of the delays.
Run: python tools/vita/test_ftp_deadline.py
"""
from __future__ import annotations

import ftplib
import socket
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import deploy  # noqa: E402

DEADLINE = 1.0       # seconds the client may spend
DRIP = 0.25          # gap between server fragments (far below the deadline)
MARGIN = 0.35        # allowed overshoot (thread scheduling)


class SlowServer(threading.Thread):
    def __init__(self, mode: str):
        super().__init__(daemon=True)
        self.mode = mode
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(2)
        self.port = self.listener.getsockname()[1]
        self.data_listener: socket.socket | None = None
        self.stop = threading.Event()

    def drip(self, conn: socket.socket, first: bytes, count: int, tail: bytes) -> None:
        conn.sendall(first)
        for _ in range(count):
            if self.stop.wait(DRIP):
                return
            conn.sendall(b"220-more\r\n" if tail.startswith(b"220") else b"name\r\n")
        conn.sendall(tail)

    def run(self) -> None:
        try:
            conn, _ = self.listener.accept()
        except OSError:
            return
        with conn:
            if self.mode == "greeting":
                self.drip(conn, b"220-hello\r\n", 40, b"220 ready\r\n")
                return
            conn.sendall(b"220 ready\r\n")
            reader = conn.makefile("rb")
            while not self.stop.is_set():
                line = reader.readline()
                if not line:
                    return
                cmd = line.decode().strip().upper()
                if cmd.startswith("USER"):
                    conn.sendall(b"331 pass\r\n")
                elif cmd.startswith("PASS"):
                    conn.sendall(b"230 ok\r\n")
                elif cmd.startswith("TYPE"):
                    conn.sendall(b"200 ok\r\n")
                elif cmd.startswith("PASV"):
                    self.data_listener = socket.socket()
                    self.data_listener.bind(("127.0.0.1", 0))
                    self.data_listener.listen(1)
                    port = self.data_listener.getsockname()[1]
                    conn.sendall(f"227 Entering Passive Mode (127,0,0,1,{port >> 8},{port & 255})\r\n".encode())
                elif cmd.startswith("NLST"):
                    conn.sendall(b"150 here\r\n")
                    assert self.data_listener is not None
                    data, _ = self.data_listener.accept()
                    with data:
                        for _ in range(60):
                            if self.stop.wait(DRIP):
                                return
                            data.sendall(b"na")  # a fragment with no newline yet
                            if self.stop.wait(0):
                                return
                        data.sendall(b"me\r\n")
                    conn.sendall(b"226 done\r\n")
                elif cmd.startswith("HELP"):
                    self.drip(conn, b"214-help\r\n", 40, b"214 end\r\n")
                else:
                    conn.sendall(b"500 ?\r\n")


def timed(label: str, server: SlowServer, action) -> bool:
    server.start()
    started = time.monotonic()
    deadline = started + DEADLINE
    outcome = "completed"
    ftp = deploy._CappedFTP()
    ftp.deadline = deadline
    try:
        action(ftp, server.port)
    except (OSError, EOFError, ftplib.Error) as error:
        outcome = type(error).__name__
    finally:
        ftp.abort_sockets()
        server.stop.set()
        server.listener.close()
    elapsed = time.monotonic() - started
    ok = outcome != "completed" and elapsed <= DEADLINE + MARGIN
    print(f"{'PASS' if ok else 'FAIL'} {label}: {outcome} after {elapsed:.2f} s (deadline {DEADLINE:.1f} s)")
    return ok


def greeting(ftp: deploy._CappedFTP, port: int) -> None:
    ftp.connect("127.0.0.1", port, timeout=DEADLINE)


def reply(ftp: deploy._CappedFTP, port: int) -> None:
    ftp.connect("127.0.0.1", port, timeout=DEADLINE)
    ftp.login("anonymous", "")
    ftp.sendcmd("HELP")


def listing(ftp: deploy._CappedFTP, port: int) -> None:
    ftp.connect("127.0.0.1", port, timeout=DEADLINE)
    ftp.login("anonymous", "")
    ftp.set_pasv(True)
    ftp.nlst("/")


class PausedFTP(deploy._CappedFTP):
    """Consumes already-buffered lines slowly (processing paused between them)."""

    def getline(self):
        line = super().getline()
        time.sleep(0.06)
        return line


def buffered_cases() -> list[bool]:
    results = []

    def check(label: str, fn, expect) -> None:
        try:
            fn()
            outcome = "completed"
        except expect:
            outcome = "rejected"
        except Exception as error:  # noqa: BLE001
            outcome = f"wrong error {type(error).__name__}"
        ok = outcome == "rejected"
        print(f"{'PASS' if ok else 'FAIL'} {label}: {outcome}")
        results.append(ok)

    def prebuffered_reply() -> None:
        ftp = PausedFTP()
        ftp._rx = b"214-a\r\n214-b\r\n214-c\r\n214 end\r\n"
        ftp.deadline = time.monotonic() + 0.1
        ftp.getresp()

    def expired_before_read() -> None:
        ftp = deploy._CappedFTP()
        ftp._rx = b"200 ok\r\n"
        ftp.deadline = time.monotonic() - 1
        ftp.getresp()

    def oversized_complete_line() -> None:
        ftp = deploy._CappedFTP()
        ftp._rx = b"x" * (ftp.maxline + 10) + b"\r\n"
        ftp.getline()

    check("prebuffered multi-line reply past the deadline", prebuffered_reply, socket.timeout)
    check("buffered reply with the deadline already expired", expired_before_read, socket.timeout)
    check("complete overlong control line", oversized_complete_line, ftplib.Error)
    return results


def main() -> int:
    results = [
        timed("multi-line greeting", SlowServer("greeting"), greeting),
        timed("multi-line reply", SlowServer("commands"), reply),
        timed("dripped NLST listing", SlowServer("commands"), listing),
    ] + buffered_cases()
    return 0 if all(results) else 1


if __name__ == "__main__":
    raise SystemExit(main())
