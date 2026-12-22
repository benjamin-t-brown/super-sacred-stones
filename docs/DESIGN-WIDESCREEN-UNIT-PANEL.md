# Widescreen Unit panel

S3-01 design for the native port. The panel is a read-only part of the main game picture. It follows the map cursor and uses the same unit and forecast data as the standalone Second Screen. Ordinary map commands, the native combat forecast and the standalone screen keep their existing controls.

## Frame and map viewport

All dimensions are logical GBA pixels. Rectangles use half-open bounds. The main frame remains `W × 160`, where `W` is the existing even width from `PortConfig_WideWidth()` or the headless width override. Keep the existing 320 px cap and texture sizes. A 426 px frame is outside the current renderer's width budget.

When the setting is enabled and the current frame qualifies, use `M = min(248, W - 44)` and `P = W - M`. Draw the map at `[0,M) × [0,160)` and the panel at `[M,W) × [0,160)` with no gap. The panel begins at the same column for every camera position at a given width.

| Output | Map width `M` | Panel width `P` | Layout |
| --- | ---: | ---: | --- |
| 240×160, native GBA | 240 | 0 | Existing native frame |
| 256×160, 16:10 | 256 | 0 | Existing widescreen frame on eligible maps |
| 284×160, 16:9 | 240 | 44 | Compact |
| 292×160 | 248 | 44 | Compact |
| 310×160 | 248 | 62 | Compact |
| 312×160 | 248 | 64 | Full |
| 320×160, 2:1 | 248 | 72 | Full |

Widths below 284 use the existing path. On a 4:3 display, Auto still resolves to the native 240×160 image with the host's existing letterboxing. In a claimed wide map frame, pass the effective map width `M` to the existing placement math in `port/src/widescreen.c`. With `cam = frame.cameraX`, use `L = min(frame.left, cam)` and `R = max(frame.right, cam + 240)` to preserve the native screen even on undersized maps. Compute the native origin `O` as follows.

- If `R - L >= M`, clamp `floor((M - 240) / 2)` to `[cam + M - R, cam - L]`.
- Otherwise use `cam - L + floor((M - (R - L)) / 2)`. Center the available span within the map viewport and black-fill beyond it using the existing edge treatment.
- Clamp the result to `[0, M - 240]`. For example, a 248 px viewport over a 240 px span has four black columns on each side of that span. A map narrower than 240 keeps the game's placement and backdrop inside the native core. The panel never moves into that space.

The native core is always `[O,O + 240)`. Keep the native cursor, HUD, windows and menus inside that interval. For `M > 240`, use the existing terrain, validated range tiles and OAM tags to fill the map viewport. The visible world clip is `[clamp(L - cam + O, 0, M), clamp(R - cam + O, visL, M))`. World OBJ wrap uses `M - O`; weather keeps the existing 256 px repeat and shares the visible-world clip. Report `O` and `M - 240 - O` through `Port_WideLeft/Right()` for the existing unit sprite culling and the standalone map camera outline. These margins describe the last rendered map frame. A newly exposed fringe can take the normal OAM update to populate when leaving the panel or resizing. The native 240 columns are available throughout.

For `M = 240`, use the native PPU path, with both reported map extensions zero. For either width, call the PPU once, then copy each map row using source stride `M` and destination stride `W` into the existing presentation buffer `sWide`. Draw clipped, opaque panel pixels directly into the remaining columns. Complete the composite before SDL or headless presentation. Keep `Port_WideWidth()` as the output width and record the effective map width separately so `Port_WideRight()` never counts panel columns. The PPU never sees panel pixels or a panel-adjusted camera register.

## Visibility and transitions

`Port_WideGameFrame()` remains the authority for whether the PPU currently shows a battle map. Its mode, BG3, forced-blank, battle-map proc and validated tile-ring checks run every frame. Publish a separate per-frame panel eligibility bit alongside the validated map frame. Apply it only when the setting and width qualify. If the map frame fails validation, use the existing centered native picture and bars. If the panel is suppressed while the map frame still validates, give all `W` columns back to the existing widescreen map renderer.

