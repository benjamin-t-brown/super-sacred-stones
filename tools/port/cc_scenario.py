#!/usr/bin/env python3
"""Spin up targeted Cerulean Crescent runtime scenarios in seconds.

Every scenario jumps straight to a chapter (cc_chapter_jump + skip_opening),
edits units (position, items, stats, classId, status, skills), then drives the
game from the map_ready milestone.  It runs through tools/port/test_harness.py
(--cerulean --target sdl: hidden desktop, no audio).

Examples:
  python tools/port/cc_scenario.py --run-all-l3   # also fails on any UNHANDLED ASMC
  python tools/port/cc_scenario.py --run-all-l4   # progression, promotion, save copy, suspend
  python tools/port/cc_scenario.py --chapter 57 \\
      --edit "charId=1,faction=blue" '{"skills":[83],"x":2,"y":5}' \\
      --edit "unitId=130" '{"x":2,"y":6}' \\
      --do "A A+40 snap:menu" \\
      --unit "charId=1,faction=blue" '{"acted":false}'

--do tokens (space separated):
  KEYS        press (A B S start, U D L R, l r shoulders), then wait 20 frames
  KEYS+N      press, then wait N frames
  KEYS*N      repeat the press N times
  wait:N      idle N frames
  ready:ID    let unit ID act again
  snap:NAME   write NAME.ppm
--spec FILE reads the same data as JSON: {"chapter", "units", "do", "assertions", "flags"}.
"""
import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
HARNESS = HERE / "test_harness.py"
SCENARIOS = HERE / "scenarios"
OUT = HERE.parent.parent / "build-cc-windows-harness" / "test-out"
MSYS_BIN = Path("C:/progs/msys2/ucrt64/bin")


def selector(text):
    """'charId=1,faction=blue' -> {"charId": 1, "faction": "blue"}."""
    result = {}
    for part in text.split(","):
        key, value = part.split("=", 1)
        result[key.strip()] = int(value) if value.strip().lstrip("-").isdigit() else value.strip()
    return result


def build(chapter, units=(), do="", assertions=(), animations=False, flags=()):
    """Return a harness scenario dict."""
    at = {"chapter_id": chapter, "milestone": "map_ready"}
    steps = []

    def step(op, **fields):
        steps.append({"id": f"s{len(steps)}", "at": at, "op": op, **fields})

    if units:
        step("edit_units", units=list(units))
    step("press", frames=20)
    for token in do.split():
        if token.startswith("wait:"):
            step("press", frames=int(token[5:]))
        elif token.startswith("ready:"):
            step("edit_units", units=[{"op": "edit", "select": {"unitId": int(token[6:])}, "acted": False}])
        elif token.startswith("snap:"):
            step("dump_screen", name=token[5:])
        else:
            match = re.fullmatch(r"([ABSUDLRlr]+)(?:\+(\d+))?(?:\*(\d+))?", token)
            if not match:
                raise SystemExit(f"bad --do token: {token}")
            for _ in range(int(match.group(3) or 1)):
                step("press", keys=match.group(1), frames=3)
                step("press", frames=int(match.group(2) or 20))
    step("stop")
    return {
        "version": 1,
        "mode": "scenario",
        "save": {"source": "new", "slot": 0},
        "start": {"chapter_id": chapter, "difficulty": "normal", "animations": animations,
                  "cc_chapter_jump": True, "skip_opening": True,
                  **({"flags": list(flags)} if flags else {})},
        "limits": {"frames": 12000, "step_frames": 6000, "wall_seconds": 60},
        "steps": steps,
        "assertions": [{"id": "reach-map", "kind": "reach_chapter", "chapter_id": chapter,
                        "by_frame": 3000}, *assertions],
    }


def run(paths):
    command = [sys.executable, str(HARNESS), "--cerulean", "--target", "sdl"]
    for path in paths:
        command += ["--scenario", str(path)]
    env = dict(os.environ)
    if os.name == "nt" and MSYS_BIN.is_dir():  # the game's DLLs
        env["PATH"] = str(MSYS_BIN) + os.pathsep + env.get("PATH", "")
    status, unhandled = 0, []
    with subprocess.Popen(command, env=env, stdout=subprocess.PIPE, text=True) as process:
        for line in process.stdout:
            print(line, end="", flush=True)
            match = re.match(r"(?:PASS|FAIL) (.+) \(", line)
            log = Path(match.group(1)) / "run.log" if match else None
            if log and log.is_file():
                unhandled += [text for text in log.read_text(errors="replace").splitlines()
                              if "UNHANDLED ASMC" in text]
        status = process.wait(timeout=600)
    for text in sorted(set(unhandled)):
        print(f"FAIL {text}")
    return status or (1 if unhandled else 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--run-all-l3", action="store_true", help="run every scenarios/cc-l3-*.json")
    parser.add_argument("--run-all-l4", action="store_true", help="run every scenarios/cc-l4-*.json")
    parser.add_argument("--spec", type=Path, help="JSON file with chapter/units/do/assertions")
    parser.add_argument("--chapter", type=int, default=57)
    parser.add_argument("--edit", nargs=2, action="append", default=[], metavar=("SELECT", "JSON"),
                        help="edit the selected unit (skills, classId, status, x, y, items, stats, ...)")
    parser.add_argument("--do", default="", help="input tokens, see above")
    parser.add_argument("--unit", nargs=2, action="append", default=[], metavar=("SELECT", "JSON"),
                        help="assert unit fields after the actions finish")
    parser.add_argument("--assert", dest="asserts", action="append", default=[], metavar="JSON",
                        help="raw harness assertion")
    parser.add_argument("--flag", type=int, action="append", default=[], help="event flag set at map_ready")
    parser.add_argument("--animations", action="store_true", help="keep battle animations on")
    parser.add_argument("--save", type=Path, help="write the generated scenario here")
    parser.add_argument("--no-run", action="store_true")
    args = parser.parse_args()

    layers = [layer for layer, wanted in (("l3", args.run_all_l3), ("l4", args.run_all_l4)) if wanted]
    if layers:
        paths = []
        for layer in layers:
            found = sorted(SCENARIOS.glob(f"cc-{layer}-*.json"))
            if not found:
                raise SystemExit(f"no cc-{layer}-*.json scenarios found")
            paths += found  # save.from_scenario producers must be in the same run
        return run(paths)

    spec = json.loads(args.spec.read_text(encoding="utf-8")) if args.spec else {}
    chapter = spec.get("chapter", args.chapter)
    units = spec.get("units", []) + [
        {"op": "edit", "select": selector(who), **json.loads(fields)} for who, fields in args.edit]
    assertions = spec.get("assertions", []) + [json.loads(text) for text in args.asserts]
    do = " ".join(filter(None, (spec.get("do", ""), args.do)))
    scenario = build(chapter, units, do, assertions, args.animations or spec.get("animations", False),
                     spec.get("flags", []) + args.flag)
    # Unit assertions observe at an exact frame or milestone; put them on the stop step's milestone.
    for index, (who, fields) in enumerate(args.unit):
        scenario["assertions"].append({
            "id": f"unit{index}", "kind": "unit", "at": {"chapter_id": chapter, "milestone": "map_ready"},
            "select": selector(who), "equals": json.loads(fields)})

    path = args.save or OUT / "adhoc.json"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(scenario, indent=1), encoding="utf-8")
    return 0 if args.no_run else run([path])


if __name__ == "__main__":
    sys.exit(main())
