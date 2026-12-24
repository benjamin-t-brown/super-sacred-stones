#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fail-fast end-to-end campaign crash sweep for Sacred Stones and Cerulean Crescent.

Wraps each repository's tools/port/test_harness.py (which runs the game on a
hidden desktop or on a PS Vita), plays every chapter of the selected routes with
auto-won turn 1, and writes e2e-report.md / e2e-report.json.  It stops at the
first crash, event error, unhandled ASMC, hang, wrong chapter or GPU fallback.
See docs/DESIGN-E2E-CAMPAIGN.md section 4 and docs/DESKTOP.md.
"""

import argparse
import copy
import gzip
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib

REPO_ROOT = Path(__file__).resolve().parents[2]
GBA_HZ = 59.7275
MIN_FAST_FORWARD = 5
DEFAULT_VITA_IP = "192.168.0.148"
# A campaign is several hundred thousand frames; the Vita runner triples this.
VITA_MIN_WALL_SECONDS = 1800
# Headless draws every frame in software, so a campaign takes several minutes.
HEADLESS_MIN_WALL_SECONDS = 1200
ROM_DIR = Path("C:/progs/msys2/tmp/opencode/rom")
MSYS_BIN = next((p for p in (Path("C:/progs/msys2/ucrt64/bin"), Path("C:/msys64/ucrt64/bin")) if p.is_dir()),
                Path("C:/msys64/ucrt64/bin"))

GAMES = {
    "ss": {
        "name": "Sacred Stones",
        "repo": Path("C:/progs/super-sacred-stones"),
        "rom": ROM_DIR / "Fire Emblem - The Sacred Stones (Europe) (En,Fr,De,Es,It).gba",
        "rom_env": "FE8_SS_ROM",
        "scenario": "campaign.json",
        "sdl": "build-windows-harness/fe8.exe",
        "headless": "build-headless-eu/fe8_headless.exe",
        "vpk": "build-vita-test-eu/fe8.vpk",
        "routes": ("eirika", "ephraim"),
    },
    "cc": {
        "name": "Cerulean Crescent",
        "repo": Path("C:/progs/super-sacred-stones-cc"),
        "rom": ROM_DIR / "CeruleanCrescent.gba",
        "rom_env": "FE8_CC_ROM",
        "scenario": "cc-campaign.json",
        "sdl": "build-cc-windows-harness/fe8.exe",
        "headless": "build-cc-headless/fe8_headless.exe",
        "vpk": "build-cc-vita-test/fe8.vpk",
        "routes": ("common",),
    },
}
# --route name -> scenario route key ("main" is Cerulean Crescent's one route).
ROUTE_KEYS = {"eirika": "eirika", "ephraim": "ephraim", "main": "common"}
PHASES = {0x00: "player", 0x40: "other", 0x80: "enemy"}


class Blocked(Exception):
    pass


# ---- chapter names ----------------------------------------------------------

def chapter_names(game, repo):
    """Chapter ID -> human name: the CC audit table, or the SS chapter enum comments."""
    names = {}
    if game == "cc":
        path = Path(repo) / "docs" / "CC-CHAPTER-AUDIT.md"
        if path.is_file():
            for match in re.finditer(r"(?m)^\| *(\d+) *\|([^|\n]*)\|", path.read_text(encoding="utf-8")):
                if match[2].strip():
                    names[int(match[1])] = match[2].strip()
        return names
    path = Path(repo) / "include" / "constants" / "chapters.h"
    if path.is_file():
        value = -1
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            match = re.match(r"\s*(CHAPTER_\w+)\s*(?:=\s*(0x[0-9A-Fa-f]+|\d+))?\s*,?\s*(?://\s*(.*))?$", line)
            if match:
                value = int(match[2], 0) if match[2] else value + 1
                names[value] = (match[3] or match[1].replace("CHAPTER_", "").replace("_", " ").title()).strip()
    return names


def chapter_name(names, chapter):
    return "(none)" if chapter is None else names.get(chapter, f"Chapter {chapter}")


# ---- trace ------------------------------------------------------------------

def read_trace(path):
    """Trace records; a line cut off by a crash or kill is dropped."""
    records = []
    path = Path(path)
    if path.is_file():
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            try:
                record = json.loads(line)
            except ValueError:
                continue
            if isinstance(record, dict) and "type" in record:
                records.append(record)
    return records


def trace_context(records):
    """Where the run was when the trace stopped."""
    context = {"chapter_id": None, "visit": None, "route": None, "frame": None, "turn": None, "phase": None,
               "event": None}
    for record in records:
        for key in ("chapter_id", "visit", "route", "frame", "turn"):
            if record.get(key) is not None:
                context[key] = record[key]
        if record["type"] == "chapter_entry":
            context["turn"] = context["phase"] = None
        if record["type"] == "phase":
            context["phase"] = PHASES.get(record.get("faction"), record.get("faction"))
        if record["type"] == "event_start":
            context["event"] = f"0x{record.get('event', 0):08x} (running)"
        if record["type"] == "event_end":
            context["event"] = None
    return context


def chapter_table(records, names):
    """One row per chapter entry, from the records between it and the next."""
    entries = [i for i, record in enumerate(records) if record["type"] == "chapter_entry"]
    gpu_record = next((r for r in records if r["type"] == "gpu"), None)
    run_percent = gpu_record.get("gpu_percent") if gpu_record else None
    end_record = next((r for r in reversed(records) if r["type"] == "run_end"), None)
    rows = []
    for position, start in enumerate(entries):
        stop = entries[position + 1] if position + 1 < len(entries) else len(records)
        first = records[start]
        last = records[stop] if stop < len(records) else (end_record or records[-1])
        frames = last["frame"] - first["frame"]
        probes = [r for r in records[start:stop] if r["type"] == "ui_probe"]
        wall = speed = None
        if "ms" in first and "ms" in last:
            wall = max(last["ms"] - first["ms"], 1) / 1000.0
            speed = frames / GBA_HZ / wall
        percent = run_percent
        if "gpu_total" in first and "gpu_total" in last:
            total = last["gpu_total"] - first["gpu_total"]
            percent = 100.0 * (last["gpu_drawn"] - first["gpu_drawn"]) / total if total else run_percent
        rows.append({
            "chapter_id": first["chapter_id"], "name": chapter_name(names, first["chapter_id"]),
            "visit": first.get("visit"), "frames": frames,
            "ui_items_checked": sum(r.get("items_checked", 0) for r in probes) if probes else None,
            "ui_skills_checked": sum(r.get("skills_checked", 0) for r in probes) if probes else None,
            "gpu_percent": None if percent is None else round(percent, 2),
            "speed": None if speed is None else round(speed, 1),
            "wall_seconds": None if wall is None else round(wall, 2),
        })
    return rows


# ---- failure classification -------------------------------------------------

def category(messages, diagnostic, status):
    text = " | ".join(messages)
    if "UNHANDLED ASMC" in text:
        return "UNHANDLED_ASMC"
    if (diagnostic or "").startswith("native crash") or "native crash" in text:
        return "CRASH"
    if re.search(r"event \S+ rejected command|EVC_ERROR", text):
        return "EVENT_ERROR"
    if re.search(r"sweep expected chapter|sweep left chapter|unexpected chapter|unexpected map ID", text):
        return "CHAPTER_SEQUENCE"
    if re.search(r"(?i)deadline|wall timeout|frame limit|sweep ended before|timed out|did not (open|close)", text) \
            or status == 4:
        return "DEADLINE_HANG"
    if re.search(r"(?m)(^| \| )gpu[: ]", text):
        return "GPU_FALLBACK"
    return "HARNESS_FAILURE"


def diagnostics_from_log(text):
    """Harness_GameDiagnostic and harness error lines from run.log / the Vita log."""
    result = {"harness": [], "event_engine": [], "procs": [], "unhandled_asmc": []}
    for line in text.splitlines():
        line = line.rstrip()
        if "UNHANDLED ASMC" in line:
            result["unhandled_asmc"].append(line)
        if re.search(r"harness frame \d+ chapter -?\d+:", line):
            result["harness"].append(line)
        elif re.search(r"chapter=-?\d+ route=\d+ phase=|event start=", line):
            result["event_engine"].append(line)
        elif re.search(r" proc=\S+ parent=", line):
            result["procs"].append(line)
    for key in result:
        result[key] = result[key][-64:]
    return result


# ---- PC (gdb) ---------------------------------------------------------------

def mi_console(text):
    """Join the console stream (~"...") records of a GDB/MI log."""
    chunks = []
    for line in text.splitlines():
        if line.startswith('~"') and line.endswith('"'):
            chunks.append(line[2:-1].encode("latin-1", "replace").decode("unicode_escape"))
    return "".join(chunks)


def fault_address_x86(instruction, registers):
    """Effective address of the AT&T memory operand of the faulting instruction."""
    if not instruction or re.search(r"\b(lea|nop)", instruction):
        return None
    match = re.search(r"(-?0x[0-9a-f]+)?\(%(\w+)?(?:,%(\w+),(\d))?\)", instruction)
    if not match:
        return None

    def value(name):
        if not name:
            return 0
        if name in registers:
            return registers[name]
        wide = "r" + name[1:] if name.startswith("e") else name.rstrip("d")
        return registers[wide] & 0xFFFFFFFF if wide in registers else None

    base, index = value(match[2]), value(match[3])
    if base is None or index is None or match[2] == "rip":
        return None
    return (int(match[1] or "0", 16) + base + index * int(match[4] or 1)) & 0xFFFFFFFFFFFFFFFF


def parse_gdb(text):
    """Signal, faulting thread's backtrace, registers and fault address from gdb.log."""
    signals = re.findall(r'reason="signal-received",signal-name="([^"]+)"', text)
    console = mi_console(text)
    backtrace, registers, instruction = [], {}, None
    current = re.search(r"(?m)^\*\s+(\d+)\s+Thread", console)
    wanted = current[1] if current else "1"
    threads = re.split(r"(?m)^Thread (\d+) \(.*\):\s*$", console)
    blocks = dict(zip(threads[1::2], threads[2::2]))
    block = blocks.get(wanted) or (threads[2] if len(threads) > 2 else console)
    expected = 0
    for line in block.splitlines():
        match = re.match(r"#(\d+)\s+(.*)", line)
        if match:
            if int(match[1]) != expected:
                break
            backtrace.append(line.strip())
            expected += 1
        elif backtrace and re.match(r"\s+(at|from) ", line):
            backtrace[-1] += " " + line.strip()
    for match in re.finditer(r"(?m)^(r[a-z0-9]{1,2}|eflags)\s+(0x[0-9a-f]+)\s", console):
        registers.setdefault(match[1], int(match[2], 16))
    match = re.search(r"(?m)^=>\s*(.*)$", console)
    if match:
        instruction = match[1].strip()
    return {
        "signal": signals[0] if signals else None, "backtrace": backtrace[:24],
        "registers": {key: f"0x{value:x}" for key, value in registers.items()},
        "instruction": instruction,
        "fault_address": (f"0x{address:x}" if signals
                          and (address := fault_address_x86(instruction, registers)) is not None else None),
    }


