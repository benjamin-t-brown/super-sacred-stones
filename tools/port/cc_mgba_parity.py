#!/usr/bin/env python3
"""Layer 5: native Cerulean Crescent vs headless mGBA parity (numbers and screens).

Each case drives the retail hack in libmgba (poking unit memory to set up the
same state as the harness edit_units step), drives the native harness build the
same way, then compares:
  * battle forecasts: gBattleActor/gBattleTarget RAM vs the native trace
  * staff use: HP healed / staff range map
  * stat screen / forecast / Battle Prep: pixel difference of the 240x160 frames
  * chapters 2-5: chapter id, map size and enemy deployment

Writes contact_sheet_parity.png and parity_report.json under
build-cc-windows-harness/.  Exit code 1 if any check fails.

Usage (Windows Python with Pillow):
    python tools/port/cc_mgba_parity.py [--case NAME ...]
"""
import argparse
import json
import os
import pathlib
import re
import subprocess
import sys
import time

from PIL import Image, ImageChops, ImageDraw

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import cc_mgba_contact_sheet as sheet_tools  # noqa: E402
import cc_scenario  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parents[2]
BUILD = ROOT / "build-cc-windows-harness"
WORK = BUILD / "parity_work"
ROM = "C:/progs/msys2/tmp/opencode/rom/CeruleanCrescent.gba"
if cc_scenario.MSYS_BIN.is_dir():  # libmgba and the game's DLLs
    os.environ["PATH"] = str(cc_scenario.MSYS_BIN) + os.pathsep + os.environ.get("PATH", "")
KEYS = sheet_tools.GBA_KEYS

# FE8U RAM layout (the hack keeps it).
PLAY_ST = 0x0202BCF0
BM_MAP_SIZE = 0x0202E4D4
BLUE = 0x0202BE4C
RED = 0x0202CFBC
UNIT_SIZE = 0x48
ACTOR = 0x0203A4EC
TARGET = 0x0203A56C

DRIVER_EXT = [
    ("ndumps < 32", "ndumps < 1024"),
    ("    DumpReq dumps[32];\n",
     "    static DumpReq dumps[1024];\n    static struct { int start, end; unsigned addr, size, value; } pokes[512];\n"
     "    static struct { int frame; unsigned addr, len; char name[64]; } reads[512];\n"
     "    int npokes = 0, nreads = 0;\n"),
    ("        if (line[0] == 'K') {",
     "        if (line[0] == 'W') {\n"
     "            if (npokes < 512 && sscanf(line + 1, \"%d %d %u %u %u\", &pokes[npokes].start, &pokes[npokes].end,\n"
     "                    &pokes[npokes].addr, &pokes[npokes].size, &pokes[npokes].value) == 5)\n"
     "                npokes++;\n"
     "        } else if (line[0] == 'R') {\n"
     "            if (nreads < 512 && sscanf(line + 1, \"%d %u %u %63s\", &reads[nreads].frame,\n"
     "                    &reads[nreads].addr, &reads[nreads].len, reads[nreads].name) == 4) {\n"
     "                if (reads[nreads].frame > max_frame) max_frame = reads[nreads].frame;\n"
     "                nreads++;\n"
     "            }\n"
     "        } else if (line[0] == 'K') {"),
    ("        core->setKeys(core, mask);\n",
     "        core->setKeys(core, mask);\n"
     "        for (int i = 0; i < npokes; i++)\n"
     "            if (f >= pokes[i].start && f < pokes[i].end)\n"
     "                for (unsigned b = 0; b < pokes[i].size; b++)\n"
     "                    core->rawWrite8(core, pokes[i].addr + b, -1, (uint8_t)(pokes[i].value >> (8 * b)));\n"),
    ("        core->runFrame(core);\n",
     "        core->runFrame(core);\n"
     "        for (int i = 0; i < nreads; i++)\n"
     "            if (reads[i].frame == f) {\n"
     "                printf(\"%s \", reads[i].name);\n"
     "                for (unsigned b = 0; b < reads[i].len; b++)\n"
     "                    printf(\"%02x\", (unsigned)core->rawRead8(core, reads[i].addr + b, -1));\n"
     "                printf(\"\\n\");\n"
     "            }\n"),
]


