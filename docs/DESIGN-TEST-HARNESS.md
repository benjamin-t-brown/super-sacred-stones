# Headless scenario and campaign test harness

This design covers focused map and party tests, individual recruitment events, and
continuous campaign sweeps through the ending. The entry points below are proposed
for implementation after the design gate.

## Entry points and isolation

```text
fe8_headless --rom ROM --scenario SCENARIO.json --out RUN_DIR [--save RUN_DIR/run.sav]
fe8 --scenario SCENARIO.json --out RUN_DIR [--save RUN_DIR/run.sav] [--rom ROM]
python tools/port/test_harness.py --target headless|sdl|vita3k --exe EXE --rom ROM \
  --scenario SCENARIO.json --out BUILD_DIR/runs [--gdb GDB] [--jobs N] [--vpk VPK]
python tools/port/test_harness.py --target vita3k --install-vpk --vpk BUILD/fe8.vpk
```

- `FE8_TEST_HARNESS` enables the scenario harness in test builds. It is always
  enabled for the headless host and defaults off for SDL desktop/Vita; a Vita
  build with `FE8_VITA_TEST=ON` turns it on. Release SDL/Vita builds compile
  out all harness game hooks and host code. Desktop SDL scenario runs use the
  same flags as headless, skip real-time pacing, present only every 4th frame
  plus captures, and exit with the harness status.
- On Vita the harness runs only when `ux0:data/super-sacred-stones/test/scenario.json`
  exists. Relative fixture paths resolve against that directory and artifacts
  are written to `ux0:data/super-sacred-stones/test/run/`. The Vita3K runner
  target owns only `scenario.json`, `run/` and `fixtures/` there: it clears
  `run/` and `fixtures/`, stages each save fixture as `fixtures/<name>` (so it
  cannot collide with `scenario.json`), leaves other files alone, launches the
  portable Vita3K with `--frontend sdl --installed-path FE8GMEU01` minimized
  without taking focus, waits for the app to exit (or `wall_seconds`), copies
  `run/` back, and evaluates assertions and reports wall time like headless.
  It uses `build-vita-emulator/portable` and can install or refresh a VPK in
  `ux0/app/FE8GMEU01` through `--install-vpk`. Without `--vpk` that helper only
  selects `build-vita-test-eu/fe8.vpk` and otherwise requires an explicit VPK.
  It validates the archive's `TITLE_ID` and paths, extracts into a staging
  directory, and replaces the installed title only after extraction succeeds.
  During a scenario launch the runner temporarily sets the portable emulator's
  `disable-surface-sync` to `false` so the guest CPU display readback sees the
  completed rendered frame, and `audio-volume` to `0` so runs are silent (the
  game still mixes audio, so the m4a paths stay exercised), then restores the
  original configuration.
  No synthetic OS keystrokes or window-focus automation are used; started
  emulator processes are killed on timeout or teardown.
- On Windows the `sdl` and `vita3k` targets relaunch the runner on a private,
  never-shown desktop (`fe8-tests`), so the game and emulator windows open there
  and do not interrupt whoever is using the machine. A kill-on-close job ties the
  relaunched runner to the original. `--visible` keeps them on the current
  desktop. The `sdl` target also passes `--no-audio`.
- Ordinary `save.path` fixtures resolve relative to their source scenario and
  fail when missing. A chained scenario can instead use
  `{"source":"file","from_scenario":"producer.json","slot":N}`. The producer
  scenario must be selected exactly once in the same runner invocation; it runs
  first, and the consumer reads the producer's successful `run.sav` directly.
  A failed producer blocks consumers without running them; there is no shared
  fallback save path between runs.

- The C host owns validated scenario execution, engine hooks, and frame capture.
  The Python runner expands a sweep into one run per route, creates a unique
  working directory per run, supervises each process, and evaluates assertions
  against its JSON Lines trace. It uses argument arrays so paths with spaces work.
  Each route has its own save, input plan, log, and artifact directory.
- Direct headless runs use the same scenario format and emit the same observations
  for debugging. Their exit status covers execution, including host errors and
  frame deadlines. The runner also enforces all scenario assertions and the wall
  watchdog, and returns nonzero if any run fails.
- In scenario mode, the scenario owns frame limits, keys, saves, and renderer
  settings. `--save` can name the writable save destination inside the run
  directory and defaults to `RUN_DIR/run.sav`. Reject an existing destination,
  conflicting CLI switches (`--frames`, `--press`, `--width` and related
  toggles), and `--state-save`/`--state-load`. Existing invocations without
  `--scenario` retain their behavior. Scenario startup takes precedence over
  `FE8_WARP`. Periodic capture defaults off in scenario mode.
