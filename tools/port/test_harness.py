#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run FE8 headless JSON scenarios and isolated campaign routes."""

import argparse
import concurrent.futures
from contextlib import contextmanager, ExitStack
import copy
import ftplib
import ctypes
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import queue
import re
import shutil
import signal
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zipfile

SCENARIOS = Path(__file__).with_name("scenarios")
REPO_ROOT = Path(__file__).resolve().parents[2]
VITA3K_ROOT = REPO_ROOT / "build-vita-emulator" / "portable"
VITA3K_EXE = VITA3K_ROOT / "Vita3K.exe"
VITA3K_FS = VITA3K_ROOT / "portable" / "fs"
VITA3K_DATA = VITA3K_FS / "ux0" / "data" / "super-sacred-stones"
VITA3K_TEST = VITA3K_DATA / "test"
VITA3K_RUN = VITA3K_TEST / "run"
VITA3K_FIXTURES = VITA3K_TEST / "fixtures"
VITA3K_APP_DIR = VITA3K_FS / "ux0" / "app"
VITA3K_TITLE_ID = "FE8GMEU01"
VITA3K_ROM = VITA3K_DATA / "fe8_eu.gba"
VITA3K_LOG = VITA3K_ROOT / "portable" / "vita3k.log"
DEFAULT_VPK = REPO_ROOT / "build-vita-test-eu" / "fe8.vpk"
DEFAULT_SDL_EXE = REPO_ROOT / "build-windows-harness" / "fe8.exe"
DEFAULT_CC_SDL_EXE = REPO_ROOT / "build-cc-windows-harness" / "fe8.exe"
DEFAULT_CC_ROM = Path("C:/progs/msys2/tmp/opencode/rom/CeruleanCrescent.gba")
DEFAULT_REFERENCE_EXE = DEFAULT_SDL_EXE
DEFAULT_CC_VPK = REPO_ROOT / "build-cc-vita-test" / "fe8.vpk"
# Vita game-frame captures are compared with the desktop capture of the same step.
COMPARE_CHANNEL_DELTA = 40   # per-channel difference that makes a pixel "different"
COMPARE_MAX_DIFFERENT = 0.005  # allowed fraction of different pixels per region
COMPARE_FEATURE_MISS = 0.10   # allowed fraction of a feature's own pixels that differ
COMPARE_FEATURE_DELTA = 8     # feature pixels are compared this finely, so the faint red enemy tint counts
COMPARE_FEATURE_MIN_PIXELS = 6  # fewer pixels than this and a feature is not in the capture
COMPARE_FEATURES = ("unit_panel", "threat_indicators", "map_battle_stats")
# What each capture must show (checked on the desktop reference, so a broken
# scenario cannot pass by showing nothing).
# Captures whose panel is enabled at run time (so no feature-off reference exists).
COMPARE_PANEL_CONTENT = ("menu-panel",)
COMPARE_REQUIRED = {
    "panel-friendly": ("unit_panel",), "panel-selected": ("unit_panel",), "panel-enemy": ("unit_panel",),
    "display-selection": ("unit_panel",), "display-forecast": ("unit_panel",),
    "display-battle": ("unit_panel", "map_battle_stats"),
    "threat-destination": ("threat_indicators",), "threat-destination-2": ("threat_indicators",),
    "danger-badge": ("threat_indicators",),
}
COMPARE_PANEL_WIDTH = 44     # right-hand unit panel columns of the 284x160 frame
EXIT_TYPES = {2: "invalid input", 3: "runtime check", 4: "frame deadline", 5: "host I/O"}
WINDOWS_THREAD_EXIT = re.compile(rb'^~"\[Thread .* exited with code (-?[0-9]+)\]\\n"$')


class InputError(Exception):
    pass


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise InputError(f"duplicate JSON key {key!r}")
        result[key] = value
    return result


def read_json(path):
    def invalid_constant(value):
        raise InputError(f"invalid JSON value {value}")
    if path.stat().st_size > 1024 * 1024:
        raise InputError(f"{path} exceeds the 1 MiB scenario limit")
    return json.loads(path.read_text(encoding="utf-8-sig"), object_pairs_hook=unique_object,
                      parse_constant=invalid_constant)


def render_settings_file(settings):
    if not isinstance(settings, dict):
        raise InputError("$.settings must be an object of sections")
    lines = []
    for section, values in settings.items():
        if not isinstance(section, str) or not section or not isinstance(values, dict):
            raise InputError("$.settings sections must be named objects")
        if "\n" in section or "\r" in section or "[" in section or "]" in section:
            raise InputError(f"$.settings section {section!r} has invalid characters")
        lines.append(f"[{section}]")
        for key, value in values.items():
            if not isinstance(key, str) or not key or "=" in key or "\n" in key or "\r" in key:
                raise InputError(f"$.settings.{section} keys must be nonempty strings without '='")
            if isinstance(value, bool):
                text = "true" if value else "false"
            elif isinstance(value, (int, str)):
                text = str(value)
            else:
                raise InputError(f"$.settings.{section}.{key} must be a boolean, integer or string")
            if "\n" in text or "\r" in text:
                raise InputError(f"$.settings.{section}.{key} must not contain newlines")
            lines.append(f"{key} = {text}")
        lines.append("")
    return "\n".join(lines) + "\n"


def stage_settings(directory, run_dir, settings):
    """Write a scenario's controlled settings.ini into the game's run directory.

    Scenario runs keep settings.ini (and save states) in their run directory,
    so the player's own settings are never read or changed. The run directory
    also keeps the staged file as settings.initial.ini for settings assertions;
    the game leaves its final settings.ini next to it.
    """
    if settings is None:
        return
    text = render_settings_file(settings)
    for path in (run_dir / "settings.ini", directory / "settings.initial.ini"):
        path.write_text(text, encoding="utf-8", newline="\n")


def parse_settings_file(path):
    values = {}
    section = ""
    for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw
        for marker in (";", "#"):
            position = line.find(marker)
            if position >= 0:
                line = line[:position]
        line = line.strip()
        if not line:
            continue
        if line.startswith("[") and "]" in line:
            section = line[1:line.index("]")]
            continue
        if "=" not in line:
            continue
        key, value = line.split("=", 1)
        values[(section, key.strip())] = value.strip()
    return values


def scenarios(path):
    config = read_json(path)
    if not isinstance(config, dict):
        raise InputError("scenario must be a JSON object")
    save = config.get("save")
    if isinstance(save, dict) and save.get("source") == "file":
        producer = save.get("from_scenario")
        fixture = save.get("path")
        if producer is not None:
            if not isinstance(producer, str) or not producer or fixture is not None:
                raise InputError("$.save.from_scenario must be a nonempty string without path")
        elif isinstance(fixture, str) and fixture:
            resolved = (path.parent / fixture).resolve()
            if not resolved.is_file():
                raise InputError(f"missing save fixture {fixture!r} for {path.name} (resolved to {resolved})")
            save["path"] = str(resolved)
        else:
            raise InputError("$.save requires a nonempty path or from_scenario for source file")
    limits = config.get("limits", {})
    wall = limits.get("wall_seconds", 180) if isinstance(limits, dict) else None
    if type(wall) is not int or not 1 <= wall <= 2**31 - 1:
        raise InputError("$.limits.wall_seconds must be a positive signed 32-bit integer")
    runs = config.get("runs")
    if runs is not None:
        # "runs": [{"name": ..., <top-level keys to replace, e.g. display, assertions>}]
        # expands one scenario file into several independent runs.
        if (config.get("mode") != "scenario" or not isinstance(runs, list) or not runs
                or any(not isinstance(run, dict) or not isinstance(run.get("name"), str) for run in runs)
                or len({run["name"] for run in runs}) != len(runs)):
            raise InputError("$.runs must be named, distinct run objects in a scenario")
        for run in runs:
            expanded = copy.deepcopy(config)
            del expanded["runs"]
            expanded.update(copy.deepcopy({key: value for key, value in run.items() if key != "name"}))
            yield f"{path.stem}-{run['name']}", expanded, wall
        return
    if config.get("mode") != "sweep":
        yield path.stem, config, wall
        return

    sweep = config.get("sweep", {})
    if not isinstance(sweep, dict):
        raise InputError("$.sweep must be an object")
    routes, expected = sweep.get("routes"), sweep.get("expected_chapters")
    if (not isinstance(routes, list) or not routes
            or any(route not in ("eirika", "ephraim", "common") for route in routes)
            or len(set(routes)) != len(routes)):
        raise InputError("$.sweep.routes must contain one or both distinct campaign routes")
    if not isinstance(expected, dict) or set(expected) != set(routes):
        raise InputError("$.sweep.expected_chapters must have an entry for each selected route")
    for route in routes:
        normalized = copy.deepcopy(config)
        normalized["sweep"]["routes"] = [route]
        normalized["sweep"]["expected_chapters"] = {route: expected[route]}
        if isinstance(config.get("assertions"), list):
            normalized["assertions"] = [
                assertion for assertion in normalized["assertions"]
                if not (isinstance(assertion, dict) and assertion.get("kind") == "campaign_end"
                        and assertion.get("route") in routes and assertion["route"] != route)
            ]
        yield f"{path.stem}-{route}", normalized, wall


class WindowsJob:
    """Kill the debugger and its inferior together when this handle closes."""

    def __init__(self):
        from ctypes import wintypes

        class BasicLimits(ctypes.Structure):
            _fields_ = [("process_time", ctypes.c_longlong), ("job_time", ctypes.c_longlong),
                        ("flags", wintypes.DWORD), ("min_working", ctypes.c_size_t),
                        ("max_working", ctypes.c_size_t), ("processes", wintypes.DWORD),
                        ("affinity", ctypes.c_size_t), ("priority", wintypes.DWORD),
                        ("scheduling", wintypes.DWORD)]

        class ExtendedLimits(ctypes.Structure):
            _fields_ = [("basic", BasicLimits), ("io_counters", ctypes.c_ulonglong * 6),
                        ("memory", ctypes.c_size_t * 4)]

        self.kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        self.kernel.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
        self.kernel.CreateJobObjectW.restype = wintypes.HANDLE
        self.kernel.SetInformationJobObject.argtypes = [
            wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
        self.kernel.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
        self.kernel.CloseHandle.argtypes = [wintypes.HANDLE]
        self.handle = self.kernel.CreateJobObjectW(None, None)
        if not self.handle:
            raise ctypes.WinError(ctypes.get_last_error())
        limits = ExtendedLimits()
        limits.basic.flags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        if not self.kernel.SetInformationJobObject(self.handle, 9, ctypes.byref(limits), ctypes.sizeof(limits)):
            error = ctypes.WinError(ctypes.get_last_error())
            self.close()
            raise error

    def assign(self, process):
        if not self.kernel.AssignProcessToJobObject(self.handle, int(process._handle)):
            raise ctypes.WinError(ctypes.get_last_error())

    def close(self):
        self.kernel.CloseHandle(self.handle)


TEST_DESKTOP = "fe8-tests"
TEST_DESKTOP_ENV = "FE8_TEST_DESKTOP"


def relaunch_on_test_desktop():
    """Rerun this runner on a private, never-shown Windows desktop and return its
    exit status. Processes inherit their creator's desktop, so Vita3K and the SDL
    game open there instead of over the user's windows. A kill-on-close job ties
    the relaunched runner (and everything it starts) to this process."""
    from ctypes import wintypes

    class StartupInfo(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("reserved", wintypes.LPWSTR), ("desktop", wintypes.LPWSTR),
                    ("title", wintypes.LPWSTR), ("x", wintypes.DWORD), ("y", wintypes.DWORD),
                    ("x_size", wintypes.DWORD), ("y_size", wintypes.DWORD), ("x_chars", wintypes.DWORD),
                    ("y_chars", wintypes.DWORD), ("fill", wintypes.DWORD), ("flags", wintypes.DWORD),
                    ("show", wintypes.WORD), ("reserved2_size", wintypes.WORD), ("reserved2", ctypes.c_void_p),
                    ("stdin", wintypes.HANDLE), ("stdout", wintypes.HANDLE), ("stderr", wintypes.HANDLE)]

    class ProcessInfo(ctypes.Structure):
        _fields_ = [("process", wintypes.HANDLE), ("thread", wintypes.HANDLE),
                    ("pid", wintypes.DWORD), ("tid", wintypes.DWORD)]

    user32 = ctypes.WinDLL("user32", use_last_error=True)
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    user32.CreateDesktopW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR, ctypes.c_void_p,
                                      wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p]
    user32.CreateDesktopW.restype = wintypes.HANDLE
    user32.CloseDesktop.argtypes = [wintypes.HANDLE]
    kernel.GetStdHandle.restype = wintypes.HANDLE
    kernel.CreateProcessW.argtypes = [wintypes.LPCWSTR, wintypes.LPWSTR, ctypes.c_void_p, ctypes.c_void_p,
                                      wintypes.BOOL, wintypes.DWORD, ctypes.c_void_p, wintypes.LPCWSTR,
                                      ctypes.c_void_p, ctypes.c_void_p]
    kernel.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    kernel.ResumeThread.argtypes = [wintypes.HANDLE]
    kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    kernel.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]

    desktop = user32.CreateDesktopW(TEST_DESKTOP, None, None, 0, 0x10000000, None)  # GENERIC_ALL
    if not desktop:
        raise ctypes.WinError(ctypes.get_last_error())
    job = WindowsJob()
    try:
        info = StartupInfo(cb=ctypes.sizeof(StartupInfo), desktop=TEST_DESKTOP,
                           flags=0x100,  # STARTF_USESTDHANDLES
                           stdin=kernel.GetStdHandle(-10), stdout=kernel.GetStdHandle(-11),
                           stderr=kernel.GetStdHandle(-12))
        process = ProcessInfo()
        command = subprocess.list2cmdline([sys.executable, *sys.argv])
        env = dict(os.environ, **{TEST_DESKTOP_ENV: TEST_DESKTOP})
        block = ctypes.create_unicode_buffer("".join(f"{k}={v}\0" for k, v in env.items()) + "\0")
        if not kernel.CreateProcessW(None, ctypes.create_unicode_buffer(command), None, None, True,
                                     0x4 | 0x400,  # CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT
                                     block, None, ctypes.byref(info), ctypes.byref(process)):
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            if not kernel.AssignProcessToJobObject(job.handle, process.process):
                raise ctypes.WinError(ctypes.get_last_error())
            kernel.ResumeThread(process.thread)
            while kernel.WaitForSingleObject(process.process, 200) == 0x102:  # WAIT_TIMEOUT; keeps Ctrl+C live
                pass
            code = wintypes.DWORD()
            kernel.GetExitCodeProcess(process.process, ctypes.byref(code))
            return code.value
        finally:
            kernel.CloseHandle(process.thread)
            kernel.CloseHandle(process.process)
    finally:
        job.close()
        user32.CloseDesktop(desktop)