def mgba_exe():
    source = sheet_tools.C_DRIVER
    for old, new in DRIVER_EXT:
        assert old in source, old
        source = source.replace(old, new, 1)
    sheet_tools.C_DRIVER, original = source, sheet_tools.C_DRIVER
    try:
        return sheet_tools.ensure_mgba_capture(WORK)
    finally:
        sheet_tools.C_DRIVER = original


class Mgba:
    """One deterministic mGBA replay: taps, pokes, reads and screen dumps."""

    def __init__(self, name):
        self.name, self.f, self.lines, self.dumps, self.groups = name, 0, [], {}, {}

    def tap(self, keys, wait=20, hold=3):
        mask = 0
        for ch in keys:
            mask |= KEYS[ch]
        self.lines.append(f"K {self.f} {self.f + hold} {mask}")
        self.f += hold + wait

    def wait(self, frames):
        self.f += frames

    def poke(self, addr, value, size=1, until=None):
        self.lines.append(f"W {self.f} {until or self.f + 1} {addr} {size} {value}")

    def read(self, label, addr, length):
        self.lines.append(f"R {self.f} {addr} {length} {label}")

    def dump(self, name):
        path = (WORK / f"{self.name}-{name}.mgba.ppm").resolve()
        path.unlink(missing_ok=True)
        self.dumps[name] = path
        self.lines.append(f"D {self.f} {path.as_posix()}")
        self.wait(1)

    def burst(self, name, count=8, every=8):
        """Consecutive frames of one screen, used to find the pixels that hold still."""
        for index in range(count):
            self.dump(f"{name}.{index}")
            self.wait(every - 1)
        self.groups[name] = [self.dumps[f"{name}.{index}"] for index in range(count)]

    def run(self, rom):
        script = WORK / f"{self.name}.txt"
        # The driver stops at the last dump/read frame.
        script.write_text("\n".join(self.lines) + "\n")
        result = subprocess.run([str(mgba_exe()), rom, str(script)], capture_output=True, text=True,
                                check=True, timeout=120)
        values = {}
        for line in result.stdout.splitlines():
            parts = line.split()
            if len(parts) == 2 and len(parts[1]) % 2 == 0:
                try:
                    values[parts[0]] = bytes.fromhex(parts[1])
                except ValueError:
                    pass
        return values


def s16(data, offset):
    return int.from_bytes(data[offset:offset + 2], "little", signed=True)


def s8(value):
    return value - 256 if value > 127 else value


# ---------------------------------------------------------------------------
# Shared plumbing

# Harness stat name -> offset in struct Unit; rank order starts at 0x28.
MIN_STATIC = 0.15  # a comparison of less of the screen than this proves nothing
STATS = {"hp": 0x13, "pow": 0x14, "skl": 0x15, "spd": 0x16, "def": 0x17, "res": 0x18, "lck": 0x19, "mag": 0x3A}
RANKS = ["sword", "lance", "axe", "bow", "staff", "anima", "light", "dark"]
CLASS_SIZE = 0x54
# Native port overlays are turned off so both frames are the plain 240x160 game.
DISPLAY = {"widescreen": False, "unit_panel": False, "threat_indicators": False, "map_battle_stats": False}
FIRST_UNIT = 1  # unit id of blue[0]; red ids start at 129


def unit_addr(unit_id):
    return (RED if unit_id > 128 else BLUE) + ((unit_id - 1) & 0x3F) * UNIT_SIZE


def boot_spans(before=None):
    spans, dumps = sheet_tools.build_cc_ch1_mgba_script()
    ready = {name: frame for frame, name in dumps}["ally_hover"]
    if before is not None:
        spans = [span for span in spans if span[0] < before]
        return spans, max(end for _, end, _ in spans)
    return [span for span in spans if span[0] < ready], ready


def start_replay(name, before=None):
    replay = Mgba(name)
    spans, replay.f = boot_spans(before)
    replay.lines = [f"K {s} {e} {k}" for s, e, k in spans]
    return replay


