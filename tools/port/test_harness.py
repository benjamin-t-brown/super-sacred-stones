#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run FE8 headless JSON scenarios and isolated campaign routes."""

import argparse
import concurrent.futures
from contextlib import contextmanager, ExitStack
import copy
import ctypes
import hashlib
import json
import os
from pathlib import Path
import queue
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

SCENARIOS = Path(__file__).with_name("scenarios")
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


def scenarios(path):
    config = read_json(path)
    if not isinstance(config, dict):
        raise InputError("scenario must be a JSON object")
    save = config.get("save")
    if isinstance(save, dict) and save.get("source") == "file" and isinstance(save.get("path"), str):
        save["path"] = str((path.parent / save["path"]).resolve())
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
            or any(route not in ("eirika", "ephraim") for route in routes)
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


@contextmanager
def supervised(command, directory, stdin, stdout):
    flags = subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0
    job = WindowsJob() if os.name == "nt" else None
    try:
        with subprocess.Popen(command, cwd=directory, stdin=stdin, stdout=stdout,
                              stderr=subprocess.STDOUT, creationflags=flags,
                              start_new_session=os.name != "nt") as process:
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


def run_bounded(command, directory, timeout):
    with (directory / "run.log").open("wb") as log:
        with supervised(command, directory, subprocess.DEVNULL, log) as process:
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

            def snapshot():
                commands = [
                    "info threads", "thread apply all bt full", "info registers",
                    "p sFrameCount", "p sRun.boundary", "p sRun.chapter", "p sRun.phase",
                    "p sRun.action ? sRun.action->id : 0", "p sHarnessActiveProc",
                    "p *sHarnessActiveProc", "p *(struct Proc *)sHarnessActiveProc->proc_parent",
                ]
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
                        snapshot()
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


def assertion_error(assertion, trace, directory):
    kind = assertion["kind"]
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

    def matches(record):
        if record["frame"] > assertion["by_frame"]:
            return False
        if kind == "reach_chapter":
            return (record["type"] == "map_ready" and record["chapter_id"] == assertion["chapter_id"]
                    and record["visit"] == assertion.get("visit", 1))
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


def execute(args, entry):
    name, config, timeout = entry
    directory = Path(tempfile.mkdtemp(prefix=f"{name}-", dir=args.out))
    plan = directory / "scenario.json"
    plan.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
    command = [str(args.exe), "--rom", str(args.rom), "--scenario", str(plan), "--out", str(directory)]
    trace, failures = [], []
    status, diagnostic = None, None
    try:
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
        if status is None:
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
        failures.extend(record["message"] for record in trace if record["type"] == "error")
    except (OSError, ValueError, KeyError, InputError) as error:
        failures.append(str(error))
    result = {
        "passed": not failures, "exit_status": status, "diagnostic": diagnostic,
        "last_record": trace[-1] if trace else None, "failures": failures,
    }
    (directory / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return directory, failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True, help="fe8_headless executable")
    parser.add_argument("--rom", type=Path, required=True, help="ROM accepted by the selected build")
    inputs = parser.add_mutually_exclusive_group(required=True)
    inputs.add_argument("--scenario", action="append", type=Path, help="scenario or sweep JSON (repeatable)")
    inputs.add_argument("--starter", action="store_true", help="run the bundled focused scenarios and early sweep")
    inputs.add_argument("--campaign", action="store_true", help="sweep both complete campaign routes")
    parser.add_argument("--out", type=Path, required=True, help="parent directory for isolated run artifacts")
    parser.add_argument("--gdb", default=None, help="gdb executable (defaults to PATH)")
    parser.add_argument("--jobs", type=int, default=1, help="maximum concurrent scenario processes")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    args.exe = args.exe.resolve()
    args.rom = args.rom.resolve()
    args.out = args.out.resolve()
    if not args.exe.is_file() or not args.rom.is_file():
        parser.error("--exe and --rom must name existing files")
    requested_gdb = args.gdb
    args.gdb = shutil.which(requested_gdb or "gdb")
    if requested_gdb and not args.gdb:
        parser.error(f"gdb executable not found: {requested_gdb}")
    paths = args.scenario
    if args.starter:
        paths = [SCENARIOS / f"{name}.json" for name in ("effective-weapon", "map-anim-combat", "map-anim-stats", "map-anim-stats-nocounter", "prologue-to-ch3")]
    if args.campaign:
        paths = [SCENARIOS / "campaign.json"]
    try:
        entries = [entry for path in paths for entry in scenarios(path.resolve())]
        args.out.mkdir(parents=True, exist_ok=True)
    except (OSError, ValueError, InputError) as error:
        parser.error(str(error))
    failed = False
    with concurrent.futures.ThreadPoolExecutor(max_workers=min(args.jobs, len(entries))) as pool:
        for directory, failures in pool.map(lambda entry: execute(args, entry), entries):
            failed |= bool(failures)
            print(f"{'FAIL' if failures else 'PASS'} {directory}", flush=True)
            for failure in failures:
                print(f"  {failure}")
    print(f"{len(entries)} run{'s' if len(entries) != 1 else ''} complete", flush=True)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