# ---- PS Vita (psp2dmp) ------------------------------------------------------

STOP_REASONS = {0x30002: "undefined instruction", 0x30003: "prefetch abort", 0x30004: "data abort",
                0x60080: "division by zero"}
ARM_REGISTERS = {**{f"r{i}": i for i in range(16)}, "sl": 10, "fp": 11, "ip": 12, "sp": 13, "lr": 14, "pc": 15}


def is_rom_pointer(value):
    return 0x08000000 <= value < 0x0A000000


def read_dump(path):
    data = Path(path).read_bytes()
    if data[:2] == b"\x1f\x8b":
        try:
            data = gzip.decompress(data)
        except (OSError, EOFError, zlib.error):
            # A .psp2dmp.tmp can be cut short: keep what can be inflated.
            data = zlib.decompressobj(31).decompress(data)
    return data


def parse_psp2dmp(data):
    """Faulting thread registers, stop reason and module load address from an ELF core."""
    if data[:4] != b"\x7fELF" or len(data) < 52:
        raise ValueError("not an ELF core (truncated or unknown dump format)")
    phoff = struct.unpack_from("<I", data, 28)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 42)
    notes = {}
    for index in range(phnum):
        if phoff + index * phentsize + 20 > len(data):
            break
        kind, offset, _v, _p, size = struct.unpack_from("<5I", data, phoff + index * phentsize)
        if kind != 4:
            continue
        pos, end = offset, min(len(data), offset + size)
        while pos + 12 <= end:
            namesz, descsz, _type = struct.unpack_from("<3I", data, pos)
            name = data[pos + 12:pos + 12 + namesz].rstrip(b"\0").decode("ascii", "replace")
            start = pos + 12 + (namesz + 3) // 4 * 4
            notes.setdefault(name, data[start:start + descsz])
            pos = start + (descsz + 3) // 4 * 4

    def entries(note):
        desc = notes.get(note, b"")
        if len(desc) < 8:
            return
        count, pos = struct.unpack_from("<I", desc, 4)[0], 8
        for _ in range(min(count, 256)):
            if pos + 4 > len(desc):
                return
            size = struct.unpack_from("<I", desc, pos)[0]
            if size < 8:
                return
            yield desc[pos:pos + size]
            pos += size

    threads = {}
    for entry in entries("THREAD_INFO"):
        if len(entry) >= 0xA0:
            uid = struct.unpack_from("<I", entry, 4)[0]
            threads[uid] = {"name": entry[8:0x28].split(b"\0")[0].decode("ascii", "replace"),
                            "stop_reason": struct.unpack_from("<I", entry, 0x74)[0]}
    registers = []
    for entry in entries("THREAD_REG_INFO"):
        if len(entry) >= 0x48:
            registers.append((struct.unpack_from("<I", entry, 4)[0], list(struct.unpack_from("<16I", entry, 8))))
    faulting = (next((r for r in registers if threads.get(r[0], {}).get("stop_reason")), None)
                or next((r for r in registers if 0x81000000 <= r[1][15] < 0x90000000), None))
    if faulting is None:
        raise ValueError("no faulting thread registers in the dump")
    text_base = None
    module = notes.get("MODULE_INFO", b"")
    at = module.find(b"fe8_vita\0")
    if at >= 0 and at + 0x38 <= len(module):
        text_base = struct.unpack_from("<I", module, at + 0x34)[0]
    thread = threads.get(faulting[0], {})
    return {"thread_id": faulting[0], "thread": thread.get("name"), "stop_reason": thread.get("stop_reason", 0),
            "registers": faulting[1], "text_base": text_base}