def poke_edit(replay, edit, class_table):
    """Apply one harness edit_units entry to mGBA memory."""
    base = unit_addr(edit["select"]["unitId"])
    for key, value in edit.get("stats", {}).items():
        replay.poke(base + STATS[key], value)
    if "classId" in edit:
        replay.poke(base + 4, class_table + edit["classId"] * CLASS_SIZE, 4)
    for name, value in edit.get("ranks", {}).items():
        replay.poke(base + 0x28 + RANKS.index(name), value)
    if "items" in edit:
        items = edit["items"] + [{"itemId": 0, "uses": 0}] * (5 - len(edit["items"]))
        for slot, item in enumerate(items):
            replay.poke(base + 0x1E + slot * 2, item["itemId"] | item["uses"] << 8, 2)
    if "acted" in edit:
        raise ValueError("acted is not mirrored into mGBA")


def native_run(scenarios):
    """Run scenario dicts through the harness; returns {name: run directory}."""
    out = WORK / "native"
    out.mkdir(parents=True, exist_ok=True)
    command = [sys.executable, str(cc_scenario.HARNESS), "--cerulean", "--target", "sdl", "--out", str(out)]
    for name, scenario in scenarios.items():
        path = WORK / f"parity-{name}.json"
        path.write_text(json.dumps(scenario, indent=1))
        command += ["--scenario", str(path)]
    started = time.time() - 1
    result = subprocess.run(command, capture_output=True, text=True, timeout=300)
    print(result.stdout, end="")
    runs = {}
    for name in scenarios:
        found = [d for d in out.glob(f"parity-{name}-*") if d.stat().st_mtime >= started
                 and re.fullmatch(rf"parity-{name}-[a-z0-9_]{{8}}", d.name)]
        if not found:
            raise RuntimeError(f"native scenario {name} left no run directory:\n{result.stdout}{result.stderr}")
        runs[name] = max(found, key=lambda d: d.stat().st_mtime)
    return runs


def records(run, kind):
    trace = run / "trace.jsonl"
    if not trace.exists():
        return []
    found = [json.loads(line) for line in trace.read_text().splitlines() if line.strip()]
    return [record for record in found if record.get("type") == kind]


def frame_of(path):
    with Image.open(path) as image:
        return image.convert("RGB").resize((240, 160), Image.NEAREST)


def bgr555(image):
    """Both renderers expand BGR555 to 8 bits differently; compare the 5-bit values."""
    return image.point(lambda v: v >> 3)


def peak_delta(a, b):
    bands = ImageChops.difference(bgr555(a), bgr555(b)).split()
    return ImageChops.lighter(ImageChops.lighter(bands[0], bands[1]), bands[2])


def changed(a, b):
    """255 where two frames differ by more than one BGR555 step in any channel."""
    return peak_delta(a, b).point(lambda v: 255 if v > 1 else 0)


def lit(mask):
    return mask.histogram()[255]


def compare(native, group, mode):
    """(differing ratio, share of the screen compared, closest mGBA frame)."""
    best = min(group, key=lambda frame: lit(changed(native, frame)))
    if mode == "title":
        # The background scrolls behind the banner: compare the white glyphs.
        box = (20, 72, 220, 90)
        masks = [image.crop(box).convert("L").point(lambda v: 255 if v >= 230 else 0) for image in (native, best)]
        union = lit(ImageChops.lighter(*masks))
        xor = lit(ImageChops.difference(*masks))
        return (xor / union if union else 1.0), union / (240 * 160), best
    # Only pixels that hold still in mGBA are comparable: scrolling backgrounds,
    # water, idle sprites and windows blended over them are not phase locked.
    static = Image.new("L", (240, 160), 255)
    for frame in group:
        static = ImageChops.subtract(static, changed(group[0], frame))
    covered = lit(static)
    differing = lit(ImageChops.multiply(changed(native, best), static))
    return (differing / covered if covered else 1.0), covered / (240 * 160), best


