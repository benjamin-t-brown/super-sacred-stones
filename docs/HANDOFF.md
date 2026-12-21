# Handoff: sdl2w port, GPU renderer, and PS Vita (state at 2026-12-21)

Written by the facilitator agent so the next session can pick up cleanly. The authoritative design is
`docs/DESIGN-SDL2W-PORT.md`; the task queue is `.omcl/queue.json` (run with OMCL, `C:/progs/omcl`).

## Where things stand

- **Desktop frontend:** fully on sdl2w (SDL3, Android and the second screen are gone). Windows build:
  `cmake --preset windows && cmake --build build-windows` (play build `build-windows/fe8.exe [--skip-intro]`),
  harness build preset `windows-harness`, headless build `build-headless-eu` (clang, `FE8_HOST=headless`).
- **sdl2w / bmin:** pinned to sdl2w `main` `9e37cc5` and bmin `experiment/cpp-modules` `074285f` (PR #1 merged:
  32-bit `size_t` overload guard in `StringStream` for VitaSDK/WASM; local checkout `C:/progs/bmin-074285f`).
- **GPU renderer (port/gpu/):** Phase 4 (`R9-01..R9-04`) and Phase 5 (`R10-01..R10-04`) complete and verified:
  **100% GPU frames** across all 52 desktop SDL runs (324,661/324,661, 0 oracle mismatches, 0 fallbacks), software
  presentation fallback removed from `sdl2w`.
- **PS Vita (`V11-01..V11-05`):** complete and verified on physical Vita hardware (`192.168.0.148`):
  - Presets `vita` (`build-vita-eu/fe8.vpk`, release) and `vita-test` (`build-vita-test-eu/fe8.vpk`).
  - Locked **60 fps** (`16.74 ms` avg, 0 slow frames >20 ms, 0 audio underruns) across all paced workloads
    (`map`, `battle-anim`, `battle-map`, `save`, `title`, `level-up`, `menu`, `ending`), zero-target-switch GXM
    exact-path resolve, async `settings.ini` save, and non-reference GPU threat/danger indicators.
- **Recent QoL & bug fixes (committed on `main`):**
  - Vita `touch_controls` defaults to `off` and rear touchpad ignored (`291fffc`).
  - Vita fast-forward defaults to **Triangle (`north`)** (`4e91031`).
  - Unit Panel no longer snaps to stale `gActiveUnit` when opening the map menu on an empty tile (`929391b`).
  - Subtle floating pink support hearts (~1.6s) when adjacent units gain support points on Turn 2+ (`fd3765f`, `c8ff164`).
  - Game Over screen centered with pure black sides / no bezel bars (`6d52331`).
  - **Start** button skips Enemy/NPC Phase (`gProcScr_CpPhase`) and Player Phase combat animations with smooth fade to
    black + centered label, stopping immediately on Player Phase, blue unit death/lethal battle, dialogue/events,
    Game Over, or Start/B (`4b3d55a`, `947f851`, `2e9183c`).
  - Fixed vanilla GBA out-of-bounds reads in `AiGetFriendZoneCombatScoreComponent` (`f6e62e0`) and
    `RefreshUnitsOnBmMap` (`11bcad2`, `84f9468`).
- **Remaining roadmap phases:** Linux (Phase 6), Web/WASM (Phase 8), Cleanup & Docs (Phase 9, including parked `P8-10`
  and removing merged worktree `C:/progs/super-sacred-stones-ui`), and the future mod/campaign loader & authoring suite.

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

## Shelved / Future Backlog (2026-12-20)

- **Test suite efficiency & token-reduction pass (shelved for now):**
  - Consolidate redundant Vita scenarios (many repeat the same boot/intro/quit/FTP cycle) into fewer continuous runs.
  - Strictly split implementor vs. reviewer verification so implementors only run targeted checks while iterating and reviewers run the broader regression once.
  - Default desktop harness runs to `--jobs 10` (approved by owner).
- **Long-term direction:** keep Sacred Stones' authentic feel, UI, sprites, and Super Sacred Stones QoL mods, and build toward a clean runtime mod/campaign pack loader + scenario authoring suite on top of this engine.
