# Design: E2E Full-Campaign Crash Sweep (Sacred Stones & Cerulean Crescent)

An occasional, fail-fast end-to-end test that plays through every chapter of both
**Sacred Stones (`main`, EU)** and **Cerulean Crescent (`cerulean-crescent`, US hack)**,
runs an optional per-chapter UI / Stat Screen / HelpBox probe, auto-wins on turn 1,
fast-forwards all cutscenes and map/world-map transitions at high speed (≥ 5x real-time,
typically 15x–40x on desktop), and stops immediately on the first crash or engine error
with exact location and stack diagnostics.

## Motivation

Two real PS Vita playtest crashes showed the two failure classes this sweep must catch:

1. **Cutscene / event / transition crashes:** e.g. Sacred Stones Chapter 5's Guiding Ring
   ending calling `EventA6_WmUnitSetOnNode` while `GM_MAIN == NULL` (previously masked in
   harness runs by `#ifdef FE8_TEST_HARNESS` guards, now promoted to `#ifdef PLATFORM_PC`).
2. **Per-chapter UI / Stat Screen / HelpBox crashes:** e.g. Cerulean Crescent Level 1
   opening R-info on Ellerie's 4-line *Fengyan* HelpBox (`HelpBoxTextScroll_OnLoop`
   indexing uninitialized `proc->texts[3]`).

## Architecture

Extend the existing `sweep` harness ([port/src/harness.c](../port/src/harness.c),
[port/game/harness_game.c](../port/game/harness_game.c),
[port/src/harness_config.c](../port/src/harness_config.c),
[port/src/host_sdl2w.cpp](../port/src/host_sdl2w.cpp), and
[tools/port/test_harness.py](../tools/port/test_harness.py)) rather than duplicating
engine/harness plumbing.

### 1. Fast-Forward Execution (≥ 5x Real-Time)

- In `port/src/host_sdl2w.cpp`, harness runs (`sHarness && !sPaceScenario`) already
  disable VSync (`SDL_RenderSetVSync(..., 0)`) and bypass `WaitFrame()` pacing, but still
  run `DrawScene()` + `SDL_RenderPresent()` every single frame.
- Add sweep fast-forward frame batching (`FE8_SWEEP_FF` env var or `"fast_forward": N`
  in sweep JSON, default **8**, minimum **5** when enabled for E2E sweeps):
  - Inside `LoopStep()` (`port/src/host_sdl2w.cpp` around line 2282), when
    `Harness_Active() && !sPaceScenario` and `sSweepFastForward > 1`:
    - Step `Port_GameStep()` up to `N` frames per `LoopStep()` with `sSkipFrame = true`
      for the first `N - 1` frames and `sSkipFrame = false` on the final frame of the
      batch, stopping the batch early whenever `Harness_CapturePending()`,
      `Harness_Status()`, `Port_QuitRequested()`, or a chapter/UI-probe boundary occurs.
    - Never skip GPU draw on `map_ready`, during `probe_ui`, or when a capture/oracle
      check is active (`FE8_GPU_ORACLE=1` forces `N = 1`).
  - Result: `--target sdl` sweeps exercise the real `sdl2w` host and GPU renderer on
    every map/UI probe and every `N`th cutscene frame while running at **~20x–40x
    real-time** on PC (finishing a full ~300k–450k frame campaign in ~1–3 minutes instead
    of 10+ minutes) and **≥ 5x real-time** on physical PS Vita (`--target vita-hw`,
    where skipping `DrawScene()` + `SDL_RenderPresent()` on `N - 1` of every `N` frames
    eliminates the 60 Hz display/GPU bottleneck). `--target headless` already has no SDL
    present and runs at ~25x–40x on PC.

### 2. Cerulean Crescent Campaign Sweep (`E2E-01`)

Add full campaign sweep support under `#ifdef FE8_GAME_CERULEAN`:

- **`src/cc_skills.c` + `include/cc_skills.h`:**
  - Expose `_Bool CcIsChoiceMenuDef(const struct MenuDef *def)` returning
    `def == &sCcChoiceMenuDef` so `Harness_MenuInput` can detect CC cutscene choice menus
    started by `CcAsmc_CallChoiceMenu` (`0x08B88D61`).