Use the following suppression checks on the game side, before collecting panel data.

- Title, save menus and full-screen UI use the failed-map fallback. Also suppress if the stat screen (`gProcScr_StatScreen`), preparation menu (`ProcScr_PrepMenu`) or world map (`ProcScr_WorldMapMain`) is present while the map parent is still alive.
- Suppress scripted cutscenes while `EventEngineExists()` or `BattleEventEngineExists()` is true, and during `gProcScr_ChapterIntro` or `gProcScr_ChapterIntroTitleOnly`. This includes events staged on the actual chapter map.
- Suppress full battle animation while the battle proc or its daemon (`gProc_ekrBattle`, `gProc_ekrBattleDeamon`) is active. For battles shown on the map, suppress during `ProcScr_MapAnimBattle`, `ProcScr_MapAnimEventBattle` and `ProcScr_MapAnimEnd`. Resume from a fresh snapshot on the first qualifying frame after the transition.

An ordinary unit command menu, movement range, AI phase and an idle empty tile remain eligible. `canControl` gates standalone input only. A valid `gProcScr_BKSEL` forecast replaces the sidebar contents in place, subject to the same suppression checks. Canceling immediately restores unit or terrain details. Confirming combat switches to the battle suppression path and discards the forecast.

Keep output width fixed during automatic collapse and reappearance. Publish rendered-frame metadata with the panel width, content mode (unit, terrain or forecast) and native origin. In SDL, invalidate blending with the previous frame when the panel width or content mode changes, even though the texture width may stay fixed. Capture the metadata alongside the frame before processing resize events and clear that presentation history on state load. Keep the existing host scaling and filter options.

## FE8 panel drawing

The panel is **widescreen-only** (never shown in 4:3 or widths below `284` px) and sits **flush against the right edge of the battle map** (zero outer black margin or gap) with compact, native FE8 styling:

- **Flush FE8 border & dynamic Window Color interior**:
  - Top trim (`y = 0..4`): **2 px rich brown** `(82, 49, 16)`, **1 px subtle warm cream line** `(247, 239, 198)`, **2 px rich brown** `(82, 49, 16)`.
  - Bottom trim (`y = 155..159`): matching **2 px rich brown**, **1 px subtle warm cream line**, **2 px rich brown**.
  - Vertical edges (`y = 5..154`): 1 px dark seam + 1 px subtle light highlight on the left edge (flush against the map), and 1 px subtle shade + 1 px dark outer edge on the right.
  - Matte interior fill: derived directly from the player's active `gPlaySt.config.windowColor` (`0..3` -> `gUiFramePaletteA`, `gUiFramePaletteB`, `gUiFramePaletteC`, `gUiFramePaletteD` from `src/uiutils.c`), exported as `uint8_t windowColor` in the snapshot. Changing Window Color in FE8's in-game Options menu immediately re-themes the sidebar.
- **Unit art — Battle Animation Sprite** (not portraits):
  - Display the unit's **battle/attack animation sprite** directly on the matte panel background (**no dark inset box**), centered both horizontally and vertically inside the art region (using the unit's equipped weapon animation, or unarmed/default if no weapon is equipped).
  - Draw the battle sprite **before** the name/class header text so text always renders cleanly on top if any tall sprite ever reaches upward.
  - Keep 1:1 pixel rendering when the sprite fits inside the art region (`34×34` in Full, `36×32` in Compact); if a larger sprite (e.g., long weapons, mounted Paladin, Wyvern Knight) exceeds the region, scale proportionally with nearest-neighbor sampling to fit centered inside the region so heads, weapons, and mounts never clip.
  - Resolve `banimId` and `banimPalId` on the game side via `GetBattleAnimationId_WithUnique(unit, unit->pClassData->pBattleAnimDef, GetUnitEquippedWeapon(unit), &uniquePal)` (from `include/anime.h`), falling back to faction palette `GetBanimFactionPalette(UNIT_FACTION(unit))` when no unique character palette applies.
  - Decode the combat stance / attack sprite frame from `banim_data[banimId - 1]` (LZ77-decompressed `script`, `oam_r`, sheet tiles, and `pal` or `character_battle_animation_palette_table`) into a bounded private host cache (never touching GBA VRAM or OAM).
  - Fall back to the standing map sprite (`Port_S2Sprite()`) for units/objects without battle animations (e.g. civilians, snags, walls).
