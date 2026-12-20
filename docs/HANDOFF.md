# Handoff: sdl2w port and GPU renderer (state at 2026-12-19)

Written by the previous facilitator agent so the next one can pick up the work. The authoritative design is
`docs/DESIGN-SDL2W-PORT.md`; the task queue is `.omcl/queue.json` (run with OMCL, `C:/progs/omcl`).

## Where things stand

- **Desktop frontend:** fully on sdl2w (SDL3, Android and the second screen are gone). Windows build:
  `cmake --preset windows && cmake --build build-windows` (play build `build-windows/fe8.exe [--skip-intro]`),
  harness build preset `windows-harness`, headless build `build-headless-eu` (clang, `FE8_HOST=headless`).
- **sdl2w:** the bmin version (classic headers only), pinned to sdl2w `main` `9e37cc5` and bmin `e60f65b`
  in `CMakeLists.txt`. vortexxe, zag2000 and scoundrel are pinned to the std-type sdl2w `d75745d` (pushed).
  carcer-wayward-world pins `experiment/cpp-modules` by commit.
- **GPU renderer (port/gpu/):** on by default, software PPU kept as the headless renderer and the oracle.
  Phase 4 done (R9-01..R9-04). Phase 5: R10-01 (coverage scenarios + per-reason baseline table in the design doc)
  and R10-02 (affine BGs/sprites, mid-frame register changes, commit `6477000`) done. About 87 % of frames are
  GPU-drawn before R10-03.
- **Side bars (widescreen pillars / right panel):** reworked and owner-approved: they follow fades, hold across
  cuts, never brighten over a (nearly) black picture, no bars during the chapter-start animation, the title exit fade
  follows its own timer, white fades ease out, textured panel, battle-animation portraits. Code:
  `port/src/widescreen.c` (`UpdateSideLevel`/`ShadeSides`), `port/src/unit_panel.c`, `port/game/unit_panel_assets.c`.
  Merged to main (`03020d8`, `c9c06e1`). Do not regress them.

## In flight: R10-03 (BLOCKED, uncommitted work in the tree)

R10-03 = remaining colour effects, the sprite priority quirk and tinted sprites on the GPU. Its work is
**uncommitted in the main working tree**: `port/gpu/gpu.c`, `gpu.h`, `gpu_render.cpp`, `tools/port/gpu_render_test.cpp`,
new `port/gpu/test_exact.inc`, `docs/DESIGN-SDL2W-PORT.md` (plus `.omcl/queue.json` bookkeeping). Both full sweeps pass
(52 runs, 0 oracle mismatches) and the coverage table matches. The last review (Sol) blocked on:

1. **Backdrop double blend (real bug):** `PlanRegion` (gpu_render.cpp ~1048) can blend BG0 against the backdrop after
   the backdrop already blended with itself; red 123 where the PPU formula gives 112 (32,061 pixels one level past the
   tolerance in Sol's Direct3D 11 fixture). Fix: use the raw backdrop as the lower contribution (or route via the render
   target path); add the case to the independent fixture suite in `fe8_gpu_render_test` and run the colour-effect
   fixtures on Direct3D 11.
2. **Minor:** the per-recipe colour-mod reset of the cached mask (~1540) ignores the SDL return value; check it and
   reject the pending GPU frame on failure.
3. **Minor:** `docs/DESIGN-SDL2W-PORT.md` ~203 still says EVA+EVB < 16 stays on software, and the test description says
   15 scenes (the fixture has 17).

Recommended: `omcl.py unblock R10-03 --reset-attempts --note "<keep the tree's work; fix exactly the three items>"`,
then run R10-03 and R10-04 (see "Running the queue"). Then R10-04 (mosaic, OBJ window, remove the software fallback
from the frontend; gate = 100 % GPU frames, oracle-clean). After phase 5: Linux, Vita (first GPU measurement on the
Vita; check bmin builds with VitaSDK), Web, cleanup (includes parked P8-10).

## Running the queue

- Owner's current choice for R10: **Sonnet implements, Sol (Codex) reviews**:
  `python C:/progs/omcl/omcl.py run --task R10-03 --implementor-runner claude --reviewer-runner codex --timeout 5400 --auto-commit`
- Always launch game-running work on the hidden desktop: `python tools/dev/run_on_test_desktop.py <exe> [args]`
  (wrap the omcl command, a bash script, or the Codex CLI with it). `tools/dev/omcl_chain_example.sh` chains tasks and
  stops at the first one that is not `done`.
- R10-03/R10-04 instructions split checks: the implementor runs builds, both GPU unit tests, affected scenarios and the
  smoke set; the reviewer runs the full sweeps. Use `--jobs 2` (the machine runs other GPU/CPU-heavy software).
- Full regression after an approval (the reviewer sometimes skips parts; verify yourself):
  three builds warning-free; `build-headless-eu/fe8_gpu_test.exe`; `build-windows-harness/fe8_gpu_render_test.exe`
  (run from that folder); every scenario in `tools/port/scenarios` except `campaign` and `vita-perf-*` with
  `python tools/port/test_harness.py --target sdl --oracle --rom <EU ROM> --jobs 2 --out <dir> --scenario ...` and
  without `--oracle`; `--starter --exe build-headless-eu/fe8_headless.exe`; `FE8_GPU_BREAK=1` on one scenario must fail.
  EU ROM: `C:\progs\msys2\tmp\opencode\rom\Fire Emblem - The Sacred Stones (Europe) (En,Fr,De,Es,It).gba`.
- Side-bar check: `FE8_WIDE_TRACE=1` with `tools/dev/wide-sweep-284.json` and `wide-sweep-320.json`, then
  `python tools/dev/side_bar_flicker.py <run>/run.log` must report 0 abrupt side jumps and 0 short dark blinks;
  `wide-title-menu`, `wide-chapter-intro` and `eu-class-reel-wide` must pass.
- Codex CLI for work outside the queue (owner used it for side-bar fixes, in a separate worktree):
  `codex exec -C <worktree> -m gpt-6.2-sol --color never --approve-for-me -c 'model_reasoning_effort="medium"' -o <last.md> - < prompt.md`.

## Rules and pitfalls learned

- **Never launch a normal (non-scenario) `fe8.exe` for tests.** It reads and writes the owner's real profile in
  `%APPDATA%/fire-emblem-ss-recomp` (a timing run once rewrote the save). Use scenario mode; `FE8_PACE_SCENARIO=1` for
  real-time pacing.
- **OMCL loads the queue once per run and rewrites it from memory**: queue edits made while a run is active are lost.
  Edit between runs.
- When Codex fails before writing a verdict, OMCL can reuse a stale `reviewer_codex_last.json`; check its timestamp and
  `reviewer_stderr.log` for usage-limit errors. Usage-limit (429) failures are infrastructure: unblock with
  `--reset-attempts` and a note saying the partial work is in the tree.
- Backslash escapes inside Python strings in Bash heredocs have come out as real NUL/newline bytes; build such text with
  `chr()` or write scripts with a file editor, and grep edited files for NUL.
- `core.autocrlf` is `input` (owner's global); repos store LF. Check `git diff --ignore-cr-at-eol --stat` before pushing.
- Ask the owner before pushing anything or touching other repos. The owner merges sdl2w PRs.
- The scratch worktree `C:/progs/super-sacred-stones-ui` (branch `ui-whitefade`, merged) can be removed.