@contextmanager
def supervised(command, directory, stdin, stdout, cwd=None, startupinfo=None):
    flags = subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0
    job = WindowsJob() if os.name == "nt" else None
    extra = {"startupinfo": startupinfo} if os.name == "nt" and startupinfo is not None else {}
    try:
        with subprocess.Popen(command, cwd=cwd or directory, stdin=stdin, stdout=stdout,
                              stderr=subprocess.STDOUT, creationflags=flags,
                              start_new_session=os.name != "nt", **extra) as process:
            try:
                if job:
                    try:
                        job.assign(process)
                    except OSError:
                        if process.poll() is None:
                            raise
                yield process
            finally:
                if job:
                    job.close()
                    job = None
                else:
                    try:
                        os.killpg(process.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=5)
    finally:
        if job:
            job.close()


def run_bounded(command, directory, timeout, cwd=None, startupinfo=None):
    with (directory / "run.log").open("wb") as log:
        with supervised(command, directory, subprocess.DEVNULL, log, cwd=cwd,
                        startupinfo=startupinfo) as process:
            try:
                return process.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                return None


def mi_status(line):
    match = re.search(rb'exit-code="(0[0-7]+|[0-9]+)"', line)
    if match:
        code = match[1]
        return int(code, 8 if code.startswith(b"0") else 10) & 0xFFFFFFFF
    return 0 if b'reason="exited-normally"' in line else None


def run_debugger(gdb, command, directory, timeout):
    """Return (inferior exit status, diagnostic classification)."""
    messages = queue.Queue()
    deadline = time.monotonic() + timeout
    reader = None
    with (directory / "gdb.log").open("wb") as log, (directory / "run.log").open("wb") as inferior:
        with ExitStack() as cleanup:
            cleanup.callback(lambda: reader and reader.join(timeout=5))
            process = cleanup.enter_context(supervised(
                [gdb, "-q", "-nx", "--interpreter=mi2", "--args", *command],
                directory, subprocess.PIPE, subprocess.PIPE))
            def read_output():
                try:
                    for line in process.stdout:
                        log.write(line)
                        log.flush()
                        if not re.match(rb"(?:[0-9]*\^|[=*~&+@]|\(gdb\))", line):
                            inferior.write(line)
                            inferior.flush()
                        if line.startswith((b"*stopped", b"^error", b"91^")):
                            messages.put(line)
                        elif os.name == "nt" and (match := WINDOWS_THREAD_EXIT.match(line.rstrip())):
                            messages.put(int(match[1]) & 0xFFFFFFFF)
                finally:
                    messages.put(None)

            def send(*commands):
                process.stdin.write(("\n".join(commands) + "\n").encode("ascii"))
                process.stdin.flush()

            def receive(until):
                return messages.get(timeout=max(0, until - time.monotonic()))

            def snapshot(crashed=False):
                commands = [
                    "info threads", "thread apply all bt full", "info registers",
                    "p sFrameCount", "p sRun.boundary", "p sRun.chapter", "p sRun.phase",
                    "p sRun.action ? sRun.action->id : 0", "p sHarnessActiveProc",
                    "p *sHarnessActiveProc", "p *(struct Proc *)sHarnessActiveProc->proc_parent",
                    "x/i $pc",
                ]
                if crashed:
                    # A native crash never reaches Harness_Fail, so ask for the
                    # Proc tree and event engine state here (logged to run.log).
                    commands += ["set unwindonsignal on", "call Harness_GameDiagnostic()"]
                send(*(f'7-interpreter-exec console "{cmd}"' for cmd in commands), "91-gdb-version")
                until = time.monotonic() + 5
                while (line := receive(until)) is not None:
                    if isinstance(line, bytes) and line.startswith(b"91^"):
                        break

            reader = threading.Thread(target=read_output)
            reader.start()
            try:
                send("-gdb-set mi-async on", "-gdb-set pagination off", "-gdb-set confirm off",
                     "-gdb-set debuginfod enabled off")
                if os.name != "nt":
                    send("-gdb-set startup-with-shell off")
                send("-break-insert -f Harness_DiagnosticFailure", "-exec-run")
                diagnostic = None
                crash_signal = None
                windows_status = None
                while True:
                    line = receive(deadline)
                    if isinstance(line, int):
                        if crash_signal and line:
                            windows_status = line
                        continue
                    if line is None or line.startswith(b"^error"):
                        return None, "debugger failed before inferior exit"
                    if b'reason="breakpoint-hit"' in line:
                        # Keep the native exit code after collecting the logical failure stack.
                        snapshot()
                        send("-exec-continue")
                        diagnostic = "runtime diagnostic"
                    elif b'reason="signal-received"' in line:
                        if crash_signal is not None:
                            return None, diagnostic
                        match = re.search(rb'signal-name="([^"]+)"', line)
                        crash_signal = match[1].decode("ascii") if match else "unknown signal"
                        diagnostic = f"native crash ({crash_signal})"
                        snapshot(crashed=True)
                        if re.fullmatch(r"SIG[A-Z0-9]+", crash_signal):
                            # Windows can report the same SEH exception on two
                            # chances. Pass it through both to get the OS exit code.
                            send(f'-interpreter-exec console "handle {crash_signal} nostop noprint pass"',
                                 "-exec-continue")
                        else:
                            return None, diagnostic
                    elif b'reason="exited-signalled"' in line:
                        status = mi_status(line) or windows_status
                        if status is None and crash_signal:
                            status = -getattr(signal, crash_signal, 0)
                        return status or None, diagnostic or "native crash (inferior exited before stack capture)"
                    elif b'reason="exited' in line:
                        return mi_status(line), diagnostic
            except queue.Empty:
                try:
                    send("-exec-interrupt --all")
                    until = time.monotonic() + 5
                    while (line := receive(until)) is not None:
                        if isinstance(line, int):
                            continue
                        if line.startswith(b"*stopped"):
                            snapshot()
                            return None, "wall timeout"
                        if line.startswith(b"^error"):
                            break
                except (queue.Empty, BrokenPipeError):
                    pass
                return None, "wall timeout (debugger did not capture a live stack)"


def read_trace(path):
    trace = []
    if path.is_file():
        with path.open(encoding="utf-8") as stream:
            for line in stream:
                if line.endswith("\n"):
                    trace.append(json.loads(line))
    return trace


def equal_fields(expected, actual):
    if isinstance(expected, dict):
        return isinstance(actual, dict) and all(
            key in actual and equal_fields(value, actual[key]) for key, value in expected.items())
    if isinstance(expected, list):
        return isinstance(actual, list) and len(expected) == len(actual) and all(
            equal_fields(want, found) for want, found in zip(expected, actual))
    return type(expected) is type(actual) and expected == actual


def check_ppm(assertion, trace, directory):
    name = assertion["name"]
    width, height = assertion["width"], assertion["height"]
    if not any(record["type"] == "ppm" and record.get("name") == name
               and record.get("width") == width and record.get("height") == height for record in trace):
        return f"missing capture record for {name!r} at {width}x{height}"
    with (directory / f"{name}.ppm").open("rb") as stream:
        if (stream.readline(64) != b"P6\n"
                or stream.readline(64) != f"{width} {height}\n".encode()
                or stream.readline(64) != b"255\n"):
            return f"invalid P6 header for {name!r}"
        length = width * height * 3
        pixels = stream.read(length + 1)
    if len(pixels) != length:
        return f"expected {length} RGB bytes, got {len(pixels)}"
    expected_hash = assertion.get("sha256")
    digest = hashlib.sha256(pixels).hexdigest()
    if expected_hash and digest != expected_hash.lower():
        return f"expected RGB SHA-256 {expected_hash}, got {digest}"
    return None


def check_capture(assertion, trace, directory):
    name = assertion["name"]
    if not any(record["type"] == "ppm" and record.get("name") == name for record in trace):
        return f"missing capture record for {name!r}"
    path = directory / f"{name}.ppm"
    if not path.is_file():
        return f"missing capture file for {name!r}"
    try:
        with path.open("rb") as stream:
            if stream.readline(64) != b"P6\n":
                return f"invalid P6 header for {name!r}"
            dimensions = stream.readline(64).split()
            if len(dimensions) != 2:
                return f"invalid P6 dimensions for {name!r}"
            try:
                width, height = int(dimensions[0]), int(dimensions[1])
            except ValueError:
                return f"invalid P6 dimensions for {name!r}"
            if width <= 0 or height <= 0:
                return f"invalid P6 dimensions for {name!r}"
            if stream.readline(64) != b"255\n":
                return f"invalid P6 header for {name!r}"
            length = width * height * 3
            pixels = stream.read(length + 1)
    except OSError as error:
        return f"cannot read capture {name!r}: {error}"
    if len(pixels) != length:
        return f"expected {length} RGB bytes for {name!r}, got {len(pixels)}"
    expected_hash = assertion.get("frame_sha256")
    if expected_hash:
        # NAME.frame.ppm is the game frame itself, independent of the window size.
        try:
            parts = (directory / f"{name}.frame.ppm").read_bytes().split(b"\n", 3)
        except OSError as error:
            return f"cannot read game frame {name!r}: {error}"
        digest = hashlib.sha256(parts[-1]).hexdigest()
        if digest != expected_hash.lower():
            return f"expected frame RGB SHA-256 {expected_hash}, got {digest}"
    return None


def check_settings(assertion, directory):
    section, key, expected = assertion["section"], assertion["key"], assertion["value"]
    final = directory / "settings.ini"
    if not final.is_file():
        return f"missing final settings.ini snapshot for [{section}] {key}"
    actual = parse_settings_file(final).get((section, key))
    if actual != expected:
        return f"expected final [{section}] {key} = {expected!r}, got {actual!r}"
    if "initial" in assertion:
        initial = directory / "settings.initial.ini"
        if not initial.is_file():
            return f"missing controlled initial settings.ini snapshot for [{section}] {key}"
        actual_initial = parse_settings_file(initial).get((section, key))
        if actual_initial != assertion["initial"]:
            return (f"expected initial [{section}] {key} = {assertion['initial']!r}, "
                    f"got {actual_initial!r}")
    return None