- **HP bar & text accents**:
  - HP bar colors (BGR555 expanded to ABGR8888): normal `(9,25,11)`, ≤50% `(28,22,7)`, ≤25% `(28,9,8)`, predicted loss `(14,6,7)`.
  - **FE8 proportional ROM font**: Render unit names, class names, item names, and status text using FE8's own proportional `System` ROM glyph table (`EuGetGlyphTable(gEuTextGlyphs_System, 0x100)` on EU builds, or the US system glyph table in `src/fontgrp.c`) decoded directly from `struct Glyph` (all **16 rows** so descenders like `p`/`y`/`g` never clip; `glyph->width` and 2bpp bitmap: `0`=transparent, `1`=shadow, `2`=body, `3`=dark outline) into a private host cache. Use a crisp 3×5 pixel font (4 px advance) with 1 px drop shadow only for dense compact stat labels/numbers where horizontal space is tight. Use whole-glyph clipping with a trailing `.` when truncating.

All panel coordinates below are local to `(M,0)`. Tight inner margins span `[4,P-4)` in Compact and `[5,P-5)` in Full, with top content starting at `y = 6` and bottom trim at `y = 155`.

### Unit details

| Content | Compact, `P = 44–62` | Full, `P = 64–80` |
| --- | --- | --- |
| Name and class | Name at `x=4, y=5`, class at `x=4, y=16` (FE8 ROM font) | Name at `x=40, y=6`, class at `x=40, y=17` (FE8 ROM font) |
| Character art | Battle animation sprite drawn directly on panel background (no inset box), centered & fit-to-box in `36×32` at `x=4, y=28` (drawn before header text; fallback: standing map sprite) | Battle animation sprite drawn directly on panel background (no inset box), centered & fit-to-box in `34×34` at `x=5, y=8` (fallback: standing map sprite) |
| Level and experience | `y=62`, `Lv` at left and `Ex` at right, dense font | `x=42, y=31` (`Lv`) and `y=38` (`Ex`), right-aligned values |
| HP | `HP` and right-aligned `current/max` at `y=69`, bar `[4,P-4) × [76,80)` | `HP` and right-aligned `current/max` at `y=46`, bar `[5,P-5) × [53,57)` |
| Stats | Two columns split at `P/2`. Row tops `83, 90, 97, 104, 111` | Same split, row tops `60, 67, 74, 81, 88` |
| Inventory | Subtle 2 px etched divider at `y=119`; **no item text** — 2-column grid of `[8×8 ROM item icon][uses]` starting at `y=123` (`19` px column pitch, `10` px row pitch, up to 5 items; gold uses + gold underline under equipped icon) | Subtle 2 px etched divider at `y=96`; up to 5 rows starting at `y=100` (`10×10` or `8×8` ROM item icon at `x=5`, full 16-row FE8 ROM font name at `x=16`, right-aligned uses at `x=P-4`; equipped item in gold) |
| Bottom area (`y = 144..154` Compact, `y = 135..154` Full) | **Intentionally left blank** (reserved for future features; omit terrain name) | **Intentionally left blank** (reserved for future features; omit terrain name) |

The stat pairs are Str or Mag / Skl, Spd / Lck, Def / Res, Con / Mov, Aid / empty. Use `St/Mg`, `Sk`, `Sp`, `Lu`, `Df`, `Rs`, `Cn`, `Mv`, `Ad` in the compact columns. If a signed value needs four characters in compact mode, shorten its label to one character for that row. Values and labels are drawn in separate measured runs. Treat the game's disabled EXP value (255) as a dash. Draw a 1 px dark trough around the HP fill and use `floor(innerWidth * clamp(hp, 0, maxHp) / maxHp)` for the fill, with a one-pixel minimum for positive HP and an empty bar if max HP is zero.

