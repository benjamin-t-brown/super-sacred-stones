#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Deploy the FE8 Vita test build to a PS Vita running VitaCompanion.

VitaCompanion exposes an FTP server on port 1337 and a plain-text command
server on port 1338.  The first deployment extracts the VPK into
ux0:temp/<TITLEID>, uploads that directory and promotes it to LiveArea.  Later
deployments quit the running app, upload the new eboot.bin to
ux0:app/<TITLEID>/ and launch it again.

The script is also imported by tools/port/test_harness.py (--target vita-hw).
"""

from __future__ import annotations

import argparse
import contextlib
import ftplib
import gzip
import hashlib
import io
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zipfile

DEFAULT_IP = os.environ.get("FE8_VITA_IP", "192.168.0.148")
FTP_PORT = 1337
CMD_PORT = 1338
CONNECT_TIMEOUT = 3.0
TRANSFER_TIMEOUT = 30.0
TITLE_ID = "FE8GMEU01"
DATA_DEVICE = "ux0:"
DATA_DIR = "ux0:data/super-sacred-stones"
TEST_DIR = DATA_DIR + "/test"
RUN_DIR = TEST_DIR + "/run"
FIXTURES_DIR = TEST_DIR + "/fixtures"
ROM_NAME = "fe8_eu.gba"
ROM_REGION = "eu"  # None: the ROM is a hack with no checked-in SHA-1
LOG_NAME = "fe8_eu.log"
APP_DIR = "ux0:app/" + TITLE_ID
TEMP_APP_DIR = "ux0:temp/" + TITLE_ID
CERULEAN_TITLE_ID = "FECCUS001"
# title id -> (data directory, ROM file name, ROM region to verify, log name)
TITLES = {
    "FE8GMEU01": ("ux0:data/super-sacred-stones", "fe8_eu.gba", "eu", "fe8_eu.log"),
    CERULEAN_TITLE_ID: ("ux0:data/cerulean-crescent", "CeruleanCrescent.gba", None, "fe8_us.log"),
}

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_VPK = REPO_ROOT / "build-vita-test-eu" / "fe8.vpk"
DEFAULT_CC_VPK = REPO_ROOT / "build-cc-vita-test" / "fe8.vpk"
EXPECTED_EU_SHA1 = "51b166dcca231369d7f98000766746dd4b98839c"
BLOCKED_MESSAGE = "Vita unreachable at {ip}, please wake it and leave it on the home screen"

def select_title(title_id: str) -> None:
    """Point every path and the app commands at one of the TITLES."""
    global TITLE_ID, DATA_DIR, TEST_DIR, RUN_DIR, FIXTURES_DIR, ROM_NAME, ROM_REGION, LOG_NAME
    global APP_DIR, TEMP_APP_DIR
    if title_id not in TITLES:
        raise ValueError(f"unsupported title id {title_id!r}; expected one of {', '.join(TITLES)}")
    TITLE_ID = title_id
    DATA_DIR, ROM_NAME, ROM_REGION, LOG_NAME = TITLES[title_id]
    TEST_DIR = DATA_DIR + "/test"
    RUN_DIR = TEST_DIR + "/run"
    FIXTURES_DIR = TEST_DIR + "/fixtures"
    APP_DIR = "ux0:app/" + title_id
    TEMP_APP_DIR = "ux0:temp/" + title_id


# Deploy paths use native Vita device paths (ux0:...), while FTP commands use
# an absolute slash before the device name (/ux0:/...).
def ftp_path(path: str) -> str:
    path = path.replace("\\", "/")
    match = re.match(r"^/?(ux0|ur0|uma0|imc0|xmc0|grw0):(.*)$", path)
    if match:
        device, rest = match.group(1), match.group(2)
        if not rest.startswith("/"):
            rest = "/" + rest
        return f"/{device}:{rest}"
    if not path.startswith("/"):
        path = "/" + path
    return path


def native_path(path: str) -> str:
    path = path.replace("\\", "/")
    if path.startswith("/"):
        return path[1:]
    return path


def parse_sfo_title_id(data: bytes) -> str:
    """Return TITLE_ID from a Vita param.sfo (PSF) blob."""
    if len(data) < 20 or data[:4] != b"\0PSF":
        raise ValueError("sce_sys/param.sfo is not a PSF file")
    version, keys_off, data_off, count = struct.unpack_from("<4I", data, 4)
    if version != 0x00000101 or count > 4096:
        raise ValueError("sce_sys/param.sfo has an unsupported format")
    for index in range(count):
        entry_off = 20 + index * 16
        if entry_off + 16 > len(data):
            raise ValueError("sce_sys/param.sfo has a truncated entry table")
        key_off, fmt, length, _max_len, value_off = struct.unpack_from("<HHIII", data, entry_off)
        key_start = keys_off + key_off
        if key_start >= len(data):
            raise ValueError("sce_sys/param.sfo has an invalid key offset")
        key_end = data.find(b"\0", key_start)
        if key_end < 0:
            raise ValueError("sce_sys/param.sfo has an unterminated key")
        if data[key_start:key_end] == b"TITLE_ID":
            if fmt != 0x0204:
                raise ValueError("sce_sys/param.sfo TITLE_ID is not a UTF-8 string")
            value_start = data_off + value_off
            value_end = value_start + length
            if value_end > len(data):
                raise ValueError("sce_sys/param.sfo has a truncated TITLE_ID")
            value = data[value_start:value_end].split(b"\0", 1)[0]
            return value.decode("ascii")
    raise ValueError("sce_sys/param.sfo has no TITLE_ID")


def vpk_title_id(vpk: Path) -> str:
    """TITLE_ID from the VPK's sce_sys/param.sfo."""
    try:
        with zipfile.ZipFile(vpk) as archive:
            return parse_sfo_title_id(archive.read("sce_sys/param.sfo"))
    except (OSError, KeyError, zipfile.BadZipFile) as error:
        raise ValueError(f"could not read sce_sys/param.sfo from {vpk}: {error}") from error