- **`port/game/harness_game.c`:**
  - In `Harness_GameEnter`: guard the vanilla SS `sInterlude` check
    (`CHAPTER_CASTLE_FRELIA` / `CHAPTER_L_5`) with `#ifndef FE8_GAME_CERULEAN` so CC
    chapters 5 (`Family Reunion`) and 8 (`Enan`) are treated as real chapters.
  - In `Harness_GameConsumeVictory`: guard the vanilla `CHAPTER_I_10` Beran check with
    `#ifndef FE8_GAME_CERULEAN`.
  - In `AutoRecruit()` / `Harness_GameVerifyRecruits()`: no-op under
    `#ifdef FE8_GAME_CERULEAN` (CC recruits come from its own events, not vanilla
    `sRecruits[]`).
  - In `Harness_MenuInput`: under `#ifdef FE8_GAME_CERULEAN`, when
    `CcIsChoiceMenuDef(route->def)` is active during a sweep, select the configured
    choice index (default `0`, with optional per-chapter override via sweep config for
    branch coverage) and press `A_BUTTON`.
  - In `Harness_GameBoot` / `Harness_ChapterStarted`:
    - Handle CC's fresh-save opening redirect cleanly: Chapter 0 (`Sightseeing`) runs its
      beginning event and redirects via `MNC2 57` to Chapter 57 (`First Blood`) before
      returning to Chapter 0. Record that initial redirect as an interlude/redirect rather
      than failing with `"sweep left chapter 0 before turn-one victory"`.
    - Recognize CC's campaign ending (e.g. `StartCharacterEndings` /
      `StartEndingTurnRecordScreen` / Chapter 62 `MNTS`) and trigger
      `Harness_EndingStarted()` / `Harness_EndingFinished()` cleanly.
  - Verify how every CC hub chapter (`3 Irinde`, `8 Enan`, `12 Irinde II`, `17 The Seahawk`,
    `21 Yalunzar`, `25 Irinde III`, `26 Hunter's Hollow`, `33 Hunter's Hollow II`) exits
    when `EVFLAG_WIN` is set; handle any hub-specific win/exit trigger cleanly under
    `#ifdef FE8_GAME_CERULEAN`.
- **`tools/port/scenarios/cc-campaign.json`:**
  - `mode: "sweep"`, `recruitment: "none"`, `fast_forward: 8`, starting from a fresh save
    through the main CC campaign spine (`57 → 0 → 1 → 2 → 3 → 4 → 5 → 6 → 7 → 8 → 9 → 10
    → 11 → 12 → 13 → 14 → 61 → 15 → 16 → 17 → 18 → 19 → 20 → 21 → 22 → 23 → 24 → 25 → 60
    → 26 → 27 → 28 → 29 → 30 → 31 → 32 → 33 → 35 → 37 → 34 → 36 → 38 → 39 → 62 → Ending`,
    verified against runtime transitions).
  - Fails immediately on any `UNHANDLED ASMC` log line or `EVC_ERROR`.
- **As implemented (`E2E-01`):** the CC scenario uses the single route key `"common"` and
  starts at chapter 0; chapter 57 is the first expected entry. Choice menus always take
  option 0 (no per-chapter override yet). The sweep also required CC ROM-hack parity fixes:
  relocated world-map node and ending tables (`port/data/rom_symbols_cc.txt`), the patched
  leader lookup, a larger map buffer for 30x45 maps, and off-map unit guards.

### 3. Per-Chapter Map-Ready UI & HelpBox Probe (`E2E-02`)

Add an optional `"probe_ui": true` sweep flag (parsed in `port/src/harness_config.c`,
driven by a small state machine in `port/src/harness.c` + `port/game/harness_game.c`)
shared by both `main` and `cerulean-crescent`:

