# Handoff: Super Sacred Stones & Cerulean Crescent Port (2026-12-22)

Written by the facilitator agent so the next session can pick up cleanly.
- **Authoritative designs:** `docs/DESIGN-CERULEAN-CRESCENT.md`, `docs/DESIGN-SDL2W-PORT.md`, `docs/CC-CHAPTER-AUDIT.md`
- **Task queue:** `.omcl/queue.json` (86/92 done, 0 pending, 6 parked/blocked legacy tasks; run with OMCL at `C:/progs/omcl`)

---

## 1. Workspaces & Branch State

| Worktree | Branch | HEAD | Purpose |
| --- | --- | --- | --- |
| `C:/progs/super-sacred-stones` | `cerulean-crescent` | `CC9-03` | Primary workspace: Fire Emblem: Cerulean Crescent v2.12 native port (Windows + PS Vita) |
| `C:/progs/super-sacred-stones-main` | `main` | `d5dd038` | OG Fire Emblem: The Sacred Stones (EU) port deployed to physical PS Vita (`FE8GMEU01`) |

All 9 shared `#ifdef PLATFORM_PC` crash guards and OG Sacred Stones / Vita QoL & perf fixes are synced across both `main` and `cerulean-crescent`.

---

## 2. Completed Work

### Cerulean Crescent Port (`cerulean-crescent`)
- **Phases CC1–CC4 (`CC1-01`..`CC4-03`):** ROM loading, custom text/portraits/map/class/item/weapon tables, CSA custom spell engine (`CcStartCustomSpellAnimation` for `0x48`–`0x6B`), early Ch0–Ch3 personal/class skills, early unit/map menu commands (`Smite`, `Pivot`, `Reposition`, `Swap`, `Swarp`, `Rally`, `Escape`, `Arrive`, `Special`, `Supply`, `T. Turns`), Ch0–Ch2 ASMCs, mGBA contact sheet (`build-cc-windows-harness/contact_sheet.png`).
- **Phase CC5 (`CC5-01`..`CC5-04`, all 4 approved attempt 1/2 via Sonnet 5.6 + Neon Medium):**
  - `CC5-01` (`a98c61d`): Str/Mag split Stat Screen Page 0 layout & R-help graph matching mGBA.
  - `CC5-02` (`bfe14d4`): Remaining unit/combat-art/item menu commands (`Lunge`, `Stun`, `Quick Rain`, `Capture`, `Leyline`, `Stairs`, `Promote`, `AoE`, item `0x0505`) + all 6 repointed item/staff dispatch tables.
  - `CC5-03` (`749fc07`) & `CC5-04` (`65235d0`): All 51 remaining event ASMCs (`0x0801xxxx`–`0x08CDxxxx`) -> **0 static UNHANDLED ASMCs across all 79 chapters** in `docs/CC-CHAPTER-AUDIT.md`; 10-chapter smoke sweep (`57, 0..8`) passed at 100% GPU frames.
- **Phase CC6 (`CC6-01`, `484ba9c`, approved attempt 1/2 via Sonnet 5.6 + Neon Medium):**
  - Split Mag stored in `unit->_u3A` under `#ifdef FE8_GAME_CERULEAN` and carried through init, autolevel, level-up (rolled after Lck), promotion bonus, stat boosters (`ItemStatBonuses` byte 9), class caps, battle/staff formulas (heal, Mag/2 range, offensive staff accuracy), battle + map level-up UI (HP/Str/Mag/Skl/Spd/Lck/Def/Res, dropping Con), stat screen, and widescreen unit panel.
  - Save/suspend persistence via separate SRAM side-records at `0x7800` (leaves vanilla save structs unchanged; Mag values are therefore not interchangeable with mGBA `.sav` files).
  - Added `mag` unit stat to scenario harness and 4 `cc-mag-*` verification scenarios (level-up, suspend/resume, chapter save/load, Mana Cubes booster).
  - Note: CC ROM has no Select-button growth toggle in its patched stat screen, so none was added. Two minor non-blocking edge cases noted by reviewer: `UnitAutolevelPenalty` Mag reset and zero-gain level-up reroll.