def file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
        while chunk := stream.read(1 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def vpk_elf(vpk: Path) -> tuple[Path | None, str]:
    """The linked ELF of the build that produced `vpk`, with a verdict.

    The build writes fe8_vita.stamp (packaging/vita/stamp.cmake) after packing
    the VPK, recording the SHA-256 of the ELF and of the SELF packed from it.
    The ELF is accepted only when the stamp, the ELF file, the build's SELF
    and the VPK's eboot.bin all agree; otherwise symbolization is disabled.
    """
    vpk = Path(vpk).resolve()
    build = vpk.parent
    elf, self_path, stamp = build / "fe8_vita", build / "fe8_vita.self", build / "fe8_vita.stamp"
    if not (elf.is_file() and self_path.is_file() and stamp.is_file()):
        return None, f"no fe8_vita/fe8_vita.self/fe8_vita.stamp next to {vpk}"
    try:
        values = dict(line.split("=", 1) for line in stamp.read_text(encoding="utf-8").split() if "=" in line)
        with zipfile.ZipFile(vpk) as archive:
            eboot = archive.read("eboot.bin")
    except (OSError, KeyError, zipfile.BadZipFile) as error:
        return None, f"cannot read the build stamp or eboot.bin from {vpk}: {error}"
    if hashlib.sha256(eboot).hexdigest() != values.get("self_sha256"):
        return None, f"{vpk} eboot.bin does not match the build stamp; rebuild the VPK"
    if file_sha256(self_path) != values.get("self_sha256"):
        return None, f"{self_path} does not match the build stamp; rebuild the VPK"
    if file_sha256(elf) != values.get("elf_sha256"):
        return None, f"{elf} does not match the build stamp; rebuild the VPK"
    return elf, f"{elf} (build stamp ties it to the deployed VPK's eboot.bin)"


def expected_sha1(region: str = "eu") -> str:
    path = REPO_ROOT / f"fe8_{region}.sha1"
    try:
        return path.read_text(encoding="utf-8").split()[0].lower()
    except OSError:
        return EXPECTED_EU_SHA1


def verify_rom(path: Path, region: str = "eu") -> str:
    path = Path(path)
    if not path.is_file():
        raise ValueError(f"ROM not found: {path}")
    digest = hashlib.sha1()
    with path.open("rb") as stream:
        while chunk := stream.read(1 << 20):
            digest.update(chunk)
    actual = digest.hexdigest()
    expected = expected_sha1(region)
    if actual != expected:
        raise ValueError(f"ROM SHA-1 mismatch for {path}: expected {expected}, got {actual}")
    return actual


class VitaUnreachable(Exception):
    pass


class _CappedFTP(ftplib.FTP):
    """ftplib.FTP whose every network step is bounded by an absolute deadline.

    `deadline` (a time.monotonic() value, or None) is re-read before each
    blocking call: the control-socket reads and writes, the passive data
    connection's connect, and every chunk of a transfer.  Nothing runs on
    another thread, so ftplib's state is only ever touched by the caller; a
    step that cannot finish raises socket.timeout and the caller drops the
    session with abort_sockets().
    """

    def __init__(self):
        self._rx = b""  # control-connection bytes read but not yet consumed
        super().__init__()
        self.conns: list[socket.socket] = []
        self.deadline: float | None = None

    def _left(self) -> float:
        """Seconds the next blocking step may take."""
        if self.deadline is None:
            return TRANSFER_TIMEOUT
        left = self.deadline - time.monotonic()
        if left <= 0:
            raise socket.timeout("deadline reached")
        return min(left, TRANSFER_TIMEOUT)

    def connect(self, host="", port=0, timeout=-999, source_address=None):
        # The caller passes the time that remains; the welcome line is read
        # under the same timeout (ftplib sets it on the socket).
        return super().connect(host, port, min(timeout, self._left()) if timeout != -999 else self._left(),
                               source_address)

    def getline(self):
        """One control-connection line, every recv bounded by the deadline.

        ftplib reads through a buffered file whose socket timeout applies per
        recv, so a server dripping a multi-line reply could run far past the
        deadline; here the time that remains is re-read before each recv.
        """
        # Even a line that is already buffered is only returned while the
        # deadline still holds.
        self._left()
        while b"\n" not in self._rx:
            if len(self._rx) > self.maxline:
                raise ftplib.Error(f"got more than {self.maxline} bytes")
            if self.sock is None:
                raise EOFError
            self.sock.settimeout(self._left())
            chunk = self.sock.recv(4096)
            if not chunk:
                raise EOFError
            self._rx += chunk
        raw, _, self._rx = self._rx.partition(b"\n")
        if len(raw) > self.maxline:
            raise ftplib.Error(f"got more than {self.maxline} bytes")
        self._left()
        line = (raw + b"\n").decode(self.encoding)
        if self.debugging > 1:
            print("*get*", self.sanitize(line))
        if line[-2:] == "\r\n":
            line = line[:-2]
        elif line[-1:] in "\r\n":
            line = line[:-1]
        return line

    def putline(self, line):
        if self.sock is not None:
            self.sock.settimeout(self._left())
        return super().putline(line)

    def getresp(self):
        if self.sock is not None:
            self.sock.settimeout(self._left())
        resp = super().getresp()
        self._left()  # a reply that completed past the deadline is a timeout
        return resp

    def makepasv(self):
        result = super().makepasv()
        # ftplib opens the data connection right after this returns, using
        # self.timeout: give it the time that remains now, not the time that
        # remained when the previous command was issued.
        self.timeout = self._left()
        return result

    def ntransfercmd(self, cmd, rest=None):
        conn, size = super().ntransfercmd(cmd, rest)
        self.conns = [c for c in self.conns if c.fileno() != -1]
        self.conns.append(conn)
        return conn, size

    def retrbinary(self, cmd, callback, blocksize=8192, rest=None):
        self.voidcmd("TYPE I")
        with self.transfercmd(cmd, rest) as conn:
            while True:
                conn.settimeout(self._left())
                data = conn.recv(blocksize)
                if not data:
                    break
                callback(data)
        return self.voidresp()

    def storbinary(self, cmd, fp, blocksize=8192, callback=None, rest=None):
        self.voidcmd("TYPE I")
        with self.transfercmd(cmd, rest) as conn:
            while True:
                buf = fp.read(blocksize)
                if not buf:
                    break
                conn.settimeout(self._left())
                conn.sendall(buf)
                if callback:
                    callback(buf)
        return self.voidresp()

    def retrlines(self, cmd, callback=None):
        if callback is None:
            callback = ftplib.print_line
        self.sendcmd("TYPE A")
        with self.transfercmd(cmd) as conn:
            pending = b""
            while True:
                # Listings are bounded chunk by chunk, not line by line: a
                # slow server cannot stretch one readline past the deadline.
                conn.settimeout(self._left())
                chunk = conn.recv(8192)
                if not chunk:
                    break
                pending += chunk
                while b"\n" in pending:
                    self._left()
                    raw, _, pending = pending.partition(b"\n")
                    if len(raw) > self.maxline:
                        raise ftplib.Error(f"got more than {self.maxline} bytes")
                    line = raw.decode(self.encoding)
                    callback(line[:-1] if line.endswith("\r") else line)
                if len(pending) > self.maxline:
                    raise ftplib.Error(f"got more than {self.maxline} bytes")
            if pending:
                callback(pending.decode(self.encoding))
        self._left()
        return self.voidresp()

    def abort_sockets(self) -> None:
        """Close every socket now (no QUIT); called by the thread that owns us."""
        for sock in [self.sock, *self.conns]:
            if sock is None:
                continue
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                sock.close()
            except OSError:
                pass
        self.conns.clear()
        self.sock = None
        self.file = None


class Vita:
    """A connected VitaCompanion command/FTP session."""

    def __init__(self, ip: str = DEFAULT_IP, timeout: float = CONNECT_TIMEOUT):
        self.ip = ip
        self.connect_timeout = timeout
        self.ftp: _CappedFTP | None = None
        self._deadline: float | None = None
        self.log: list[str] = []

    def note(self, message: str) -> None:
        stamp = time.strftime("%H:%M:%S")
        line = f"[{stamp}] {message}"
        self.log.append(line)
        print(line, file=sys.stderr, flush=True)

    def probe_ports(self) -> None:
        """Step 0: require both VitaCompanion ports within the connect timeout."""
        failed = None
        for port in (FTP_PORT, CMD_PORT):
            try:
                with socket.create_connection((self.ip, port), timeout=self.connect_timeout):
                    pass
            except OSError as error:
                failed = f"{port}: {error}"
                break
        if failed is not None:
            message = BLOCKED_MESSAGE.format(ip=self.ip)
            self.note(f"port check failed ({failed})")
            raise VitaUnreachable(message)

    def command(self, text: str, timeout: float = TRANSFER_TIMEOUT) -> str:
        with socket.create_connection((self.ip, CMD_PORT), timeout=self.connect_timeout) as sock:
            sock.settimeout(timeout)
            sock.sendall((text.rstrip("\r\n") + "\n").encode("ascii"))
            chunks: list[bytes] = []
            while True:
                try:
                    data = sock.recv(4096)
                except socket.timeout:
                    break
                if not data:
                    break
                chunks.append(data)
                if data.endswith(b"\n"):
                    # Commands return one response line; keep reading if more.
                    sock.settimeout(0.2)
            response = b"".join(chunks).decode("utf-8", errors="replace").strip()
        self.note(f"command {text!r} -> {response!r}")
        return response

    def connect(self) -> "Vita":
        self.probe_ports()
        response = self.command("nosleep on")
        if "enabled" not in response.lower():
            raise VitaUnreachable(BLOCKED_MESSAGE.format(ip=self.ip))
        self.open_ftp()
        return self

    def _remaining(self) -> float:
        """Seconds left before the active deadline (unbounded when none)."""
        if self._deadline is None:
            return TRANSFER_TIMEOUT
        remaining = self._deadline - time.monotonic()
        if remaining <= 0:
            raise socket.timeout("deadline reached")
        return remaining

    def open_ftp(self) -> None:
        """Connect/login if needed and point the session at the active
        deadline.  Inside capped() every step uses the time that remains."""
        if self.ftp is None:
            ftp = _CappedFTP()
            ftp.deadline = self._deadline
            self.ftp = ftp
            try:
                ftp.connect(self.ip, FTP_PORT, timeout=self._remaining())
                ftp.login("anonymous", "")
                ftp.set_pasv(True)
            except BaseException:
                self.abort_ftp()
                raise
        self.ftp.deadline = self._deadline

    @contextlib.contextmanager
    def capped(self, deadline: float):
        """Bound everything inside the block to the absolute time.monotonic()
        `deadline`: connect, login, commands, passive data connections and
        every transfer chunk use the time that remains (see _CappedFTP).  A
        failed or timed-out session is closed without QUIT so the next call
        reconnects instead of reusing a half-finished transfer."""
        self._deadline = deadline
        if self.ftp is not None:
            self.ftp.deadline = deadline
        try:
            self._remaining()
            yield
            if time.monotonic() > deadline:
                raise socket.timeout("deadline reached")
        except (OSError, EOFError, ftplib.Error):
            self.abort_ftp()
            raise
        finally:
            self._deadline = None
            if self.ftp is not None:
                self.ftp.deadline = None

    def abort_ftp(self) -> None:
        """Drop the FTP session immediately (no QUIT round trip)."""
        ftp, self.ftp = self.ftp, None
        if ftp is not None:
            ftp.abort_sockets()

    def close(self) -> None:
        if self.ftp is not None:
            try:
                self.ftp.quit()
            except Exception:
                pass
            self.abort_ftp()

    # ---- VitaCompanion commands -------------------------------------------------
    def quit_app(self) -> str:
        response = self.command(f"quit {TITLE_ID}")
        if response.lower().startswith("quit"):
            time.sleep(1.0)
        return response

    def launch_app(self) -> None:
        # With the display off the launch is accepted but the app never runs.
        self.command("screen on")
        time.sleep(1.0)
        response = self.command(f"launch {TITLE_ID}")
        if "Launched" not in response:
            raise RuntimeError(f"could not launch {TITLE_ID}: {response}")
        self.note(f"launched {TITLE_ID}")

    # ---- FTP helpers ------------------------------------------------------------
    def ensure_dir(self, path: str) -> None:
        self.open_ftp()
        assert self.ftp is not None
        path = path.replace("\\", "/").lstrip("/").rstrip("/")
        if not path:
            return
        match = re.match(r"^(ux0|ur0|uma0|imc0|xmc0|grw0):(.*)$", path)
        if match:
            parts = [match.group(1) + ":"] + [p for p in match.group(2).split("/") if p]
        else:
            parts = [p for p in path.split("/") if p]
        current = ""
        for part in parts:
            current = f"{current}/{part}" if current else part
            if current.endswith(":"):
                continue
            try:
                self.ftp.mkd(ftp_path(current))
            except ftplib.error_perm as error:
                # Existing directories return an error.
                if "550" not in str(error) and "521" not in str(error):
                    raise
                try:
                    self.ftp.nlst(ftp_path(current))
                except ftplib.error_perm:
                    raise

    def exists(self, path: str) -> bool:
        self.open_ftp()
        assert self.ftp is not None
        # ftpvita's SIZE implementation stalls, so check directory listings.
        remote = ftp_path(path).rstrip("/")
        parent, _, name = remote.rpartition("/")
        return name in self.listdir(parent or "/")

    def size(self, path: str) -> int | None:
        # ftpvita does not answer SIZE reliably; callers use listings instead.
        return None

    def listdir(self, path: str) -> list[str]:
        self.open_ftp()
        assert self.ftp is not None
        try:
            entries = self.ftp.nlst(ftp_path(path))
        except ftplib.error_perm:
            return []
        names = []
        for entry in entries:
            entry = entry.replace("\\", "/").rstrip("/")
            name = entry.split("/")[-1]
            if name not in ("", ".", ".."):
                names.append(name)
        return names

    def upload_file(self, local: Path | str, remote: str, blocksize: int = 65536) -> None:
        self.open_ftp()
        assert self.ftp is not None
        local = Path(local)
        with local.open("rb") as stream:
            self.ftp.storbinary(f"STOR {ftp_path(remote)}", stream, blocksize=blocksize)

    def upload_bytes(self, data: bytes, remote: str) -> None:
        self.open_ftp()
        assert self.ftp is not None
        self.ftp.storbinary(f"STOR {ftp_path(remote)}", io.BytesIO(data), blocksize=65536)

    def download_bytes(self, remote: str) -> bytes | None:
        self.open_ftp()
        assert self.ftp is not None
        buffer = io.BytesIO()
        try:
            self.ftp.retrbinary(f"RETR {ftp_path(remote)}", buffer.write, blocksize=65536)
        except ftplib.error_perm:
            return None
        return buffer.getvalue()

    def download_file(self, remote: str, local: Path | str, blocksize: int = 65536) -> bool:
        self.open_ftp()
        assert self.ftp is not None
        local = Path(local)
        local.parent.mkdir(parents=True, exist_ok=True)
        try:
            with local.open("wb") as stream:
                self.ftp.retrbinary(f"RETR {ftp_path(remote)}", stream.write, blocksize=blocksize)
            return True
        except ftplib.error_perm:
            if local.exists() and local.stat().st_size == 0:
                answer = local.unlink(missing_ok=True)
            return False
        except ftplib.error_temp:
            return False

    def remove(self, path: str) -> bool:
        self.open_ftp()
        assert self.ftp is not None
        try:
            self.ftp.delete(ftp_path(path))
            return True
        except ftplib.error_perm:
            return False

    def clear_dir(self, path: str) -> None:
        self.open_ftp()
        assert self.ftp is not None
        self.ensure_dir(path)
        for name in self.listdir(path):
            child = f"{path.rstrip('/')}/{name}"
            remote = ftp_path(child)
            try:
                self.ftp.delete(remote)
                continue
            except ftplib.error_perm:
                pass
            # A subdirectory: empty it recursively and remove it.
            self.clear_dir(child)
            try:
                self.ftp.rmd(remote)
            except ftplib.error_perm:
                pass

    # ---- Deployment -------------------------------------------------------------
    def install_vpk(self, vpk: Path) -> None:
        vpk = Path(vpk).resolve()
        if not vpk.is_file():
            raise ValueError(f"VPK not found: {vpk}")
        try:
            archive = zipfile.ZipFile(vpk)
        except zipfile.BadZipFile as error:
            raise ValueError(f"invalid VPK {vpk}: {error}") from error
        with archive:
            names = {info.filename for info in archive.infolist()}
            if "eboot.bin" not in names or "sce_sys/param.sfo" not in names:
                raise ValueError(f"{vpk} is not a Vita VPK (missing eboot.bin or sce_sys/param.sfo)")
            title_id = parse_sfo_title_id(archive.read("sce_sys/param.sfo"))
            if title_id != TITLE_ID:
                raise ValueError(f"{vpk} installs title {title_id!r}, expected {TITLE_ID!r}")
            for info in archive.infolist():
                name = info.filename.replace("\\", "/")
                if (not name or name.startswith("/") or re.match(r"^[A-Za-z]:", name)
                        or ":" in name or any(part == ".." for part in name.split("/"))):
                    raise ValueError(f"unsafe path in VPK: {info.filename!r}")
            self.note(f"installing {vpk} into {TEMP_APP_DIR} (upload + promote)")
            with tempfile.TemporaryDirectory(prefix="fe8-vita-install-") as staging:
                root = Path(staging).resolve()
                archive.extractall(root)
                self.ensure_dir(TEMP_APP_DIR)
                self.clear_dir(TEMP_APP_DIR)
                for directory, _subdirs, files in os.walk(root):
                    rel_dir = Path(directory).relative_to(root)
                    remote_dir = TEMP_APP_DIR + ("/" + rel_dir.as_posix() if rel_dir.as_posix() != "." else "")
                    self.ensure_dir(remote_dir)
                    for filename in files:
                        local = Path(directory) / filename
                        remote = remote_dir + "/" + filename
                        self.upload_file(local, remote)
        self.ftp_sync()
        if self.exists(APP_DIR + "/eboot.bin"):
            # Promoting over an installed title refreshes only icon0.png; the
            # boot image (pic0.png) and LiveArea are registered on a fresh
            # install only. Uninstalling removes ux0:app/<TITLEID> and its
            # ur0:appmeta entry but not the ROM, saves and settings in
            # ux0:data.
            response = self.command(f"uninstall {TITLE_ID}")
            if "Uninstalled" not in response:
                raise RuntimeError(f"uninstall failed: {response}")
        response = self.command(f"promote {TEMP_APP_DIR}")
        if "Promoted" not in response:
            raise RuntimeError(f"promote failed: {response}")
        time.sleep(1.5)
        if not self.exists(APP_DIR + "/eboot.bin"):
            raise RuntimeError(f"app {TITLE_ID} was not found at {APP_DIR} after promotion")

    def ftp_sync(self) -> None:
        self.open_ftp()
        assert self.ftp is not None
        try:
            self.ftp.voidcmd("NOOP")
        except ftplib.all_errors:
            pass

    def vpk_eboot(self, vpk: Path) -> bytes:
        vpk = Path(vpk).resolve()
        try:
            with zipfile.ZipFile(vpk) as archive:
                return archive.read("eboot.bin")
        except (OSError, KeyError, zipfile.BadZipFile) as error:
            raise ValueError(f"could not read eboot.bin from {vpk}: {error}") from error

    def deploy_vpk(self, vpk: Path, force_install: bool = False) -> None:
        """Install the VPK once, then quit, upload eboot.bin and launch."""
        vpk = Path(vpk).resolve()
        if not vpk.is_file():
            raise ValueError(f"VPK not found: {vpk}")
        # The fast path overwrites the installed eboot.bin, so prove the VPK
        # belongs to this title before touching anything on the Vita.
        title_id = vpk_title_id(vpk)
        if title_id != TITLE_ID:
            raise ValueError(f"{vpk} has TITLE_ID {title_id!r}, expected {TITLE_ID!r}; "
                             f"refusing to overwrite the installed app")
        if force_install or not self.exists(APP_DIR + "/eboot.bin"):
            self.quit_app()
            self.install_vpk(vpk)
        self.quit_app()
        self.note(f"uploading eboot.bin from {vpk} to {APP_DIR}")
        self.upload_bytes(self.vpk_eboot(vpk), APP_DIR + "/eboot.bin")
        self.launch_app()

    # ---- Data files -------------------------------------------------------------
    def ensure_rom(self, rom: Path | None) -> None:
        remote = f"{DATA_DIR}/{ROM_NAME}"
        if self.exists(remote):
            return
        if rom is None:
            raise ValueError(f"Vita ROM missing ({remote}); pass --rom PATH")
        if ROM_REGION:
            verify_rom(rom, ROM_REGION)
        self.note(f"uploading ROM {rom} to {remote} ({Path(rom).stat().st_size} bytes)")
        self.ensure_dir(DATA_DIR)
        self.upload_file(rom, remote, blocksize=131072)

    def remote_crash_dumps(self) -> list[str]:
        return sorted(name for name in self.listdir("ux0:data") if name.endswith(".psp2dmp"))

    def fetch_crash_dumps(self, directory: Path, before: set[str], elf: Path | None = None) -> list[str]:
        """Fetch newly appeared crash dumps and decode them when possible."""
        reports: list[str] = []
        new_dumps = [name for name in self.remote_crash_dumps() if name not in before]
        for name in new_dumps:
            local = directory / name
            if not self.download_file(f"ux0:data/{name}", local):
                continue
            report = decode_crash_dump(local, elf)
            reports.append(report)
            (directory / (name + ".txt")).write_text(report + "\n", encoding="utf-8")
            self.note(report)
        return reports

    def fetch_run(self, directory: Path, log_name: str | None = None) -> None:
        log_name = log_name or LOG_NAME
        directory.mkdir(parents=True, exist_ok=True)
        for name in self.listdir(RUN_DIR):
            self.download_file(f"{RUN_DIR}/{name}", directory / name)
        data_names = self.listdir(DATA_DIR)
        for candidate in (log_name, log_name + ".old"):
            if candidate in data_names:
                self.download_file(f"{DATA_DIR}/{candidate}", directory / candidate)


def decode_crash_dump(path: Path, elf: Path | None = None) -> str:
    """Decode a psp2dmp with vita-parse-core, or report its raw PC via addr2line."""
    path = Path(path)
    tool = shutil.which("vita-parse-core") or os.environ.get("VITA_PARSE_CORE")
    if tool:
        try:
            result = subprocess.run([tool, str(path)], capture_output=True, text=True, timeout=60)
            output = (result.stdout + result.stderr).strip()
            if output:
                return f"{path.name}: vita-parse-core:\n{output}"
        except (OSError, subprocess.SubprocessError) as error:
            return f"{path.name}: vita-parse-core failed: {error}"
    # Fallback: psp2dmp is a gzip-compressed ELF core file. Its
    # THREAD_REG_INFO note is a 12-byte header, then per thread its UID and
    # r0-r15 (SP at 0x44, LR at 0x48, PC at 0x4C of the note). Map PC and LR to
    # the linked ELF with addr2line. The system loads the app's code at a
    # different base on each launch (MODULE_INFO has it), so addresses are
    # moved back to the ELF's link address first. A data abort can be imprecise
    # (the PC is a few instructions past the faulting access), so the registers
    # are listed too: a raw 0x08xxxxxx value is an untranslated GBA ROM pointer.
    try:
        data = path.read_bytes()
        if data[:2] == b"\x1f\x8b":
            data = gzip.decompress(data)
    except (OSError, gzip.BadGzipFile):
        data = b""
    raw_pc = None
    raw_lr = None
    regs = None
    text_base = None
    if data[:4] == b"\x7fELF" and len(data) >= 52:
        e_phoff = struct.unpack_from("<I", data, 28)[0]
        e_phentsize, e_phnum = struct.unpack_from("<HH", data, 42)
        for index in range(e_phnum):
            if e_phoff + (index + 1) * e_phentsize > len(data):
                break
            p_type, p_offset, _vaddr, _paddr, p_filesz = struct.unpack_from("<5I", data, e_phoff + index * e_phentsize)
            if p_type != 4:
                continue
            pos, end = p_offset, min(len(data), p_offset + p_filesz)
            while pos + 12 <= end:
                namesz, descsz, _ntype = struct.unpack_from("<3I", data, pos)
                name = data[pos + 12:pos + 12 + namesz].rstrip(b"\0")
                desc_off = pos + 12 + ((namesz + 3) // 4 * 4)
                desc = data[desc_off:desc_off + descsz]
                if name == b"MODULE_INFO" and text_base is None:
                    at = desc.find(b"fe8_vita\0")
                    if at >= 0 and at + 0x38 <= len(desc):
                        text_base = struct.unpack_from("<I", desc, at + 0x34)[0]
                if name == b"THREAD_REG_INFO" and len(desc) >= 0x50 and raw_pc is None:
                    candidate = struct.unpack_from("<16I", desc, 0x10)
                    if 0x81000000 <= candidate[15] < 0x90000000:
                        regs = candidate
                        raw_pc = candidate[15] & ~1
                        raw_lr = candidate[14] & ~1
                pos = desc_off + ((descsz + 3) // 4 * 4)
    if raw_pc is None:
        match = re.search(r"-0x([0-9a-fA-F]+)-", path.name)
        if match:
            raw_pc = int(match.group(1), 16) & 0xFFFFFFFF
    if raw_pc is None:
        return f"{path.name}: no vita-parse-core and no PC could be extracted"
    addr2line = shutil.which("arm-vita-eabi-addr2line")
    if not addr2line:
        vitasdk = os.environ.get("VITASDK", r"C:\progs\vitasdk")
        candidate = Path(vitasdk) / "bin" / ("arm-vita-eabi-addr2line.exe" if os.name == "nt" else "arm-vita-eabi-addr2line")
        if candidate.is_file():
            addr2line = str(candidate)
    delta = 0
    if text_base is not None and elf and Path(elf).is_file():
        image = Path(elf).read_bytes()
        if image[:4] == b"\x7fELF":
            phoff = struct.unpack_from("<I", image, 28)[0]
            phentsize, phnum = struct.unpack_from("<HH", image, 42)
            for index in range(phnum):
                p_type, _off, p_vaddr = struct.unpack_from("<3I", image, phoff + index * phentsize)
                if p_type == 1:
                    delta = text_base - p_vaddr
                    break

    def symbolize(address: int) -> str:
        address -= delta
        if not (addr2line and elf and Path(elf).is_file()):
            return ""
        try:
            result = subprocess.run(
                [addr2line, "-f", "-C", "-e", str(elf), f"0x{address:08x}"],
                capture_output=True, text=True, timeout=30)
            return (result.stdout + result.stderr).strip()
        except (OSError, subprocess.SubprocessError) as error:
            return f"addr2line failed: {error}"

    text = f"{path.name}: raw PC 0x{raw_pc:08x}"
    if delta:
        text += f" (code loaded at +0x{delta:x})"
    mapped = symbolize(raw_pc)
    if mapped:
        text += f" -> {mapped}"
    if raw_lr is not None and 0x81000000 <= raw_lr < 0x90000000:
        text += f"\n  LR 0x{raw_lr:08x}"
        mapped = symbolize(raw_lr)
        if mapped:
            text += f" -> {mapped}"
    if regs is not None:
        text += "\n  " + " ".join(f"r{i}={value:08x}" for i, value in enumerate(regs[:13]))
    return text


def connect(ip: str = DEFAULT_IP) -> Vita:
    return Vita(ip).connect()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ip", default=DEFAULT_IP, help=f"Vita IP address (default {DEFAULT_IP}, or FE8_VITA_IP)")
    parser.add_argument("--vpk", type=Path,
                        help=f"VPK to install/update (default {DEFAULT_VPK}, or {DEFAULT_CC_VPK} with --cerulean); "
                             "its TITLE_ID selects the app and data directory")
    parser.add_argument("--cerulean", action="store_true", help="deploy Cerulean Crescent (FECCUS001)")
    parser.add_argument("--rom", type=Path, help="upload this ROM to the title's data directory if it is missing")
    parser.add_argument("--force-install", action="store_true",
                        help="re-upload the VPK to ux0:temp and promote it even if already installed")
    parser.add_argument("--check", action="store_true",
                        help="only perform the STEP 0 port check / nosleep and exit")
    parser.add_argument("--install-only", action="store_true",
                        help="install/update the VPK but do not launch the app")
    args = parser.parse_args(argv)
    if args.cerulean:
        select_title(CERULEAN_TITLE_ID)
    args.vpk = args.vpk or (DEFAULT_CC_VPK if args.cerulean else DEFAULT_VPK)
    if not args.check:
        try:
            title_id = vpk_title_id(args.vpk)
            if args.cerulean and title_id != CERULEAN_TITLE_ID:
                raise ValueError(f"{args.vpk} installs title {title_id!r}, expected {CERULEAN_TITLE_ID!r}")
            select_title(title_id)
        except ValueError as error:
            print(f"error: {error}", file=sys.stderr, flush=True)
            return 1
    vita = Vita(args.ip)
    try:
        if args.check:
            vita.connect()
            print(f"Vita reachable at {args.ip}; nosleep enabled")
            return 0
        vita.connect()
        if args.rom:
            vita.ensure_rom(args.rom)
        if args.install_only:
            vita.quit_app()
            if args.force_install or not vita.exists(APP_DIR + "/eboot.bin"):
                vita.install_vpk(args.vpk)
            else:
                vita.note(f"{TITLE_ID} is already installed")
            return 0
        vita.deploy_vpk(args.vpk, force_install=args.force_install)
    except VitaUnreachable as error:
        print(f"BLOCKED: {error}", flush=True)
        return 2
    except (ValueError, RuntimeError, OSError, ftplib.Error) as error:
        print(f"error: {error}", file=sys.stderr, flush=True)
        return 1
    finally:
        vita.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