- Compile the adapter into `fe8_headless` and into SDL/Vita executables when
  `FE8_TEST_HARNESS` is enabled, and gate game-side call sites with the same
  compile definition. Release SDL/Vita and GBA builds compile out the hooks.
  Keep the JSON parser, schedules, once-only state,
  and trace buffers in host heap or ordinary host storage excluded from
  `port/src/savestate.c` capture. The only persistent game changes travel
  through the normal SRAM save API. Save states and SRAM layouts stay compatible.
- Preserve the existing fixed mappings for EWRAM `0x02000000`, IWRAM
  `0x03000000`, IO `0x04000000`, palette `0x05000000`, VRAM `0x06000000`,
  OAM `0x07000000`, ROM `0x08000000`, and SRAM `0x0E000000`. Windows
  keeps `FE8_IMAGE_BASE=0x10000000` and disables ASLR, dynamic base and high
  entropy VA. Guard Windows-specific C and CMake paths with `_WIN32` and
  `if(WIN32)`, respectively, and preserve POSIX paths and ELF linker flags.
  Use the selected build's accepted US or EU ROM and retain ROMs and artifacts
  locally. Place runs in an ignored build directory such as `build-headless-eu/`.

## Scenario schema v1

UTF-8 JSON with one top-level object. The following tables define the accepted
keys. Reject duplicate or unknown keys, wrong types, unsupported versions, and
out-of-range values with the JSON path and offending value before boot whenever
possible. Validate ROM table IDs after ROM acceptance and map-dependent data at
the requested checkpoint. IDs are decimal JSON integers. Offsets and coordinates
are zero-based. All frame counts are integers. A route run always receives a
normalized single-route scenario.

| Key | Type and semantics |
| --- | --- |
| `version` | Required integer, `1`. |
| `mode` | Required `"scenario"` or `"sweep"`. |
| `save` | Required `{"source":"new","slot":0}`, `{"source":"file","path":"fixture.sav","slot":0}`, or chained `{"source":"file","from_scenario":"producer.json","slot":0}`. Slots are 0–2. Resolve file input paths relative to the scenario file before changing the working directory; fail if a file fixture is missing. `from_scenario` is resolved by the Python runner to the producer run's own `run.sav`. |
| `start` | Required object described below. |
| `display` | Optional `{widescreen, width, unit_panel, map_battle_stats, threat_indicators}`. Boolean flags default false. Width defaults to 240 or 284 with widescreen, and must be an integer accepted by the port width setter. Reject conflicting width and widescreen choices and panel mode below 284 pixels. |
| `settings` | Optional object of INI sections (`{"video":{"engage_indicators":true}}`) written by `tools/port/test_harness.py` as the run's `settings.ini` before launch (sdl and vita3k targets). Values are booleans, integers or strings. Scenario runs of the SDL frontend keep `settings.ini` and save states in the run directory and never read or write the player's own files; without `settings` the game starts from defaults. The runner keeps the staged file as `settings.initial.ini`; the game leaves its final `settings.ini` next to it. |
| `seed` | Optional nonnegative signed 32-bit integer, default 1. Seed the native game and world-map RNG initialization consistently before the first transition, and log the effective seed. |
| `limits` | Optional positive integers `{frames, step_frames, wall_seconds}`. Defaults are 200000 frames, 12000 frames per pending transition or async step, and 180 wall seconds per run. |
| `sweep` | Required in sweep mode only. `{routes, recruitment, expected_chapters, advance}` described below. |
| `steps` | Optional ordered array of checkpoint/operation objects, default empty. |
| `assertions` | Optional array of assertions described below, default empty. |
| `expect` | Optional `{"exit_status":N}` (0–5, default 0) for scenarios that intentionally fail before boot. The runner requires the matching host status and error trace status instead of success, and does not print expected error records as failures. |