Use `Port_S2Sprite()` with its existing three-frame cadence and faction palette, at 1×. The full variant prefers the unit's 32×32 minimug. Decode ordinary face IDs from the existing `FaceData.imgChibi` and palette using the tile ordering in `PutFaceChibi()`, into a bounded host cache. Fall back to the standing sprite for absent, unsupported special or out-of-range faces. If both graphics are unavailable, use a centered 8×8 faction-colored tile. Compact always uses the sprite so moved units remain recognizable at 16:9.

Use the existing inventory order and equipped flag. Decode item icon tiles and palette directly from `item_icon_tiles` and `item_icon_palette[0]` as four 4bpp tiles per icon. Sample nearest-neighbor at the stated icon sizes. Use a dash glyph in the icon slot for an invalid icon ID. Display durability as `uses/max`, or `--` for unbreakable items. Reserve its measured width before clipping the name. In compact mode the icon strip shows all held slots while the name and durability belong to the equipped item. If a unit holds only unequipped items, the icons remain and the equipped name reads `No equip.`. Use `No items` in the first inventory row or at y=117 for an empty inventory. Leave the bottom area (`y = 139..156`) intentionally blank (reserved for future features; do not display terrain name there).

If a frame qualifies but there is no visible unit or forecast, keep the viewport steady with the active FE8 popup window frame and blank interior (no terrain footer). Clear the body for every frame.

### Battle forecast

Use the entire panel with a neutral `Forecast` title in the dense font at x=4, y=4 and two stacked side cards with top coordinates `t=16` and `t=86`. Both variants use this arrangement. Each card spans `[4,P-4) × [t,t+68)`. Use the following offsets from `t`.

| Offset | Content |
| ---: | --- |
| 0 | Name on an 8 px faction strip. Attacker above defender |
| 9 | Weapon name, or dash if absent |
| 18 | `HP` and right-aligned current/max |
| 24 | 4 px HP trough with current fill and a loss tint within that fill |
| 30 | `To` and the projected HP value |
| 38, 46, 54 | Damage, hit, crit. Right-align numbers and append `xN` to damage for multiple attacks |
| 62 | `Eff.` for effective attacks |

Use the dense font for numeric rows. Treat negative damage, hit or crit as unavailable and show `--` with no attack multiplier. Compute projected HP as `max(0, hp - max(0, foe.mt) * max(0, foe.hits))` with bounded arithmetic. Match the standalone forecast's nominal damage for all listed strikes, without rolling hit or crit. Tint the portion between projected and current HP with the loss color. These are display values and the sidebar never runs battle simulation or handles clicks.

## Data flow and state ownership

The existing snapshot API is `Port_S2Snapshot()`, returning `const struct PortS2State *`. The sidebar uses the contract in `include/port/screen2.h`, which `port/game/screen2_game.c` fills from the map after game updates. Reuse `onMap`, `detail.valid`, `detail.unit`, EXP, all nine stats, magic flag, status, `items[]` and `forecast`. The snapshot already provides sprite ID, faction, acted/rescuing flags, item icon, durability, equipped flag and forecast hit count and effectiveness. Add `unsigned short banimId` and `short banimPalId` to `PortS2Detail` (resolved via `GetBattleAnimationId_WithUnique()`, `0` = no battle animation -> fall back to standing map sprite) and `unsigned char windowColor` to `PortS2State` (filled via `gPlaySt.config.windowColor & 3`). Any other consumer of the snapshot can ignore those fields.

Factor terrain, unit detail and forecast collection into a shared internal helper. Add a game-thread lightweight entry point, `Port_S2UnitSnapshot()`, that fills a separate transient `PortS2State` with just those fields and `onMap`. Keep the existing full entry point for the standalone map, army, controls and diagnostics. Its existing map-picture rebuild, unit scan and camera outline remain on that path. Reuse the same localized text cache and game-side getters, with localized text decoded into caller-owned scratch. The sidebar calls the lightweight API once on eligible frames and consumes the result immediately, before any other consumer. It falls back to the legacy map renderer if `onMap` is false. This API has no input queue side effects.