def load_delta(elf, text_base):
    if text_base is None or not elf or not Path(elf).is_file():
        return 0
    image = Path(elf).read_bytes()
    if image[:4] != b"\x7fELF":
        return 0
    phoff = struct.unpack_from("<I", image, 28)[0]
    phentsize, phnum = struct.unpack_from("<HH", image, 42)
    for index in range(phnum):
        kind, _offset, vaddr = struct.unpack_from("<3I", image, phoff + index * phentsize)
        if kind == 1:
            return text_base - vaddr
    return 0


def vita_tool(name):
    found = shutil.which(name)
    if found:
        return found
    path = Path(os.environ.get("VITASDK", "C:/progs/vitasdk")) / "bin" / (name + (".exe" if os.name == "nt" else ""))
    return str(path) if path.is_file() else None


def run_tool(command):
    try:
        return subprocess.run(command, capture_output=True, text=True, timeout=30).stdout.strip()
    except (OSError, subprocess.SubprocessError) as error:
        return f"{Path(command[0]).name} failed: {error}"


def addr2line(elf, address):
    tool = vita_tool("arm-vita-eabi-addr2line")
    if not (tool and elf):
        return None
    lines = run_tool([tool, "-f", "-C", "-e", str(elf), f"0x{address:08x}"]).splitlines()
    return f"{lines[0]} at {lines[1]}" if len(lines) >= 2 else (lines[0] if lines else None)


def objdump_instruction(elf, address):
    tool = vita_tool("arm-vita-eabi-objdump")
    if not (tool and elf):
        return None
    output = run_tool([tool, "-d", f"--start-address=0x{address:x}", f"--stop-address=0x{address + 4:x}", str(elf)])
    match = re.search(rf"(?m)^\s*{address:x}:\s+(?:[0-9a-f]+ )+\s*(.*)$", output)
    return match[1].replace("\t", " ").strip() if match else None


def fault_address_arm(instruction, registers):
    """Effective address of a faulting load/store: psp2dmp notes carry no FAR."""
    if not instruction or not re.match(r"v?(ldr|str|ldm|stm)", instruction):
        return None
    match = re.search(r"\[(\w+)(?:, *#(-?\d+))?(?:, *(\w+)(?:, *lsl #(\d+))?)?\](!?)", instruction)
    if not match:
        multiple = re.match(r"v?(?:ldm|stm)\S* +(\w+)!?,", instruction)
        number = ARM_REGISTERS.get(multiple[1]) if multiple else None
        return registers[number] if number is not None else None
    base = ARM_REGISTERS.get(match[1])
    if base is None or base == 15:
        return None
    address = registers[base] + int(match[2] or 0)
    if match[3]:
        index = ARM_REGISTERS.get(match[3])
        if index is None:
            return None
        address += registers[index] << int(match[4] or 0)
    return address & 0xFFFFFFFF