`start.chapter_id` is required for new games and optional for loaded saves
(omitted means the slot's chapter). Accept every ROM-backed playable map ID
including split maps, Tower, Ruins, and optional maps. Validate the map and
event group and reject placeholder or sentinel IDs. `difficulty` is
`easy|normal|hard`, `route` is `common|eirika|ephraim`, `gold` is
0–999999, `turn` is 1–65535, and `animations` is boolean. New games default
to normal, zero gold, turn 1 and animations on. Infer the route for a
route-specific map and otherwise default to common for the shared story.
Require an explicit route if a map needs a route and has no unique mapping.
Reject a route-specific map with a conflicting route. For loaded games,
omitted difficulty, gold, route and animation settings inherit from the slot,
with route inference when a warp targets a different route. A loaded chapter
save still starts a fresh battle on turn 1 unless overridden. Explicit turn
overrides set the counter at `map_ready`. Use real turns to exercise preceding
turn events. Optional `language` is `en|fr|de|es|it`, defaulting to the
slot's language for a file or English for a new game. US accepts `en` only.
Optional `resume_suspend` (boolean, default false) boots straight into the
slot's suspend data through the same load path as Resume Chapter (the fixture
must contain a valid suspend block whose saved `gameSaveSlot` matches `save.slot`).
A resume omits the seed initialization so the regular RNG state restored from
the suspend block stays intact, and preserves the saved turn unless an explicit
`start.turn` override is supplied. Explicit chapter, difficulty, route, gold,
animation and language overrides are applied after restoring the suspend data
just like loaded chapter saves; omitted fields inherit the saved state.

Each step is `{id, at, op, ...}`. IDs are unique nonempty strings. `at` is
either `{"chapter_id":N,"milestone":"map_ready","visit":1}` or
`{"frame":N}`. The milestone fires once per chapter entry, after the intro,
preparations, initial phase events and map unit loads, at the first idle
blue-phase input point. `visit` defaults to 1 and counts entries into that
chapter ID. `frame` is the absolute `Port_FrameCount()` at the main-loop
boundary immediately before the next engine update. If an operation needs an
idle map and that boundary is unsafe, fail with the active state at the requested
frame. An exact-frame step never slides to a later frame.

A step may instead use `"milestone":"prep_ready"`, which fires when the chapter's
Battle Preparations main menu is waiting for input (before `map_ready`). While
such steps remain, automatic advance does not press Start to leave the screen.
`edit_units` may also run at `prep_ready`, for example to give a unit the items
the item screens need.
End the run with a `stop` step if the scenario does not go on to the battle.

| Operation | Additional keys |
| --- | --- |
| `edit_units` | `units`, a nonempty array of unit edit records applied as one batch at a safe map boundary. |
| `map_event` | `trigger`, a selector described under recruitment. Optional `expect_join` lists PIDs that must be living blue units when the event and its popup drain. |
| `press` | `keys` in the format accepted by the existing `--press` parser, and positive `frames`. Scenario parsing additionally accepts `x/X/y/Y` for virtual right-stick directions (`rightx`/`righty` + or -) so Vita tests can drive analog fast-forward bindings. On SDL frontend test builds (sdl and vita3k targets) pressed keys also drive the controller combos: L+R+Select or Select+Start opens the options menu (then driven as a virtual gamepad), L+R+Up saves and L+R+Down loads a save state; combo buttons do not reach the game. `savestate-combo.json` covers them; the headless host has no save-state hotkeys. Inject starting with the next key poll. Scheduled presses take priority over automatic prompt advancement. |
| `win` | Optional `recruitment` (`natural` or `auto`, default `natural`). Requires a live map and delegates to the chapter victory hook. |
| `dump_ppm` | `name`, a basename containing only letters, digits, underscores or hyphens, unique per run. Capture the first presentation after dispatch and record the actual rendered frame. |
| `tap` | `x` (0-239), `y` (0-159) in GBA screen pixels, and positive `frames` to let the game react before the next step; optional `touch: true` sends a front-touch with the Automatic touch pad hidden over one of its buttons, and fails the run unless the contact stays out of the pad exactly when a screen is taking taps; optional `pad: true` sends the mouse click with the touch pad shown over that point (it must still reach the game). The sdl target feeds a synthetic left click (Vita: front-touch) through the host's real window-to-GBA mapping; headless queues the tap directly. On every target the game drops a tap unless a screen with R-info is waiting for input (with or without its HelpBox open). `help-box.json` covers the stat screen's click-to-inspect; `help-box-menus.json`, `help-box-unit-list.json`, `help-box-prep.json` and `help-box-prep-items.json` cover the other screens. |
| `dump_screen` | `name`, same basename rules. Capture the first final presented host output after dispatch through the renderer's completed-output readback (including window letterbox/pillarbox bars, effects and any ImGui overlay) and record its actual dimensions. Fail the scenario if renderer readback is unavailable or returns a black frame instead of substituting the raw game buffer. |
| `suspend` | No additional keys. At a safe map boundary perform the game's own suspend save (player-idle suspend point). |
| `stop` | No additional keys. End an isolated scenario after due observations and captures. Omit in sweep mode, which stops at the verified ending. |

