#!/usr/bin/env python3
"""Capture key Cerulean Crescent frames in headless mGBA (libmgba) and stitch a
side-by-side contact sheet against cc-windows-harness scenario captures.

Usage:
    python tools/port/cc_mgba_contact_sheet.py \
        --rom C:/progs/msys2/tmp/opencode/rom/CeruleanCrescent.gba \
        --native-dir build-cc-windows-harness/smoke_out8/cc-ch1-smoke-... \
        --out build-cc-windows-harness/contact_sheet.png

If --native-dir is omitted, the script runs tools/port/test_harness.py first.
"""

import argparse
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw

GBA_KEYS = {
    "A": 1 << 0,
    "B": 1 << 1,
    "s": 1 << 2,  # Select
    "S": 1 << 3,  # Start
    "R": 1 << 4,  # Right
    "L": 1 << 5,  # Left
    "U": 1 << 6,  # Up
    "D": 1 << 7,  # Down
    "r": 1 << 8,  # R shoulder
    "l": 1 << 9,  # L shoulder
}

C_DRIVER = r"""
#include <fcntl.h>
#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba/core/interface.h>
#include <mgba/core/serialize.h>
#include <mgba-util/vfs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIDTH 240
#define HEIGHT 160

typedef struct {
    int start;
    int end;
    uint32_t keys;
} KeySpan;

typedef struct {
    int frame;
    char path[512];
} DumpReq;

static void write_ppm(const char *path, const color_t *buf)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "failed to open %s\n", path);
        exit(2);
    }
    fprintf(f, "P6\n%d %d\n255\n", WIDTH, HEIGHT);
    uint8_t row[WIDTH * 3];
    for (int y = 0; y < HEIGHT; y++) {
        for (int x = 0; x < WIDTH; x++) {
            color_t c = buf[y * WIDTH + x];
            row[x * 3 + 0] = (uint8_t)((c) & 0xFF);
            row[x * 3 + 1] = (uint8_t)((c >> 8) & 0xFF);
            row[x * 3 + 2] = (uint8_t)((c >> 16) & 0xFF);
        }
        fwrite(row, 1, sizeof(row), f);
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <rom.gba> <script.txt> [mGBA state]\n", argv[0]);
        return 1;
    }
    const char *rom_path = argv[1];
    const char *script_path = argv[2];

    FILE *sf = fopen(script_path, "r");
    if (!sf) {
        fprintf(stderr, "failed to open script %s\n", script_path);
        return 1;
    }

    KeySpan keys[256];
    int nkeys = 0;
    DumpReq dumps[32];
    int ndumps = 0;
    int max_frame = 0;

    char line[1024];
    while (fgets(line, sizeof(line), sf)) {
        if (line[0] == 'K') {
            int s = 0, e = 0;
            unsigned k = 0;
            if (sscanf(line + 1, "%d %d %u", &s, &e, &k) == 3 && nkeys < 256) {
                keys[nkeys].start = s;
                keys[nkeys].end = e;
                keys[nkeys].keys = k;
                nkeys++;
            }
        } else if (line[0] == 'D') {
            int fr = 0;
            char out[512] = {0};
            if (sscanf(line + 1, "%d %511s", &fr, out) == 2 && ndumps < 32) {
                dumps[ndumps].frame = fr;
                strncpy(dumps[ndumps].path, out, sizeof(dumps[ndumps].path) - 1);
                if (fr > max_frame)
                    max_frame = fr;
                ndumps++;
            }
        }
    }
    fclose(sf);

    if (max_frame <= 0) {
        fprintf(stderr, "no dump frames requested\n");
        return 1;
    }

    struct mCore *core = mCoreFind(rom_path);
    if (!core) {
        fprintf(stderr, "mCoreFind failed for %s\n", rom_path);
        return 2;
    }
    core->init(core);

    mCoreConfigInit(&core->config, NULL);
    mCoreConfigSetIntValue(&core->config, "skipBios", 1);
    mCoreConfigSetIntValue(&core->config, "mute", 1);
    core->loadConfig(core, &core->config);

    color_t *buf = calloc(WIDTH * HEIGHT, sizeof(color_t));
    if (!buf)
        return 3;
    core->setVideoBuffer(core, buf, WIDTH);

    if (!mCoreLoadFile(core, rom_path)) {
        fprintf(stderr, "mCoreLoadFile failed for %s\n", rom_path);
        return 2;
    }
    core->reset(core);
    if (argc > 3) {
        struct VFile *state = VFileOpen(argv[3], O_RDONLY);
        if (!state || !mCoreLoadStateNamed(core, state, 0)) {
            fprintf(stderr, "failed to load state %s\n", argv[3]);
            return 2;
        }
        state->close(state);
    }

    for (int f = 0; f <= max_frame; f++) {
        uint32_t mask = 0;
        for (int i = 0; i < nkeys; i++) {
            if (f >= keys[i].start && f < keys[i].end)
                mask |= keys[i].keys;
        }
        core->setKeys(core, mask);
        core->runFrame(core);
        for (int i = 0; i < ndumps; i++) {
            if (dumps[i].frame == f) {
                write_ppm(dumps[i].path, buf);
            }
        }
    }

    free(buf);
    core->unloadROM(core);
    core->deinit(core);
    return 0;
}
"""