def decode_vita(path, elf, symbolize=addr2line, disassemble=objdump_instruction):
    """Structured crash report of one .psp2dmp / .psp2dmp.tmp."""
    path = Path(path)
    report = {"dump": str(path), "elf": str(elf) if elf else None}
    try:
        dump = parse_psp2dmp(read_dump(path))
    except (OSError, ValueError, struct.error, zlib.error) as error:
        report["error"] = str(error)
        return report
    registers = dump["registers"]
    delta = load_delta(elf, dump["text_base"])
    names = [f"r{i}" for i in range(13)] + ["sp", "lr", "pc"]
    report.update({
        "thread": dump["thread"], "thread_id": f"0x{dump['thread_id']:08x}",
        "stop_reason": STOP_REASONS.get(dump["stop_reason"], f"0x{dump['stop_reason']:x}"),
        "load_delta": f"0x{delta:x}",
        "registers": {name: f"0x{value:08x}" for name, value in zip(names, registers)},
        "rom_pointers": [f"{name}=0x{value:08x} (untranslated GBA ROM pointer)"
                         for name, value in zip(names, registers) if is_rom_pointer(value)],
    })
    for label, number in (("pc", 15), ("lr", 14)):
        address = registers[number] & ~1
        report[label] = f"0x{address:08x}"
        report[label + "_symbol"] = symbolize(elf, address - delta) if elf else None
    instruction = disassemble(elf, (registers[15] & ~1) - delta) if elf else None
    report["instruction"] = instruction
    address = fault_address_arm(instruction, registers) if dump["stop_reason"] != 0x30003 else registers[15]
    report["far"] = None if address is None else f"0x{address:08x}"
    report["far_source"] = ("not available" if address is None else
                            "faulting PC (prefetch abort)" if dump["stop_reason"] == 0x30003 else
                            "computed from the faulting instruction and registers (the dump notes have no FAR; "
                            "may be wrong for an imprecise abort)")
    return report


# ---- failure report ---------------------------------------------------------

def build_failure(job, directory, messages, diagnostic, status, records, names, vita_log="", vita=None):
    """Everything known about the first failing run."""
    directory = Path(directory) if directory else None

    def text_of(name):
        path = directory / name if directory else None
        return path.read_text(encoding="utf-8", errors="replace") if path and path.is_file() else ""

    log = vita_log if job["target"] == "vita-hw" else text_of("run.log")
    logs = diagnostics_from_log(log + "\n" + (text_of("harness.log") if job["target"] == "vita-hw" else ""))
    messages = list(messages) + logs["unhandled_asmc"]
    context = trace_context(records)
    failure = {
        **context, "target": job["target"], "game": job["game"], "route": job["route"],
        "chapter_name": chapter_name(names, context["chapter_id"]),
        "category": "CRASH" if vita else category(messages, diagnostic, status),
        "messages": messages or [diagnostic or "unknown failure"], "diagnostic": diagnostic, "exit_status": status,
        "run_directory": str(directory) if directory else None,
        "diagnostics": logs, "last_trace": records[-10:],
    }
    if job["target"] == "vita-hw":
        failure["vita"] = vita or []
    else:
        gdb = parse_gdb(text_of("gdb.log"))
        failure["gdb"] = gdb
    return failure


def failure_markdown(failure):
    lines = ["## FAILURE", ""]
    for key in ("target", "game", "route", "category"):
        lines.append(f"- {key}: {failure[key]}")
    lines += [f"- chapter: {failure['chapter_id']} {failure['chapter_name']} (visit {failure['visit']})",
              f"- frame: {failure['frame']}  turn: {failure['turn']}  phase: {failure['phase']}",
              f"- event engine: {failure['event'] or 'idle'}",
              f"- run directory: {failure['run_directory']}", ""]
    lines += [f"- {message}" for message in failure["messages"][:12]]

    def block(title, rows):
        if rows:
            lines.extend(["", f"### {title}", "", "```", *rows, "```"])

    gdb = failure.get("gdb")
    if gdb:
        rows = [f"signal: {gdb['signal']}" if gdb["signal"] else "signal: none",
                f"fault address: {gdb['fault_address']}" if gdb["fault_address"] else "fault address: not available",
                f"instruction: {gdb['instruction']}"]
        block("gdb", rows + gdb["backtrace"][:16])
        block("Registers", [f"{key}={value}" for key, value in gdb["registers"].items()])
    for dump in failure.get("vita", []):
        rows = [f"dump: {dump['dump']}", f"elf: {dump['elf']}"]
        if "error" in dump:
            rows.append(f"cannot decode: {dump['error']}")
        else:
            rows += [f"thread: {dump['thread']} ({dump['thread_id']}), {dump['stop_reason']}",
                     f"PC  {dump['pc']}  {dump['pc_symbol']}", f"LR  {dump['lr']}  {dump['lr_symbol']}",
                     f"FAR {dump['far']}  [{dump['far_source']}]", f"instruction: {dump['instruction']}"]
            registers = list(dump["registers"].items())
            rows += [" ".join(f"{k}={v}" for k, v in registers[i:i + 4]) for i in range(0, len(registers), 4)]
            rows += dump["rom_pointers"]
        block("psp2dmp", rows)
    if failure["target"] == "vita-hw" and not failure["diagnostics"]["procs"] and failure["category"] == "CRASH":
        lines += ["", "No Proc tree: a Vita native crash stops before the harness can log it."]
    block("Event engine", failure["diagnostics"]["event_engine"][-4:])
    block("Proc tree", failure["diagnostics"]["procs"][-64:])
    block("Last 10 trace records", [json.dumps(record) for record in failure["last_trace"]])
    return "\n".join(lines) + "\n"


def show(value, suffix=""):
    return "-" if value is None else f"{value}{suffix}"


def run_markdown(run):
    lines = [f"## {run['game']} / {run['route']} ({run['target']}): {'PASS' if run['passed'] else 'FAIL'}", "",
             f"{run['frames']} frames in {run['wall_seconds']} s, {run['speed']}x of {GBA_HZ} Hz, "
             f"GPU {show(run['gpu_percent'], '%')}, {len(run['chapters'])} chapter entries", "",
             "| Chapter | Name | Frames | UI items (skills) | GPU % | Speed | Wall s |",
             "| ---: | --- | ---: | ---: | ---: | ---: | ---: |"]
    for row in run["chapters"]:
        items = ("-" if row["ui_items_checked"] is None
                 else f"{row['ui_items_checked']} ({row['ui_skills_checked']})")
        lines.append(f"| {row['chapter_id']} | {row['name']} | {row['frames']} | {items} | "
                     f"{show(row['gpu_percent'])} | {show(row['speed'], 'x')} | {show(row['wall_seconds'])} |")
    return "\n".join(lines) + "\n"


def write_reports(out, report):
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    (out / "e2e-report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    text = [f"# E2E campaign sweep: {report['result']}", "",
            f"target {report['target']}, fast-forward {report['fast_forward']}, probe UI {report['probe_ui']}, "
            f"runs {len(report['runs'])} of {report['planned_runs']}", ""]
    if report["failures"]:
        text += [failure_markdown(failure) for failure in report["failures"]]
    text += [run_markdown(run) for run in report["runs"]]
    (out / "e2e-report.md").write_text("\n".join(text), encoding="utf-8")