At each boundary, process due steps in the given order, completing synchronous
edits before observations and the next update. A start-checkpoint sequence can
contain asynchronous operations such as a Talk followed by Visit or victory.
Resume it at the next safe boundary after the previous action completes.
Absolute-frame steps remain independently scheduled and fail if a conflicting
action is active. Fail on missed checkpoints, incomplete operations or a normal
exit with required observations pending. A scenario without `stop` runs its
configured frame interval. A sweep that hits the frame limit fails.

### Unit and item records

A record is `{op, select?, charId?, classId?, faction?, level?, exp?, stats?,
ranks?, items?, x?, y?, deployment?}`. The operation is one of the following.

| Operation | Identity and defaults |
| --- | --- |
| `add` | Requires `charId`, `faction` and a coordinate pair for deployment. `classId` defaults to the character's base class. An existing living blue copy of the same PID is a conflict. |
| `edit` | Requires `select`; applies only supplied fields. `charId` is immutable for existing units. Faction changes use `recruit` for blue or `edit` with `faction` for a green/red transfer. |
| `recruit` | Requires `select` for a living unit, or `charId` and a coordinate pair for a new deployed blue unit. Destination is always blue. Reapplying to a living blue unit updates supplied fields in place. Use `deployment:"reserve"` for a new undeployed blue unit. |

- `select` is either `{unitId}` or `{charId, faction?, x?, y?}`.
  `unitId` is the engine's faction-encoded deployment index and applies to
  the current chapter entry. Require exactly one match. Generic enemies often
  share a PID, so use coordinates or deployment index to disambiguate.
- `faction` is `blue|green|red`. `deployment` is `map|reserve`, default
  `map` for a new unit or the current state for an edit. Reserve is blue
  roster only and has no coordinate override. Map placement uses tile
  coordinates `x,y`, requires both when either is supplied, and must be in
  bounds, occupiable by the final class, and unoccupied in the resulting batch.
- `level` is 1–20 and `exp` is 0–99 or `"disabled"` for the engine's
  disabled-EXP sentinel. Check final class and level restrictions. Default
  a new unit to the base level and faction-appropriate EXP.
- `stats` accepts `hp,maxHp,pow,skl,spd,def,res,lck,con,mov`. HP is current
  HP and defaults to the final max HP for new units. For example,
  `{"hp":1}` weakens a boss without changing its max HP. Require
  `1 <= hp <= maxHp` for living units and enforce the engine's class,
  faction and representation limits. Convert effective con and mov to signed
  bonuses using `UNIT_CON_BASE` and `UNIT_MOV_BASE`. Preserve existing
  effective values across a class edit where valid and require overrides
  for values the resulting class cannot represent.
- `ranks` maps any of `sword,lance,axe,bow,staff,anima,light,dark` to raw
  WEXP 0–251. Omitted ranks retain their initialized or existing values.
  Validate the rank required to equip a weapon when a fixture expects it to
  be usable. Base stats and ranks for new units come from FE8 data.
- `items` replaces all five inventory slots in order and takes zero to five
  `{itemId, uses?}` entries. Omitted uses takes the engine default. For a
  breakable item, require 1 through its max uses and pack the item ID and
  durability in FE8's format. Reject custom uses on unbreakable items. Clear
  trailing slots. To arm an enemy with a Horseslayer or Longbow, place it in
  the first usable weapon slot and supply sufficient lance or bow WEXP.

Validate the whole batch against a projected roster, including faction capacity,
duplicate identities, occupied tiles, and numeric bounds, before writing any
unit. Reuse the initialization routines behind `LoadUnit` and the
`UnitDefinition` defaults, then apply overrides. Preflight free slots with
`GetFreeUnit` rules, including blue slot reservations, before calling
`UnitChangeFaction`, which assumes allocation succeeds. Resolve the new
deployment index after transfer. Reject edits to units involved in an active
action, movement, rescue, or ballista. Keep unit IDs and references consistent,
clear stale targeting UI, and rebuild occupancy, fog, sprites, and relevant
target and range caches through existing map helpers such as
`RefreshEntityBmMaps` and `RefreshUnitSprites`. Log old and new slot IDs
after each move between factions. Standard chapter saves preserve the fields FE8
normally packs for blue roster units. Map-only enemies, deployment coordinates
and fields beyond the save format's representable ranges require explicit
scenario edits on replay. Validate persistent fixture values against the packed
format, including its six-bit item uses and saved blue slot range.

## Hook protocol and lifecycle