- When `probe_ui` is enabled, after `map_ready` fires and **before** `Win()` is queued:
  1. **Hover units:** Hover the first live visible blue unit (`Harness_HoverUnit(FACTION_BLUE)`),
     step a few frames so the widescreen unit panel renders, then hover the first live
     visible enemy unit (if any) for a few frames, then return to the blue unit.
  2. **Stat Screen & HelpBox cycle:** Open the Stat Screen (`R_BUTTON`), wait for
     `gProcScr_StatScreen` to settle, flip to Page 1 (Items, `DPAD_RIGHT`), press
     `R_BUTTON` to open R-info HelpBox on item slot 0, step through item slots
     (`DPAD_DOWN` for each equipped item, up to 5) waiting enough frames for
     `HelpBoxTextScroll_OnLoop` to finish drawing all lines (including 4–5 line CC
     descriptions like *Fengyan*), then flip to Page 2 / skills (if present) and open
     R-info there, then press `B_BUTTON` to close HelpBox and `B_BUTTON` to close Stat
     Screen cleanly back to `PlayerPhase_MainIdle`.
  3. **Trace record:** Emit `{"type":"ui_probe","chapter_id":...,"items_checked":...}`
     in `trace.jsonl`, then proceed directly to turn-1 `Win()`.
- Bounded step budget (~120–180 frames per chapter ≈ < 0.5s per chapter at desktop
  unthrottled speed) with a timeout fallback error if Stat Screen or HelpBox fails to
  open/close cleanly.

- **As implemented (`E2E-02`):** `probe_ui` is a top-level scenario key (or `FE8_SWEEP_PROBE_UI=1`),
  used by sweeps only. The probed blue unit is the first visible one that can still act (on CC's
  First Blood that is Ellerie, so *Fengyan* is opened). Pages are probed as items, ranks, then page
  0 (CC skill boxes). Each wait is limited to 300 frames; a whole probe takes ~220-380 frames, all
  drawn. The `ui_probe` record has `unit_id`, `charId`, `enemy_id`, `items`, `items_checked`,
  `skills_checked` and `frames`.

### 4. Unified Fail-Fast E2E Runner — PC & PS Vita (`E2E-03`)

Add `tools/port/e2e_campaign.py` (synced to both `main` and `cerulean-crescent`),
supporting `--target sdl` (PC GPU, default), `--target headless` (PC logic-only), and
`--target vita-hw` (physical PS Vita over VitaCompanion FTP/CMD):

```powershell
# Run both SS and CC full campaigns on PC SDL GPU build at >=8x fast-forward with UI probes
python tools/port/e2e_campaign.py --game both --target sdl --fast-forward 8 --probe-ui

# Run only CC or only SS on PC, or use headless for ultra-fast logic-only sweep
python tools/port/e2e_campaign.py --game cc --target sdl --fast-forward 8 --probe-ui
python tools/port/e2e_campaign.py --game ss --target headless

# Run on physical PS Vita (192.168.0.148 by default or --vita-ip)
python tools/port/e2e_campaign.py --game both --target vita-hw --vita-ip 192.168.0.148 --fast-forward 8 --probe-ui
```

- **Fail-fast (`--stop-on-fail`, default ON):** Stops immediately on the first failing
  route/game (crash/signal, `EVC_ERROR`, unhandled CC ASMC, chapter deadline/hang,
  unexpected chapter sequence, or GPU fallback on `--target sdl` / `--target vita-hw`).
- **PC mode (`--target sdl` / `--target headless`):**
  - Auto-locates builds & ROMs across sibling worktrees (`C:/progs/super-sacred-stones`
    for SS, `C:/progs/super-sacred-stones-cc` for CC, overrideable via `--ss-repo` /
    `--cc-repo` / `--ss-rom` / `--cc-rom`), always running under `gdb` on the hidden
    Windows test desktop (`FE8_NO_AUDIO=1`, `SDL_AUDIO_DRIVER=dummy`) with isolated output
    dirs (`build-*/e2e-campaign/`).