### OG Sacred Stones & Physical PS Vita (`main`, all cherry-picked to `cerulean-crescent`)
- **`f33b9cd` / `c7539cb` — Vita Manage Items graphical glitch + perf/audio underruns:**
  - Fixed `SetupDebugFontForOBJ((u32)OBJ_CHR_ADDR(0x3C0), 0)` -> `SetupDebugFontForOBJ(0x3C0 * CHR_SIZE, 0)` in `src/prep_itemscreen.c` (bit 31 set on Vita VRAM caused negative signed offset overwriting `gSprite_PrepUnitInfoBg`).
  - Extended `DrawBandExact` Vita NEON fast path in `port/gpu/gpu_render.cpp` (per-row constant window `rowCtrl`, single-target non-blending `0x0242`, direct semi-transparent OBJ alpha blend).
  - Verified on physical Vita (`192.168.0.148`): `23.44 ms` / 26 underruns -> **`16.74 ms` avg / 0 steady-state slow frames / 0 underruns**, 0 differing pixels vs desktop.
- **`bf345ba` / `fc58b56` — Enemy-phase skip hang fix:**
  - Added `SkipBlockingPromptActive()` in `port/game/threat_game.c` (+ `Port_UiMenuActive()` in `src/uimenu.c`) so enemy-phase skip stops cleanly on talks, dialogues, choices, popups, and UI menus.
- **`d9ac9ef` / `62688e0` — Battle Prep Check Map / `PrepMenu` widescreen docking:**
  - Updated `Port_WidePanelMapDockable()` and `Port_WidePanelEligible()` in `port/game/unit_panel_assets.c` so `PrepMenu` and `gProcScr_SALLYCURSOR` (`View Map` / `Formation`) dock the right sidebar and push the map left.
- **`51e8057` / `fb3491f` — Map-anim level-up crash on Vita (animations OFF):**
  - Diagnosed from Vita core dump (`psp2core-1797899095`, `FE8GMEU01` ASLR base `0x8104c000`, `FindSubmittedOam` dereferencing `mu->sprite_anim = 0xff700000`, which was `ManimLevelUpProc::y_scroll_offset = -144` in a recycled `gProcArray` slot).
  - Guarded `FighterSpriteBounds()` in `port/game/screen2_game.c` with `mu->proc_script != ProcScr_Mu`.
- **`5cfeb88` / `7a090ee` — Enemy-phase monster death crash on Vita:**
  - Diagnosed from Vita core dump (`psp2core-1797899460`): dead monster (`pCharacterData == NULL`, `items[0] = 0xAD` with `IA_LOCK_3`) hit `HandlePostActionTraps()` -> `GetUnitCurrentHp()` -> `GetUnitMaxHp()` -> `GetUnitEquippedWeapon()` -> `CanUnitUseWeapon()` -> `UNIT_CATTRIBUTES(unit)` reading `NULL + 0x28`.
  - Guarded `UNIT_CATTRIBUTES` and `UNIT_NAME_ID` against NULL `pCharacterData`/`pClassData` under `#ifdef PLATFORM_PC` in `include/bmunit.h`. Deployed and launched on Vita (`FE8GMEU01`).

---

## 3. Holistic Verification Plan for Cerulean Crescent (Current Phase)

Approved by the owner; Layers 1–6 are now **DONE**:

1. **[DONE — `CC6-02` (`8dac5a2`)] Layer 1 — Full 79-Chapter Smoke Sweep (`0..78`):**
   - **0 native crashes** across all 79 chapters (all 19 previously crashing chapters fixed).
   - Fixed 8 root causes: `sMsgString` buffer overflow (`0x4000` CC buffers), portrait bounds/NULL palettes (`src/face.c`), `CamMove_OnLoop` div-by-zero (`src/bm.c`), missing leader cursor fallback (`src/bmcamadjust.c`), `GenerateBestMovementScript` stack smash (`src/bmidoten.c`), off-map moves (`src/muctrl.c`), full-faction NULL slot (`src/bmunit.c`, `src/eventscr.c`), and song ID `0xFFFF` (`src/soundwrapper.c`).
   - Also synced all 9 shared `#ifdef PLATFORM_PC` crash guards (including `cp_utility.c` and `ending_details.c`) across both `main` (`ca4f351`, `d5dd038`) and `cerulean-crescent` (`f55c060`).