1. **Boot.** Validate the scenario, ROM and destination before touching SRAM.
   For `source:file`, copy the exact-size SRAM file to the isolated destination,
   verify the selected game slot's magic and checksum with `IsSaveValid`, then
   `ReadGameSave`. Preserve stored blue units, permanent flags and world-map
   state as the fixture baseline. For `source:new`, initialize global save
   metadata and call `WriteNewGameSave` and `ReadGameSave` on the private
   slot. Use the same difficulty mapping as `SaveMenuWriteNewGame` and
   `InitPlayConfig`. Use `SetPartyGoldAmount` and the existing animation
   option and display setters, and apply the requested EU language at the
   normal language initialization point. Flush SRAM at normal checkpoints and
   clean shutdown. Report failed writes and readback verification.
2. **Enter the map.** An isolated scenario consumes its warp once from
   GameControl after save initialization and before entering the battle-map
   branch. Start via `StartBattleMap` so it initializes terrain, traps,
   beginning events and phase procs. Resolve playable map metadata and story
   versus dungeon/extra-map context before entry. Seed any world-map node state
   needed for `GetBattleMapKind()` to classify a story warp correctly. Use the
   existing chapter-to-node mapping, including route-specific chapter 11 and
   maps without their own normal travel node. A clean midgame warp supplies
   chapter-specific prerequisite roster/flags where required via audited
   fixtures selected by chapter, route and difficulty. A loaded save supplies
   its own prerequisites and takes precedence over fixture defaults. Validate
   those prerequisites before entering the intro and report missing fixture
   data with chapter and PID/flag. Keep fixture initialization separate from
   the map-ready editor so that opening events can safely refer to the seed
   roster before the scenario edits newly loaded map units.
3. **Drive steps.** `Port_HostFrameBoundary` runs after the engine update
   in `src/main.c`. Use it to dispatch due operations when gameplay is idle
   and to capture state. `Port_HostPollKeys` supplies input. `Port_HostPresent`
   records the video frame and writes requested P6 PPMs using the existing
   renderer output, including widescreen, panel and threat overlays. A frame
   presentation can occur inside a blocking engine call. Mutations belong at
   a safe main-loop boundary or at the dedicated game hook, before that update's
   player input processing. Safe map idle requires map and player-phase procs,
   blue phase, and no active event, movement, battle, fade, menu, or prep.
4. **Observe.** Chapter entry increments the visit counter. GameControl,
   battle-map and event hooks publish chapter and phase milestones, route
   selection, event start/end, and popup observations. They copy values into
   host-owned records. Each outbound operation receives a `step` start and
   result record with the same ID. No scenario can call a function by address,
   issue an arbitrary event pointer, or mutate game memory by offset.

### Turn-1 victory and sweep progression

`sweep.routes` is a nonempty unique array of `eirika` and/or `ephraim`.
`sweep.expected_chapters` maps each selected route to its ordered list of
playable story map IDs, starting at the Prologue (or the start of a loaded
continuation). Include chapter 5x, the route's chapter 11 ID and both final
maps. `sweep.recruitment` defaults to `auto` and accepts `natural`.
`sweep.advance` defaults to `prompts` and accepts `manual`.

For full coverage, start each route from a new Prologue save in
`CHAPTER_MODE_COMMON` and enter GameControl's normal world-map branch.
Set the route only through the game's route choice. A continuation uses a
compatible chapter save and retains its route and world-map progress. Reject
an arbitrary direct warp in sweep mode. Define explicit expectations for
story branches and mark optional locations and postgame dungeons as standalone
scenarios with their own expectations.

1. Advance each chapter to the first controllable blue turn, complete any
   scripted map-start work, then account for recruits. The sweep schedules
   exactly one implicit `win` per visit, after its map-ready steps and their
   observations finish. Reject explicit `win` steps in sweep mode. Sweep
   auto-win requires turn 1. Use a focused scenario with an explicit `win`
   to end a map on a later turn. Let the normal procs process opening scenes,
   turn banners, preparations, and intro effects. An unexpected natural win
   must surface as an observable transition rather than receive a second win.
2. Queue the synthetic victory for a safe player-phase tick. Set `EVFLAG_WIN`
   only when dispatching. Reuse the victory branch in
   `PlayerPhase_FinishAction` by extracting its refresh/music,
   `MaybeCallEndEvent_`, and player-phase proc transition sequence into a
   callable helper. The headless hook enters that branch from the idle loop.
   This avoids the unrelated active-unit, canto and action assumptions at
   the front of `PlayerPhase_FinishAction`. `MaybeCallEndEvent_` calls
   `CallEndEvent`, which runs the ROM chapter ending script and updates the
   allies and event state. Record the synthetic trigger once per chapter visit
   before handing control back to the procs. For playable maps with a distinct
   victory path, use a map-kind adapter to its native end hook (including the
   skirmish common end where applicable). Missing adapters fail explicitly
   with chapter and kind. Focused objective tests can instead play the normal
   action sequence to cover seize, rout, boss, or survival objective scripts.