Preserve the existing cursor/selected-unit priority. Read terrain only for an in-bounds cursor and resolve the unit from `gBmMapUnit` first. On an empty tile during non-idle player phase, use the existing acting-unit fallback. For sidebar presentation reject invalid/dead/rescued units, hidden cursor candidates and any non-player candidate outside player fog visibility. A deliberately hidden blue acting unit may still be shown while moving if it is the active player unit, valid, alive and deployed. Never infer a unit from other occupancy maps through fog. Keep the standalone selection behavior available through its existing entry point. Zero or freshly fill the sidebar view each call, and require forecast participants as well as the forecast proc before rendering the forecast.

Put sidebar layout metadata, snapshots, decoded glyph/icon/portrait caches, and compositing buffers in ordinary host or game-side non-serialized storage. Game-side scratch follows the existing `#pragma clang section bss = "" data = ""` scope. Avoid `PORT_STATE`, the serialized game/EWRAM/IWRAM sections, GBA registers, palettes, OAM and VRAM when drawing the sidebar. Use bounded, validated ROM asset reads and private decode scratch, never the native face, icon or text drawing routines that allocate tiles or schedule DMA. Use existing fixed GBA mappings and low image base `0x10000000` with the current Windows linker settings. Keep POSIX and ELF build paths intact.

Keep save-state version, region order, section sizes and serialized structs intact. Preserve the current native build/address checks, which already limit states containing raw native pointers to compatible binaries. The panel preference stays in the host config across loads. Rebuild layout/snapshot on the next frame after load, reset or chapter transition and discard cached presentation geometry on load or reset. Cache only immutable art by asset ID within a loaded ROM and clear it when the ROM changes. For SDL save thumbnails, record the native origin alongside the last uploaded frame. When the panel is visible, copy its 240 native map columns into the existing 240×160 thumbnail. Continue the legacy center crop for frames without the panel. The thumbnail byte format is unchanged.

## Settings and host integration

```ini
[video]
widescreen_unit_panel = true
```

Add `bool widescreenUnitPanel` to `PortConfig` in `port/include/port_config.h`, default true (desktop also defaults **Widescreen** to 16:9). Read and write the key using the existing boolean convention in `port/src/config.c`. In `port/src/menu.cpp`, add the **Widescreen unit panel** checkbox directly below **Widescreen** on the Video page, with help text “Shows unit details on battle maps at 16:9 or wider.” Keep the checkbox editable at every width so a preference can be set before resizing. Use the existing config apply/save path in `host_sdl.c` to pass the option to the compositor on the game thread, including initial configuration. Apply on the following rendered frame. The composed frame continues through the normal presentation path and includes the panel in main-window captures.

The `second_screen` setting is independent. The desktop window and Android lower display can still show Map, Unit or Army. A standalone Unit view and the sidebar can display the same forecast simultaneously. The sidebar uses no touch regions, hotkeys or mouse targets. The standalone screen still owns its tab, cursor and button handling. When disabled, the 240 px native path, current widescreen geometry, OAM rules and fallback rendering follow the existing code path.

## Implementation sequence and verification

1. Share the game-side snapshot collection, add the lightweight reader and portrait field, and publish sidebar eligibility from validated wide frames.
2. Add effective viewport placement and compositing to `port/src/widescreen.c`. Put the plain C renderer in `port/src/unit_panel.c` and add it to the common `fe8_port` sources in CMake. Add the settings and host wiring, including the presentation history and thumbnail changes. Add `--unit-panel on|off` to `port/src/host_headless.c` so the headless host can drive the same option independently of SDL. Default it to off and reject other values.
3. Run the matrix below on a Windows UCRT64 headless EU build and smoke-check the SDL toggle. Keep fixtures, save copies, logs and output under ignored `build-headless-eu/` or `build-eu/`. Use a private SRAM copy per run and the local matching EU ROM. Start with bounded runs of at most 3,000 frames and a 60-second process timeout. Use `--dump-every 1` only for short transition replays located from a sparse capture or the existing Second Screen trace.