class Report:
    def __init__(self):
        self.checks, self.rows, self.skipped = [], [], []

    def check(self, case, name, passed, **detail):
        self.checks.append({"case": case, "check": name, "passed": bool(passed), **detail})
        shown = " ".join(f"{key}={value}" for key, value in detail.items())
        print(f"{'PASS' if passed else 'FAIL'} {case}: {name} {shown}", flush=True)

    def screen(self, case, name, native_path, groups, limit, mode="static"):
        """Compare a native capture with the closest group of consecutive mGBA frames."""
        groups = [[frame_of(path) for path in group if path.exists()] for group in groups]
        groups = [group for group in groups if group]
        if not native_path.exists() or not groups:
            self.check(case, name, False, error="missing capture")
            return
        native = frame_of(native_path)
        results = [compare(native, group, mode) for group in groups]
        usable = [result for result in results if mode == "title" or result[1] >= MIN_STATIC]
        ratio, covered, best = min(usable or results, key=lambda result: result[0])
        self.check(case, name, ratio <= limit and (mode == "title" or covered >= MIN_STATIC),
                   differing=round(ratio, 4), limit=limit, compared=round(covered, 3))
        self.rows.append((f"{case}: {name}  {ratio:.2%} of compared pixels differ", native, best))

    def save(self):
        sheet = Image.new("RGB", (1470, max(1, len(self.rows)) * 342), (24, 24, 28))
        draw = ImageDraw.Draw(sheet)
        for index, (label, native, mgba) in enumerate(self.rows):
            y = index * 342
            draw.text((6, y + 5), label + "   |   native", fill=(235, 235, 245))
            draw.text((496, y + 5), "mGBA", fill=(235, 235, 245))
            draw.text((986, y + 5), "difference", fill=(235, 235, 245))
            delta = changed(native, mgba).convert("RGB")
            for column, image in enumerate((native, mgba, delta)):
                sheet.paste(image.resize((480, 320), Image.NEAREST), (column * 490, y + 20))
        sheet.save(BUILD / "contact_sheet_parity.png")
        failed = sum(not check["passed"] for check in self.checks)
        (BUILD / "parity_report.json").write_text(json.dumps(
            {"passed": not failed, "total": len(self.checks), "failed": failed, "checks": self.checks,
             "skipped": self.skipped}, indent=1))
        print(f"{len(self.checks) - failed}/{len(self.checks)} checks passed; "
              f"wrote {BUILD / 'contact_sheet_parity.png'} and {BUILD / 'parity_report.json'}")
        return 1 if failed else 0


# ---------------------------------------------------------------------------
# Chapter 0 cases: stat screen, combat forecasts and staff math

LANCE, TOME, HEAL, PHYSIC, SILENCE = 20, 57, 75, 78, 81
MAGE = 37
ELLERIE, HEALER, PIRATE_DX = 1, 5, (5, -1)


def item(item_id, uses=20):
    return {"itemId": item_id, "uses": uses}


def edit(unit_id, **fields):
    return {"op": "edit", "select": {"unitId": unit_id}, **fields}


def mirror(replay, tokens, stats):
    """cc_scenario.py --do tokens, played on mGBA (plus its initial 20 idle frames)."""
    replay.wait(20)
    for token in tokens.split():
        if token.startswith("wait:"):
            replay.wait(int(token[5:]))
        elif token.startswith("snap:"):
            if token[5:] in stats:
                replay.read("actor", ACTOR, 0x70)
                replay.read("target", TARGET, 0x70)
            replay.burst(token[5:])
        else:
            keys, wait, count = re.fullmatch(r"([ABSUDLRlr]+)(?:\+(\d+))?(?:\*(\d+))?", token).groups()
            for _ in range(int(count or 1)):
                replay.tap(keys, wait=int(wait or 20))


FORECAST = "A+14 R*4 U+15 A+25 A+25 A+40 snap:forecast"
STAFF_USE = "D A+25 A+30 snap:menu A+30 snap:staff A+40 snap:target A+240"