3. Let the chapter ending script choose the next chapter or game completion.
   Run GameControl's normal chapter switch, cleanup and postchapter save,
   world-map wrapper and next chapter initialization. Verify each observed
   `map_ready` against the expected sequence. Treat duplicates, extras,
   incorrect routes and early title returns as failures. The expected sequence
   is an oracle for validation. The input driver selects available story
   destinations using the world-map state and reports ambiguous transitions.
4. The headless clock already runs without real-time pacing. Fast-forward by
   running every update and frame without periodic disk capture, and
   injecting short press/release pairs only at identified prompts.
   `prompts` handles text waits, popups needing acknowledgment, route
   selection, story destinations, preparations and save dialogs using the
   owning proc's state. Preserve rendering and event evaluation, including
   EU popup text resolution. `manual` uses only scheduled input.
   Unknown waits reach a bounded timeout with details of the blocking proc.
5. After the last map, require the played-through transition,
   `CallGameEndingEvent`, event drain, and `StartFinScreen` plus the game-end
   flag. Resolve remaining assertions and emit the final result. Checking
   only the final chapter ID would miss faults in epilogue scripts.

### Map-trigger recruitment

`map_event.trigger` is one of these structured selectors. Resolve it against
the active ROM chapter's event lists and drive the normal dispatch path.

| Kind | Selector and dispatch |
| --- | --- |
| `talk` | `{kind,actor,target}` where actor and target are unit selectors. Validate the active blue actor, adjacency, eligibility and event flag. Use the normal Talk action and `StartCharacterEvent` with its active-unit context. |
| `visit` | `{kind,actor,x,y}`. Require the blue actor at the open village and the eligible Visit action, then use location action dispatch and `StartAvailableTileEvent` so the tile/flag and popup logic run. |
| `turn` | `{kind,turn,faction,ordinal}`. Arm an observation of the selected entry in the current turn-event list and advance actual phases via normal end-turn input until `RunPhaseSwitchEvents` dispatches it. `ordinal` is its zero-based index in that list. |
| `area` | `{kind,actor,x,y,ordinal}`. Drive the selected blue unit's legal move/wait action and require the specified entry from the misc event list to fire through the engine's wait-event checks. |

Record dispatch and completion separately with chapter, list entry, trigger
flag, actor/PID, and roster delta. Match the ROM entry even when its flag is
zero, since zero can occur on multiple events. Preceding scheduled edits or
inputs may place actors, but the dispatch checks still apply. Enforce
normal predicates, flag and tile consumption, and dialogue/popup completion.
Bound missing, already consumed, ambiguous or ineligible triggers and show
which check failed. This path exercises the underlying events and can test
conditions that require later turns.

For a turn-1 sweep, use an audited recruitment table keyed by chapter and
route. Each entry names the joining PID, natural trigger/prerequisites, a
reference to the chapter unit definition for absent units, carry-forward
constraints, and any specific flag updates required by later scripts.
Derive and verify entries against the region's event groups and unit data.
Use starts/turn/area entries to distinguish units already introduced by
chapter logic from optional recruits. At minimum cover these early joins.

| Chapter | Expected accounting |
| --- | --- |
| 2 (`0x02`) | Eirika talks to Ross, then Ross to Garcia. Apply that dependency order in auto mode. |
| 3 (`0x03`) | Neimi joins via the opening flow. Check for her first and account for Colm's scheduled appearance and Neimi-to-Colm Talk even if victory precedes his spawn. |
| 4 (`0x04`) | Account for Artur through the opening flow and Lute through her village. Exercise Visit separately to cover the village script and any resulting dialogue. |
| 5 (`0x06`) | Natasha talks to Joshua. Check her availability and retain Joshua's blue roster entry after the map. |

Extend the table to every route chapter before declaring full campaign
coverage, including delayed Turn/Area joins, route-specific joins and fallback
recruitment on later maps. After scripted recruits settle and before victory,
auto mode leaves living blue units in place, transfers living green/red units
using the party editor, and creates eligible missing units from their normal
join definitions as undeployed blue reserves when the real join expects a
reserve. For a deployed join use a validated tile from the join definition
or a documented alternate, with reserve fallback only when the downstream
script supports it. Clear chapter-only restrictions as specified by the
recruit entry and preserve normal character, inventory and support data.
Honor route, dependencies and defeat/death state. Never duplicate, resurrect,
or silently drop a required recruit. Apply only explicitly audited flag
changes, with chapter and permanent flags kept distinct. Record each PID as
`natural`, `simulated` or `ineligible` with the reason, and fail when an
eligible recruit cannot be carried into the blue roster. Compare the living
blue roster at victory and the next safe chapter point, accounting for
temporary party changes such as chapter 5x. Simulated joins carry roster
state and receive separate coverage from exercised map events.