# ---- running ----------------------------------------------------------------

def load_module(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise Blocked(f"cannot load {path}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def find_gdb():
    found = shutil.which("gdb")
    if not found and (MSYS_BIN / "gdb.exe").is_file():
        found = str(MSYS_BIN / "gdb.exe")
    return found


def plan(args):
    """The runs to make, after checking every game's build, ROM and harness."""
    jobs = []
    for game in (("ss", "cc") if args.game == "both" else (args.game,)):
        info = GAMES[game]
        routes = [r for r in info["routes"] if args.route == "all" or ROUTE_KEYS[args.route] == r]
        if not routes:
            continue
        repo = Path(getattr(args, f"{game}_repo") or info["repo"]).resolve()
        rom = Path(getattr(args, f"{game}_rom") or os.environ.get(info["rom_env"]) or info["rom"]).resolve()
        harness = repo / "tools" / "port" / "test_harness.py"
        scenario = repo / "tools" / "port" / "scenarios" / info["scenario"]
        binary = repo / info["vpk" if args.target == "vita-hw" else args.target]
        for label, path in (("harness", harness), ("scenario", scenario), ("ROM", rom), ("build", binary)):
            if not path.is_file():
                raise Blocked(f"{info['name']}: {label} not found: {path}")
        source = repo / "port" / "src" / "harness_config.c"
        supported = source.read_text(encoding="utf-8", errors="replace") if source.is_file() else ""
        for key, wanted in (("fast_forward", True), ("probe_ui", args.probe_ui)):
            if wanted and f'"{key}"' not in supported:
                raise Blocked(f"{info['name']}: the harness in {repo} has no \"{key}\" sweep support; "
                              "bring E2E-01/E2E-02 to that worktree (or pass --game cc)")
        for route in routes:
            jobs.append({"game": game, "route": "main" if route == "common" else route, "key": route,
                         "target": args.target, "repo": repo, "rom": rom, "harness": harness,
                         "scenario": scenario, "binary": binary})
    if not jobs:
        raise Blocked(f"no route {args.route!r} in game {args.game!r}")
    return jobs


def make_scenario(job, args):
    """The repository's campaign sweep, cut to one route, with the runner's options."""
    config = json.loads(job["scenario"].read_text(encoding="utf-8-sig"))
    config = copy.deepcopy(config)
    key = job["key"]
    config["fast_forward"] = args.fast_forward
    if args.probe_ui:
        config["probe_ui"] = True
    else:
        config.pop("probe_ui", None)
    config["sweep"]["routes"] = [key]
    config["sweep"]["expected_chapters"] = {key: config["sweep"]["expected_chapters"][key]}
    config["assertions"] = [a for a in config.get("assertions", [])
                            if a.get("kind") != "campaign_end" or a.get("route") == key]
    minimum = {"vita-hw": VITA_MIN_WALL_SECONDS, "headless": HEADLESS_MIN_WALL_SECONDS}.get(job["target"], 0)
    config["limits"]["wall_seconds"] = max(config["limits"].get("wall_seconds", 180), minimum)
    return config


class VitaSide:
    """What the runner itself needs from the Vita: the log and dump baselines before
    a run, then this run's log lines and any new dump (including a .psp2dmp.tmp)."""

    def __init__(self, job, ip, harness_module):
        self.job, self.ip, self.harness = job, ip, harness_module
        self.deploy = load_module(job["repo"] / "tools" / "vita" / "deploy.py", f"e2e_deploy_{job['game']}")
        # main's deploy.py drives one title; the hack's picks it from the VPK.
        if hasattr(self.deploy, "select_title"):
            self.deploy.select_title(self.deploy.vpk_title_id(job["binary"]))
        self.elf, self.elf_note = self.deploy.vpk_elf(job["binary"])
        self.dumps, self.logs = set(), {}

    def session(self):
        try:
            return self.deploy.Vita(self.ip).connect()
        except (self.deploy.VitaUnreachable, OSError) as error:
            raise Blocked(f"PS Vita: {error}") from error

    def list_dumps(self, vita):
        return {n for n in vita.listdir("ux0:data") if n.endswith((".psp2dmp", ".psp2dmp.tmp"))}

    def log_names(self, vita):
        return [n for n in vita.listdir(self.deploy.DATA_DIR) if re.fullmatch(r"fe8_[a-z]+\.log(\.old)?", n)]

    def before(self):
        vita = self.session()
        try:
            self.dumps = self.list_dumps(vita)
            self.logs = {n: vita.download_bytes(f"{self.deploy.DATA_DIR}/{n}") or b"" for n in self.log_names(vita)}
        finally:
            vita.close()

    def after(self, directory, failed):
        """(this run's game log text, decoded dumps)"""
        vita = self.session()
        try:
            scratch = directory / "vita-logs"
            scratch.mkdir(exist_ok=True)
            names = self.log_names(vita)
            for name in names:
                vita.download_file(f"{self.deploy.DATA_DIR}/{name}", scratch / name)
            text = "".join(self.harness.vita_run_log_text(scratch, n, self.logs, False).decode("utf-8", "replace")
                           for n in names if n.endswith(".log"))
            new = self.list_dumps(vita) - self.dumps
            if failed and not new:
                time.sleep(10)  # the system may still be writing the dump
                new = self.list_dumps(vita) - self.dumps
            dumps = []
            for name in sorted(new):
                if vita.download_file(f"ux0:data/{name}", directory / name):
                    dumps.append(decode_vita(directory / name, self.elf))
        finally:
            vita.close()
        return text, dumps


def run_harness(command, job_dir, env, timeout, watch):
    """Run the harness; with `watch`, stop it as soon as run.log reports an unhandled ASMC."""
    with (job_dir / "harness-output.log").open("wb") as output:
        process = subprocess.Popen(command, stdout=output, stderr=subprocess.STDOUT, env=env)
        deadline = time.monotonic() + timeout
        offsets, reason = {}, None
        try:
            while process.poll() is None:
                if time.monotonic() > deadline:
                    reason = f"wall timeout ({timeout} s) running the harness"
                    break
                if watch:
                    for log in job_dir.glob("*/run.log"):
                        with log.open("rb") as stream:
                            stream.seek(max(offsets.get(log, 0) - 32, 0))
                            data = stream.read()
                            offsets[log] = stream.tell()
                        if b"UNHANDLED ASMC" in data:
                            reason = "UNHANDLED ASMC in run.log"
                    if reason:
                        break
                time.sleep(0.2)
        finally:
            # Killing the runner closes its kill-on-close jobs: desktop relaunch, gdb and game die with it.
            if process.poll() is None:
                process.kill()
                process.wait(timeout=15)
    return process.returncode, reason


def run_job(job, args, out, gdb):
    """One game route. Returns (run summary, failure or None)."""
    names = chapter_names(job["game"], job["repo"])
    job_dir = Path(tempfile.mkdtemp(prefix=f"{job['game']}-{job['route']}-", dir=out))
    config = make_scenario(job, args)
    scenario = job_dir / f"e2e-{job['game']}.json"
    scenario.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
    command = [sys.executable, str(job["harness"]), "--target", job["target"], "--scenario", str(scenario),
               "--out", str(job_dir), "--rom", str(job["rom"])]
    env = dict(os.environ, FE8_NO_AUDIO="1", SDL_AUDIO_DRIVER="dummy")
    # The command line is authoritative: no leftover overrides from the shell.
    for key in ("FE8_SWEEP_FF", "FE8_SWEEP_PROBE_UI", "FE8_GPU_ORACLE"):
        env.pop(key, None)
    if MSYS_BIN.is_dir():
        env["PATH"] = str(MSYS_BIN) + os.pathsep + env.get("PATH", "")
    vita = None
    wall = config["limits"].get("wall_seconds", 180)
    if job["target"] == "vita-hw":
        command += ["--ip", args.ip, "--vpk", str(job["binary"])]
        if job["game"] == "cc":
            command.append("--cerulean")
        vita = VitaSide(job, args.ip, load_module(job["harness"], f"e2e_harness_{job['game']}"))
        print(f"  {vita.elf_note}", flush=True)
        vita.before()
        timeout = wall * 3 + 900  # install, ROM upload and artifact download
    else:
        command += ["--exe", str(job["binary"]), "--gdb", gdb]
        if args.oracle:
            command.append("--oracle")
        timeout = wall + 120
    print(f"run {job['game']} {job['route']} on {job['target']} -> {job_dir}", flush=True)
    started = time.monotonic()
    code, killed = run_harness(command, job_dir, env, timeout, job["target"] != "vita-hw")
    elapsed = time.monotonic() - started
    output = (job_dir / "harness-output.log").read_text(encoding="utf-8", errors="replace")
    directory = next((p for p in job_dir.iterdir() if p.is_dir() and not p.name.startswith(".")), None)
    if code == 2 or directory is None:
        raise Blocked(f"test_harness.py did not run the scenario (exit {code}):\n{output[-2000:]}")
    records = read_trace(directory / "trace.jsonl")
    result_path = directory / "result.json"
    result = json.loads(result_path.read_text(encoding="utf-8")) if result_path.is_file() else {}
    messages = list(result.get("failures", []))
    if killed:
        messages.insert(0, killed)
    vita_log, dumps = "", []
    if vita:
        vita_log, dumps = vita.after(directory, bool(code))
        (directory / "vita-game.log").write_text(vita_log, encoding="utf-8")
        if dumps:
            messages.insert(0, "native crash (crash dump)")
    log_path = directory / "run.log"
    log = vita_log if vita else (log_path.read_text(encoding="utf-8", errors="replace") if log_path.is_file() else "")
    if "UNHANDLED ASMC" in log and not killed:
        messages.insert(0, "UNHANDLED ASMC in the game log")
    if code and not messages:
        messages.append(f"test_harness.py exited {code}")
    if not messages and not any(r["type"] == "campaign_end" for r in records):
        messages.append("the sweep recorded no campaign ending")
    if not messages and args.probe_ui and not any(r["type"] == "ui_probe" for r in records):
        messages.append("the sweep recorded no UI probe")
    frames = records[-1]["frame"] if records else 0
    wall_seconds = result.get("wall_seconds", round(elapsed, 3))
    gpu = result.get("gpu") or {}
    run = {"game": job["game"], "route": job["route"], "target": job["target"], "passed": not messages,
           "frames": frames, "wall_seconds": wall_seconds,
           "speed": round(frames / GBA_HZ / max(wall_seconds, 0.001), 1),
           "gpu_percent": gpu.get("gpu_percent") if job["target"] != "headless" else None,
           "run_directory": str(directory), "chapters": chapter_table(records, names)}
    failure = None
    if messages:
        failure = build_failure(job, directory, messages, result.get("diagnostic") or killed,
                                result.get("exit_status"), records, names, vita_log, dumps)
    return run, failure


def build_parser():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game", choices=("ss", "cc", "both"), default="both")
    parser.add_argument("--target", choices=("sdl", "headless", "vita-hw"), default="sdl")
    parser.add_argument("--ip", "--vita-ip", dest="ip", default=os.environ.get("FE8_VITA_IP", DEFAULT_VITA_IP),
                        help="PS Vita address for --target vita-hw (default FE8_VITA_IP or %(default)s)")
    parser.add_argument("--fast-forward", type=int, default=8, help="game frames per drawn frame (default 8, >= 5)")
    parser.add_argument("--probe-ui", action=argparse.BooleanOptionalAction, default=True,
                        help="open the Stat Screen and HelpBox on every chapter (default on)")
    parser.add_argument("--route", choices=("all", "eirika", "ephraim", "main"), default="all")
    parser.add_argument("--stop-on-fail", action=argparse.BooleanOptionalAction, default=True)
    parser.add_argument("--oracle", action="store_true", help="sdl: compare GPU frames with the software PPU")
    parser.add_argument("--out", type=Path, help="report and run directory (default build-e2e-campaign/<time>)")
    for game in ("ss", "cc"):
        parser.add_argument(f"--{game}-repo", type=Path, help=f"default {GAMES[game]['repo']}")
        parser.add_argument(f"--{game}-rom", type=Path, help=f"default ${GAMES[game]['rom_env']} or the locked path")
    parser.add_argument("--self-test", action="store_true", help="check the crash report parsers and exit")
    return parser


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.self_test:
        return self_test()
    if args.oracle and args.target != "sdl":
        parser.error("--oracle needs --target sdl")
    if not 1 <= args.fast_forward <= 1000 or (args.fast_forward < MIN_FAST_FORWARD and not args.oracle):
        parser.error(f"--fast-forward must be {MIN_FAST_FORWARD}..1000 (lower only with --oracle)")
    out = (args.out or REPO_ROOT / "build-e2e-campaign" / time.strftime("%Y%m%d-%H%M%S")).resolve()
    try:
        jobs = plan(args)
        gdb = find_gdb() if args.target != "vita-hw" else None
        if args.target != "vita-hw" and not gdb:
            raise Blocked("gdb not found (PC sweeps always run under gdb)")
    except Blocked as error:
        print(f"BLOCKED: {error}", flush=True)
        return 2
    out.mkdir(parents=True, exist_ok=True)
    report = {"result": "INCOMPLETE", "target": args.target, "fast_forward": args.fast_forward,
              "probe_ui": args.probe_ui, "planned_runs": len(jobs), "runs": [], "failures": []}
    blocked = None
    try:
        for job in jobs:
            run, failure = run_job(job, args, out, gdb)
            report["runs"].append(run)
            print(run_markdown(run), flush=True)
            if failure:
                report["failures"].append(failure)
                print(failure_markdown(failure), flush=True)
                if args.stop_on_fail:
                    break
            write_reports(out, report)
    except Blocked as error:
        blocked = str(error)
        report["blocked"] = blocked
    report["result"] = ("FAIL" if report["failures"] else "BLOCKED" if blocked
                        else "PASS" if len(report["runs"]) == len(jobs) else "INCOMPLETE")
    write_reports(out, report)
    if blocked:
        print(f"BLOCKED: {blocked}", flush=True)
    print(f"{report['result']}: {sum(r['passed'] for r in report['runs'])}/{len(jobs)} runs passed; "
          f"reports in {out / 'e2e-report.md'} and e2e-report.json", flush=True)
    return {"PASS": 0, "BLOCKED": 2}.get(report["result"], 1)


# ---- self test --------------------------------------------------------------

def fake_dump(registers, stop_reason=0x30004, text_base=0x81200000):
    """A minimal gzip-compressed psp2dmp with the three notes the decoder reads."""
    def note(name, desc):
        raw = name.encode() + b"\0"
        return (struct.pack("<3I", len(raw), len(desc), 0) + raw + b"\0" * (-len(raw) % 4)
                + desc + b"\0" * (-len(desc) % 4))

    def table(*entries):
        return struct.pack("<2I", 1, len(entries)) + b"".join(entries)

    def thread(uid, name, reason):
        entry = bytearray(0xC8)
        struct.pack_into("<2I", entry, 0, len(entry), uid)
        entry[8:8 + len(name)] = name
        struct.pack_into("<I", entry, 0x74, reason)
        return bytes(entry)

    def regs(uid, values):
        return struct.pack("<2I16I", 0x178, uid, *values).ljust(0x178, b"\0")

    other = [0] * 15 + [0x81000100]
    module = bytearray(0x60)
    module[8:17] = b"fe8_vita\0"
    struct.pack_into("<I", module, 8 + 0x34, text_base)
    notes = (note("MODULE_INFO", bytes(module))
             + note("THREAD_INFO", table(thread(1, b"idle", 0), thread(2, b"fe8", stop_reason)))
             + note("THREAD_REG_INFO", table(regs(1, other), regs(2, registers))))
    header = bytearray(52)
    header[:4] = b"\x7fELF"
    struct.pack_into("<I", header, 28, 52)
    struct.pack_into("<HH", header, 42, 32, 1)
    program = struct.pack("<8I", 4, 84, 0, 0, len(notes), 0, 0, 0)
    return gzip.compress(bytes(header) + program + notes)


def self_test():
    def check(condition, label):
        if not condition:
            raise AssertionError(label)
        print(f"  ok: {label}")

    records = [{"type": "chapter_entry", "frame": 100, "chapter_id": 1, "visit": 1, "route": "common", "ms": 1000,
                "gpu_total": 0, "gpu_drawn": 0}]
    records += [{"type": "heartbeat", "frame": 100 + i, "chapter_id": 1, "visit": 1} for i in range(1, 15)]
    records += [{"type": "phase", "frame": 200, "chapter_id": 1, "visit": 1, "faction": 0, "turn": 1},
                {"type": "ui_probe", "frame": 300, "chapter_id": 1, "items_checked": 3, "skills_checked": 2},
                {"type": "event_start", "frame": 400, "chapter_id": 1, "event": 0x08001234}]
    log = ("harness frame 400 chapter 1: event 0x8001234 rejected command 0x40 at 0x8001240\n"
           "chapter=1 route=1 phase=0 turn=1 keys=0 masked=0\n"
           "event start=000000000a000000 current=000000000a000010 command=0x40 state=0\n"
           "  Event proc=000000000b000000 parent=0 script=0 command=0 callback=0 sleep=0 locks=0\n")

    def mi(text):
        return "".join('~"' + line.replace("\\", "\\\\").replace('"', '\\"') + '\\n"\n' for line in text.split("\n"))

    gdb_log = ('*stopped,reason="signal-received",signal-name="SIGSEGV",signal-meaning="Segmentation fault"\n'
               + mi("  Id   Target Id         Frame \n* 1    Thread 5.0x1 fe8 0x1 in HelpBoxTextScroll_OnLoop ()\n"
                    "\nThread 2 (Thread 5.0x2):\n#0  0x2 in NtWaitForSingleObject ()\n\n"
                    "Thread 1 (Thread 5.0x1):\n#0  0x1 in HelpBoxTextScroll_OnLoop (proc=0x0) at src/helpbox.c:42\n"
                    "        i = 3\n#1  0x3 in Proc_Run () at src/proc.c:7\n"
                    "rax            0x10                16\nrip            0x1                 0x1\n"
                    "=> 0x1 <HelpBoxTextScroll_OnLoop+4>:\tmov    0x8(%rax),%edx\n"))

    # The CC audit table exists only in the Cerulean Crescent worktree.
    audit = REPO_ROOT / "docs" / "CC-CHAPTER-AUDIT.md"
    names = chapter_names("cc", REPO_ROOT if audit.is_file() else GAMES["cc"]["repo"])
    check(names.get(57) == "First Blood", "CC chapter names from the audit table")
    enum = REPO_ROOT / "include" / "constants" / "chapters.h"
    check(chapter_names("ss", REPO_ROOT).get(1, "").startswith("Ch1") if enum.is_file() else False,
          "SS chapter names from the chapter enum")

    with tempfile.TemporaryDirectory(prefix="e2e-self-test-") as temporary:
        directory = Path(temporary)
        (directory / "gdb.log").write_text(gdb_log, encoding="utf-8")
        (directory / "run.log").write_text(log, encoding="utf-8")
        trace = "".join(json.dumps(r) + "\n" for r in records) + '{"type":"cut'
        (directory / "trace.jsonl").write_text(trace, encoding="utf-8")
        records_read = read_trace(directory / "trace.jsonl")
        check(len(records_read) == len(records), "trace reader drops a cut-off line")

        print("PC gdb report")
        job = {"target": "sdl", "game": "cc", "route": "main"}
        failure = build_failure(job, directory, ["native crash (SIGSEGV) (exit 3221225477)"],
                                "native crash (SIGSEGV)", 3221225477, records_read, names)
        text = failure_markdown(failure)
        check(failure["category"] == "CRASH", "failure category")
        check("chapter: 1 Friendly Locals (visit 1)" in text and failure["route"] == "main",
              "route, chapter ID, name and visit")
        check("frame: 400  turn: 1  phase: player" in text, "frame, turn and phase")
        check(failure["gdb"]["signal"] == "SIGSEGV" and len(failure["gdb"]["backtrace"]) == 2
              and "src/helpbox.c:42" in text, "signal and faulting thread's backtrace")
        check(failure["gdb"]["fault_address"] == "0x18" and "rax=0x10" in text, "fault address and registers")
        check("event start=" in text and "Event proc=" in text, "Proc tree and EventEngine diagnostics")
        check(len(failure["last_trace"]) == 10 and '"event_start"' in text, "last 10 trace records")
        check(category(["event 0x1 rejected command 0x2 at 0x3"], None, 3) == "EVENT_ERROR"
              and category(["UNHANDLED ASMC in run.log"], None, None) == "UNHANDLED_ASMC"
              and category(["wall timeout"], "wall timeout", None) == "DEADLINE_HANG"
              and category(["gpu: the run did not render every frame on the GPU"], None, 0) == "GPU_FALLBACK"
              and category(["sweep expected chapter 2 at position 3, reached 4 (exit 3)"], None, 3)
              == "CHAPTER_SEQUENCE", "other failure categories")

        print("PS Vita psp2dmp report")
        registers = [0x08B88D61, 0, 0x20, 3] + [0] * 9 + [0x81F00000, 0x81200201, 0x81200104]
        dump = directory / "psp2core-1-0x0000000000-eboot.bin.psp2dmp.tmp"
        dump.write_bytes(fake_dump(registers))
        elf = directory / "fe8_vita"
        image = bytearray(84)
        image[:4] = b"\x7fELF"
        struct.pack_into("<I", image, 28, 52)
        struct.pack_into("<HH", image, 42, 32, 1)
        struct.pack_into("<3I", image, 52, 1, 0, 0x81000000)
        elf.write_bytes(image)
        decoded = decode_vita(dump, elf,
                              symbolize=lambda _e, a: {0x81000104: "Draw at a.c:1", 0x81000200: "Loop at b.c:2"}.get(a),
                              disassemble=lambda _e, _a: "ldr r1, [r2, r3, lsl #2]")
        check("error" not in decoded and decoded["thread"] == "fe8", "faulting thread chosen by stop reason")
        check(decoded["pc_symbol"] == "Draw at a.c:1" and decoded["lr_symbol"] == "Loop at b.c:2",
              "PC/LR symbolized after the load-address shift")
        check(decoded["far"] == "0x0000002c", "FAR computed from the faulting instruction")
        failure = build_failure({"target": "vita-hw", "game": "cc", "route": "main"}, directory,
                                ["native crash (crash dump)"], "native crash (crash dump)", None, records_read, names,
                                log, [decoded])
        text = failure_markdown(failure)
        check(failure["category"] == "CRASH" and "Friendly Locals" in text, "category and chapter")
        check("PC  0x81200104" in text and "LR  0x81200200" in text and "FAR 0x0000002c" in text, "PC/LR/FAR")
        check("r0=0x08b88d61 (untranslated GBA ROM pointer)" in text, "raw 0x08xxxxxx register flagged")
        check("event start=" in text and "Last 10 trace records" in text and len(failure["last_trace"]) == 10,
              "event diagnostics and last 10 trace records")
        dump.write_bytes(b"\x1f\x8b\x08junk")
        check("error" in decode_vita(dump, None), "a damaged dump is reported, not fatal")

        print("report files")
        rows = chapter_table(records_read + [{"type": "run_end", "frame": 700, "chapter_id": 1, "ms": 2000,
                                              "gpu_total": 100, "gpu_drawn": 100}], names)
        check(rows[0]["frames"] == 600 and rows[0]["ui_items_checked"] == 3 and rows[0]["gpu_percent"] == 100.0
              and rows[0]["speed"] == 10.0, "per-chapter table row")
        write_reports(directory, {"result": "FAIL", "target": "vita-hw", "fast_forward": 8, "probe_ui": True,
                                  "planned_runs": 1, "failures": [failure], "runs": []})
        check("Friendly Locals" in (directory / "e2e-report.md").read_text(encoding="utf-8")
              and json.loads((directory / "e2e-report.json").read_text(encoding="utf-8"))["result"] == "FAIL",
              "e2e-report.md and e2e-report.json written")
    print("self-test passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