def chapter0_cases(pirate, healer_class):
    healer = {"classId": healer_class, "ranks": {"staff": 200}}
    return {
        # name: (edits, input tokens, screens to compare, units whose end state must match)
        "stat-screen": ([edit(ELLERIE, stats={"pow": 11, "mag": 17})], "r+60 snap:page0",
                        ["page0"], []),
        "stat-screen-magic": ([edit(HEALER, stats={"pow": 3, "mag": 19})], "D r+60 snap:page0",
                              ["page0"], []),
        "forecast-physical": ([edit(ELLERIE, stats={"pow": 14, "mag": 2, "skl": 9, "spd": 9}),
                               edit(pirate, stats={"def": 6, "res": 1})], FORECAST, ["forecast"], []),
        "forecast-magic": ([edit(ELLERIE, classId=MAGE, items=[item(TOME)], stats={"pow": 2, "mag": 16},
                                 ranks={"anima": 200, "light": 200, "dark": 200}),
                            edit(pirate, stats={"def": 9, "res": 3})], FORECAST, ["forecast"], []),
        "staff-heal": ([edit(HEALER, items=[item(HEAL)], stats={"mag": 9}, **healer),
                        edit(ELLERIE, stats={"hp": 1})], STAFF_USE, ["menu", "staff", "target"], [ELLERIE]),
        "staff-range": ([edit(HEALER, items=[item(PHYSIC)], stats={"mag": 9}, **healer),
                         edit(ELLERIE, stats={"hp": 1})], "D A+25 A+30 A+30 snap:staff A+40 snap:target",
                        ["staff", "target"], []),
        "staff-accuracy": ([edit(HEALER, items=[item(SILENCE, 3)], stats={"mag": 30, "skl": 7}, **healer),
                            edit(pirate, stats={"res": 4})], "D A+25 A+30 A+30 snap:staff A+40 snap:target",
                           ["staff", "target"], []),
    }


def probe_party(rom):
    """Read the deployment: class table address and the pirate next to Ellerie."""
    replay = start_replay("probe")
    for unit_id in [ELLERIE, HEALER, *range(129, 160)]:
        replay.read(str(unit_id), unit_addr(unit_id), UNIT_SIZE)
    units = replay.run(rom)
    klass = int.from_bytes(units[str(ELLERIE)][4:8], "little")
    number = Mgba("probe-class")
    spans, number.f = boot_spans()
    number.lines = [f"K {s} {e} {k}" for s, e, k in spans]
    number.read("class", klass + 4, 1)
    number.read("healer", int.from_bytes(units[str(HEALER)][4:8], "little") + 4, 1)
    numbers = number.run(rom)
    ex, ey = units[str(ELLERIE)][0x10], units[str(ELLERIE)][0x11]
    pirate = next(u for u in range(129, 160) if any(units[str(u)][:4])
                  and (units[str(u)][0x10], units[str(u)][0x11]) == (ex + PIRATE_DX[0], ey + PIRATE_DX[1]))
    return klass - numbers["class"][0] * CLASS_SIZE, pirate


def native_chapter0(edits, tokens, assertions):
    """Chapter 0 opens with tutorial and option menus that Start cannot skip."""
    scenario = cc_scenario.build(0, edits, tokens, assertions)
    del scenario["start"]["skip_opening"]
    scenario["start"]["difficulty"] = DIFFICULTY
    scenario["display"] = DISPLAY
    presses = [(frame, "A") for frame in range(700, 1600, 150)] + [(1600, "S"), (1900, "S")]
    scenario["steps"][:0] = [{"id": f"boot{frame}", "at": {"frame": frame}, "op": "press", "keys": keys, "frames": 3}
                             for frame, keys in presses]
    return scenario