def assertion_error(assertion, trace, directory):
    kind = assertion["kind"]
    if kind == "capture":
        return check_capture(assertion, trace, directory)
    if kind == "settings":
        return check_settings(assertion, directory)
    if kind == "survive_frames":
        actual = trace[-1]["frame"]
        return f"expected {assertion['frames']} frames, got {actual}" if actual < assertion["frames"] else None
    if kind == "unit":
        match = next((record for record in trace if record["type"] == "unit"
                      and record["id"] == assertion["id"]), None)
        wanted = int(assertion.get("exists", True))
        if match is None:
            return "unit checkpoint was not observed"
        if match["matches"] != wanted:
            return f"expected {wanted} matching units at frame {match['frame']}, got {match['matches']}"
        fields = assertion.get("equals")
        if fields is not None and not equal_fields(fields, match.get("unit")):
            return f"expected {fields} at frame {match['frame']}, got {match.get('unit')}"
        return None
    if kind == "ppm":
        return check_ppm(assertion, trace, directory)
    if kind == "battle_forecast":
        expected = {key: assertion[key] for key in (
            "chapter_id", "actor", "target", "weapon", "attacker", "defender"
        )}
        forecasts = [
            record for record in trace if record["type"] == "battle_forecast"
            and record["frame"] <= assertion["by_frame"]
            and all(record.get(key) == expected[key] for key in ("chapter_id", "actor", "target", "weapon"))
        ]
        if any(equal_fields(expected, record) for record in forecasts):
            return None
        observed = {key: forecasts[0][key] for key in expected} if forecasts else None
        return f"expected forecast {expected}, got {observed}"
    if kind == "battle_damage":
        animation = None
        for record in trace:
            if record["frame"] > assertion["by_frame"]:
                break
            if any(record.get(key) != assertion[key] for key in ("chapter_id", "actor", "target")):
                continue
            if record["type"] == "battle_start":
                animation = None
            elif record["type"] == "battle_animation_end":
                animation = record
            elif record["type"] == "battle_end" and animation is not None:
                expected = (assertion["weapon"], assertion["initial_hp"], assertion["final_hp"])
                displayed = (animation["weapon"], animation["initial_hp"], animation["displayed_hp"])
                if displayed == expected and record["target_hp"] == assertion["final_hp"]:
                    return None
                return (f"expected weapon and HP transition {expected}, got {displayed} "
                        f"with committed target HP {record['target_hp']}")
        return "no matching battle animation and committed damage by the deadline"

    def matches(record):
        if record["frame"] > assertion["by_frame"]:
            return False
        if kind == "reach_chapter":
            return (record["type"] == "map_ready" and record["chapter_id"] == assertion["chapter_id"]
                    and record["visit"] == assertion.get("visit", 1)
                    and ("turn" not in assertion or record.get("turn") == assertion["turn"]))
        if kind == "popup":
            return (record["type"] == "popup" and record["chapter_id"] == assertion["chapter_id"]
                    and record["text"] == assertion["text"]
                    and ("msg_ids" not in assertion or record.get("msg_ids") == assertion["msg_ids"]))
        if kind == "campaign_end":
            return record["type"] == "campaign_end" and record["route"] == assertion["route"]
        raise InputError(f"unknown assertion kind {kind!r}")

    if not any(matches(record) for record in trace):
        return f"no matching observation by frame {assertion['by_frame']} for {assertion}"
    return None


def parse_sfo_title_id(data):
    """Return TITLE_ID from a Vita param.sfo (PSF) blob."""
    if len(data) < 20 or data[:4] != b"\0PSF":
        raise InputError("sce_sys/param.sfo is not a PSF file")
    try:
        version, keys_off, data_off, count = struct.unpack_from("<4I", data, 4)
    except struct.error as error:
        raise InputError("sce_sys/param.sfo has a truncated header") from error
    if version != 0x00000101 or count > 4096:
        raise InputError("sce_sys/param.sfo has an unsupported format")
    for index in range(count):
        entry_off = 20 + index * 16
        if entry_off + 16 > len(data):
            raise InputError("sce_sys/param.sfo has a truncated entry table")
        key_off, fmt, length, _max_len, value_off = struct.unpack_from("<HHIII", data, entry_off)
        key_start = keys_off + key_off
        if key_start >= len(data):
            raise InputError("sce_sys/param.sfo has an invalid key offset")
        key_end = data.find(b"\0", key_start)
        if key_end < 0:
            raise InputError("sce_sys/param.sfo has an unterminated key")
        if data[key_start:key_end] == b"TITLE_ID":
            if fmt != 0x0204:
                raise InputError("sce_sys/param.sfo TITLE_ID is not a UTF-8 string")
            value_start = data_off + value_off
            value_end = value_start + length
            if value_end > len(data):
                raise InputError("sce_sys/param.sfo has a truncated TITLE_ID")
            value = data[value_start:value_end].split(b"\0", 1)[0]
            try:
                return value.decode("ascii")
            except UnicodeDecodeError as error:
                raise InputError("sce_sys/param.sfo TITLE_ID is not ASCII") from error
    raise InputError("sce_sys/param.sfo has no TITLE_ID")


def validate_vpk_entries(archive, vpk):
    infos = archive.infolist()
    names = {info.filename for info in infos}
    if "eboot.bin" not in names or "sce_sys/param.sfo" not in names:
        raise InputError(f"{vpk} is not a Vita VPK (missing eboot.bin or sce_sys/param.sfo)")
    title_id = parse_sfo_title_id(archive.read("sce_sys/param.sfo"))
    if title_id != VITA3K_TITLE_ID:
        raise InputError(f"{vpk} installs title {title_id!r}, expected {VITA3K_TITLE_ID!r}")
    for info in infos:
        name = info.filename.replace("\\", "/")
        if (not name or name.startswith("/") or re.match(r"^[A-Za-z]:", name)
                or ":" in name or any(part == ".." for part in name.split("/"))):
            raise InputError(f"unsafe path in VPK: {info.filename!r}")
        if stat.S_ISLNK(info.external_attr >> 16):
            raise InputError(f"symlink in VPK: {info.filename!r}")
    return infos


def install_vpk(vpk):
    """Install or refresh a Vita VPK in the portable Vita3K filesystem."""
    vpk = Path(vpk).resolve()
    if not vpk.is_file():
        raise InputError(f"VPK not found: {vpk}")
    try:
        archive = zipfile.ZipFile(vpk)
    except zipfile.BadZipFile as error:
        raise InputError(f"invalid VPK {vpk}: {error}") from error
    staging = None
    backup = None
    try:
        with archive:
            infos = validate_vpk_entries(archive, vpk)
            VITA3K_APP_DIR.mkdir(parents=True, exist_ok=True)
            staging = Path(tempfile.mkdtemp(prefix=f".{VITA3K_TITLE_ID}-", dir=VITA3K_APP_DIR))
            try:
                archive.extractall(staging)
            except (OSError, zipfile.BadZipFile) as error:
                raise InputError(f"could not extract VPK {vpk}: {error}") from error
            root = staging.resolve()
            if not (root / "eboot.bin").is_file() or not (root / "sce_sys" / "param.sfo").is_file():
                raise InputError(f"{vpk} extraction did not produce eboot.bin and sce_sys/param.sfo")
            for info in infos:
                destination = (staging / info.filename).resolve()
                if destination != root and root not in destination.parents:
                    raise InputError(f"unsafe path in VPK: {info.filename!r}")
        target = VITA3K_APP_DIR / VITA3K_TITLE_ID
        if target.exists():
            backup = VITA3K_APP_DIR / f".{VITA3K_TITLE_ID}.old-{os.getpid()}-{time.time_ns()}"
            target.rename(backup)
        try:
            staging.rename(target)
        except OSError:
            if backup is not None and backup.exists() and not target.exists():
                backup.rename(target)
                backup = None
            raise
        staging = None
        if backup is not None:
            shutil.rmtree(backup, ignore_errors=True)
            backup = None
        return target.resolve()
    except zipfile.BadZipFile as error:
        raise InputError(f"invalid VPK {vpk}: {error}") from error
    except OSError as error:
        raise InputError(f"could not replace installed title {VITA3K_TITLE_ID}: {error}") from error
    finally:
        if staging is not None and staging.exists():
            shutil.rmtree(staging, ignore_errors=True)
        if backup is not None and backup.exists():
            target = VITA3K_APP_DIR / VITA3K_TITLE_ID
            if not target.exists():
                try:
                    backup.rename(target)
                except OSError:
                    pass
            else:
                shutil.rmtree(backup, ignore_errors=True)


def ensure_vita_rom(rom):
    rom = Path(rom).resolve()
    VITA3K_DATA.mkdir(parents=True, exist_ok=True)
    same = False
    if VITA3K_ROM.is_file() and VITA3K_ROM.stat().st_size == rom.stat().st_size:
        same = True
        with rom.open("rb") as source, VITA3K_ROM.open("rb") as destination:
            while True:
                left, right = source.read(1 << 20), destination.read(1 << 20)
                if left != right:
                    same = False
                    break
                if not left:
                    break
    if not same:
        shutil.copyfile(rom, VITA3K_ROM)


def vita_startupinfo():
    if os.name != "nt":
        return None
    info = subprocess.STARTUPINFO()
    info.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    # Create the window without activating it. Vita3K's Vulkan renderer fails
    # to initialize if the window is minimized at creation time, so it is
    # minimized below as soon as the window exists (still without activating).
    info.wShowWindow = 4  # SW_SHOWNOACTIVATE
    return info


def minimize_window_without_focus(process, timeout=3.0):
    if os.name != "nt":
        return
    from ctypes import wintypes
    user32 = ctypes.WinDLL("user32", use_last_error=True)
    enum_callback = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    get_pid = user32.GetWindowThreadProcessId
    get_pid.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    is_visible = user32.IsWindowVisible
    is_visible.argtypes = [wintypes.HWND]
    show_window = user32.ShowWindow
    show_window.argtypes = [wintypes.HWND, ctypes.c_int]
    enum_windows = user32.EnumWindows
    enum_windows.argtypes = [enum_callback, wintypes.LPARAM]
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline and process.poll() is None:
        windows = []

        @enum_callback
        def collect(hwnd, _):
            pid = wintypes.DWORD()
            get_pid(hwnd, ctypes.byref(pid))
            if pid.value == process.pid and is_visible(hwnd):
                windows.append(hwnd)
            return True

        enum_windows(collect, 0)
        for hwnd in windows:
            show_window(hwnd, 7)  # SW_SHOWMINNOACTIVE: minimize without activating.
        if windows:
            return
        time.sleep(0.05)


def prepare_vita_test(config, directory):
    # The runner owns only scenario.json, run/ and fixtures/ in the test
    # directory; anything else there is left alone.
    for owned in (VITA3K_RUN, VITA3K_FIXTURES):
        for attempt in range(5):
            try:
                if owned.is_dir():
                    shutil.rmtree(owned)
                elif owned.exists():
                    owned.unlink()
                break
            except OSError as error:
                # Windows can still hold a run file briefly after a timeout.
                if getattr(error, "winerror", None) != 32 or attempt == 4:
                    raise
                time.sleep(0.25)
    VITA3K_RUN.mkdir(parents=True, exist_ok=True)
    VITA3K_FIXTURES.mkdir(parents=True, exist_ok=True)
    vita_config = copy.deepcopy(config)
    save = vita_config.get("save")
    if isinstance(save, dict) and save.get("source") == "file" and isinstance(save.get("path"), str):
        fixture = Path(save["path"])
        if not fixture.is_file():
            raise OSError(f"missing save fixture {fixture}")
        shutil.copyfile(fixture, VITA3K_FIXTURES / fixture.name)
        # Relative to scenario.json, which the game resolves fixtures against.
        save["path"] = f"{VITA3K_FIXTURES.name}/{fixture.name}"
    (VITA3K_TEST / "scenario.json").write_text(json.dumps(vita_config, indent=2) + "\n", encoding="utf-8")


@contextmanager
def vita3k_test_config():
    """Patch Vita3K's config for the run and restore it afterwards: keep guest
    framebuffer writes visible to CPU readback, keep info-level diagnostics
    without per-operation tracing, and mute the emulator's audio output."""
    path = VITA3K_ROOT / "portable" / "config.yml"
    if not path.is_file():
        yield
        return
    original = path.read_bytes()
    text = original.decode("utf-8", errors="surrogateescape")
    updated = text
    for key, value in (("disable-surface-sync", "false"), ("log-level", "2"), ("audio-volume", "0")):
        if re.search(rf"(?m)^{key}:", updated):
            updated = re.sub(rf"(?m)^{key}:.*$", f"{key}: {value}", updated)
        else:
            updated += ("" if updated.endswith("\n") else "\n") + f"{key}: {value}\n"
    changed = updated != text
    if changed:
        path.write_bytes(updated.encode("utf-8", errors="surrogateescape"))
    try:
        yield
    finally:
        if changed:
            path.write_bytes(original)


