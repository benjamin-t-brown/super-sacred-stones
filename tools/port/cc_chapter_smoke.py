#!/usr/bin/env python3
"""Jump into Cerulean Crescent chapter maps using the shared scenario runner."""

import argparse
from collections import Counter
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from test_harness import REPO_ROOT


DEFAULT_CHAPTERS = (57, 0, 1)  # First Blood, Sightseeing, Friendly Locals
WALL_SECONDS = 15
FRAMES = 6500
# Story chapters whose events load no red units: Irinde and Enan.
NO_ENEMY_CHAPTERS = {3, 8}


def scenario(chapter):
    at = {"chapter_id": chapter, "milestone": "map_ready"}

    def step(name, op, **fields):
        return {"id": name, "at": at, "op": op, **fields}

    steps = []
    if chapter == 0:
        # Ch0's opening event presents the mode-selection choice menu ("Begin Journey!").
        steps.append({"id": "accept-ch0-mode", "at": {"frame": 700}, "op": "press", "keys": "A", "frames": 3})
    steps.extend([
        step("hover-player", "cc_hover", faction="blue"),
        step("render-player", "press", frames=24),
    ])
    if chapter not in NO_ENEMY_CHAPTERS:
        steps.extend([
            step("hover-enemy", "cc_hover", faction="red"),
            step("render-enemy", "press", frames=24),
        ])
    steps.extend([
        step("open-stat-screen", "press", keys="r", frames=3),  # R shoulder
        step("render-stat-screen", "press", frames=40),
        step("check-stat-screen", "cc_check_stat_screen"),
        step("stop", "stop"),
    ])

    return {
        "version": 1, "mode": "scenario",
        "save": {"source": "new", "slot": 0},
        "start": {"chapter_id": chapter, "cc_chapter_jump": True},
        "display": {"widescreen": True, "unit_panel": True, "threat_indicators": True},
        "limits": {"frames": FRAMES, "wall_seconds": WALL_SECONDS},
        "steps": steps,
        "assertions": [
            {"id": "map-ready", "kind": "reach_chapter", "chapter_id": chapter, "by_frame": FRAMES}
        ],
    }


def summarize(chapter, directory):
    result_path = directory / "result.json"
    if not result_path.is_file():
        print(f"FAIL chapter {chapter}: harness did not produce a result in {directory}")
        return False
    result = json.loads(result_path.read_text(encoding="utf-8"))
    log_path = directory / "run.log"
    log = log_path.read_text(encoding="utf-8", errors="replace") if log_path.is_file() else ""
    hits = Counter(re.findall(r"WARNING: UNHANDLED ASMC (0x[0-9A-Fa-f]{8})", log))
    calls = ", ".join(f"{address} ({count})" for address, count in sorted(hits.items())) or "none"
    gpu = result.get("gpu")
    gpu_text = (f"{gpu['gpu_frames']}/{gpu['frames']} ({gpu['gpu_percent']:.1f}%)"
                if gpu else "unavailable")
    passed = result["passed"]
    print(f"{'PASS' if passed else 'FAIL'} chapter {chapter} in {result['wall_seconds']:.2f}s"
          f" | GPU {gpu_text} | unhandled ASMCs {calls}")
    for failure in result["failures"]:
        print(f"  {failure}")
    return passed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("chapters", nargs="*", type=lambda value: int(value, 0),
                        help="ROM map IDs in decimal or 0x hex (default: 57 0 1)")
    parser.add_argument("--rom", type=Path, help="override the harness's Cerulean ROM path")
    parser.add_argument("--exe", type=Path, help="override the Cerulean harness executable")
    parser.add_argument("--out", type=Path, default=REPO_ROOT / "build-eu/cc-chapter-smoke",
                        help="parent directory for scenario and run artifacts")
    args = parser.parse_args()
    chapters = list(dict.fromkeys(args.chapters or DEFAULT_CHAPTERS))
    if any(not 0 <= chapter <= 0x4E for chapter in chapters):
        parser.error("chapter IDs must be in 0..78")

    args.out.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="sweep-", dir=args.out.resolve()))
    command = [sys.executable, str(Path(__file__).with_name("test_harness.py")),
               "--cerulean", "--target", "sdl", "--out", str(directory)]
    for flag, path in (("--rom", args.rom), ("--exe", args.exe)):
        if path:
            command.extend((flag, str(path.resolve())))
    for chapter in chapters:
        path = directory / f"cc-jump-{chapter}.json"
        path.write_text(json.dumps(scenario(chapter)), encoding="utf-8")
        command.extend(("--scenario", str(path)))

    # The runner owns the hidden desktop and enforces each scenario's deadline.
    status = 1
    try:
        status = subprocess.run(command, timeout=30 + len(chapters) * (WALL_SECONDS + 10)).returncode
    except subprocess.TimeoutExpired:
        print("FAIL: shared harness exceeded the sweep deadline")
    print(f"Artifacts: {directory}")
    results = []
    for chapter in chapters:
        run = next(directory.glob(f"cc-jump-{chapter}-*"), directory / f"cc-jump-{chapter}")
        results.append(summarize(chapter, run))
    return int(status != 0 or not all(results))


if __name__ == "__main__":
    sys.exit(main())