2. **[DONE — `CC6-03` (`cc5b623`) & `CC6-04` (`f02bf96`)] Layer 2 — Mid/Late-Game SkillSystem & Custom Spell Audit:**
   - All **73 / 73** chapter-used personal/class skills in `docs/CC-CHAPTER-AUDIT.md` ported and verified against `CeruleanCrescent.gba` (`src/cc_skills.c` compiles with 0 `-Wall -Wextra` warnings).
   - Verified all 29 custom spell IDs (`0x48`–`0x6B`) use the ported CSA handler (`0x0895D7ED`, 0 non-CSA callbacks).
3. **[DONE — `CC7-01` (`53fabaa`)] Layer 3 — Fast Spin-Up Primitives & Runtime Tests for Commands, Skills & ASMCs:**
   - Added fast spin-up harness primitives (`skills`, extended `classId`/`itemId`, `status`/`statusDuration` in `edit_units`; `skip_opening` and `flags` in `start`; reusable `tools/port/cc_scenario.py` running in ~2s/scenario without playing from Ch0).
   - 21 new Layer 3 scenarios (`cc-l3-*`, run via `python tools/port/cc_scenario.py --run-all-l3`) all PASS at 100.0% GPU frames with 0 unhandled ASMCs.
   - Caught & fixed 2 real runtime bugs: ROM-backed `gPromoJidLut` for CC Promote, and `SetBattleAnimFacing` NULL opponent guard for Logmancy summon.
4. **[DONE — `CC7-02` (`25dea93`) + Supply/Prep/Shop LZ77 Fix] Layer 4 — Chapter Progression, Save/Copy & Suspend/Resume:**
   - Fixed `UnitAutolevelPenalty` split-Mag reset; verified `CheckBattleUnitLevelUp` zero-gain check, `CopyGameSave` (`0x7800` Mag side-records), and suspend/resume round-trip.
   - Fixed the Supply/Prep/Shop `Decompress` segfault by adding the 4 overwritten CC LZ77 graphics (`Img_PrepPopupWindow`, `Img_PrepItemUseScreen`, `gUnknown_08A1B730`, `Img_ShopGoldBox`) to `CC_EXTRA_OVERRIDES` in `tools/port/gen_abs_symbols.py`.
   - 8 Layer 4 scenarios (`cc-l4-*`, run via `python tools/port/cc_scenario.py --run-all-l4`) all PASS at 100.0% GPU frames.
5. **[DONE — `CC7-03` (`4a37de3`)] Layer 5 — Expanded mGBA Parity Checks:**
   - `tools/port/cc_mgba_parity.py` passes **38/38 parity checks** vs. mGBA across Stat Screen Page 0, physical/magic combat forecasts, staff heal/range/accuracy, Battle Prep, and Chapters 2–5 (`contact_sheet_parity.png` + `parity_report.json` under `build-cc-windows-harness/`).
   - Caught and fixed 10 real CC-vs-mGBA discrepancies (deterministic enemy autolevels, difficulty bonus threshold `0x1B`, boss level-up path, promoted level bonuses `5`/`0`, per-chapter convoy Supply table, unit menu order/width, opaque map HUD windows, stat screen header glow, 64-bit chapter title card offset, Battle Prep header).
6. **[DONE] Layer 6 — Compiler Warning Hygiene & Vanilla FE8 Regression:**
   - `clang -Wall -Wextra` on `src/cc_skills.c`: **0 warnings**.
   - OG Sacred Stones `main` (`d5dd038`) verified with full 2-route `--campaign` (~590k frames), `--starter` (6/6), and all 22 playable Tower/Lagdou/extra maps at 100.0% GPU frames with 0 crashes.