Example post-implementation commands from the repository root in the UCRT64 shell. Prepare `panel-fixtures/map.sav` as a disposable SRAM copy with a resumable chapter and derive the resume input from one sparse run for that fixture. Put the replay arguments in `panel-fixtures/replay-args.txt`, one shell argument per line (for example, `--press` on one line and `700:A:3` on the next). Replay the same input in every variant. Set the frame budget to the final sample plus one.

```sh
cmake -S . -B build-headless-eu -G Ninja -DFE8_HOST=headless -DFE8_REGION=eu \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang \
  -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_ASM_COMPILER=clang
ninja -C build-headless-eu -j4
rom='/c/progs/msys2/tmp/opencode/rom/Fire Emblem - The Sacred Stones (Europe) (En,Fr,De,Es,It).gba'
cp build-headless-eu/panel-fixtures/map.sav build-headless-eu/panel-on.sav
mapfile -t replay < build-headless-eu/panel-fixtures/replay-args.txt
timeout 60s ./build-headless-eu/fe8_headless.exe --rom "$rom" --width 284 \
  --unit-panel on --screen2 2 --frames 3000 --dump-every 60 "${replay[@]}" \
  --save build-headless-eu/panel-on.sav --out build-headless-eu/panel-on
```

Use existing `--press FRAME:KEYS:LEN` for chapter entry, cursor movement, forecast, confirmation, cancellation and menu transitions. When coordinating with the standalone Map view, `--screen2 1 --touch2 FRAME:X:Y` can move the cursor while player input is free. Capture P6 main frames from `frame_*.ppm` and standalone frames from `screen2_*.ppm`. Parse width, height and pixel bytes, then use per-row crops for comparisons. Inspect nearest-neighbor magnified captures for readability as well.

| Check | Evidence required |
| --- | --- |
| Disabled and below threshold | Compare matched 240, 256, 284 and 320 disabled frames byte-for-byte against the pre-feature build. On/off equality at 240 and 256. Use deterministic boot/input and matching SRAM for cross-build runs. |
| Panel bounds and camera | Compare a 284 enabled map's first 240 columns with the same native frame. At 292, 310, 312 and 320, verify the stated seam, then compare the enabled map crop to a panel-disabled run at width `M` using the same gameplay frame. Check center and both camera limits, the native cursor and HUD, movement/range tiles, weather and a world sprite crossing the visible fringe. On a narrow-map fixture, verify black columns and centering in `[0,M)` with an opaque panel at `[M,W)`. |
| Unit, empty terrain and fog | Hover blue, green and red units, an acted blue unit and an empty tile. Inspect art, clipped long names, HP thresholds, held-item order, equip marker, durability, rescue/status and neutral terrain. On a fog fixture verify that moving onto a hidden enemy tile yields terrain only. Check missing art and five-item rows at 284 and 320. |
| Forecast and collapse | Sample consecutive frames around forecast open, cancel and confirm. Verify names, initial and projected HP, damage multiplier and no-counter display against standalone Unit output. Verify collapse for title, world map, stat screen, event dialogue and both battle animation modes, and recovery on return. Compare collapsed output with legacy rendering at the same width at settled frames. |
| State and host behavior | Within the feature build, save a map with `--state-save FRAME:FILE` while off and load it with `--state-load FRAME:FILE` while on, then reverse the options. Confirm current data and config drive the first eligible frame, and compare matched state sizes and serialized region layout against the pre-feature build. Test an existing state from an address-compatible build with the normal loader. Use `--dump-mem FRAME:FILE` on matched on/off frames to compare I/O, palette, VRAM and OAM at width 284 versus native width 240 after the map settles. In SDL, toggle while on a map and on a non-map screen, restart to check persistence, resize through the threshold, check the 240×160 state thumbnail, and exercise standalone modes and touches with the sidebar enabled. Check that frame blending never shows the outgoing panel after collapse. |