@contextmanager
def vita3k_pacing_flags(args, name):
    """Stage the hardware pacing flags for an emulator perf run as well."""
    if not vita_paced(args, name):
        yield
        return
    originals = {}
    try:
        for filename, enabled in (("realtime.txt", True), ("realsaves.txt", name.startswith("vita-perf-save"))):
            path = VITA3K_TEST / filename
            originals[path] = path.read_bytes() if path.exists() else None
            if enabled:
                path.write_bytes(b"1\n")
            else:
                path.unlink(missing_ok=True)
        yield
    finally:
        for path, original in originals.items():
            if original is None:
                path.unlink(missing_ok=True)
            else:
                path.write_bytes(original)


def run_vita3k(directory, timeout):
    command = [str(VITA3K_EXE), "--frontend", "sdl", "--installed-path", VITA3K_TITLE_ID]
    started = time.monotonic()
    with vita3k_test_config(), (directory / "run.log").open("wb") as log:
        with supervised(command, directory, subprocess.DEVNULL, log, cwd=VITA3K_ROOT,
                        startupinfo=vita_startupinfo()) as process:
            minimize_window_without_focus(process)
            remaining = max(0.0, timeout - (time.monotonic() - started))
            try:
                status = process.wait(timeout=remaining)
            except subprocess.TimeoutExpired:
                status = None
    diagnostic = "wall timeout" if status is None else None
    if VITA3K_RUN.is_dir():
        shutil.copytree(VITA3K_RUN, directory, dirs_exist_ok=True)
    if VITA3K_LOG.is_file():
        shutil.copyfile(VITA3K_LOG, directory / "vita3k.log")
    # Vita3K intermittently dies with a fail-fast exit code while tearing the
    # emulator down after the game has already written its terminal record;
    # the trace, not the emulator's exit code, is the scenario's verdict.
    trace = read_trace(directory / "trace.jsonl")
    if status not in (None, 0) and trace and trace[-1].get("type") == "run_end":
        status = trace[-1].get("status")
    return status, diagnostic