7. **[DONE — `CC7-04` (`ded8c4c`), `CC8-01`..`CC8-03` (`23e22db`, `eb20768`, `ee13038`), `00f0eb3`] Playtest Fixes, Weapon Skills, Auto-Repair, Map HP Bars & QoL Sync:**
   - **Map skill icon popups (`ce0a72f`, `ded8c4c`):** Full `0x08B89481` / `0x08B8AC5C` AP sprite effect with `0x08B89559` 8-frame 2x zoom (`Lead By Example`, `War Ballad`, `Galeforce`, etc.).
   - **Targeting UX (`2fc50a9`, `ce0a72f`, `ded8c4c`):** `Swarp` aligned to `ForEachUnitInMagBy2Range` (`min 5`, green range overlay kept visible during targeting, Blue+Green allies); `ClearBg0Bg1()` added to `Swarp`, `Shove`, `Smite`, `Pivot`, `Reposition`, `Swap`, `AoE`, and `Armsmaster`; missing skill `0x4D` (+8 bow range) added.
   - **Weapon-granted skills (`CC8-01`, `23e22db`):** `ItemData` byte `0x23` wired into `CcSkillTester`/`CcGetUnitSkills` per `0x08B409E8`; Sanctuary (`0xF8`/`0xC3`) per `0x08B509F8`; all 9 missing weapon skills (`0x72` Rock On for Lindros + Lunge, `0x8D` Dazzle, `0x59` Savage Blow, `0xB8` Poison Strike, `0x8E` Triangle Adept, `0x6E` Quick Draw, `0x86` Slow Burn, `0xBE` Perfectionist, `0xC7` Charge) + 6 others implemented.
   - **Auto-Repair & PRF attributes (`CC8-02`, `eb20768`):** 0-use persistence + chapter-start refill for Auto-Repair weapons, `Can't x2`, `x4 Strikes`, `Uses Mag`, `Hits Def`, `Can't miss/crit`, `No dmg`, `Active Bonus`, and special PRFs (`0x09E62850`, `0x69`, `0x6A`, `0xE7`, `0xFC`).
   - **Map HP Bars & `main` QoL sync (`CC8-03`, `ee13038`):** Map HP bars + warning/droppable/talk icons in `src/bmudisp.c`, desktop default `widescreen = PORT_WIDE_16_9` (Vita stays `auto`), textured bevel bars (`3c10926`, `6cf605f`), Danger Zone overlay, Trade screen perf, stat-screen flash/SFX polish, single-battle skip, remaining item uses, `GMapData.nodes` `0x1D`.
   - **Pomelo Landboat (`00f0eb3`):** Wired `RideCommandUsability`/`ExitCommandUsability` & effects in `src/bmmenu.c` to CC transform table `0x09C33554` (Pomelo `0x42<->0x92` / `0x43<->0xCA`, Wisp `0x18<->0xC3`, Dragon Form `0xD0<->0xD1`).
   - **Suite totals:** Ch1 smoke/combat/skills + **53/53** L3 scenarios + **8/8** L4 scenarios + **38/38** mGBA parity checks all PASS at 100.0% GPU frames; 0 `-Wall -Wextra` warnings in `src/cc_skills.c`.

8. **[DONE — `CC9-01` (`fb5eb2f`), `CC9-02` (`73a186a`), `CC9-03`] Gimmicks, In-Battle Skill Popups & Layer 7 Physical PS Vita (`FECCUS001`):**
   - **Gimmicks & Edge Cases (`CC9-01`, `fb5eb2f`):** Audited 6 mechanics against `CeruleanCrescent.gba` and added 6 `cc-l3-gimmick-*` scenarios: confirmed 10-range Lunge (`0x08B5BD8C`) and attacking/Rescue staves; aligned Dance (`0x08B4F3AC`, `CA_DANCE` or skill `0x2E`, single-target) and Shove (unrestricted Con/faction); fixed `LoadTrapData` skipping Leyline trap type `6` (`0x08B2EE20`) in `src/bmtrap.c`; fixed cross-chapter Summon Self (`0xDD`) respawn leak.
   - **In-Battle Skill Popups (`CC9-02`, `73a186a`):** Wired `CcNewEfxSkillAttack`/`CcNewEfxSkillDefend` in `src/banim-efxskill.c` reading ROM table `0x08B49AB4` via `GBA_GET`, with Astra (`0x11`) verified in `cc-l3-battle-skill-popup.json`. (Other proc skills in `0x08B49AB4` have their graphics mapped and will display automatically once each battle proc calls `CcSetHitSkill`.)
   - **Layer 7 — Physical PS Vita (`CC9-03`, `FECCUS001`, `ux0:data/cerulean-crescent`):**
     - Added `cc-vita-test` preset (`CMakePresets.json`), generalized `tools/vita/deploy.py --cerulean` and `tools/port/test_harness.py --cerulean --target vita-hw` (with `TITLE_ID` auto-selection and `screen on` wake).
     - Fixed on hardware: enemy-phase crash in `GetUnitSupportBonuses` (CC affinities 11–14 read from `cc_table_affinity_bonuses`), Vita release ROM filename (`CeruleanCrescent.gba`), and two GPU renderer slowdowns (`SinkInvisibleBg` + `QuirkRows`, 0 desktop `--oracle` mismatches across 7,105 frames).
     - **Paced `cc-ch1-smoke` on physical Vita (`192.168.0.148`, 7,105 frames, 100% GPU):** 16.74 ms avg / 18.03–18.33 ms worst / **0 frames over 20 ms** / **0 audio underruns**; release `build-cc-vita/fe8.vpk` deployed to `FECCUS001`. Full measurements in `packaging/vita/README.md`.