## Assertions and diagnostics

All assertions have a unique `id` and a `kind` with operands below. The
runner validates the trace against them and reports expected and actual
values and the relevant frame. An unfinished assertion fails at its deadline
or the end of the run. Host and runner measure deadlines from run frame zero.

| Assertion kind | Operands and match |
| --- | --- |
| `reach_chapter` | `chapter_id`, optional `visit` (default 1), optional `turn`, and `by_frame`. Pass on the matching `map_ready` at or before the deadline. |
| `survive_frames` | `frames`. Pass after that many frames complete without a fault. A timeout or crash anywhere in the run still fails the run. |
| `unit` | `at` as for steps, `select`, optional `exists` (default true), and optional `equals` with unit edit fields to compare. Check after due operations at the checkpoint complete, using the normalized stat/rank/item representation above. Items compare in slot order. Ambiguous matches fail even with `exists:false`. |
| `popup` | `chapter_id`, `by_frame`, required `text` and optional `msg_ids` (ordered resolved IDs). Match an exact normalized rendered line in the configured language. |
| `ppm` | `name,width,height`, optional `sha256`. Verify the capture record, P6 header, dimensions and complete RGB payload. Compare a hash of the RGB payload when provided. |
| `capture` | `name`, optional `frame_sha256` (hash of the `NAME.frame.ppm` game-frame RGB payload). Verify a `ppm` trace record exists for the named capture and its P6 file has a valid header and complete RGB payload at its recorded dimensions (for `dump_screen` captures whose size depends on the host). |
| `settings` | `section,key,value`, optional `initial`. Verify the post-run `settings.ini` snapshot has `[section] key = value`; when `initial` is present, also verify the controlled starting `settings.initial.ini` snapshot had that initial value. |
| `campaign_end` | `route,by_frame`. Require the ending milestones and all expected chapter entries. |

Example isolated enemy weapon test. The fixture's deployment ID and unit
class must match the map state reported by the selected build.

```json
{
  "version": 1,
  "mode": "scenario",
  "save": {"source": "new", "slot": 0},
  "start": {
    "chapter_id": 2, "difficulty": "normal", "route": "common",
    "gold": 3000, "turn": 1, "animations": false
  },
  "display": {"widescreen": true, "unit_panel": true, "threat_indicators": true},
  "limits": {"frames": 2400, "step_frames": 1200, "wall_seconds": 30},
  "steps": [
    {
      "id": "equip-enemy",
      "at": {"chapter_id": 2, "milestone": "map_ready"},
      "op": "edit_units",
      "units": [
        {
          "op": "edit", "select": {"unitId": 129}, "classId": 78,
          "stats": {"hp": 1}, "ranks": {"lance": 121},
          "items": [{"itemId": 27, "uses": 9}]
        }
      ]
    },
    {
      "id": "capture",
      "at": {"chapter_id": 2, "milestone": "map_ready"},
      "op": "dump_ppm", "name": "horseslayer"
    }
  ],
  "assertions": [
    {"id": "entered", "kind": "reach_chapter", "chapter_id": 2, "by_frame": 1200},
    {"id": "stable", "kind": "survive_frames", "frames": 2400},
    {
      "id": "weapon", "kind": "unit",
      "at": {"chapter_id": 2, "milestone": "map_ready"},
      "select": {"unitId": 129},
      "equals": {"stats": {"hp": 1}, "items": [{"itemId": 27, "uses": 9}]}
    },
    {"id": "image", "kind": "ppm", "name": "horseslayer", "width": 284, "height": 160}
  ]
}
```

### Trace and failure report

- Write `trace.jsonl` with a schema version and monotonically ordered
  sequence numbers. Every record includes `type,seq,frame,chapter_id,visit,route`
  (nullable chapter before map initialization). Emit `run_start` with executable
  identity, ROM hash, language, seed and normalized scenario identity.
  Emit `milestone`, `step`, `event`, `recruit`, `unit`, `popup`,
  `ppm`, `heartbeat`, `error`, and `run_end` records. Unit records carry
  the assertion ID and match count. Result records include outcome, deadline
  where applicable, and structured details. Flush transitions and bounded
  heartbeats so termination leaves a readable prefix. The runner verifies the
  final result and process exit code and writes `result.json` per run and a
  concise aggregate summary. Preserve stderr and the normalized scenario.