def load_vita_deploy():
    path = REPO_ROOT / "tools" / "vita" / "deploy.py"
    spec = importlib.util.spec_from_file_location("fe8_vita_deploy", path)
    if spec is None or spec.loader is None:
        raise ImportError(f"cannot load {path}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def trace_has_run_end(data):
    for line in data.splitlines():
        try:
            record = json.loads(line.decode("utf-8"))
        except (ValueError, UnicodeDecodeError):
            continue
        if isinstance(record, dict) and record.get("type") == "run_end":
            return True
    return False


VITA_PERF_DRY = re.compile(r"perf dry frame: index=(\d+) count=(\d+)")
VITA_PERF_DRY_COUNTS = re.compile(r"perf dry counts: start=(\d+) counts=(\d+(?:,\d+)*)$")
VITA_PERF_MEMORY = re.compile(r"perf free memory: user=(\d+) cdram=(\d+) phycont=(\d+)")
VITA_PERF_AUDIO_OUTPUT = re.compile(r"perf audio output: clipped_samples=(\d+) peak=([0-9.]+)")
VITA_PERF_STAGES = ("game", "render", "ppu", "apu", "present", "input", "wait")
VITA_PERF_STAGE_TOTALS = re.compile(
    r"perf stage totals: start=(\d+)" + "".join(rf" {stage}=([0-9.]+)" for stage in VITA_PERF_STAGES))
VITA_PERF_SAVES = re.compile(r"perf real saves: (\d+)")
VITA_PERF_DRY_LOST = re.compile(r"perf dry frames lost: (\d+)")
VITA_PERF = re.compile(
    r"perf window: start=(\d+) end=(\d+) frames=(\d+) avg_frame_ms=([0-9.]+) worst_frame_ms=([0-9.]+)"
    r" slow_frames=(\d+) dry=(\d+) dropped=(\d+)(?: total_ms=([0-9.]+))?")


def vita_paced(args, name):
    """--vita-realtime paces only the vita-perf-* scenarios; producers and
    functional scenarios keep their unpaced budgets. With --cerulean it also
    paces the cc-* scenarios (the hardware soak)."""
    return bool(args.vita_realtime) and (
        name.startswith("vita-perf") or (getattr(args, "cerulean", False) and name.startswith("cc-")))


def paced_cc(args, name):
    """A cc-* scenario paced as the hardware soak (see vita_paced)."""
    return vita_paced(args, name) and name.startswith("cc-")


def vita_run_log_text(directory, log_name, baselines, strict):
    """The bytes this run appended to one pulled Vita log.

    The Vita log appends across launches and rotates to `<log>.old` at
    128 KiB, so baselines (log name -> bytes that existed before the run)
    decide what is new: the current log must extend its baseline, or, after
    one rotation, the rotated file must extend the baseline and the current
    log is entirely new.  With `strict`, a log that cannot be matched this
    way (replaced, truncated or rotated twice) raises ValueError instead of
    guessing, because old windows could then be mistaken for this run's.
    """
    log_path = directory / log_name
    old_path = directory / (log_name + ".old")
    data = log_path.read_bytes() if log_path.is_file() else b""
    old = old_path.read_bytes() if old_path.is_file() else b""
    base = baselines.get(log_name, b"")
    old_base = baselines.get(log_name + ".old", b"")
    # Presence is tracked apart from content: an absent file and an empty one
    # are different pre-run states.
    old_same_presence = old_path.is_file() == ((log_name + ".old") in baselines)
    if data.startswith(base) and old == old_base and old_same_presence:
        return data[len(base):]
    if strict:
        # A rotation is only believed when the rotated file provably is the
        # pre-run log plus this run's lines: an empty or absent baseline is a
        # prefix of everything, so it proves nothing and the log cannot be
        # matched.
        if (log_name in baselines and base and old_path.is_file() and old != old_base
                and old.startswith(base) and len(old) > len(base)):
            return old[len(base):] + data
        raise ValueError(f"{log_name}: the pulled log cannot be matched to its pre-run baseline "
                         f"({len(base)} B before, {len(data)} B now, {len(old)} B rotated)")
    if old.startswith(base) and (old != old_base or not base):
        return old[len(base):] + data
    return data


def vita_perf_windows(directory, baselines=None, strict=False, meta=None):
    """Parse this run's `perf window:` lines from the pulled Vita log.

    Each window covers the frame samples with start <= index < end (one
    sample per presented game frame); the Vita closes windows on the
    map_ready/battle_start/battle_end/run_end trace events.  Returns
    (windows, error): error is a message when `strict` and the log could not
    be matched to its baseline or its windows overlap (duplicated frames).
    """
    windows = []
    dry_frames = []
    dry_counts = {}
    stage_totals = {}
    dry_lost = 0
    baselines = baselines or {}
    names = sorted(path.name for path in directory.glob("fe8_*.log"))
    if strict and not names:
        return [], "no pulled fe8_*.log to read frame-time windows from"
    for name in names:
        try:
            data = vita_run_log_text(directory, name, baselines, strict)
        except ValueError as error:
            return [], str(error)
        for line in data.decode("utf-8", errors="replace").splitlines():
            stage = VITA_PERF_STAGE_TOTALS.search(line)
            if stage:
                start = int(stage.group(1))
                if start in stage_totals:
                    return [], f"duplicate stage totals at frame {start}"
                stage_totals[start] = dict(zip(VITA_PERF_STAGES, map(float, stage.groups()[1:])))
                continue
            counts = VITA_PERF_DRY_COUNTS.search(line)
            if counts:
                start = int(counts.group(1))
                if start in dry_counts:
                    return [], f"duplicate audio underrun counts at frame {start}"
                dry_counts[start] = [int(count) for count in counts.group(2).split(",")]
                continue
            memory = VITA_PERF_MEMORY.search(line)
            if memory and meta is not None:
                meta["free_memory_bytes"] = dict(zip(("user", "cdram", "phycont"), map(int, memory.groups())))
                continue
            audio = VITA_PERF_AUDIO_OUTPUT.search(line)
            if audio and meta is not None:
                meta["audio_output"] = {"clipped_samples": int(audio.group(1)), "peak": float(audio.group(2))}
                continue
            dry = VITA_PERF_DRY.search(line)
            if dry:
                dry_frames.append((int(dry.group(1)), int(dry.group(2))))
                continue
            saves = VITA_PERF_SAVES.search(line)
            if saves and meta is not None:
                meta["real_saves"] = meta.get("real_saves", 0) + int(saves.group(1))
                continue
            lost = VITA_PERF_DRY_LOST.search(line)
            if lost:
                dry_lost += int(lost.group(1))
                continue
            match = VITA_PERF.search(line)
            if match:
                window = {
                    "start": int(match.group(1)), "end": int(match.group(2)),
                    "frames": int(match.group(3)),
                    "avg_ms": float(match.group(4)), "worst_ms": float(match.group(5)),
                    "slow": int(match.group(6)), "dry": int(match.group(7)),
                    "dropped": int(match.group(8)),
                }
                window["total_ms"] = (float(match.group(9)) if match.group(9) is not None
                                      else window["avg_ms"] * window["frames"])
                windows.append(window)
    windows.sort(key=lambda w: (w["start"], w["end"]))
    for window in windows:
        start = window["start"]
        if start in stage_totals:
            window["stage_total_ms"] = stage_totals.pop(start)
        window["dry_frames"] = [(index, count) for index, count in dry_frames
                                if window["start"] <= index < window["end"]]
        if start in dry_counts:
            counts = dry_counts.pop(start)
            if len(counts) != window["frames"] or window["dry_frames"]:
                return windows, f"invalid compact audio underrun counts at frame {start}"
            window["dry_frames"] = [(start + i, count) for i, count in enumerate(counts) if count]
    if dry_counts or stage_totals:
        return windows, "audio underrun counts or stage totals have no matching frame-time window"
    for before, after in zip(windows, windows[1:]):
        if after["start"] < before["end"]:
            return windows, (f"frame-time windows overlap or repeat: {before['start']}-{before['end']} "
                             f"and {after['start']}-{after['end']}")
    if dry_lost:
        return windows, f"{dry_lost} audio underrun frames were not recorded (the Vita's list overflowed)"
    return windows, None


def perf_segment(windows, start, end):
    """Aggregate the windows covering frame samples [start, end) exactly.

    The windows must be contiguous from `start` to `end`, none crossing
    either boundary, and each must hold one sample per frame it spans
    (frames == end - start): no gap, no duplicate and no missing sample.
    Otherwise a (None, reason) pair is returned.
    """
    if end <= start:
        return None, "empty frame range"
    chosen = [w for w in windows if w["end"] > start and w["start"] < end]
    if not chosen:
        return None, "no frame-time windows in range"
    position = start
    for w in chosen:
        if w["start"] != position:
            return None, (f"frame-time windows have a gap or overlap at frame {position} "
                          f"(next window starts at {w['start']})")
        if w["end"] > end:
            return None, f"a frame-time window (frames {w['start']}-{w['end']}) crosses the boundary at frame {end}"
        if w["frames"] != w["end"] - w["start"]:
            return None, (f"window {w['start']}-{w['end']} timed {w['frames']} of "
                          f"{w['end'] - w['start']} frames")
        recorded = sum(count for _, count in w.get("dry_frames", []))
        if recorded != w["dry"]:
            return None, (f"window {w['start']}-{w['end']} reports {w['dry']} underruns but "
                          f"{recorded} are recorded by frame")
        position = w["end"]
    if position != end:
        return None, f"frame-time windows stop at frame {position}, range ends at {end}"
    frames = sum(w["frames"] for w in chosen)
    total_ms = sum(w["total_ms"] for w in chosen)
    segment = {
        "start_frame": start, "end_frame": end, "frames": frames,
        "seconds": round(total_ms / 1000.0, 2),
        "avg_frame_ms": round(total_ms / frames, 3),
        "worst_frame_ms": round(max(w["worst_ms"] for w in chosen), 3),
        "slow_frames": sum(w["slow"] for w in chosen),
        "audio_dry": sum(w["dry"] for w in chosen),
        # Underruns count in the frame they happened in; only the first
        # VITA_PERF_WARMUP_FRAMES frames of the run are exempt.
        "audio_dry_after_first_second": sum(count for w in chosen for index, count in w.get("dry_frames", [])
                                            if index >= VITA_PERF_WARMUP_FRAMES),
        "audio_dropped": sum(w["dropped"] for w in chosen),
    }
    if all("stage_total_ms" in w for w in chosen):
        segment["stage_total_ms"] = {
            stage: sum(w["stage_total_ms"][stage] for w in chosen) for stage in VITA_PERF_STAGES}
        segment["stage_avg_ms"] = {
            stage: round(total / frames, 3) for stage, total in segment["stage_total_ms"].items()}
    return segment, None


VITA_PERF_MAP_SECONDS = 60.0
# Real-time targets for a paced hardware run (60 fps with clean audio).
VITA_PERF_AVG_MS = (16.0, 17.5)
VITA_PERF_SLOW_MS = 20.0       # frames longer than this are "slow" (logged by the Vita)
VITA_PERF_WARMUP_FRAMES = 60   # audio underruns are tolerated during the first second


def merge_segments(parts):
    """One aggregate over several measured intervals."""
    frames = sum(p["frames"] for p in parts)
    total_ms = sum(p["avg_frame_ms"] * p["frames"] for p in parts)
    merged = {
        "start_frame": parts[0]["start_frame"], "end_frame": parts[-1]["end_frame"], "frames": frames,
        "seconds": round(total_ms / 1000.0, 2),
        "avg_frame_ms": round(total_ms / frames, 3),
        "worst_frame_ms": max(p["worst_frame_ms"] for p in parts),
        "slow_frames": sum(p["slow_frames"] for p in parts),
        "audio_dry": sum(p["audio_dry"] for p in parts),
        "audio_dry_after_first_second": sum(p["audio_dry_after_first_second"] for p in parts),
        "audio_dropped": sum(p["audio_dropped"] for p in parts),
    }
    if all("stage_total_ms" in p for p in parts):
        merged["stage_avg_ms"] = {
            stage: round(sum(p["stage_total_ms"][stage] for p in parts) / frames, 3)
            for stage in VITA_PERF_STAGES}
    return merged


def perf_segment_failures(label, seg):
    """Real-time verdict for one aggregated segment."""
    failures = []
    low, high = VITA_PERF_AVG_MS
    if not low <= seg["avg_frame_ms"] <= high:
        failures.append(f"perf: {label} averages {seg['avg_frame_ms']:.2f} ms per frame, need {low}-{high} ms")
    if seg["slow_frames"]:
        failures.append(f"perf: {label} has {seg['slow_frames']} of {seg['frames']} frames over "
                        f"{VITA_PERF_SLOW_MS:.0f} ms, none allowed")
    if seg["audio_dry_after_first_second"]:
        failures.append(f"perf: {label} had {seg['audio_dry_after_first_second']} audio underruns "
                        f"after the first second")
    if seg["audio_dropped"]:
        failures.append(f"perf: {label} dropped {seg['audio_dropped']} audio blocks")
    return failures


def vita_perf_report(directory, name, trace, windows, error=None, meta=None):
    """Frame-time and audio numbers for a paced hardware run.

    Map play spans map_ready to the first battle (or the end of the run);
    each battle spans a battle_start/battle_end trace pair, whose battle_start
    carries the number of combat rounds the engine generated. Returns a list
    of failure messages and writes perf.json.
    """
    failures = []
    report = {"name": name, "windows": len(windows), "map": None, "battles": []}
    if meta and "free_memory_bytes" in meta:
        report["free_memory_bytes"] = meta["free_memory_bytes"]
    if meta and "audio_output" in meta:
        report["audio_output"] = meta["audio_output"]
        clipped = meta["audio_output"]["clipped_samples"]
        if clipped:
            failures.append(f"perf: APU digital output clipped {clipped} samples")
    ready = next((r["frame"] for r in trace if r["type"] == "map_ready"), None)
    end = next((r["frame"] for r in trace if r["type"] == "run_end"), None)
    starts = [r for r in trace if r["type"] == "battle_start"]
    ends = [r for r in trace if r["type"] == "battle_end"]
    ending = next((r["frame"] for r in trace if r["type"] == "ending_start"), None)
    if name == "vita-perf-ending" and ending is None:
        failures.append("perf: ending never started")
    if error:
        failures.append(f"perf: {error}")
        windows = []
    if not windows:
        failures.append("perf: no frame-time windows in the Vita log (not a paced FE8_VITA_TEST run?)")
    if windows and end is not None and name in {
        "vita-perf-title", "vita-perf-level-up", "vita-perf-menu", "vita-perf-ending",
    }:
        first = next((w["start"] for w in windows if w["start"] >= VITA_PERF_WARMUP_FRAMES), end)
        segment, why = perf_segment(windows, first, end)
        if segment is None:
            failures.append(f"perf: frames after startup not fully covered: {why}")
        else:
            report["after_startup"] = segment
            failures.extend(perf_segment_failures("run after startup", segment))
        if ending is not None:
            segment, why = perf_segment(windows, ending, end)
            if segment is None:
                failures.append(f"perf: ending frames not fully covered: {why}")
            else:
                report["ending"] = segment
    used_ends = set()
    battles = []
    for index, begin in enumerate(starts):
        finish = next((e for e in ends if e["seq"] > begin["seq"] and e["seq"] not in used_ends), None)
        if finish is None:
            # A CC soak may stop inside its last battle: its frames are still
            # timed, as part of the map interval that ends the run.
            if end is not None and index == len(starts) - 1 and name.startswith("cc-"):
                report["unfinished_battle"] = index + 1
                continue
            failures.append(f"perf: battle {index + 1} has no battle_end trace record")
            continue
        used_ends.add(finish["seq"])
        battles.append((index, begin, finish))
    if ready is not None and end is not None:
        # Everything from map_ready to run_end is timed: the map intervals
        # before, between and after the battles, and each battle itself.
        map_segments, position = [], ready
        for _, begin, finish in sorted(battles, key=lambda b: b[1]["frame"]):
            if begin["frame"] < position or finish["frame"] > end:
                failures.append(f"perf: battle frames {begin['frame']}-{finish['frame']} do not nest in the run")
                continue
            if begin["frame"] > position:
                map_segments.append((position, begin["frame"]))
            position = finish["frame"]
        if end > position:
            map_segments.append((position, end))
        parts = []
        for first, last in map_segments:
            segment, why = perf_segment(windows, first, last)
            if segment is None:
                failures.append(f"perf: map play frames {first}-{last} not fully covered: {why}")
            else:
                parts.append(segment)
        report["map_intervals"] = parts
        for part in parts:
            failures.extend(perf_segment_failures(
                f"map play frames {part['start_frame']}-{part['end_frame']}", part))
        if parts and len(parts) == len(map_segments):
            report["map"] = merge_segments(parts)
        elif not map_segments:
            failures.append("perf: no map play between map_ready and run_end")
    for index, begin, finish in battles:
        entry = {"index": index + 1, "actor": begin.get("actor"), "target": begin.get("target"),
                 "hits": begin.get("hits"), "start_frame": begin["frame"], "end_frame": finish["frame"]}
        if not begin.get("hits"):
            failures.append(f"perf: battle {index + 1} generated no combat rounds")
        segment, why = perf_segment(windows, begin["frame"], finish["frame"])
        if segment is None:
            failures.append(f"perf: battle {index + 1} not fully covered: {why}")
        else:
            entry.update(segment)
        report["battles"].append(entry)
    if "battle" in name:
        if not starts:
            failures.append("perf: no battle_start trace record; combat did not run")
        elif not any(b.get("hits") for b in report["battles"]):
            failures.append("perf: no battle with combat rounds was timed")
    if name.startswith("vita-perf-save"):
        # Real save writes during timed frames: no frame may be slow and
        # the audio may not underrun (past the first second), and the saves
        # must really have gone through the background writer.
        saves = (meta or {}).get("real_saves", 0)
        report["real_saves"] = saves
        if saves < 5:
            failures.append(f"perf: only {saves} real save write completions landed in the paced frames, need at least 5")
        seg = report["map"]
        if seg and (seg["slow_frames"] or seg["worst_frame_ms"] > VITA_PERF_SLOW_MS):
            failures.append(f"perf: a frame took {seg['worst_frame_ms']:.1f} ms around the saves "
                            f"({seg['slow_frames']} frames over {VITA_PERF_SLOW_MS:.0f} ms), none allowed")
    if name.startswith("vita-perf-map"):
        seconds = report["map"]["seconds"] if report["map"] else 0.0
        if seconds < VITA_PERF_MAP_SECONDS:
            failures.append(f"perf: map play covered {seconds:.1f} s of paced frames, "
                            f"need {VITA_PERF_MAP_SECONDS:.0f} s")
    (directory / "perf.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    def show(label, seg):
        print(f"PERF {name} {label}: frames={seg['frames']} seconds={seg['seconds']} "
              f"avg_frame_ms={seg['avg_frame_ms']:.2f} worst_frame_ms={seg['worst_frame_ms']:.2f} "
              f"slow_frames={seg['slow_frames']} audio_dry={seg['audio_dry']} "
              f"audio_dropped={seg['audio_dropped']}", flush=True)
    if report["map"]:
        failures.extend(perf_segment_failures("map play", report["map"]))
    for entry in report["battles"]:
        if "frames" in entry:
            failures.extend(perf_segment_failures(f"battle {entry['index']}", entry))
    if report["map"]:
        show("map", report["map"])
    for entry in report["battles"]:
        if "frames" in entry:
            show(f"battle {entry['index']} (hits={entry['hits']}, frames {entry['start_frame']}-{entry['end_frame']})",
                 entry)
    return failures


def run_vita_hw(args, entry, directory, config=None):
    """Stage a scenario on the Vita, launch it and poll run/ over FTP."""
    vita = args.vita
    deploy = args.vita_deploy
    name = entry["name"]
    config = entry["config"] if config is None else config
    # The GPU port draws every scenario frame on the handheld. Keep the
    # original deadlines for paced measurements and all desktop targets.
    # The cc-* budgets are desktop ones even when paced.
    timeout = entry["timeout"] * (1 if vita_paced(args, name) and not paced_cc(args, name) else 3)
    stage = Path(tempfile.mkdtemp(prefix=f".{name}-upload-", dir=args.out))
    log_start = len(vita.log)
    # Symbolize crashes only against the ELF the deployed VPK was built from.
    elf, elf_note = deploy.vpk_elf(args.vpk)
    vita.note(f"crash symbolization ELF: {elf_note}" if elf else f"crash symbolization disabled: {elf_note}")
    status, diagnostic = None, None
    try:
        (stage / "fixtures").mkdir(parents=True, exist_ok=True)
        vita_config = copy.deepcopy(config)
        if paced_cc(args, name):
            # Reading a capture back and writing it stalls the Vita for seconds, which
            # would be timed as game frames. The unpaced run dumps and compares them.
            vita_config["steps"] = [s for s in vita_config.get("steps", []) if s.get("op") != "dump_screen"]
            vita.note("paced cc run: dump_screen steps left out (run unpaced to compare captures)")
        save = vita_config.get("save")
        if isinstance(save, dict) and save.get("source") == "file" and isinstance(save.get("path"), str):
            fixture = Path(save["path"])
            if not fixture.is_file():
                raise OSError(f"missing save fixture {fixture}")
            shutil.copyfile(fixture, stage / "fixtures" / fixture.name)
            save["path"] = f"fixtures/{fixture.name}"
        (stage / "scenario.json").write_text(
            json.dumps(vita_config, indent=2) + "\n", encoding="utf-8")
        settings_text = None
        settings = config.get("settings")
        if settings is not None:
            settings_text = render_settings_file(settings)
            (directory / "settings.initial.ini").write_text(
                settings_text, encoding="utf-8", newline="\n")
            (stage / "settings.ini").write_text(settings_text, encoding="utf-8", newline="\n")
        try:
            vita.quit_app()
        except OSError:
            pass
        vita.ensure_dir(deploy.TEST_DIR)
        vita.ensure_dir(deploy.FIXTURES_DIR)
        vita.ensure_dir(deploy.RUN_DIR)
        vita.clear_dir(deploy.RUN_DIR)
        vita.clear_dir(deploy.FIXTURES_DIR)
        vita.upload_file(stage / "scenario.json", deploy.TEST_DIR + "/scenario.json")
        for fixture in sorted((stage / "fixtures").iterdir()):
            vita.upload_file(fixture, deploy.FIXTURES_DIR + "/" + fixture.name)
        if settings_text is not None:
            vita.upload_bytes(settings_text.encode("utf-8"), deploy.RUN_DIR + "/settings.ini")
        if vita_paced(args, name):
            vita.upload_bytes(b"1\n", deploy.TEST_DIR + "/realtime.txt")
        else:
            vita.remove(deploy.TEST_DIR + "/realtime.txt")
        # vita-perf-save-* scenarios keep the harness from holding SRAM writes
        # back: the game's saves go through the real background writer.
        if vita_paced(args, name) and name.startswith("vita-perf-save"):
            vita.upload_bytes(b"1\n", deploy.TEST_DIR + "/realsaves.txt")
        else:
            vita.remove(deploy.TEST_DIR + "/realsaves.txt")
        before_dumps = set(vita.remote_crash_dumps())
        before_logs = {}
        # Every region's log and rotated log: a baseline missing for a file
        # that existed would let a replaced log pass as an empty-baseline match.
        for log_name in sorted(n for n in vita.listdir(deploy.DATA_DIR)
                               if re.fullmatch(r"fe8_[a-z]+\.log(\.old)?", n)):
            data = vita.download_bytes(f"{deploy.DATA_DIR}/{log_name}")
            if data is None:
                raise OSError(f"cannot read the pre-run baseline {deploy.DATA_DIR}/{log_name}")
            before_logs[log_name] = data
        # Deploy installs the test VPK once, then quits, uploads eboot.bin
        # and launches the app.
        vita.deploy_vpk(args.vpk)
        deadline = time.monotonic() + timeout
        trace_complete = False
        crashed = False
        last_data = None
        poll = 0
        # Every FTP operation is capped to the wall time that remains, and a
        # run_end that arrives after the deadline is never accepted.
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            try:
                with vita.capped(deadline):
                    if poll % 10 == 0:
                        new_dumps = [dump for dump in vita.remote_crash_dumps() if dump not in before_dumps]
                    else:
                        new_dumps = []
                    data = None if new_dumps else vita.download_bytes(deploy.RUN_DIR + "/trace.jsonl")
            except (OSError, EOFError, ftplib.Error):
                # Timed out or dropped: the session was reset, poll again
                # while time remains.
                poll += 1
                continue
            poll += 1
            if time.monotonic() > deadline:
                break
            if new_dumps:
                crashed = True
                diagnostic = "native crash (crash dump)"
                break
            if data and data != last_data:
                last_data = data
                if trace_has_run_end(data):
                    trace_complete = True
                    break
            pause = min(5.0, deadline - time.monotonic())
            if pause > 0:
                time.sleep(pause)
        if trace_complete:
            time.sleep(0.3)
            vita.quit_app()
        else:
            if not crashed:
                diagnostic = "wall timeout"
            vita.quit_app()
        if crashed or not trace_complete:
            reports = vita.fetch_crash_dumps(directory, before_dumps, elf)
            if reports:
                diagnostic = "native crash (crash dump)"
        vita.fetch_run(directory)
        meta = {}
        windows, windows_error = vita_perf_windows(directory, before_logs, strict=vita_paced(args, name),
                                                   meta=meta)
        (directory / "perf_windows.json").write_text(
            json.dumps({"windows": windows, "error": windows_error, "meta": meta}) + "\n", encoding="utf-8")
        trace = read_trace(directory / "trace.jsonl")
        terminal = trace[-1] if trace and trace[-1].get("type") == "run_end" else None
        if trace_complete and terminal is not None:
            status = terminal.get("status")
            diagnostic = None
        else:
            status = None
            if diagnostic is None:
                diagnostic = "wall timeout"
        (directory / "run.log").write_text(
            "\n".join(vita.log[log_start:]) + "\n", encoding="utf-8")
    finally:
        shutil.rmtree(stage, ignore_errors=True)
        try:
            vita.quit_app()
        except OSError:
            pass
    return status, diagnostic


def read_ppm(path):
    data = Path(path).read_bytes()
    fields, pos = [], 0
    while len(fields) < 4:
        while pos < len(data) and data[pos:pos + 1].isspace():
            pos += 1
        if pos >= len(data):
            raise ValueError(f"{path}: incomplete PPM header")
        if data[pos:pos + 1] == b"#":
            pos = data.find(b"\n", pos)
            if pos < 0:
                raise ValueError(f"{path}: incomplete PPM header")
            continue
        end = pos
        while end < len(data) and not data[end:end + 1].isspace():
            end += 1
        fields.append(data[pos:end])
        pos = end
    pos += 1
    if fields[0] != b"P6" or fields[3] != b"255" or not (fields[1].isdigit() and fields[2].isdigit()):
        raise ValueError(f"{path}: not a binary 8-bit PPM")
    width, height = int(fields[1]), int(fields[2])
    if len(data) - pos < width * height * 3:
        raise ValueError(f"{path}: truncated PPM")
    return width, height, data[pos:pos + width * height * 3]


def for_host(config, target):
    """Drop the steps meant for the other kind of host. A step whose id ends in
    ".vita" runs only on the Vita targets and one ending in ".desktop" only on
    the headless/sdl targets (and in the desktop reference run): the options
    menu lists Fullscreen on desktop only, so the same page needs another
    number of D-pad presses."""
    drop = ".desktop" if target in ("vita3k", "vita-hw") else ".vita"
    steps = config.get("steps")
    if isinstance(steps, list):
        config["steps"] = [step for step in steps
                           if not (isinstance(step, dict) and str(step.get("id", "")).endswith(drop))]
    return config


def region_counts(actual, reference, mask=None, delta=COMPARE_CHANNEL_DELTA):
    """Count pixels of two same-size PPMs that differ by more than
    COMPARE_CHANNEL_DELTA in any channel, split into the unit panel columns and
    the map area. With a mask (a set of pixel indexes) only those are counted.
    Returns the counts and the set of differing pixel indexes."""
    aw, ah, apx = read_ppm(actual)
    rw, rh, rpx = read_ppm(reference)
    if (aw, ah) != (rw, rh):
        raise ValueError(f"capture sizes differ: {aw}x{ah} vs {rw}x{rh}")
    panel_x = aw - COMPARE_PANEL_WIDTH if aw >= 284 else aw
    counts = {"panel": [0, 0], "map": [0, 0]}
    differing = set()
    for index in range(aw * ah) if mask is None else sorted(mask):
        a = index * 3
        region = counts["panel" if index % aw >= panel_x else "map"]
        region[1] += 1
        if (abs(apx[a] - rpx[a]) > delta or abs(apx[a + 1] - rpx[a + 1]) > delta
                or abs(apx[a + 2] - rpx[a + 2]) > delta):
            region[0] += 1
            differing.add(index)
    return counts, differing


def panel_has_content(path):
    """Whether the unit panel columns of a capture show a unit (its cream text
    and portrait), not just the empty blue window."""
    width, height, px = read_ppm(path)
    bright = 0
    for y in range(8, height - 8):
        for x in range(width - COMPARE_PANEL_WIDTH + 4, width - 4):
            i = (y * width + x) * 3
            bright += px[i] > 200 and px[i + 1] > 170
    return bright >= 150


def strip_tint(path, features, capture):
    """Negative control (--strip-tint): rewrite the capture so the enemy tint
    pixels (the feature pixels that differ from the feature-off desktop capture
    by no more than COMPARE_CHANNEL_DELTA) are untinted while the badge stays."""
    off = features.get("threat_indicators")
    if off is None:
        return
    width, height, px = read_ppm(path)
    _, _, off_px = read_ppm(off / f"{capture}.frame.ppm")
    px = bytearray(px)
    for i in range(width * height):
        a = i * 3
        delta = max(abs(px[a + c] - off_px[a + c]) for c in range(3))
        if COMPARE_FEATURE_DELTA < delta <= COMPARE_CHANNEL_DELTA:
            px[a:a + 3] = off_px[a:a + 3]
    Path(path).write_bytes(f"P6\n{width} {height}\n255\n".encode() + bytes(px))


def compare_captures(actual, reference, mask_features=None):
    """Compare a Vita game-frame capture (NAME.frame.ppm, the 284x160 frame the
    game drew, before the host scales it) with the desktop SDL capture of the
    same scenario step.

    A pixel differs when any channel differs by more than COMPARE_CHANNEL_DELTA.
    The unit panel columns and the map area are judged separately, each failing
    above COMPARE_MAX_DIFFERENT of its pixels, so a missing panel or battle card
    fails the run. mask_features maps a feature name to the set of pixels the
    desktop draws differently with that feature off (see compare_with_reference):
    those pixels are the feature itself, and the capture must match the
    reference on all but COMPARE_FEATURE_MISS of them, so a missing threat arrow,
    danger badge or stats box fails even though it covers well under
    COMPARE_MAX_DIFFERENT of the frame. Returns (failure text or None, stats)."""
    counts, _ = region_counts(actual, reference)
    stats = {name: {"different": c[0], "total": c[1], "fraction": round(c[0] / c[1], 5) if c[1] else 0.0}
             for name, c in counts.items()}
    problems = [f"{name} differs in {v['different']}/{v['total']} pixels ({v['fraction']:.2%} > {COMPARE_MAX_DIFFERENT:.1%})"
                for name, v in stats.items() if v["total"] and v["fraction"] > COMPARE_MAX_DIFFERENT]
    for feature, mask in sorted((mask_features or {}).items()):
        feature_counts, _ = region_counts(actual, reference, mask, COMPARE_FEATURE_DELTA)
        total = sum(c[1] for c in feature_counts.values())
        missed = sum(c[0] for c in feature_counts.values())
        stats[feature] = {"pixels": total, "different": missed}
        if total and missed > total * COMPARE_FEATURE_MISS:
            problems.append(f"{feature} drawn in {total} pixels of the desktop capture, {missed} differ")
    return ("; ".join(problems) if problems else None), stats


def run_reference(args, config, plan_config, directory, label):
    """Run a scenario on the desktop SDL build; returns (run dir, error)."""
    exe = args.reference_exe
    rom = args.rom or (VITA3K_ROM if VITA3K_ROM.is_file() else None)
    if exe is None or not exe.is_file() or rom is None:
        return None, (f"reference comparison needs the desktop SDL build ({DEFAULT_REFERENCE_EXE}) and a ROM; "
                      "pass --reference-exe/--rom or --no-reference")
    reference = directory / label
    reference.mkdir()
    plan = directory / f"{label}.json"
    plan.write_text(json.dumps(plan_config, indent=2) + "\n", encoding="utf-8")
    stage_settings(directory, reference, config.get("settings"))
    command = [str(exe), "--no-audio", "--rom", str(rom), "--scenario", str(plan), "--out", str(reference)]
    status = run_bounded(command, reference, 180)
    if status != 0:
        return None, f"desktop {label} run failed (exit {status}); see {reference / 'run.log'}"
    return reference, None


def reference_save(args, entry, directory):
    """Generate a dependency's SRAM on the same build that will load it."""
    config = for_host(copy.deepcopy(entry["config"]), "sdl")
    dependency = entry.get("dependency")
    if dependency:
        source, error = reference_save(args, dependency, directory)
        if error:
            return None, error
        config["save"].pop("from_scenario")
        config["save"]["path"] = str(source)
    reference, error = run_reference(args, config, config, directory, f"reference-save-{entry['name']}")
    if error:
        return None, error
    save = reference / "run.sav"
    if not save.is_file():
        return None, f"desktop producer {entry['name']} did not write {save.name}"
    return save, None


def compare_with_reference(args, config, directory, dependency):
    """Run the scenario on the desktop SDL build and compare every dump_screen
    capture of the (Vita) run directory against it. For each display feature the
    scenario turns on, a second desktop run with only that feature off gives
    the pixels the feature draws in each capture. Returns failure strings."""
    names = [step["name"] for step in config.get("steps", []) if step.get("op") == "dump_screen"]
    if not names:
        return []
    if dependency:
        save, error = reference_save(args, dependency, directory)
        if error:
            return [error]
        config["save"].pop("from_scenario")
        config["save"]["path"] = str(save)
    reference, error = run_reference(args, config, config, directory, "reference")
    if error:
        return [error]
    features = {}
    display = config.get("display", {})
    for feature in COMPARE_FEATURES:
        if display.get(feature):
            variant = copy.deepcopy(config)
            variant["display"][feature] = False
            off, error = run_reference(args, config, variant, directory, f"reference-no-{feature}")
            if error:
                return [error]
            features[feature] = off
    failures, report_rows = [], {}
    raw_names = {step["name"] for step in config.get("steps", []) if step.get("op") == "dump_ppm"}
    for label, run in (("Vita", directory), ("desktop", reference)):
        trace = read_trace(run / "trace.jsonl")
        raw_frames = {row["frame"] for row in trace if row["type"] == "ppm" and row["name"] in raw_names}
        native_gpu = {row["frame"] for row in trace
                      if row["type"] == "gpu_frame" and row["gpu"] and row.get("software_reference") is False}
        for row in trace:
            if (row["type"] == "ppm" and row["name"] in names
                    and row["frame"] not in raw_frames and row["frame"] not in native_gpu):
                failures.append(f"{row['name']}: {label} capture did not use the non-reference GPU path")
    for capture in names:
        mine, theirs = directory / f"{capture}.frame.ppm", reference / f"{capture}.frame.ppm"
        if not mine.is_file() or not theirs.is_file():
            failures.append(f"{capture}: capture missing ({'run' if not mine.is_file() else 'reference'})")
            continue
        try:
            sw, sh, screen = read_ppm(directory / f"{capture}.ppm")
            if (sw, sh) != (960, 544):
                failures.append(f"{capture}: Vita screen capture is {sw}x{sh}, expected 960x544")
            elif not any(screen) and any(read_ppm(mine)[2]):
                failures.append(f"{capture}: Vita display is black despite a visible game frame")
            masks = {}
            for feature, off in features.items():
                _, differing = region_counts(theirs, off / f"{capture}.frame.ppm", None, COMPARE_FEATURE_DELTA)
                if len(differing) >= COMPARE_FEATURE_MIN_PIXELS:
                    masks[feature] = differing
            for feature in COMPARE_REQUIRED.get(capture, ()):
                if feature in features and feature not in masks:
                    failures.append(f"{capture}: the desktop capture does not show {feature}; fix the scenario")
            if capture in COMPARE_PANEL_CONTENT or "unit_panel" in COMPARE_REQUIRED.get(capture, ()):
                if not panel_has_content(theirs):
                    failures.append(f"{capture}: the desktop capture shows no unit in the panel; fix the scenario")
                elif not panel_has_content(mine):
                    failures.append(f"{capture}: the panel shows no unit details (portrait, level, HP, stats)")
            if args.strip_tint:
                strip_tint(mine, features, capture)
            problem, stats = compare_captures(mine, theirs, masks)
        except (OSError, ValueError) as error:
            problem, stats = str(error), None
        report_rows[capture] = stats
        if problem:
            failures.append(f"{capture}: differs from the desktop SDL capture: {problem}")
    (directory / "comparison.json").write_text(json.dumps(report_rows, indent=2) + "\n", encoding="utf-8")
    return failures


def execute(args, entry, dependency_dir=None):
    started = time.monotonic()
    name = entry["name"]
    config = for_host(copy.deepcopy(entry["config"]), args.target)
    reference_config = for_host(copy.deepcopy(entry["config"]), "sdl")
    for feature in args.disable_feature or ():
        # Proves the comparison catches a missing feature: only the Vita run loses it.
        config.setdefault("display", {})[feature] = False
    timeout = entry["timeout"]
    directory = Path(tempfile.mkdtemp(prefix=f"{name}-", dir=args.out))
    trace, failures = [], []
    status, diagnostic = None, None
    gpu = None
    expected_status = 0
    try:
        expect = config.get("expect")
        if expect is not None:
            if (not isinstance(expect, dict) or type(expect.get("exit_status")) is not int
                    or not 0 <= expect["exit_status"] <= 5):
                raise InputError("$.expect.exit_status must be an integer in [0,5]")
            expected_status = expect["exit_status"]
        save = config.get("save")
        if isinstance(save, dict) and "from_scenario" in save:
            if "path" in save:
                raise InputError("$.save.from_scenario cannot be combined with path")
            save.pop("from_scenario")
            if dependency_dir is None:
                raise InputError(f"{name} requires a successful producer scenario run")
            producer_save = Path(dependency_dir) / "run.sav"
            if not producer_save.is_file():
                raise OSError(f"dependency {entry['dependency']['name']} did not produce run.sav")
            save["path"] = str(producer_save)
        elif isinstance(save, dict) and save.get("source") == "file":
            fixture = Path(save["path"])
            if not fixture.is_file():
                raise OSError(f"missing save fixture {fixture}")
        plan = directory / "scenario.json"
        plan.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
        if args.target == "vita3k":
            prepare_vita_test(config, directory)
            stage_settings(directory, VITA3K_RUN, config.get("settings"))
            with vita3k_pacing_flags(args, name):
                status, diagnostic = run_vita3k(directory, timeout)
        elif args.target == "vita-hw":
            status, diagnostic = run_vita_hw(args, entry, directory, config)
        else:
            if args.target == "sdl":
                stage_settings(directory, directory, config.get("settings"))
            command = [str(args.exe), "--rom", str(args.rom), "--scenario", str(plan),
                       "--out", str(directory)]
            if args.target == "sdl":
                command.insert(1, "--no-audio")
            if args.gdb:
                status, diagnostic = run_debugger(args.gdb, command, directory, timeout)
            elif config.get("mode") == "sweep":
                diagnostic = "gdb is required for a sweep"
            else:
                status = run_bounded(command, directory, timeout)
                if status is None:
                    diagnostic = "wall timeout"
        trace = read_trace(directory / "trace.jsonl")
        terminal = trace[-1] if trace and trace[-1]["type"] == "run_end" else None
        if expected_status:
            if status is None:
                failures.append(diagnostic or "debugger did not report an inferior exit")
            elif status != expected_status:
                failures.append(f"expected exit status {expected_status}, got {status}")
            elif terminal is None or terminal.get("status") != expected_status:
                actual = terminal.get("status") if terminal else None
                failures.append(f"expected error trace status {expected_status}, got {actual}")
            else:
                for assertion in config.get("assertions", []):
                    error = assertion_error(assertion, trace, directory)
                    if error:
                        failures.append(f"{assertion['id']}: {error}")
        elif status is None:
            failures.append(diagnostic or "debugger did not report an inferior exit")
        elif status != 0:
            failure = diagnostic if diagnostic and diagnostic.startswith("native crash") else EXIT_TYPES.get(
                status, "native crash" if status < 0 or status >= 128 else "unexpected exit")
            failures.append(f"{failure} (exit {status})")
        elif terminal is None or terminal.get("status") != 0:
            failures.append("unexpected exit without a successful run_end record")
        else:
            for assertion in config.get("assertions", []):
                error = assertion_error(assertion, trace, directory)
                if error:
                    failures.append(f"{assertion['id']}: {error}")
        if not expected_status:
            failures.extend(record["message"] for record in trace if record["type"] == "error")
        gpu = next((record for record in trace if record["type"] == "gpu"), None)
        if args.target in ("sdl", "vita3k", "vita-hw") and not expected_status and not failures:
            if gpu is None:
                failures.append("gpu: the run recorded no GPU renderer statistics")
            elif not gpu["frames"] or gpu["gpu_frames"] != gpu["frames"] or any(gpu.get("fallback_reasons", {}).values()):
                failures.append("gpu: the run did not render every frame on the GPU")
        if args.oracle and gpu is not None and gpu["oracle_mismatches"]:
            failures.append(f"gpu oracle: {gpu['oracle_mismatches']} mismatching frames")
        elif args.oracle and gpu is not None and not expected_status and not failures and not gpu["oracle_frames"]:
            failures.append("gpu oracle: the run reached no GPU pixel comparison")
        if (args.target in ("vita3k", "vita-hw") and not expected_status and not failures
                and not args.no_reference and not paced_cc(args, name)):
            failures.extend(compare_with_reference(args, reference_config, directory, entry.get("dependency")))
        if args.target == "vita-hw" and vita_paced(args, name) and not expected_status:
            perf = json.loads((directory / "perf_windows.json").read_text(encoding="utf-8"))
            failures.extend(vita_perf_report(directory, name, trace, perf["windows"], perf["error"],
                                              perf.get("meta")))
    except (OSError, ValueError, KeyError, InputError) as error:
        failures.append(str(error))
    elapsed = time.monotonic() - started
    result = {
        "passed": not failures, "exit_status": status, "diagnostic": diagnostic,
        "last_record": trace[-1] if trace else None, "failures": failures,
        "wall_seconds": round(elapsed, 3),
    }
    if gpu is not None:
        result["gpu"] = {key: value for key, value in gpu.items() if key not in ("type", "frame")}
    (directory / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return directory, failures, elapsed


def resolve_dependencies(entries):
    """Link save.from_scenario references to selected producer entries."""
    by_source = {}
    for entry in entries:
        by_source.setdefault(entry["source"], []).append(entry)
    for entry in entries:
        save = entry["config"].get("save")
        if not (isinstance(save, dict) and "from_scenario" in save):
            continue
        dependency = save["from_scenario"]
        if not isinstance(dependency, str) or not dependency:
            raise InputError("$.save.from_scenario must be a nonempty string")
        if "path" in save:
            raise InputError("$.save.from_scenario cannot be combined with path")
        producer_path = (entry["source"].parent / dependency).resolve()
        producers = by_source.get(producer_path, [])
        if len(producers) != 1:
            raise InputError(
                f"{entry['name']} depends on {dependency!r}; select that producer scenario exactly once")
        producer = producers[0]
        if producer is entry:
            raise InputError(f"{entry['name']} cannot depend on itself")
        entry["dependency"] = producer
    states = {}

    def visit(entry, stack):
        state = states.get(id(entry))
        if state == 2:
            return
        if state == 1:
            chain = " -> ".join(item["name"] for item in stack + [entry])
            raise InputError(f"save dependency cycle: {chain}")
        states[id(entry)] = 1
        dependency = entry.get("dependency")
        if dependency is not None:
            visit(dependency, stack + [entry])
        states[id(entry)] = 2

    for entry in entries:
        visit(entry, [])


# Oracle coverage of the current invocation.
ORACLE_RUNS = {"gpu_drawn": 0, "no_frames": 0}
ORACLE_MIN_RUNS = 5  # docs/DESIGN-SDL2W-PORT.md section 4


def report(entry, directory, failures, elapsed):
    label = str(directory) if directory is not None else entry["name"]
    print(f"{'FAIL' if failures else 'PASS'} {label} ({elapsed:.2f}s)", flush=True)
    result_file = Path(directory) / "result.json" if directory is not None else None
    if result_file is not None and result_file.is_file():
        gpu = json.loads(result_file.read_text(encoding="utf-8")).get("gpu")
        if gpu:
            if gpu["oracle_frames"]:
                ORACLE_RUNS["gpu_drawn"] += 1
            elif not gpu["frames"]:
                ORACLE_RUNS["no_frames"] += 1  # an expected-exit run that never presents a frame
            reasons = gpu.get("fallback_reasons") or {}
            checkpoints = []
            trace_file = Path(directory) / "trace.jsonl"
            if trace_file.is_file():
                for line in trace_file.read_text(encoding="utf-8", errors="replace").splitlines():
                    if '"gpu_frame"' in line:
                        record = json.loads(line)
                        checkpoints.append(f"{record.get('frame')}:{'gpu' if record['gpu'] else record['reason']}")
            print(f"  gpu: {gpu['gpu_frames']}/{gpu['frames']} frames ({gpu['gpu_percent']:.1f} %), "
                  f"max {gpu['max_bands']} bands, oracle {gpu['oracle_frames']} frames "
                  f"{gpu['oracle_mismatches']} mismatches, bg cache {gpu.get('bg_layer_hits', 0)}/"
                  f"{gpu.get('bg_layer_checks', 0)} layers unchanged, {gpu.get('bg_cells_converted', 0)}/"
                  f"{gpu.get('bg_cells', 0)} tiles converted", flush=True)
            if reasons:
                print("  gpu fallback: " + ", ".join(f"{k} {v}" for k, v in
                                                     sorted(reasons.items(), key=lambda kv: -kv[1])), flush=True)
            if checkpoints:
                print("  gpu checkpoints: " + " ".join(checkpoints), flush=True)
    for failure in failures:
        print(f"  {failure}")


def run_entries(args, entries):
    if not entries:
        return False
    workers = 1 if args.target in ("vita3k", "vita-hw") else min(args.jobs, len(entries))
    results = {}
    pending = list(entries)
    futures = {}
    failed = False
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
        while pending or futures:
            submitted = False
            for entry in list(pending):
                if len(futures) >= workers:
                    break
                dependency = entry.get("dependency")
                dependency_dir = None
                if dependency is not None:
                    result = results.get(id(dependency))
                    if result is None:
                        continue
                    dependency_dir, dependency_failures, _ = result
                    if dependency_failures:
                        pending.remove(entry)
                        message = f"dependency {dependency['name']} did not succeed"
                        results[id(entry)] = (None, [message], 0.0)
                        failed = True
                        report(entry, None, [message], 0.0)
                        continue
                pending.remove(entry)
                futures[pool.submit(execute, args, entry, dependency_dir)] = entry
                submitted = True
            if not futures:
                if pending and not submitted:
                    raise InputError("save dependency cycle")
                continue
            done, _ = concurrent.futures.wait(futures, return_when=concurrent.futures.FIRST_COMPLETED)
            for future in done:
                entry = futures.pop(future)
                try:
                    directory, failures, elapsed = future.result()
                except Exception as error:  # Keep sibling runs reporting if a worker fails.
                    directory, failures, elapsed = None, [str(error)], 0.0
                results[id(entry)] = (directory, failures, elapsed)
                failed |= bool(failures)
                report(entry, directory, failures, elapsed)
    if getattr(args, "oracle", False):
        compared = ORACLE_RUNS["gpu_drawn"]
        print(f"oracle: pixels compared in {compared} of {len(entries)} runs "
              f"({ORACLE_RUNS['no_frames']} never presented a frame)", flush=True)
        if len(entries) >= ORACLE_MIN_RUNS and compared < ORACLE_MIN_RUNS:
            print(f"FAIL oracle: fewer than {ORACLE_MIN_RUNS} runs compared any pixels", flush=True)
            failed = True
    return failed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--target", choices=("headless", "sdl", "vita3k", "vita-hw"), default="headless",
                        help="test host: headless executable, desktop SDL executable, portable Vita3K, "
                             "or a PS Vita running VitaCompanion (vita-hw)")
    parser.add_argument("--exe", type=Path, help="fe8_headless or fe8 executable (not used for vita3k/vita-hw)")
    parser.add_argument("--rom", type=Path, help="ROM accepted by the selected build")
    parser.add_argument("--cerulean", action="store_true",
                        help="use the Cerulean Crescent harness, VPK (vita-hw) and FE8_CC_ROM defaults")
    parser.add_argument("--vpk", type=Path, help="Vita test VPK to install or refresh (vita3k or vita-hw)")
    parser.add_argument("--install-vpk", action="store_true",
                        help="install/refresh --vpk (or the test VPK) into portable Vita3K or Vita")
    parser.add_argument("--ip", default=None,
                        help="PS Vita IP for --target vita-hw (default FE8_VITA_IP or 192.168.0.148)")
    parser.add_argument("--reference-exe", type=Path,
                        help="desktop SDL executable for Vita capture comparisons "
                             "(default build-windows-harness/fe8.exe)")
    parser.add_argument("--no-reference", action="store_true",
                        help="skip the desktop reference comparison on vita3k/vita-hw")
    parser.add_argument("--strip-tint", action="store_true",
                        help="negative control: remove only the faint enemy tint from the Vita captures "
                             "before comparing; the run must then fail")
    parser.add_argument("--disable-feature", action="append", choices=COMPARE_FEATURES,
                        help="turn a display feature off in the vita3k/vita-hw run only, to show that the "
                             "desktop comparison fails without it (repeatable)")
    parser.add_argument("--compare", nargs=2, metavar=("CAPTURE", "REFERENCE"), type=Path,
                        help="compare two captures (.ppm) as the runner does and exit")
    parser.add_argument("--vita-realtime", action="store_true",
                        help="pace vita-perf-* runs in real time and log frame times on vita3k or vita-hw")
    inputs = parser.add_mutually_exclusive_group(required=False)
    inputs.add_argument("--scenario", action="append", type=Path, help="scenario or sweep JSON (repeatable)")
    inputs.add_argument("--starter", action="store_true", help="run the bundled focused scenarios and early sweep")
    inputs.add_argument("--campaign", action="store_true", help="sweep both complete campaign routes")
    parser.add_argument("--out", type=Path, help="parent directory for isolated run artifacts")
    parser.add_argument("--gdb", default=None, help="gdb executable (defaults to PATH)")
    parser.add_argument("--jobs", type=int, default=1, help="maximum concurrent scenario processes")
    parser.add_argument("--gpu", action="store_true",
                        help="legacy flag accepted for sdl runs (GPU frame statistics are always checked)")
    parser.add_argument("--oracle", action="store_true",
                        help="sdl target: GPU renderer in oracle mode (FE8_GPU_ORACLE=1): every GPU-drawn frame is "
                             "also compared with the software PPU frame (+/-1 per channel); unexplained differences "
                             "fail the scenario and write oracle-<frame>-{software,gpu,diff}.ppm to the run directory")
    parser.add_argument("--visible", action="store_true",
                        help="show Vita3K/SDL windows on the current desktop instead of the hidden test desktop")
    args = parser.parse_args()
    if args.compare:
        problem, stats = compare_captures(args.compare[0], args.compare[1])
        print(json.dumps(stats))
        print(f"FAIL: {problem}" if problem else "MATCH")
        return 1 if problem else 0
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.cerulean:
        if args.target not in ("sdl", "vita-hw"):
            parser.error("--cerulean requires --target sdl or vita-hw")
        args.rom = args.rom or Path(os.environ.get("FE8_CC_ROM", DEFAULT_CC_ROM))
        if args.target == "sdl":
            args.exe = args.exe or DEFAULT_CC_SDL_EXE
            args.out = args.out or DEFAULT_CC_SDL_EXE.parent / "test-out"
        else:
            args.vpk = args.vpk or DEFAULT_CC_VPK
            args.out = args.out or DEFAULT_CC_VPK.parent / "test-out"
    if (args.gpu or args.oracle) and args.target != "sdl":
        parser.error("--gpu and --oracle need --target sdl")
    if args.oracle:
        os.environ["FE8_GPU_ORACLE"] = "1"
    if args.target == "vita-hw":
        try:
            deploy = load_vita_deploy()
        except (ImportError, OSError) as error:
            parser.error(str(error))
        # The VPK's TITLE_ID picks the app and data directory, before any
        # command reaches the Vita.
        vpk = args.vpk or DEFAULT_VPK
        if vpk.is_file():
            try:
                title_id = deploy.vpk_title_id(vpk)
                if args.cerulean and title_id != deploy.CERULEAN_TITLE_ID:
                    parser.error(f"{vpk} installs title {title_id!r}, not Cerulean Crescent")
                deploy.select_title(title_id)
            except ValueError as error:
                parser.error(str(error))
            if title_id == deploy.CERULEAN_TITLE_ID and not args.cerulean:
                args.cerulean = True
                args.rom = args.rom or Path(os.environ.get("FE8_CC_ROM", DEFAULT_CC_ROM))
        ip = args.ip or os.environ.get("FE8_VITA_IP", deploy.DEFAULT_IP)
        vita = deploy.Vita(ip)
        try:
            vita.connect()
        except (deploy.VitaUnreachable, OSError) as error:
            message = str(error) if isinstance(error, deploy.VitaUnreachable) else deploy.BLOCKED_MESSAGE.format(ip=ip)
            print(f"BLOCKED: {message}", flush=True)
            return 2
        args.ip = ip
        args.vita = vita
        args.vita_deploy = deploy
        try:
            vita.quit_app()
        except OSError:
            pass
    if (os.name == "nt" and args.target in ("sdl", "vita3k", "vita-hw") and not args.visible
            and os.environ.get(TEST_DESKTOP_ENV) != TEST_DESKTOP):
        return relaunch_on_test_desktop()
    if args.target == "vita-hw":
        vpk = args.vpk
        if vpk is None:
            if not DEFAULT_VPK.is_file():
                parser.error(f"test VPK not found: {DEFAULT_VPK}; build build-vita-test-eu or pass --vpk PATH")
            vpk = DEFAULT_VPK
        if not vpk.is_file():
            parser.error(f"VPK not found: {vpk}")
        args.vpk = vpk.resolve()
    elif args.target != "vita3k":
        if args.install_vpk or args.vpk:
            parser.error("--vpk/--install-vpk are only used with --target vita3k or vita-hw")
        if not args.exe and args.target == "sdl":
            args.exe = DEFAULT_SDL_EXE
        if not args.exe:
            parser.error("--exe is required for the headless target")
        if not args.rom:
            parser.error("--rom is required for headless and sdl targets")
    if args.install_vpk:
        if args.target == "vita-hw":
            vpk = args.vpk
            try:
                args.vita.quit_app()
                args.vita.install_vpk(vpk)
            except (ValueError, RuntimeError, OSError) as error:
                parser.error(str(error))
            print(f"installed {vpk} -> {args.vita_deploy.APP_DIR}", flush=True)
            if not args.scenario and not args.starter and not args.campaign:
                args.vita.close()
                return 0
        else:
            vpk = args.vpk
            if vpk is None:
                if not DEFAULT_VPK.is_file():
                    parser.error(f"test VPK not found: {DEFAULT_VPK}; build build-vita-test-eu or pass --vpk PATH")
                vpk = DEFAULT_VPK
            try:
                installed = install_vpk(vpk)
            except InputError as error:
                parser.error(str(error))
            print(f"installed {vpk.resolve()} -> {installed}", flush=True)
            if not args.scenario and not args.starter and not args.campaign:
                return 0
    if args.target == "vita3k" and args.vpk and not args.install_vpk:
        try:
            installed = install_vpk(args.vpk)
        except InputError as error:
            parser.error(str(error))
        print(f"installed {args.vpk.resolve()} -> {installed}", flush=True)
    if not args.scenario and not args.starter and not args.campaign:
        parser.error("one of --scenario, --starter, --campaign is required")
    if not args.out:
        args.out = REPO_ROOT / "build-windows-harness" / "test-runs"  # gitignored
        args.out.mkdir(parents=True, exist_ok=True)
    args.out = args.out.resolve()
    if args.exe:
        args.exe = args.exe.resolve()
        if not args.exe.is_file():
            parser.error("--exe must name an existing file")
    if args.rom:
        args.rom = args.rom.resolve()
        if not args.rom.is_file():
            parser.error("--rom must name an existing file")
    args.reference_exe = (args.reference_exe
                          or (DEFAULT_CC_SDL_EXE if args.cerulean else DEFAULT_REFERENCE_EXE)).resolve()
    if args.target == "vita3k":
        if not VITA3K_EXE.is_file():
            parser.error(f"Vita3K not found: {VITA3K_EXE}")
        if args.rom:
            try:
                ensure_vita_rom(args.rom)
            except OSError as error:
                parser.error(str(error))
        elif not VITA3K_ROM.is_file():
            parser.error(f"Vita ROM not found; pass --rom (expected {VITA3K_ROM})")
    elif args.target == "vita-hw":
        try:
            if args.rom and args.vita_deploy.ROM_REGION:
                args.vita_deploy.verify_rom(args.rom, args.vita_deploy.ROM_REGION)
            args.vita.ensure_rom(args.rom)
        except (ValueError, OSError, RuntimeError) as error:
            args.vita.close()
            parser.error(str(error))
    requested_gdb = args.gdb
    if args.target in ("vita3k", "vita-hw"):
        args.gdb = None
    else:
        args.gdb = shutil.which(requested_gdb or "gdb")
        if requested_gdb and not args.gdb:
            parser.error(f"gdb executable not found: {requested_gdb}")
    paths = args.scenario
    if args.starter:
        paths = [SCENARIOS / f"{name}.json" for name in ("effective-weapon", "map-anim-combat", "map-anim-stats", "map-anim-stats-nocounter", "prologue-to-ch3")]
    if args.campaign:
        paths = [SCENARIOS / "campaign.json"]
    try:
        entries = []
        for path in paths:
            resolved = path.resolve()
            for name, config, wall in scenarios(resolved):
                entries.append({"name": name, "config": config, "timeout": wall, "source": resolved})
        resolve_dependencies(entries)
        args.out.mkdir(parents=True, exist_ok=True)
    except (OSError, ValueError, InputError) as error:
        parser.error(str(error))
    try:
        failed = run_entries(args, entries)
    finally:
        if args.target == "vita-hw":
            try:
                args.vita.quit_app()
            except OSError:
                pass
            args.vita.close()
    print(f"{len(entries)} run{'s' if len(entries) != 1 else ''} complete", flush=True)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