def find_latest_run(out_dir: pathlib.Path) -> pathlib.Path:
    runs = sorted(
        (p for p in out_dir.iterdir() if p.is_dir() and (p / "trace.jsonl").exists()),
        key=lambda p: p.stat().st_mtime,
    )
    if not runs:
        raise FileNotFoundError(f"No harness run directories found in {out_dir}")
    return runs[-1]


def find_clang() -> str:
    found = shutil.which("clang")
    if found:
        return found
    fallback = pathlib.Path("C:/progs/msys2/ucrt64/bin/clang.exe")
    if fallback.exists():
        return str(fallback)
    raise FileNotFoundError("Could not locate clang (not on PATH and missing C:/progs/msys2/ucrt64/bin/clang.exe)")


def ensure_mgba_capture(build_dir: pathlib.Path) -> pathlib.Path:
    exe = build_dir / "mgba_capture.exe"
    src = build_dir / "mgba_capture.c"
    if exe.exists() and src.exists() and src.read_text() == C_DRIVER:
        return exe
    build_dir.mkdir(parents=True, exist_ok=True)
    src.write_text(C_DRIVER)
    cmd = [
        find_clang(),
        "-O2",
        "-Wall",
        "-Wextra",
        str(src),
        "-o",
        str(exe),
        "-IC:/progs/msys2/ucrt64/include",
        "-LC:/progs/msys2/ucrt64/lib",
        "-lmgba",
    ]
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    if res.returncode != 0:
        raise RuntimeError(f"Failed to build mgba_capture.exe:\n{res.stderr}")
    return exe


def build_cc_ch1_mgba_script() -> tuple[list[tuple[int, int, int]], list[tuple[int, str]]]:
    """Calibrated headless mGBA input sequence for Cerulean Crescent Ch.0 reference screens.

    Native cc-ch1-smoke.json has boot/transition frame drift relative to libmgba (skipBios=1)
    and uses harness-only edit_units for instant combat setup, so replaying native trace.jsonl
    verbatim misses every screen. This sequence drives mGBA to the matching 5 screens directly:
    save_menu, ally_hover, enemy_hover, battle_forecast, and map_menu.
    """
    key_spans: list[tuple[int, int, int]] = []
    dump_map: dict[str, int] = {}
    f = 0

    def tap(mask: int, hold: int = 2, wait: int = 8) -> None:
        nonlocal f
        key_spans.append((f, f + hold, mask))
        f += hold + wait

    def wait(frames: int) -> None:
        nonlocal f
        f += frames

    def dump(name: str) -> None:
        dump_map[name] = f

    A = GBA_KEYS["A"]
    B = GBA_KEYS["B"]
    S = GBA_KEYS["S"]
    R = GBA_KEYS["R"]
    L = GBA_KEYS["L"]
    U = GBA_KEYS["U"]
    D = GBA_KEYS["D"]

    # Title -> Save Menu (New Game / Extras)
    wait(60)
    tap(S, 3, 137)
    tap(S, 3, 117)
    tap(S, 3, 37)
    dump("save_menu")

    # New Game -> difficulty -> slot 1 -> skip opening / Ch.0 intro -> map_ready
    wait(40)
    tap(A, 3, 37)
    tap(D, 3, 27)
    tap(A, 3, 67)
    tap(A, 3, 257)
    tap(S, 3, 197)
    tap(S, 3, 297)
    tap(S, 3, 297)
    # Tutorial prompt: No
    tap(A, 3, 397)
    # Options screens
    for _ in range(4):
        tap(A, 3, 97)
    # Skip intro cutscene -> lands on Ch.0 map with cursor on Ellerie
    tap(S, 3, 297)
    dump("ally_hover")

    # Open Ellerie's stat screen (R shoulder) to capture page 0 skills
    tap(GBA_KEYS["r"], 3, 45)
    dump("stat_screen_skills")
    tap(B, 3, 30)

    # Hover nearby Pirate (Bolgo's Boys) at (+5, -1) from Ellerie
    for _ in range(5):
        tap(R, 2, 10)
    tap(U, 2, 10)
    wait(20)
    dump("enemy_hover")

    # Return to Ellerie, move to (+4, -1) adjacent to Pirate, open Attack -> Battle Forecast
    for _ in range(5):
        tap(L, 2, 10)
    tap(D, 2, 10)
    wait(10)
    tap(A, 2, 14)  # select Ellerie
    for _ in range(4):
        tap(R, 2, 10)
    tap(U, 2, 10)
    wait(15)
    tap(A, 2, 25)  # place unit -> Unit Menu
    tap(A, 2, 25)  # choose Attack -> Weapon Menu
    tap(A, 2, 30)  # choose Iron Lance -> Battle Forecast
    dump("battle_forecast")

    # Cancel back to map, move cursor up 1 to empty tile, open Map Menu
    for _ in range(4):
        tap(B, 2, 15)
    tap(U, 2, 12)
    tap(A, 2, 25)
    dump("map_menu")

    dumps = [(frame, name) for name, frame in dump_map.items()]
    return key_spans, dumps