- Emit `battle_start` (actor and target character IDs, the number of combat
  rounds `BattleUnwind` generated, both HP values) when a real battle is
  generated and `battle_end` when its results are applied, so a run can prove
  combat ran and delimit its timing (`--vita-realtime` perf reports use them).
- Capture popups from the actual draw path in `src/popup.c`,
  `src/popup2.c`, and any battle popup path used by the suite. Emit once per
  logical presentation with resolved IDs, source site or popup kind, language,
  and decoded UTF-8 text fragments in display order, including inserted names,
  amounts and item text. Normalize display control codes and whitespace
  consistently with fixture expectations. Copy the decoded text immediately
  because the engine reuses text buffers. Treat an invalid ID, malformed text
  or mismatched localized line as a diagnosable failure even when FE8 survives.
- Track both the in-flight and last completed engine frame, chapter, phase,
  current step, and event script/command position. Update host mirrors at
  frame and lifecycle hooks and retain the last bounded proc tree snapshot.
  Enumerate roots from `gProcTreeRootArray` with traversal and cycle bounds.
  Record parent/child relationships, names, script and current command
  addresses, wait/lock state, and event PC. Snapshot the active proc ancestry
  via headless-only scheduler probes so a fault inside one update can identify
  the active proc and its parents. Symbolize native addresses with the binary's
  debug information and label ROM script addresses with the matching build's
  symbol map. Keep raw addresses when a symbol is absent.
- Use a debug-symbol build and supervise diagnostic runs with GDB/MI (or a
  platform debugger that can emit a symbolized native stack). Run under the
  debugger from launch for sweeps so transient crashes remain inspectable.
  On a fatal stop capture the faulting thread, all-thread backtraces, chapter
  and frame context, and current proc ancestry before teardown. On a logical
  deadline stop at a host failure hook for the same capture. On a wall timeout
  interrupt the live inferior, then collect its stack and the latest context.
  A heartbeat advancing without milestone progress can still exhaust a step
  deadline. A stopped heartbeat can trigger capture even inside a single
  wedged update. If context is inaccessible, label the last known frame and
  tree as a snapshot and report the specific debugger failure. Save debugger
  output with the logs. Outside diagnostic mode, the runner can attempt one
  bounded diagnostic replay with the same normalized scenario, seed, save
  input and executable. Report a replay stack as such.
- Distinguish invalid inputs, missing diagnostics tooling, failed assertions,
  native crashes, unexpected exits, frame/step deadlines and wall timeouts.
  Use exit 0 for successful execution, 2 for invalid inputs, 3 for failed
  runtime checks, 4 for deadlines, and 5 for host I/O or tooling errors.
  The runner separately classifies platform crash status and records the
  inferior's original exit status. A zero exit without `run_end` is an
  unexpected exit.
  Use a bounded debugger interrupt and teardown grace period. Terminate and
  reap both debugger and inferior on completion, timeout or cancellation,
  using a Windows job object or POSIX process group as appropriate. Keep
  independent route runs isolated and retain each failure's artifacts.

## Implementation verification

1. Confirm plain headless and SDL behavior and save-state compatibility.
   Exercise new and copied SRAM, bad checksums, duplicate selectors, occupied
   tiles, full faction arrays, and unsafe exact-frame edits. Verify source
   fixtures remain byte-identical and captures have the requested dimensions.
2. Exercise the Ross/Garcia Talk chain, the Colm Turn/Talk sequence, Lute's
   Village and an Area trigger. Compare naturally recruited rosters with auto
   recruitment and verify persistence through the next chapter. Exercise an
   enemy weapon fixture with effective-weapon overlays and verify durability
   through the normal inventory path.
3. Run both routes from new games for US and EU, recording phase, chapter,
   roster and ending coverage. Use EU per-language popup expectations for
   coverage of localized IDs. Include a representative dungeon and optional
   map in isolated runs and a late chapter save as a continuation fixture.
4. Exercise a controlled diagnostic fault, a deadline with advancing frames,
   and a stall inside one update. Verify reports identify chapter, in-flight
   frame, active proc context and native stack, and that all child processes
   exit. Retain build outputs, saves and frames only in ignored run directories.
5. Run the bundled scenarios on all host targets: `--target headless` and a
   desktop `FE8_TEST_HARNESS=ON` SDL build for the existing scenarios, and
   `--target vita3k` for `map-anim-combat.json`, `animated-battle.json`, and
   the `suspend-save.json` -> `resume-suspend.json` pair plus the
   `resume-suspend-wrong-slot.json` expected failure (select the producer and
   consumers together; `--jobs 1`). The pair verifies a saved turn later than
   turn 1, and the negative run verifies slot ownership. Report wall time per
   Vita3K scenario and confirm no emulator process remains.