def run_chapter0(rom, report, wanted):
    class_table, pirate = probe_party(rom)
    cases = {name: case for name, case in chapter0_cases(pirate, MAGE).items() if wanted(name)}
    if not cases:
        return
    scenarios = {}
    for name, (edits, tokens, _, units) in cases.items():
        at = {"chapter_id": 0, "milestone": "map_ready"}
        assertions = [{"id": f"u{unit}", "kind": "unit", "at": at, "select": {"unitId": unit}} for unit in units]
        scenarios[name] = native_chapter0(edits, tokens, assertions)
    runs = native_run(scenarios)

    for name, (edits, tokens, screens, units) in cases.items():
        replay = start_replay(name)
        for entry in edits:
            poke_edit(replay, entry, class_table)
        mirror(replay, tokens, {"forecast"})
        for unit in units:
            replay.read(f"u{unit}", unit_addr(unit), UNIT_SIZE)
        values = replay.run(rom)

        for screen in screens:
            report.screen(name, screen, runs[name] / f"{screen}.ppm", [replay.groups[screen]], UI_LIMIT)
        if "forecast" in screens:
            compare_forecast(report, name, records(runs[name], "battle_forecast"), values)
        for unit in units:
            seen = [r["unit"] for r in records(runs[name], "unit") if r.get("matches") == 1]
            native = seen[-1]["stats"]["hp"] if seen else None
            retail = values[f"u{unit}"][0x13]
            report.check(name, f"unit {unit} HP after staff", native == retail and retail > 1,
                         native=native, mgba=retail)


def compare_forecast(report, case, traced, values):
    if not traced:
        report.check(case, "battle forecast", False, error="native produced no forecast")
        return
    for side, other, label, opposite in (("actor", "target", "attacker", "defender"),
                                         ("target", "actor", "defender", "attacker")):
        data = values[side]
        retail = {"attack": s16(data, 0x5A), "defense": s16(data, 0x5C), "speed": s16(data, 0x5E),
                  "hit": s16(data, 0x64), "crit": s16(data, 0x6A)}
        retail["damage"] = max(0, retail["attack"] - s16(values[other], 0x5C))
        native = traced[-1][label]
        wrong = {key: [native[key], retail[key]] for key in retail if native[key] != retail[key]}
        report.check(case, f"{label} numbers", not wrong,
                     **({"native_vs_mgba": wrong} if wrong else {"values": retail}))


# ---------------------------------------------------------------------------
# Chapters 2-5 and Battle Prep

# chapter: (screens as name -> native dump index, mGBA taps)
CHAPTERS = {
    2: ({"title": 0, "prep": 3, "map": 4}, "S" * 8),
    3: ({"title": 0, "map": 3}, "S" * 8),
    4: ({"title": 0, "prep": 2, "map": 3}, "S" * 8),
    5: ({"title": 0}, "SS" + "A" * 90),  # see UNREACHABLE
    12: ({"title": 0, "prep": 2, "map": 3}, "S" * 8),
}
ENEMIES = range(129, 161)
DIFFICULTY = "hard"  # the mGBA menu inputs start a hard game (chapterStateBits 0x40)
# Screens retail cannot be driven to with a poked chapter number; listed in the report.
UNREACHABLE = {5: "Battle Prep and map: the poked opening stalls at its summoning scene (and goes "
                  "black if Start-skipped), because mGBA has no chapter 1-4 progress"}
MAP_LIMIT = 0.12  # idle sprites, water and cursor are not phase locked
UI_LIMIT = 0.03


def native_flow(chapter):
    steps = []
    for index in range(6):
        frame = 60 + 300 * index
        steps += [{"id": f"p{index}", "at": {"frame": frame}, "op": "press", "keys": "S", "frames": 3},
                  # An idle press keeps the harness from answering prompts itself.
                  {"id": f"w{index}", "at": {"frame": frame + 4}, "op": "press", "frames": 292},
                  {"id": f"d{index}", "at": {"frame": frame + 297}, "op": "dump_screen", "name": f"d{index}"}]
    steps.append({"id": "stop", "at": {"frame": 1860}, "op": "stop"})
    scenario = cc_scenario.build(chapter)
    del scenario["start"]["skip_opening"]
    scenario.update(steps=steps, assertions=[], display=DISPLAY)
    scenario["start"]["difficulty"] = DIFFICULTY
    return scenario