### Next Steps (for Next Session)

1. **Interactive Playtesting (Windows `build-cc-windows/fe8.exe` & PS Vita `FECCUS001`):**
   - Continue real playtesting on Windows and physical PS Vita (`FECCUS001`) and triage any remaining feel/UI/event bugs.
2. **Optional Follow-Ups:**
   - Wire remaining battle proc skills in `0x08B49AB4` (`05, 0A, 0E–10, 18, 19, 42, 43, 50, F6, F7, FB–FD`) to call `CcSetHitSkill` if needed.
   - Sync the `SinkInvisibleBg` + `QuirkRows` GPU renderer optimizations and/or desktop `widescreen = PORT_WIDE_16_9` default back to `main` if desired.

---

## 4. Operational Commands & Pitfalls

### OMCL (Preferred Runners)
- **Implementor:** `claude` / `claude-sonnet-5-6` (`--effort medium`, configured in `.omcl/models.json` under `claude.tiers.competent`).
- **Reviewer:** `agy` / `gemini-4-neon-medium`.
- **Single task:**
  ```powershell
  python C:\progs\omcl\omcl.py run --implementor-runner claude --competent-model claude-sonnet-5-6 --reviewer-runner agy --smart-model gemini-4-neon-medium --task <ID> --auto-commit
  ```
- **Batch loop:** add `--loop --max-tasks N`.
- **Unblocking a failed/rate-limited task:** use `python C:\progs\omcl\omcl.py reset <ID>` (NOT `unblock`, which keeps `attempts=2/2` and immediately re-blocks).
- **Queue editing:** OMCL loads `.omcl/queue.json` once at start and rewrites it on exit — never edit `.omcl/queue.json` while an OMCL run is active. Always validate with `python C:\progs\omcl\omcl.py validate`.

### Toolchains & Builds (Windows PowerShell 5.1)
- MSYS2 ucrt64: `C:\progs\msys2\ucrt64\bin`
- VitaSDK: `C:\progs\vitasdk\bin` (`$env:VITASDK = "C:/progs/vitasdk"`)
- **Pillow (`PIL`)** is installed in Windows system Python, NOT MSYS2 Python — run `tools/port/cc_mgba_contact_sheet.py` without prepending `C:\progs\msys2\ucrt64\bin` ahead of system `python`.
- Always set `$env:FE8_NO_AUDIO = "1"; $env:SDL_AUDIO_DRIVER = "dummy"` for desktop harness runs.
- **Never launch `fe8.exe` or `Vita3K.exe` directly** — always use `tools/port/test_harness.py` (never pass `--visible`).

### Physical PS Vita (`192.168.0.148`)
- VitaCompanion FTP on port `1337`, command port `1338`.
- Deploy & launch: `python C:\progs\super-sacred-stones-main\tools\vita\deploy.py --ip 192.168.0.148 --vpk <path-to-vpk>` (omit `--install-only` when updating `eboot.bin` on an already-installed Title ID).
- Crash dumps land in `/ux0:/data/psp2core-*-eboot.bin.psp2dmp(.tmp)` (gzipped ELF32 core dump; find `fe8_vita` ASLR base in `MODULE_INFO` note, subtract slide from `PC`/`LR` in `THREAD_REG_INFO`, symbolize with `arm-vita-eabi-addr2line -e build-vita-eu/fe8_vita`).

### Coding Constraints
- Guard all Cerulean Crescent changes under `#ifdef FE8_GAME_CERULEAN` with Vita-safe `GBA_GET` / `PORT_ROM_ADDR` reads and zero vanilla FE8 regressions.
- Never commit ROMs, `.sav` files, or frame dumps.
- Cherry-pick any perf/Vita fixes made on `main` into `cerulean-crescent`.
- Ask the owner before pushing to remote or touching other repos.