def load_trace_events(native_dir: pathlib.Path, scenario: dict):
    step_keys = {}
    for st in scenario.get("steps", []):
        if st.get("op") == "press":
            mask = 0
            for ch in st.get("keys", ""):
                mask |= GBA_KEYS[ch]
            if mask:
                step_keys[st["id"]] = mask

    key_spans = []
    open_steps = {}
    dumps = []
    for line in (native_dir / "trace.jsonl").read_text().splitlines():
        if not line.strip():
            continue
        rec = json.loads(line)
        t = rec.get("type")
        if t == "step" and rec.get("op") == "press":
            sid = rec.get("id")
            if sid in step_keys:
                if rec.get("result") == "start":
                    open_steps[sid] = rec["frame"]
                elif rec.get("result") == "ok" and sid in open_steps:
                    key_spans.append((open_steps.pop(sid), rec["frame"], step_keys[sid]))
        elif t == "ppm":
            dumps.append((rec["frame"], rec["name"]))
    return key_spans, dumps


def run_native_smoke(exe: pathlib.Path, rom: pathlib.Path, scenario: pathlib.Path, work_dir: pathlib.Path) -> pathlib.Path:
    out_dir = work_dir / "native_smoke"
    cmd = [
        sys.executable,
        "tools/port/test_harness.py",
        "--target", "sdl",
        "--rom", str(rom),
        "--exe", str(exe),
        "--jobs", "1",
        "--gpu",
        "--out", str(out_dir),
        "--scenario", str(scenario),
    ]
    res = subprocess.run(cmd, check=True, timeout=120)
    _ = res
    return find_latest_run(out_dir)