def chapter_replay(chapter, taps):
    replay = start_replay(f"chapter{chapter}", before=660)
    replay.poke(PLAY_ST + 0x0E, chapter, until=replay.f + 9000)
    for index, keys in enumerate(taps):
        replay.tap(keys, wait=297 if keys == "S" else 147)
        replay.burst(f"d{index}")
    replay.read("chapter", PLAY_ST + 0x0E, 1)
    replay.read("size", BM_MAP_SIZE, 4)
    for unit_id in ENEMIES:
        replay.read(str(unit_id), unit_addr(unit_id), UNIT_SIZE)
    return replay


def run_chapters(rom, report, wanted):
    chapters = {ch: flow for ch, flow in CHAPTERS.items() if wanted(f"chapter{ch}")}
    if not chapters:
        return
    replays, values, scenarios = {}, {}, {}
    for chapter, (_, taps) in chapters.items():
        replays[chapter] = chapter_replay(chapter, taps)
        values[chapter] = replays[chapter].run(rom)
        scenarios[f"flow{chapter}"] = native_flow(chapter)
        at = {"chapter_id": chapter, "milestone": "map_ready"}
        state = cc_scenario.build(chapter, assertions=[
            {"id": f"u{u}", "kind": "unit", "at": at, "select": {"unitId": u},
             "exists": any(values[chapter][str(u)][:4])}
            for u in ENEMIES if any(values[chapter][str(u)][:4]) or u == ENEMIES[0]])
        state["start"]["difficulty"] = DIFFICULTY
        scenarios[f"state{chapter}"] = state
    runs = native_run(scenarios)

    for chapter, (screens, _) in chapters.items():
        case, retail = f"chapter{chapter}", values[chapter]
        if chapter in UNREACHABLE:
            report.skipped.append({"case": case, "reason": UNREACHABLE[chapter]})
            print(f"SKIP {case}: {UNREACHABLE[chapter]}")
        groups = list(replays[chapter].groups.values())
        for screen, index in screens.items():
            label = "Battle Prep" if screen == "prep" else screen
            report.screen(case, label, runs[f"flow{chapter}"] / f"d{index}.ppm", groups,
                          MAP_LIMIT if screen == "map" else UI_LIMIT, "title" if screen == "title" else "static")
        entered = records(runs[f"state{chapter}"], "map_ready")
        native_chapter = entered[0]["chapter_id"] if entered else None
        report.check(case, "chapter id", native_chapter == chapter == retail["chapter"][0],
                     native=native_chapter, mgba=retail["chapter"][0])
        seen = {r["unit"]["unitId"]: r["unit"] for r in records(runs[f"state{chapter}"], "unit")
                if r.get("matches") == 1}
        differences, compared = {}, 0
        for unit_id in ENEMIES:
            data = retail[str(unit_id)]
            if not any(data[:4]):
                continue
            compared += 1
            expect = {"level": data[8], "x": data[0x10], "y": data[0x11], "maxHp": data[0x12],
                      **{key: s8(data[offset]) for key, offset in STATS.items() if key != "hp"}}
            unit = seen.get(unit_id)
            if not unit:
                differences[unit_id] = "missing natively"
                continue
            got = {"level": unit["level"], "x": unit["x"], "y": unit["y"],
                   **{key: unit["stats"][key] for key in expect if key in unit["stats"]}}
            wrong = {key: [got[key], expect[key]] for key in expect if got[key] != expect[key]}
            if wrong:
                differences[unit_id] = wrong
        extra = sorted(unit_id for unit_id in seen if not any(retail[str(unit_id)][:4]))
        differences.update({unit_id: "only present natively" for unit_id in extra})
        report.check(case, "enemy deployment and stats", not differences, units=compared,
                     **({"native_vs_mgba": differences} if differences else {}))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--rom", default=ROM)
    parser.add_argument("--case", action="append", default=[], help="only cases with this name")
    args = parser.parse_args()
    WORK.mkdir(parents=True, exist_ok=True)
    report = Report()

    def wanted(name):
        return not args.case or name in args.case

    run_chapter0(args.rom, report, wanted)
    run_chapters(args.rom, report, wanted)
    return report.save()


if __name__ == "__main__":
    sys.exit(main())
