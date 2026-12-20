#!/usr/bin/env python3
"""Offline checks for the Vita runner's evidence rules (no hardware).

Covers strict log matching (rotated logs, absent vs empty baselines) and the
paced performance report (every interval validated, underruns counted by the
frame they occur in, window totals reconciled with frame records).
"""
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "port"))
import test_harness as th  # noqa: E402

results = []


def check(label, ok):
    print(f"{'PASS' if ok else 'FAIL'} {label}")
    results.append(ok)


def text(directory, log, baselines, files):
    for name, data in files.items():
        (directory / name).write_bytes(data)
    try:
        return th.vita_run_log_text(directory, log, baselines, True)
    except ValueError:
        return None


L = "fe8_eu.log"
with tempfile.TemporaryDirectory() as tmp:
    d = Path(tmp)
    check("append to a non-empty baseline", text(d, L, {L: b"aaa\n"}, {L: b"aaa\nnew\n"}) == b"new\n")
    for f in d.iterdir():
        f.unlink()
    check("fresh log with no baseline file", text(d, L, {}, {L: b"new\n"}) == b"new\n")
    for f in d.iterdir():
        f.unlink()
    check("empty baseline + newly present empty rotated file rejected",
          text(d, L, {L: b""}, {L: b"unrelated\n", L + ".old": b""}) is None)
    for f in d.iterdir():
        f.unlink()
    check("empty baseline + changed rotated log rejected",
          text(d, L, {L: b""}, {L: b"x\n", L + ".old": b"y\n"}) is None)
    for f in d.iterdir():
        f.unlink()
    check("proven rotation accepted",
          text(d, L, {L: b"aaa\n"}, {L: b"tail\n", L + ".old": b"aaa\nmid\n"}) == b"mid\ntail\n")
    for f in d.iterdir():
        f.unlink()
    check("absent baseline + rotated file rejected",
          text(d, L, {}, {L: b"x\n", L + ".old": b"y\n"}) is None)


def window(start, end, slow=0, dry=0, dry_frames=()):
    frames = end - start
    return {"start": start, "end": end, "frames": frames, "avg_ms": 16.7, "worst_ms": 17.0, "slow": slow,
            "dry": dry, "dropped": 0, "total_ms": 16.7 * frames, "dry_frames": list(dry_frames)}


trace = [
    {"type": "map_ready", "frame": 100, "seq": 1},
    {"type": "battle_start", "frame": 400, "seq": 2, "hits": 2},
    {"type": "battle_end", "frame": 500, "seq": 3},
    {"type": "run_end", "frame": 700, "seq": 4},
]
with tempfile.TemporaryDirectory() as tmp:
    d = Path(tmp)
    good = [window(100, 400), window(400, 500), window(500, 700)]
    check("clean report passes", not th.vita_perf_report(d, "vita-perf-battle-map", trace, good))
    bad_tail = [window(100, 400), window(400, 500), window(500, 700, slow=20)]
    fails = th.vita_perf_report(d, "vita-perf-battle-map", trace, bad_tail)
    check("slow post-battle interval fails even next to long clean intervals",
          any("frames 500-700" in f for f in fails))
    fails = th.vita_perf_report(d, "vita-perf-battle-map", trace, [window(100, 400), window(400, 500)])
    check("missing tail coverage fails", any("not fully covered" in f for f in fails))
    inconsistent = [window(100, 400), window(400, 500), window(500, 700, dry=3)]
    fails = th.vita_perf_report(d, "vita-perf-battle-map", trace, inconsistent)
    check("window underruns without frame records fail", any("recorded by frame" in f for f in fails))
    # window starts at 55, underrun is at frame 61: counted (past the first 60 frames)
    seg, _ = th.perf_segment([window(55, 100, dry=1, dry_frames=[(61, 1)])], 55, 100)
    check("underrun at frame 61 counts", seg and seg["audio_dry_after_first_second"] == 1)
    seg, _ = th.perf_segment([window(0, 100, dry=1, dry_frames=[(10, 1)])], 0, 100)
    check("underrun at frame 10 is exempt", seg and seg["audio_dry_after_first_second"] == 0)

with tempfile.TemporaryDirectory() as tmp:
    d = Path(tmp)
    lines = ["perf free memory: user=100 cdram=200 phycont=300"]
    for start in range(0, 300, 15):
        lines.extend([
            f"perf window: start={start} end={start + 15} frames=15 avg_frame_ms=30.00 "
            "worst_frame_ms=35.00 slow_frames=15 dry=30 dropped=0 total_ms=450.000",
            f"perf stage totals: start={start} game=30 render=60 ppu=15 apu=15 present=300 input=15 wait=30",
            f"perf dry counts: start={start} counts=" + ",".join(["2"] * 15),
        ])
    (d / L).write_text("\n".join(lines), encoding="utf-8")
    meta = {}
    windows, error = th.vita_perf_windows(d, strict=True, meta=meta)
    segment, why = th.perf_segment(windows, 0, 300)
    check("compact underrun counts cover more than 256 affected frames",
          not error and not why and segment["audio_dry"] == 600
          and segment["audio_dry_after_first_second"] == 480)
    check("stage totals and free memory are reported",
          segment and segment["stage_avg_ms"]["present"] == 20
          and segment["stage_avg_ms"]["wait"] == 2
          and meta["free_memory_bytes"] == {"user": 100, "cdram": 200, "phycont": 300})
    (d / L).write_text("\n".join(lines[:-1] + [lines[-1][:-2]]), encoding="utf-8")
    _, error = th.vita_perf_windows(d, strict=True)
    check("an incomplete compact underrun record fails", bool(error))

raise SystemExit(0 if all(results) else 1)