def stitch_contact_sheet(
    native_dir: pathlib.Path,
    mgba_dir: pathlib.Path,
    native_dumps: list,
    mgba_frames: dict,
    out_path: pathlib.Path,
    scale: int = 2,
):
    tile_h = 160 * scale
    native_w = 284 * scale
    mgba_w = 240 * scale
    pad = 10
    header_h = 22
    row_h = tile_h + header_h + pad

    # Display both renderers at the same height regardless of the window scale.
    if native_dumps:
        first_native = native_dir / f"{native_dumps[0][1]}.frame.ppm"
        if first_native.exists():
            with Image.open(first_native) as im:
                native_w = round(im.width * tile_h / im.height)

    sheet_w = pad + native_w + pad + mgba_w + pad
    sheet_h = pad + row_h * len(native_dumps)
    sheet = Image.new("RGB", (sheet_w, sheet_h), (24, 24, 28))
    draw = ImageDraw.Draw(sheet)

    for idx, (frame, name) in enumerate(native_dumps):
        y = pad + idx * row_h
        n_path = native_dir / f"{name}.frame.ppm"
        m_path = mgba_dir / f"{name}.ppm"
        m_frame = mgba_frames.get(name, frame)

        draw.text((pad, y + 4), f"{name} (frame {frame}) - Native (cc-windows-harness)", fill=(235, 235, 245))
        draw.text((pad + native_w + pad, y + 4), f"{name} (frame {m_frame}) - mGBA 0.10 (libmgba)", fill=(235, 235, 245))

        if n_path.exists():
            with Image.open(n_path) as im:
                sheet.paste(im.resize((native_w, tile_h), Image.NEAREST), (pad, y + header_h))
        if m_path.exists():
            with Image.open(m_path) as im:
                sheet.paste(im.resize((mgba_w, tile_h), Image.NEAREST), (pad + native_w + pad, y + header_h))

    out_path.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(out_path)
    return out_path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rom", default="C:/progs/msys2/tmp/opencode/rom/CeruleanCrescent.gba")
    parser.add_argument("--exe", default="build-cc-windows-harness/fe8.exe")
    parser.add_argument("--scenario", default="tools/port/scenarios/cc-ch1-smoke.json")
    parser.add_argument("--native-dir", default=None, help="Existing harness run directory containing trace.jsonl and *.frame.ppm")
    parser.add_argument("--mgba-state", type=pathlib.Path, help="Optional local mGBA save state to replay read-only")
    parser.add_argument("--mgba-plan", type=pathlib.Path,
                        help="JSON reference replay with key_spans [start, end, mask] and frames keyed by capture name")
    parser.add_argument("--build-dir", default="build-cc-windows-harness", help="Directory for helper mgba_capture.exe")
    parser.add_argument("--out", default="build-cc-windows-harness/contact_sheet.png")
    parser.add_argument("--scale", type=int, default=2)
    args = parser.parse_args()

    rom = pathlib.Path(args.rom)
    scenario_path = pathlib.Path(args.scenario)
    build_dir = pathlib.Path(args.build_dir)
    out_path = pathlib.Path(args.out)

    scenario = json.loads(scenario_path.read_text())
    if args.native_dir:
        native_dir = pathlib.Path(args.native_dir)
    else:
        native_dir = run_native_smoke(pathlib.Path(args.exe), rom, scenario_path, build_dir / "contact_work")

    key_spans, native_dumps = load_trace_events(native_dir, scenario)
    if not native_dumps:
        raise RuntimeError(f"No dump_screen captures found in {native_dir / 'trace.jsonl'}")

    expected_names = {name for _, name in native_dumps}
    calibrated_spans, calibrated_dumps = build_cc_ch1_mgba_script()
    calibrated_names = {name for _, name in calibrated_dumps}
    if args.mgba_plan:
        plan = json.loads(args.mgba_plan.read_text())
        mgba_spans = plan["key_spans"]
        mgba_dumps = [(plan["frames"][name], name) for _, name in native_dumps]
    elif expected_names and expected_names.issubset(calibrated_names):
        mgba_spans = calibrated_spans
        mgba_dumps = [(fr, name) for fr, name in calibrated_dumps if name in expected_names]
    else:
        mgba_spans = key_spans
        mgba_dumps = native_dumps
    mgba_frames = {name: fr for fr, name in mgba_dumps}

    mgba_exe = ensure_mgba_capture(build_dir)
    with tempfile.TemporaryDirectory(prefix="cc_mgba_", dir=build_dir.resolve()) as tmp:
        mgba_dir = pathlib.Path(tmp)
        script_path = mgba_dir / "script.txt"
        lines = [f"K {s} {e} {k}" for s, e, k in mgba_spans]
        for frame, name in mgba_dumps:
            lines.append(f"D {frame} {(mgba_dir / (name + '.ppm')).as_posix()}")
        script_path.write_text("\n".join(lines) + "\n")

        command = [str(mgba_exe), str(rom), str(script_path)]
        if args.mgba_state:
            command.append(str(args.mgba_state))
        subprocess.run(
            command,
            check=True,
            timeout=60,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        stitch_contact_sheet(native_dir, mgba_dir, native_dumps, mgba_frames, out_path, scale=args.scale)

    print(f"Wrote {out_path} ({len(native_dumps)} pairs)")


if __name__ == "__main__":
    main()
