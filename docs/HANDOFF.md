# Handoff: Super Sacred Stones & Cerulean Crescent Port (2026-12-21)

Written by the facilitator agent so the next session can pick up cleanly.
- **Authoritative designs:** `docs/DESIGN-CERULEAN-CRESCENT.md`, `docs/DESIGN-SDL2W-PORT.md`, `docs/CC-CHAPTER-AUDIT.md`
- **Task queue:** `.omcl/queue.json` (73/79 done, 0 ready, 6 parked/blocked legacy tasks; run with OMCL at `C:/progs/omcl`)

---

## 1. Workspaces & Branch State

| Worktree | Branch | HEAD | Purpose |
| --- | --- | --- | --- |
| `C:/progs/super-sacred-stones` | `cerulean-crescent` | `7a090ee` | Primary workspace: Fire Emblem: Cerulean Crescent v2.12 native port (Windows + PS Vita) |
| `C:/progs/super-sacred-stones-main` | `main` | `5cfeb88` | OG Fire Emblem: The Sacred Stones (EU) port deployed to physical PS Vita (`FE8GMEU01`) |

All recent OG Sacred Stones / Vita bug & perf fixes on `main` have been cherry-picked into `cerulean-crescent`.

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

Approved by the owner; executing in this order:

1. **[DONE — BUGS TRIAGED] Layer 1 — Full 79-Chapter Smoke Sweep (`0..78`):**
   - Ran `FE8_NO_AUDIO=1 SDL_AUDIO_DRIVER=dummy python tools/port/cc_chapter_smoke.py 0..78` — **0 unhandled ASMCs** across all 79 chapters:
     - **33 PASS (100% GPU):** `0–9, 13, 15–16, 18–20, 22–24, 27–28, 30, 32, 38, 40–42, 45, 51–52, 57, 60, 62`.
     - **7 town/cutscene maps (100% GPU, no enemy or no player):** `12, 17, 34, 39, 61` (no enemy); `54, 55` (no player).
     - **13 timed out / didn't finish:** `10, 59` (wall timeout, e.g. Ch10 tactician/choice prompt); `11, 14, 29, 31, 35, 48, 56, 64, 75, 76, 78` (long intros/prep/prompts).
     - **7 `Event38_ChangeActiveUnit` (`0x3820`) jump-save artifact:** `25, 58, 65–68, 77` — `SET_ACTIVE 0x1` returns `EVC_ERROR` because `cc_chapter_jump` starts from a blank save with no recruited lord `0x1` (not a missing opcode).
     - **19 native crashes (`18 SIGSEGV + 1 SIGFPE`):** `21, 26, 33, 36–37, 43 (SIGFPE), 44, 46–47, 49–50, 53, 63, 69–74`.
       - **Ch21 (`Yalunzar`):** `SIGSEGV` in `TalkLoadFace -> StartFaceAuto -> StartFace -> CopyToPaletteBuffer` (portrait table/palette pointer bug — **real bug to fix**).
       - **Ch26 (`Hunter's Hollow`):** `SIGSEGV` in `ProcFun_ResetCursorPosition` (likely NULL leader/party unit in prep screen — verify if jump-only or real bug).
       - **Ch43:** `SIGFPE` (divide-by-zero) in `CamMove_OnLoop` (**real bug to fix** — GBA `Div` doesn't trap on 0, native does).
   - **Next action for Layer 1:** Fix the `StartFace`/`CopyToPaletteBuffer` portrait bug (Ch21+), `CamMove_OnLoop` div-by-zero (Ch43), and check `ProcFun_ResetCursorPosition` (Ch26+); re-run sweep.
2. **[DONE] Layer 6 — Compiler Warning Hygiene:**
   - Ran `clang -Wall -Wextra` on `src/cc_skills.c`: **0 warnings**.
   - Still to do: verify vanilla FE8 (`build-windows` / `build-vita-eu`) regression stays green after any new CC changes.
3. **[AUDITED — GAP FOUND] Layer 2 — Mid/Late-Game SkillSystem & Custom Spell Audit:**
   - **Skills:** Across all 79 chapters in `docs/CC-CHAPTER-AUDIT.md`, there are **73 unique personal/class skills** (61 personal, 17 class). **17 / 73** are implemented/referenced in `src/cc_skills.c`, leaving **56 unimplemented chapter-used skill IDs**:
     `0x01, 0x06, 0x07, 0x1B, 0x1E, 0x23, 0x26, 0x28, 0x2A, 0x2B, 0x38, 0x40, 0x4E, 0x51, 0x57, 0x58, 0x5B, 0x5E, 0x71, 0x74, 0x81, 0x83, 0x8C, 0x8F, 0x91, 0x94, 0x97, 0x98, 0x9B, 0x9D, 0xA6, 0xAA, 0xAE, 0xAF, 0xB1, 0xBD, 0xBF, 0xC0, 0xC4, 0xC5, 0xC8, 0xC9, 0xCA, 0xCD, 0xCE, 0xD0, 0xD1, 0xDB, 0xDC, 0xDD, 0xE2, 0xEF, 0xF4, 0xF9, 0xFA, 0xFE`.
   - **Next action for Layer 2:** Inspect those 56 skill IDs in the ROM's skill descriptions / `battle_stat_chain` (109 entries) / `battle_hit_proc_chain` (40 entries) / `unit_stat_chains`, group them into OMCL tasks (e.g. `CC6-02`..`CC6-0N`), and implement them. Also verify none of the 29 custom spell IDs (`0x48`–`0x6B`) use non-CSA callbacks (`!= 0x0895D7ED`).
4. **[TODO] Layer 3 — Runtime Tests for Ported Menu Commands, Combat Arts & ASMCs:**
   - Exercise `Lunge`, `Stun`, `Quick Rain`, `Capture`, `Leyline`, `Stairs`, `Promote`, `AoE`, item `0x0505`, staff heal/range/accuracy, and key CC5-03/CC5-04 ASMCs at runtime via harness scenarios.
5. **[TODO] Layer 4 — Multi-Chapter Progression & Save/Suspend Round-Trip:**
   - Clear chapter -> ending cutscene -> chapter transition -> battle prep -> save -> reload -> suspend -> resume -> level-up -> promotion (also verify save-slot copy for Mag side-records).
6. **[TODO] Layer 5 — Expanded mGBA Parity Checks:**
   - Extend `tools/port/cc_mgba_contact_sheet.py` and forecast/combat trace comparisons beyond Ch1 (physical vs magic combat, staff math, stat screen, battle prep, Ch2–Ch5).
7. **[TODO] Layer 7 — Physical PS Vita Deployment & Soak Test (`FECCUS001`):**
   - Verified separate Title ID (`FECCUS001` in `CMakeLists.txt`) and separate data dir (`PORT_CC_DATA_DIR` in `port/port_branding.h`) from OG Sacred Stones (`FE8GMEU01` / `ux0:data/super-sacred-stones`).
   - Build `build-cc-vita/fe8.vpk`, deploy to `192.168.0.148`, verify 60 fps / 0 underruns / 32-bit ROM-pointer safety and real playtesting.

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