- **PS Vita hardware mode (`--target vita-hw`):**
  - Reuses the existing Vita test-harness pipeline (`tools/port/test_harness.py`'s
    `run_vita_hw` and `tools/vita/deploy.py` with the `FE8TEST01` test VPK — never
    touching the user's release `FE8GMEU01` / `FECCUS001` apps or `ux0:data/` saves).
  - **Vita nosleep (auto-suspend prevention):** In `port/src/host_sdl2w.cpp`, include
    `<psp2/kernel/processmgr.h>` under `#ifdef __vita__` and call
    `sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT)` periodically (e.g. every ~60
    `LoopStep()` ticks / ~1 s) whenever `Harness_Active()` is true in
    `FE8_TEST_HARNESS` builds. This resets the Vita's auto-suspend, OLED-off, and
    OLED-dimming timers so multi-minute unattended E2E sweeps never sleep mid-run.
  - Builds/selects the Vita test harness (`build-vita-test-eu` for SS,
    `build-cc-vita-test` for CC), uploads `eboot.bin` + `scenario.json` (with
    `"fast_forward"` and `"probe_ui"` baked in) to `ux0:data/fe8-test/`, launches
    `FE8TEST01` via VitaCompanion, monitors completion/crash, and pulls `trace.jsonl`,
    `status.json`, and `harness.log`.
  - **Vita crash-dump symbolization:** On a Vita crash/reboot/unexpected exit, checks
    `ux0:data/psp2core-*.psp2dmp` for new dumps created since launch, downloads the dump,
    extracts `PC` / `LR` / `SP` / `FAR` / faulting thread + registers, and symbolizes
    against `build-*-vita-test/fe8.elf` via `arm-vita-eabi-addr2line` directly into
    `e2e-report.md` and `e2e-report.json`.
  - **Vita build target for CC:** Uses the `cc-vita-test` preset (`build-cc-vita-test`,
    `-DFE8_GAME_CERULEAN=ON -DFE8_TEST_HARNESS=ON`) alongside vanilla SS
    (`build-vita-test-eu`), both targeting `FE8TEST01` so player saves are completely
    isolated.
- **Rich failure report (`e2e-report.md` + `e2e-report.json`):**
  - Target (`sdl`, `headless`, or `vita-hw`), game, route, **chapter ID + human chapter
    name**, visit count, frame, turn, phase.
  - Failure category (`CRASH`, `EVENT_ERROR`, `UNHANDLED_ASMC`, `DEADLINE_HANG`, `GPU_FALLBACK`).
  - On PC: `gdb` signal, top backtrace frames (`function @ file:line`), faulting address/registers.
  - On Vita: `psp2core-*.psp2dmp` path, `PC` / `LR` / `FAR`, symbolized `addr2line` frames.
  - Active `Proc` tree and `EventEngine` script/command from `Harness_GameDiagnostic`.
  - Last 10 `trace.jsonl` records.
- **Pass summary:** Per-chapter table (chapter ID, name, frames, UI probe items checked,
  GPU %, effective speed multiplier vs 60 Hz, wall time).
- Document PC and Vita usage in `docs/DESKTOP.md` and `docs/VITA.md`.

### 5. Physical PS Vita Hardware Verification (`E2E-04`)

- Build `build-vita-test-eu` (SS) and `build-cc-vita-test` (CC) with `arm-vita-eabi-gcc`.
- Run `e2e_campaign.py --target vita-hw --vita-ip 192.168.0.148 --fast-forward 8 --probe-ui`
  on physical PS Vita for both SS and CC, verifying ≥ 5x effective speed, zero crashes,
  clean `trace.jsonl` + `e2e-report.md`, and intact player saves in `ux0:data/`.

## OMCL Task Breakdown

| ID | Scope | Summary |
| --- | --- | --- |
| `E2E-01` | `cerulean-crescent` | Fast-forward sweep batching (`FE8_SWEEP_FF` / `fast_forward` ≥ 5x, PC + Vita), CC sweep hooks (`CcIsChoiceMenuDef`, Ch 0→57 redirect, CC ending, skip vanilla SS assumptions), `cc-campaign.json`, full CC sweep green. |
| `E2E-02` | `cerulean-crescent` (+ sync to `main`) | Optional per-chapter `probe_ui` (unit hover + Stat Screen + item/skill R-info HelpBox cycle) in `harness_config.c`, `harness.c`, `harness_game.c`; verify on SS and CC. |
| `E2E-03` | `cerulean-crescent` (+ sync to `main`) | Unified fail-fast `tools/port/e2e_campaign.py` runner for PC (`sdl`/`headless`) **and** PS Vita (`--target vita-hw` via `FE8TEST01` + `psp2dmp` symbolization), CC Vita test build (`build-cc-vita-test`), structured crash/location reporting, docs, and PC verification. |
| `E2E-04` | `cerulean-crescent` + `main` + Vita HW | Build & run `--target vita-hw` E2E campaign sweeps (SS + CC, `fast_forward >= 8`, `--probe-ui`) on the physical PS Vita (`192.168.0.148`), verify ≥ 5x speed, clean reports, and untouched player saves. |
