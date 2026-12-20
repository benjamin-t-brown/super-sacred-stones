# sdl2w port: GPU renderer and sdl2w host

Replace the SDL3 frontend with one built on
[sdl2w](https://github.com/benjamin-t-brown/sdl2w) (SDL2, C++23), and draw the
GBA picture on the GPU instead of compositing every pixel on the CPU. The port
is built and finished on Windows x86-64 first; Linux, PS Vita and the web
(WebAssembly) follow. The SDL3 host (`port/src/host_sdl.c`) is removed once the
new host reaches parity on Windows.

Decided with the owner (2026-12-17):

- GPU renderer plus sdl2w host; targets Windows, Linux, Vita and web; replace
  SDL3 outright.
- Everything on one thread: no game, render, worker, log or save threads of
  our own, and no Asyncify.
- Windows x86-64 first. The Vita is not built, tested or measured for frame
  rate during development; it is ported at the end. That stays cheap as long
  as the frontend uses only what vortexxe already uses on the Vita (SDL2,
  SDL2_image/mixer/ttf/gfx, sdl2w, the SDL2 renderer); no Vita-specific APIs
  in the frontend.
- Android is dropped with SDL3 (and with it the AYN Thor second screen and
  device vibration). The desktop second window is dropped too.
- Every desktop frame is drawn by the GPU renderer by the end of phase 5.
  The software PPU supplies the headless picture, the harness reference and
  the inputs used by the desktop's CPU overlay pass. Phase 5 removes the
  per-frame fallback from the frontend.
- Executed through the OMCL queue, one or more tasks per phase.

## Where the port is today

- `VBlankIntrWait()` calls `Port_RunFrame()` (`port/src/frame.c`), which runs
  the VBlank interrupt, then 160 scanlines through the software PPU
  (VirtuaPPU, `port/ppu/src/mode1.c`) with `PreLine()` applying HBlank DMA and
  interrupts between lines, mixes sound, and calls `Port_HostPresent()` with
  an ABGR frame. The game's call stack stays inside `AgbMain()`.
- The game waits for a frame in exactly four places, each the last statement
  of a main-update routine that `AgbMain`'s loop calls through
  `ExecMainUpdate()`: `src/bm.c:354`, `src/banim-ekrbattle.c:235`,
  `src/banim-ekrbattlestarting.c:95`, `src/sioerror.c:32`. The only other
  waits are scanline busy-waits (Gleipnir) that finish inside a frame
  (`Port_PollVCount`). One iteration of the `AgbMain` loop is one frame, and
  save states already rely on that boundary.
- The host interface is `port/include/port.h` (`Port_HostInit`, `Present`,
  `PollKeys`, `QueueAudio`, `WaitFrame`, `LoadRom`, `LoadSave`/`WriteSave`,
  `FrameBoundary`, perf and harness hooks). `host_sdl.c` (3,900 lines) adds
  the ImGui options menu (`menu.cpp`), save states, hotkeys and controller
  combos, touch controls, widescreen presentation, frame pacing, the second
  window (dropped in this port) and the scenario-harness hooks. `host_headless.c` has no SDL.
- Widescreen (`port/src/widescreen.c`) renders a frame up to 320 pixels wide;
  the unit panel, threat arrows, danger badges and map battle stats are drawn
  onto the finished frame by CPU code afterwards.
- Memory: desktop maps the GBA regions at their bus addresses and links the
  image below 4 GiB; ROM data symbols are absolute. The Vita keeps ordinary
  memory and translates GBA pointers at typed boundaries (`GBA_GET`,
  `Port_GbaTranslate`, section-relative aliases).

## Target architecture

```
 [one thread]
 sdl2w loop ─ GameStep() ─ one AgbMain iteration ─ ExecMainUpdate ─ VBlankIntrWait ─ Port_RunFrame
                                                                       (PreLine per line, APU, snapshot)
            ─ frontend: GPU picture ─ overlays ─ ImGui ─ present
```

### 1. Build and dependencies

- sdl2w (the bmin version, branch `fe8-bmin`) and bmin (`e60f65b`) come in
  through CMake `FetchContent` pinned to commits (not `main`), or from local
  checkouts (`FE8_SDL2W_DIR`, `FE8_BMIN_DIR`). They are compiled from source as
  static libraries (`libbmin.a`, `libsdl2w.a`) and consumed only through their
  classic headers, staged under `<build>/sdl2w-bundle/include/{bmin,sdl2w}`;
  never named modules (`CMAKE_CXX_SCAN_FOR_MODULES` stays OFF). The checkouts
  are read-only. The model is carcer-wayward-world's CMake and `deps.lock`.
- Windows: MSYS2 UCRT64 packages (`SDL2`, `SDL2_image`, `SDL2_mixer`,
  `SDL2_ttf`, `SDL2_gfx`; SDL2 2.32.10 is installed), the same compiler setup
  as vortexxe's `windows` preset. Later targets use VitaSDK's SDL2 (2.32.8,
  installed), the Emscripten ports (`-sUSE_SDL=2`) and Linux distribution
  packages.
- ImGui stays (same pinned tag) with `imgui_impl_sdl2` and
  `imgui_impl_sdlrenderer2` instead of the SDL3 backends.
- `CMakePresets.json` starts with `windows`; `linux`, `vita` and `wasm`
  presets are added in their phases. The game library (`fe8_game`) and
  `port/` C code build as today; the frontend becomes C++23 to match sdl2w.
- The frontend uses only SDL2 and sdl2w APIs that vortexxe already uses on
  every target. Anything missing (richer gamepad support, streaming audio,
  `SDL_RenderGeometry` helpers, render-target read-back, a second window)
  goes into sdl2w or this repository as listed in section 7.

### 2. Who owns the loop: a per-frame step, one thread

sdl2w's `Window::startRenderLoop` calls a callback once per frame, and on the
web Emscripten requires exactly that shape (`emscripten_set_main_loop`). The
game is turned into a step function instead of the frontend waiting inside the
game:

- `AgbMain` is split into `AgbInit()` (everything before the `while (1)`) and
  `AgbStep()` (one loop iteration: `ExecMainUpdate()`,
  `SoftResetIfKeyComboPressed()`, `Port_S2Frame()`,
  `Port_HostFrameBoundary()`). The original `AgbMain` stays as
  `AgbInit(); for (;;) AgbStep();` for the headless host and the harness.
- `VBlankIntrWait()` still calls `Port_RunFrame()`, which runs the frame's
  scanlines, sound and input and hands the frame to the frontend; it no longer
  presents or waits itself. Because the four waits are the last statement of
  their routine, returning from `AgbStep()` right after is exactly where the
  game would have resumed.
- The frontend's loop callback calls `GameStep()`: it runs `AgbStep()` until
  one frame has been produced (a main-update routine that produces no frame
  just runs again, with a bound), then renders, draws the menu and presents.
  Pacing is VSync plus the existing display-rate code on desktop, and the
  browser's animation frames on the web.
- Soft reset and quit use `longjmp` today (`port/src/main.c`). The `setjmp`
  points move into `GameStep()`: a reset jumps back there, which runs
  `AgbInit()` on the next step; quit ends the loop. Plain `setjmp`/`longjmp`
  inside one call works on every target, including wasm, without Asyncify.
- The ImGui menu, harness hooks and save-state requests keep the existing
  "request now, apply at the frame boundary" pattern (`RunPendingState`,
  `sMenuRequested`), now naturally between steps.

Threads that exist today and what happens to them:

| Thread | Today | Plan |
| --- | --- | --- |
| Vita PPU workers (3 cores) | software PPU scanlines | removed; the GPU renderer does that work |
| Vita log writer | keeps memory-card writes off the frame | removed; logs written synchronously through SDL file I/O (Vita frame rate is not a concern now; revisit at the Vita phase) |
| Vita save writer | keeps SRAM writes off the frame | removed; saves written synchronously with the same `.tmp`/`.bak` replacement rules |
| SDL audio | SDL's internal device thread | stays (SDL_mixer's). Our only code on it is the `Mix_HookMusic` copy out of a ring buffer the main thread fills (section 7, G2) |

### 3. sdl2w host (`port/src/host_sdl2w.cpp`)

Feature parity with today's SDL3 host on Windows, using a desktop parity
checklist (the same rows as `packaging/vita/README.md`, desktop column):

- window and renderer through `sdl2w::Window` (GPU mode); fullscreen, window
  scale, integer scaling, smooth filter, LCD/CRT effect via render targets,
  VSync and display-rate pacing (`SDL_RenderSetVSync`, the existing pacing
  and audio-ratio code), frame blending;
- input: keyboard, `SDL_GameController` (bindings, stick dead zone, rumble,
  combos: L+R+Select / Select+Start menu, L+R+Up/Down states), touch pad and
  its layout editor (mouse on desktop);
- audio: `Port_HostQueueAudio` fills a ring buffer (resampled to SDL_mixer's
  44.1 kHz with the existing drift correction) that SDL_mixer's
  `Mix_HookMusic` callback drains (section 7, G2);
- options menu (ImGui), settings.ini, saves, save states with thumbnails, ROM
  loading and validation;
- widescreen and the unit panel, threat indicators, map battle stats;
- the options menu loses its second-screen and device-vibration settings
  (`second_screen` and `[rumble] device` are still read from old settings
  files and ignored);
- every `FE8_TEST_HARNESS` hook (`dump_screen`, virtual menu input), so
  `tools/port/test_harness.py --target sdl` keeps working; ported first, so
  the scenarios guard the rest of the port.

This phase keeps the software PPU: the host uploads its frame. It is the
parity checkpoint at which SDL3 is deleted.

### 4. GPU renderer (`port/gpu/`)

The GBA picture is rebuilt each frame from video memory and drawn with the
SDL2 renderer. SDL2 has no shaders, so palette lookup happens on the CPU when
tiles are converted to textures, and everything else (scrolling, priority,
flips, affine, blending, fades, windows) is done with textured quads, clip
rectangles, render targets and blend modes.

**Frame snapshot.** `Port_RunFrame` records the I/O registers in `PreLine()`
and captures VRAM, palette and OAM at the end of the frame. Forced blank
preserves the software PPU's early return and uses the frame-start registers
to paint a white GPU band. The CPU layout pass supplies the extended map
columns, threat-marker visibility and picture brightness for the side bars.
The harness also uses the software picture from that pass as its reference.

**Bands.** Consecutive lines with identical display registers form a band.
A normal frame is one band; HBlank effects (wavy backgrounds, spotlights,
per-line scroll in battle intros) give up to 160. Each band is drawn with a
clip rectangle of its lines.

**Textures and caches.**

- *BG layers*: each text BG's whole tile map (256 or 512 pixels square) is
  converted to an RGBA texture and kept until its map, the tiles it uses or
  its palette entries change (detected by hashing those bytes each frame).
  Scrolling is then only a source-rectangle change, so the map camera costs
  nothing. Palette fades re-convert only the changed tiles and palette
  banks, using a per-tile cache under the layer texture.
- *Affine BG2*: the same (R10-02), a source-rectangle copy for a translation
  and `SDL_RenderGeometry` quads with the band's matrix otherwise; wrap-around
  draws the neighbouring copies.
- *Sprites*: each OAM entry's pixels (tiles, palette bank, size) are
  converted to a cached texture keyed by content; regular sprites are
  copies with flips, affine and double-size sprites are geometry quads.
- *Overlays*: widescreen extra columns, unit panel, threat arrows, danger
  badges and map battle stats keep their CPU drawing code but draw into a
  transparent overlay buffer that is uploaded and drawn last.

**Composition.** For each band, draw priority 3 to 0: the enabled BGs of
that priority (BG3 first), then the sprites of that priority (higher OAM
index first). Backdrop colour first.

**Effects, mapped to the GPU:**

| GBA feature | GPU technique | Exact? |
| --- | --- | --- |
| BG scroll, flips, priority | source rects, flip flags, draw order | yes |
| 4bpp/8bpp tiles, palettes | CPU conversion into cached textures | yes |
| WIN0/WIN1 rectangles | per-layer clip rectangles | yes |
| Alpha blend (BLDCNT/BLDALPHA), EVA+EVB=16 | layered alpha when every visible lower layer is a second target, per-pixel contributions for mixed targets | within oracle tolerance |
| Alpha blend, EVA+EVB≠16 | Layered blend and additive passes where applicable. Per-pixel render-target contributions handle EVA+EVB<16 and cases that need an unmodified lower layer. | within oracle tolerance |
| Brightness fade (BLDY) | black/white rectangle for contiguous targets, per-pixel contributions otherwise | within oracle tolerance |
| Semi-transparent sprites | sprite drawn with alpha EVA/16 or resolved as the first target in a per-pixel recipe | as alpha blend |
| Affine sprites and BG2 | `SDL_RenderGeometry` quads (R10-02) | yes (sampling matched, see below) |
| HBlank per-line changes (scroll, palette, DISPCNT) | bands from the inputs the PPU uses (R10-02) | yes |
| Mosaic | snap to each block?s top-left sample and stretch cached texels with nearest copies, including partial blocks at band and sprite edges | yes for text BGs and OBJ. Affine BG2 follows the reference, which ignores its mosaic bit |
| OBJ window | obtain coverage from opaque OBJ-window texels, then apply WINOBJ through the composition mask textures wherever WIN0 and WIN1 leave the pixel uncovered | yes |
| Forced blank | fill the native viewport with white | yes |
| 5-bit colour precision | 8-bit blending | ±10 per channel only on affected pixels (`GPU_TOLERANCE_BLEND`: the PPU truncates to 5 bits, one step is 8), ±1 elsewhere |

**Phase 5 complete (R10-04).** The frontend always draws the GBA picture
through the GPU renderer. It logs a failed draw and terminates the run.
The software PPU still supplies the headless picture and the harness oracle,
and the desktop CPU layout pass supplies overlay inputs. The remaining colour
approximation is fixed-function 8-bit blending against the PPU's 5-bit
arithmetic, within the documented per-pixel tolerance.

**Oracle.** The software PPU stays in the tree as the reference: headless
builds use it, and a harness mode renders every captured frame both ways and
compares them (exact match outside the documented ±1 colour tolerance, or a
listed approximation). Scenarios fail on unexplained differences.

**Module layout (R9-01).** Everything is under `port/gpu/`:

- `gpu.h`, `gpu.c` (C, in `fe8_port`, no SDL, also linked into the headless
  build): `GpuSnapshot` (per-line display registers `io[0x58]` without
  DISPSTAT/VCOUNT, plus the line's backdrop colour; VRAM, palette and OAM at
  the end of the frame), `Gpu_BuildBands`, the classifier `Gpu_ClassifyBand` /
  `Gpu_PlanFrame`, `Gpu_CompareFrames` (the oracle's comparison) and the
  per-run `GpuStats`. `fe8_gpu_test` (`tools/port/gpu_test.c`, headless build,
  no ROM) checks bands and classifier on synthetic frames: a normal frame is
  one band, per-line scroll gives one band per distinct run, up to 160.
- `gpu_render.h`, `gpu_render.cpp` (`gpu::Draw`, `Target`, `Previous`, `ReadBack`, in the
  sdl2w host only): draws the planned bands into a ring of two native-resolution
  `SDL_TEXTUREACCESS_TARGET` textures (current and previous frame) (frame width x 160, widescreen columns
  included), one `SDL_RenderSetClipRect` per band. Only SDL_RenderCopy/Ex, render
  targets, fill rectangles, clip rectangles and (later, affine only)
  `SDL_RenderGeometry` are used; the clip-rectangle call sites are marked
  "Vita phase".
- `port/src/frame.c`: `Port_RunFrame` still runs the software PPU and
  `PreLine()` for every line, and when the snapshot is enabled records the
  registers in `PreLine()` and the memory after the frame. The snapshot is a
  static buffer in `gpu.c`, not part of save states.
- `port/src/host_sdl2w.cpp` draws every planned frame into the GPU target.
  `DrawScene` presents that texture through the scaling, LCD/CRT effect,
  menu and touch overlay. Frame blending uses the current and previous
  published GPU targets. Save-state thumbnails are read back from the
  current published target. The renderer checks the calls that determine
  the target's contents and restores renderer state after a failed draw.
- Classifier (historical, R9-01/R9-02; the current rules are the R9-04 notes below: windows,
  OBJ, colour effects and semi-transparent sprites are drawn now): a band is GPU-drawn when it is the backdrop colour alone
  (no BG/OBJ layer, no forced blank, BLDCNT does not fade the backdrop), or
  (R9-02) mode 0 with text BGs only: no OBJ, no windows, no BG mosaic and no
  colour effect that can change a pixel (effect 0, brighten/darken of nothing
  on screen or by EVY 0, or an alpha blend whose first-target layers have no
  second target below them; a backdrop first target is never a no-op, since a
  transparent BG pixel blends the backdrop). Every other band, and so every
  other frame, falls back.
- Text BG layers (R9-02, `gpu_render.cpp`): per BG one ABGR texture of the whole
  map (256/512 square, 4bpp/8bpp, flips and palette applied, colour 0
  transparent) and a per-cell cache (map entry, FNV-1a hash of the tile bytes,
  hash of only the palette entries the tile uses, so editing an entry it does
  not show converts nothing) checked every frame;
  only changed cells are converted and only the changed span of each tile row
  is uploaded. Scrolling and wrap-around are source rectangles (up to four
  `SDL_RenderCopy` pieces per band and layer); layers are drawn by priority 3
  to 0, BG3 first within a priority, over the backdrop. The GPU log line,
  `result.json` `gpu` (`bg_layer_checks`, `bg_layer_hits`, `bg_cells`,
  `bg_cells_converted`, `bg_uploads`) and the runner report the cache hit
  rates.

- Regular sprites and WIN0/WIN1 (R9-03, `gpu_render.cpp`): a band may now have
  OBJ and WIN0/WIN1 on. Each OAM entry (non-affine, normal mode, no mosaic;
  `Gpu_PlanFrame` rejects a band when an affine, semi-transparent, OBJ-window or
  mosaic sprite touches its lines, or the OBJ window is on) is converted into a
  texture cached by content (size, depth, tile bytes in the 1D/2D mapping,
  palette entries), drawn with `SDL_RenderCopyEx` flips. Per priority 3 to 0: the
  BGs (BG3 first), then the sprites, highest OAM index first. The software PPU
  lets the lowest OAM index win a pixel whatever the priorities, so `Draw`
  returns false (software frame) when a lower index with a larger priority
  number overlaps an opaque pixel of a higher index with a smaller one. A band
  is split into line segments and column spans by the window edges (WIN0 over
  WIN1 over outside, wrapped spans as the PPU does); each layer is drawn once
  per run of spans that WININ/WINOUT enable it in, inside that run's clip
  rectangle. With sprites on, a colour effect is only a no-op when no sprite or
  backdrop first target exists.

- Colour effects (R9-04, `PlanRegion` in `gpu_render.cpp`; `Gpu_ClassifyBand` no
  longer rejects effects): alpha blends with every layer below a 2nd target (the layers
  below a BG that covers the whole band, found from the layer cache's
  fully-opaque cells, are ignored), semi-transparent sprites as forced first
  targets, the backdrop as first+second target (its colour is computed), and
  BLDY fades as a black or white (248) rectangle after the topmost target layer
  when every layer under it that can show is a first target. Sprites the host
  tints (threat indicators' effective-weapon highlight) get a tinted palette
  (`GpuSnapshot.objTint`).
- The exact path (R10-03, "the exact path: per-pixel recipes" in `gpu_render.cpp`):
  a window region the layered passes above cannot draw exactly (mixed 2nd-target
  and other layers below, two blended layers, EVA+EVB<16, fades with a non-target
  layer below, a backdrop that must both self-blend and supply its raw colour
  as a lower layer, tinted sprites in an effect, and
  sprites that overlap across priorities, the PPU's quirk where the lowest OAM
  index wins the pixel whatever the priorities) is resolved per pixel. The CPU walks the
  layers' opacity like the PPU (the lowest OAM index owning the sprite layer) and
  groups the pixels by recipe (top layer, layer below, effect); the renderer makes
  the colours: each layer is an image (BGs from their cached textures, the sprites
  drawn in OAM order into their own render target, a second sprite target with the
  tint cut to five bits as the PPU does before an effect), and the recipe's mask
  texture (white on its pixels) adds the top layer at EVA/16 and the one below at
  EVB/16 (a fade scales the layer and adds white) with standard blend modes and
  colour/alpha mod. Every pixel belongs to one recipe, so the sum is exact apart
  from the 5-bit truncation, within the oracle's blend tolerance. `color_effect`
  and `sprite_order` no longer exist, and `sprite_mode` is gone for tinted and
  semi-transparent sprites (only OBJ-window and mosaic sprites remain, as
  `obj_window` and the mosaic reasons). `fe8_gpu_render_test` checks 18 scenes
  (`port/gpu/test_exact.inc`) against a per-pixel reference written from the PPU's
  rules on the software renderer and on Direct3D 11 when available.
- Overlays and widescreen (R9-04): the GPU draws the GBA picture's 240 columns
  at `nativeOrigin` into a target cleared to black; everything the CPU composes
  goes into one frame-wide transparent overlay that `Draw` uploads and draws last
  (`Port_WideOverlay()`, built by `BuildOverlay` in `widescreen.c`). Outside the
  picture columns (widescreen extra columns, black map edges, unit panel,
  pillars, battle portraits, with `UpdateSideLevel`/`ShadeSides` shading, all
  drawn by the unchanged CPU code) the overlay is the finished frame, opaque. Over
  the picture it holds only what the CPU drew on it (threat arrows, danger
  badges, map battle stats) with explicit coverage: `CapturePicture` marks every
  picture pixel alpha 0xFE, the drawers write opaque colours, and a pixel that is
  opaque again was drawn over (also when it ended up the PPU's colour); the alpha
  is restored afterwards, so the software frame is unchanged. An invalid
  overlay layout is reported as a frame error (`cpu_composed`).
- Oracle tolerance: +/-1 per channel everywhere except the pixels a colour effect
  can actually change (`Gpu_BlendMask`, a per-pixel model of the PPU's layer order:
  enabled, window-visible, opaque text BG and sprite pixels are ordered by priority;
  a pixel gets +/-10 when its top layer is a first target (or a semi-transparent
  sprite) and, for alpha, the layer below it is a second target, or for a fade
  EVY is not 0; pixels in a window without the effect flag, EVA=16/EVB=0, disabled
  or hidden first targets and CPU overlay pixels (opaque, drawn last) stay at +/-1).
  Negative controls in `gpu_test`: no-op effects, a disabled first target, a
  first target hidden under an opaque non-target BG, a window without the effect
  flag and a semi-transparent sprite inside such a window all give an empty mask,
  and an error of 3 outside the mask of a frame that has an effect elsewhere is
  reported.
- Layer cache: the layers prepared for a region are pinned until it is drawn, so
  a later layer of the same region cannot recycle them (regression in
  `gpu_render_test`: nine bands, 18 configurations, 8 slots).
- Texture state: blend and alpha setup or reset failures reject the pending GPU
  frame as `renderer`. An invalid layer, sprite or overlay texture is discarded
  so the next GPU frame can recreate it. `gpu_render_test` injects failures and
  checks that they leave the published targets intact.

**Windows GPU coverage (R10-01 baseline, table updated by R10-02).** The EU
`windows-harness` build passed 52 SDL runs from 48 scenario files with
`--oracle --jobs 2`; the R10-01 baseline had 283,796 frame comparisons and
zero mismatches, the table of R10-02 (historical, before R10-03) 300,538 and zero. The same runs passed
with the default GPU setting and produced identical frame counts. The
sweep includes every scenario file except `campaign` and `vita-perf-*`.

The `gpu-*` fixtures capture Fire, Lightning, Flux, Heal, a swordmaster
critical hit, a level-up, a Hero Crest promotion to Assassin, an Iron Bow
shot at two tiles, Bolting at five tiles, a map-only battle, and Eirika's
ride from Castle Frelia toward Ide. The battle fixtures use Chapter 2
with widescreen and the unit panel. Their PPM assertions pin the software
reference pixels while the oracle checks the GPU output. The world-map
fixture uses the chapter win operation to reach the opening travel
sequence, then focuses and selects Ide through the world-map controls.

R10-02 removed the `mode` and `midframe` reasons and the affine part of
`sprite_mode` from every one of these runs: the R10-01 table had `mode` frames
(71 to 1,484 per run) and `sprite_mode` frames (70 to 992) in 48 of them and
none with `midframe`; the table below has none of the three, and the two names no
longer exist (every valid affine input is drawn). The GPU share rose in every
run that had them, for example animated-battle 93.5 % to 96.8 %, eu-class-reel
64.2 % to 77.7 %, prologue-to-ch3-eirika 83.8 % to 86.8 %, gpu-world-map 87.4 %
to 91.0 %; wide-title-menu had none of them and is unchanged.

R10-03 removed `color_effect` and `sprite_order` (and the tinted and
semi-transparent part of `sprite_mode`) from every run: the only fallbacks left
are `obj_window` (gpu-promotion 253, the three eu-class-reel runs 300 each),
and every run has 0 oracle mismatches. Rows were re-measured on the
`windows-harness` build; the totals are the frames presented in the run.

The table uses runner names, including separate rows for scenario
variants. GPU share covers all presented frames from startup through
scenario completion. Each fallback frame is counted once under its
reported `Gpu_FallbackName`. The wrong-slot resume case exits before
presentation.

| scenario | GPU / total frames | share | fallback frames by reason | oracle mismatches |
|---|---|---|---|---|
| animated-battle | 7400 / 7400 | 100.0 % | none | 0 |
| effective-weapon | 3886 / 3886 | 100.0 % | none | 0 |
| eu-battle-popup-it | 7500 / 7500 | 100.0 % | none | 0 |
| eu-class-reel | 13700 / 14000 | 97.9 % | obj_window 300 | 0 |
| eu-class-reel-es | 13700 / 14000 | 97.9 % | obj_window 300 | 0 |
| eu-class-reel-wide | 13700 / 14000 | 97.9 % | obj_window 300 | 0 |
| eu-item-popups-it | 4542 / 4542 | 100.0 % | none | 0 |
| eu-juna-fruit-popup | 5000 / 5000 | 100.0 % | none | 0 |
| eu-stat-booster-popup | 5000 / 5000 | 100.0 % | none | 0 |
| gpu-anima-fire | 5300 / 5300 | 100.0 % | none | 0 |
| gpu-critical-hit | 5300 / 5300 | 100.0 % | none | 0 |
| gpu-dark-flux | 5300 / 5300 | 100.0 % | none | 0 |
| gpu-level-up | 5300 / 5300 | 100.0 % | none | 0 |
| gpu-light-lightning | 5300 / 5300 | 100.0 % | none | 0 |
| gpu-long-range-bolting | 5300 / 5300 | 100.0 % | none | 0 |
| gpu-map-only-battle | 5300 / 5300 | 100.0 % | none | 0 |
| gpu-promotion | 5047 / 5300 | 95.2 % | obj_window 253 | 0 |
| gpu-ranged-bow | 5300 / 5300 | 100.0 % | none | 0 |
| gpu-staff-heal | 5300 / 5300 | 100.0 % | none | 0 |
| gpu-world-map | 26000 / 26000 | 100.0 % | none | 0 |
| map-anim-combat | 4600 / 4600 | 100.0 % | none | 0 |
| map-anim-stats-4x3 | 4600 / 4600 | 100.0 % | none | 0 |
| map-anim-stats-layout-4x3 | 6000 / 6000 | 100.0 % | none | 0 |
| map-anim-stats-layout-undocked | 6000 / 6000 | 100.0 % | none | 0 |
| map-anim-stats-long-range-native | 4600 / 4600 | 100.0 % | none | 0 |
| map-anim-stats-long-range-undocked | 4600 / 4600 | 100.0 % | none | 0 |
| map-anim-stats-monster-stone | 4600 / 4600 | 100.0 % | none | 0 |
| map-anim-stats-nocounter | 4600 / 4600 | 100.0 % | none | 0 |
| map-anim-stats-pose-4x3 | 4200 / 4200 | 100.0 % | none | 0 |
| map-anim-stats-pose-undocked | 4200 / 4200 | 100.0 % | none | 0 |
| map-anim-stats-restore | 5500 / 5500 | 100.0 % | none | 0 |
| map-anim-stats-wide-panel | 4600 / 4600 | 100.0 % | none | 0 |
| prologue-to-ch3-eirika | 44019 / 44019 | 100.0 % | none | 0 |
| resume-suspend | 33 / 33 | 100.0 % | none | 0 |
| resume-suspend-wrong-slot | 0 / 0 | 0.0 % | none | 0 |
| savestate-combo | 4000 / 4000 | 100.0 % | none | 0 |
| sdl-display-menu | 4230 / 4230 | 100.0 % | none | 0 |
| sdl-menu-parity | 4180 / 4180 | 100.0 % | none | 0 |
| suspend-save | 3865 / 3865 | 100.0 % | none | 0 |
| vita-animated-battle | 4700 / 4700 | 100.0 % | none | 0 |
| vita-battle-counter | 6500 / 6500 | 100.0 % | none | 0 |
| vita-battle-levelup | 5900 / 5900 | 100.0 % | none | 0 |
| vita-display-danger | 4800 / 4800 | 100.0 % | none | 0 |
| vita-display-panel | 4800 / 4800 | 100.0 % | none | 0 |
| vita-display-parity | 4800 / 4800 | 100.0 % | none | 0 |
| vita-display-threat | 4800 / 4800 | 100.0 % | none | 0 |
| vita-help-box | 4198 / 4198 | 100.0 % | none | 0 |
| vita-map-animation-battle | 4600 / 4600 | 100.0 % | none | 0 |
| vita-resume-prologue | 49 / 49 | 100.0 % | none | 0 |
| vita-suspend-prologue | 3878 / 3878 | 100.0 % | none | 0 |
| wide-chapter-intro | 1390 / 1390 | 100.0 % | none | 0 |
| wide-title-menu | 1490 / 1490 | 100.0 % | none | 0 |

- Affine BG2, affine and double-size sprites, mid-frame changes (R10-02,
  `Gpu_PlanFrame`, `gpu_render.cpp`):
  - *Inputs the PPU uses.* `Gpu_PlanFrame` builds the bands from normalised
    lines: every line's backdrop is entry 0 of the end-of-frame palette (the PPU
    converts the palette once, after all the HBlank writes), the BG mode is the
    one at the start of the frame (GBA modes 1 and 2 are the PPU's affine path:
    BG0/BG1 text, BG2 affine, BG3 draws nothing; the other modes, bitmap ones
    included, are drawn as text BGs), and DISPCNT is the frame-start value on the
    affine path but per line otherwise (layers, windows, OBJ mapping), with
    the mode and forced-blank bits always the frame's. An HBlank palette or
    DISPCNT change is therefore ordinary bands; the BG registers, windows and
    colour-effect registers were already per band. `GpuPlan.affine` and
    `bg2RefX/Y` (BG2's internal reference per line: BG2PB/PD advance it, a changed
    BG2X/BG2Y reloads it, as `virtuappu_mode1_affine_precompute`; the host's HDMA
    write strobes are never set in this port) carry the rest.
  - *Affine BG2.* The map (128 to 1024 pixels square, one byte per cell, 8bpp,
    palette index straight into the BG palette) is a cached layer texture like
    the text BGs (same per-cell hash cache, `BgCfg.affine`), with a one texel
    border. A translation matrix (PA = PD = 256, PB = PC = 0: scrolling, the
    usual case) is the same source-rectangle copy as a text BG, wrapped or clipped.
    Anything else is `SDL_RenderGeometry`: for each wrapped copy of the map that
    the band can reach one quad from the band's matrix and the reference point
    of its first line. The quad is the texture proper (the border only catches
    the rasterizer's snapping), and neighbouring copies share their edge
    vertices exactly, so every pixel is drawn, and blended, once. A singular
    or very steep matrix (an entry beyond 16 texels per pixel), a band that
    reaches more than 64 copies and vertices beyond 16,000 pixels are drawn
    texel by texel instead: runs of equal source texels become one-texel
    `SDL_RenderCopy` stretches computed with the PPU's integer formula and the
    plan's per-line reference points. That is exact but slower; no scenario
    reaches it.
  - *Mode 2 BG3.* The software PPU leaves the affine BG3 of mode 2 transparent
    (`port/ppu/src/mode1.c` clears it) and the software PPU is the reference, so
    the GPU path draws nothing for it either; `gpu_render_test` pins that (a
    mode 2 frame with BG3 on shows the backdrop only). This is an approved exception
    to "draw affine BG3" (owner decision, 2026-12-19).
  - *Non-wrapping edges.* A clipped (overflow off) map's quad reaches half a texel into
    its transparent border, so texels at a fractional edge keep their pixels; a band
    is marked opaque (`AffineCovers`) only when the sampled source rectangle at the
    actual offset lies inside the map. `gpu_render_test` has right- and bottom-edge
    cases and a clipped-fade case.
  - *Affine and double-size sprites.* The cached sprite texture gets a transparent
    border; the quad is the whole texture transformed by the OAM matrix about
    the centre of the sprite's bounds, clipped to the bounds. An identity matrix
    is a plain copy, an all-zero matrix (every pixel samples the centre texel) is
    a one-texel stretch, and a rank-1, very steep or very far matrix is drawn
    texel by texel inside the sprite's bounds like a BG2 (the same formula as the
    PPU), so no affine sprite is `sprite_mode`; only OBJ-window and mosaic sprites are. Affine sprites join the ordering, tint and
    blend logic through the same per-pixel model (`ObjOpaque`, `Gpu_BlendMask`).
  - *Sampling.* The PPU samples texel floor(F(x, y)) for the pixel whose corner is
    (x, y); a renderer samples at the pixel centre. The quad's texture
    coordinate at a point s is F(s - 0.5) plus a bias of 1/1024 texel (F is a
    multiple of 1/256 texel on a pixel; samplers quantize to 1/256), and the
    vertices are rounded to a 1/64 pixel grid with their coordinates derived
    from the rounded positions, so the rasterizer's own snapping changes
    nothing. A sprite's quad stops half a texel inside its transparent one texel
    border, so its edge falls on transparent texels; a map's quad is the texture
    proper and a pixel the rasterizer assigns to a copy by a hair samples the
    border, which repeats the opposite edge when overflow wraps (transparent
    otherwise), so seams are exact. `SDL_RenderGeometry` ignores the texture's
    alpha modulation (checked on Direct3D 11, OpenGL and the software renderer),
    so the vertices carry it. SDL's software renderer rasterizes triangles on
    whole pixels and texels and cannot do this; the Direct3D 11 renderer matches
    the PPU exactly in `gpu_render_test` (eighteen BG2 matrices including rotation,
    shear with fractions, zoom out to 4 and 11.7 texels per pixel, 1024 maps,
    singular, zero, near-singular and steep matrices, three bands with HBlank
    matrices, and two half-transparent wrapped BG2 over the backdrop checking
    the seams; seventeen sprite cases, rank-1 and steep ones included) and in
    every scenario.
  - *Test.* `fe8_gpu_test` checks the normalised bands (palette and DISPCNT
    changes, latched DISPCNT in mode 1, the per-line BG2 reference) and that
    affine sprites are classified; `fe8_gpu_render_test` runs the text-BG tests on
    the software renderer, then the affine tests on a hidden Direct3D 11 window
    (the software renderer only gets a gross-error check when no accelerated
    renderer exists), against per-pixel references written from the PPU's
    formulas, and a mid-frame palette and DISPCNT case.
**Diagnostics.** `Port_Log`, the harness trace and `result.json`
report the GPU frame share, band counts, oracle comparisons and mismatches.
The legacy fallback counters are retained for the coverage gate. Every
successful run has zero counts for every reason.

**Oracle mode.** `test_harness.py --target sdl --oracle` sets
`FE8_GPU_ORACLE=1`. The harness reads every GPU frame back and compares it to
the software reference with a tolerance of ?1 per RGB channel. The tolerance
is ?10 only where the reference layer and window rules allow a colour effect
to change the pixel. Raw PPM assertions continue to pin the software
reference. Screen captures read the presented SDL picture. A mismatch fails
the scenario with exit 3 and writes the software, GPU and difference images.
`FE8_GPU_BREAK=1` enables the oracle and deliberately corrupts the picture
to verify the failure path.

### 5. Memory model per target

| Target | Model |
| --- | --- |
| Windows, Linux | fixed GBA mappings and absolute symbols (unchanged) |
| Vita | translated pointers and section-relative aliases (unchanged), `-fno-toplevel-reorder` |
| Web | the Vita model, generalised from `FE8_VITA` to a `FE8_TRANSLATED_MEMORY` switch: wasm memory cannot be mapped at fixed addresses, and wasm-ld lacks absolute data symbols |

### 6. Web specifics

- Same per-frame step as desktop, driven by `emscripten_set_main_loop`
  through sdl2w; single-threaded, no Asyncify, no special hosting headers.
- The player provides the ROM through a file picker; it is checked by hash
  and stored in IndexedDB (sdl2w's IDBFS support), with saves, save states
  and settings alongside. Nothing from the ROM is shipped.
- Audio starts on the first user gesture (browser autoplay rules).
- Keyboard, gamepad (browser Gamepad API through SDL2) and touch.

### 7. sdl2w gaps

What sdl2w (`src/lib`, as vortexxe uses it) does today against what the port
needs, and where each fix lives (decided 2026-12-17). Every sdl2w change is
backward compatible: vortexxe builds and behaves the same without edits.

| # | Gap | sdl2w today | Proposal |
| --- | --- | --- | --- |
| G1 | Gamepad | Turns controller 0's buttons into fake key presses (A→Space, B/L→Shift, X/R→Z, Y→Down, Back→RCtrl, Start→Return, left stick→arrows). Z is the game's B key and Return its Start, so the emulation collides with the keyboard bindings and hides which button was pressed. Raw events do reach `Events::setEventHandler`. | **Decided: sdl2w switch.** `Window2Params::controllerAsKeys` (default `true`, vortexxe unchanged) guards the controller-to-key translation for buttons, the left stick and the Vita joystick fallback; raw events still reach `Events::setEventHandler`. This game sets it `false` and keeps its own input layer (the existing keyboard and `[gamepad]` bindings, remapping capture, combos, dead zone, fast-forward axis, rumble), ported from SDL3's gamepad API to SDL2's GameController API. The keyboard path reads raw scancodes either way. |
| G2 | Audio | `Window::init` opens SDL_mixer on the device (44.1 kHz stereo). The GBA mixer needs a continuous stream pushed every frame. SDL_mixer's only stream hook (`Mix_HookMusic`) calls our code on SDL's audio thread. | **Decided: no sdl2w change.** SDL_mixer keeps the device; the GBA stream goes through `Mix_HookMusic`. The main thread writes each frame's samples into a ring buffer (resampled to 44.1 kHz with the existing drift correction) under an `SDL_mutex` the hook shares; the hook only copies from that buffer. (`SDL_LockAudio` would not do: it locks SDL's legacy device, and SDL_mixer opens its own with `SDL_OpenAudioDevice`.) That copy is the one piece of our code on SDL's audio thread. |
| G3 | Window, resize, fullscreen | No `SDL_Window*` getter; window not resizable; drawing always goes through a fixed `renderW`×`renderH` intermediate texture with `SDL_RenderSetLogicalSize`; the Vita path hard-codes 960×544 letterboxing. The port needs a resizable window, fullscreen toggle, window scale, integer scaling, auto widescreen from the window shape and the LCD/CRT effect at output resolution. | **Decided: sdl2w.** `getSdlWindow()`, a resizable flag, and an intermediate that follows the window size (or can be disabled so the host draws to the back buffer and presents). |
| G4 | Event loop | `renderLoop` stops reading the event queue on focus gain/loss and quit (`break`), so the rest of that frame's events arrive a frame late and never reach the handler. | **Decided: sdl2w.** Process every event (bug fix). |
| G5 | GPU drawing | Sprites, text, rects and lines; no geometry, custom blend modes, clip rectangles per draw, streaming textures or read-back. | This repository, on `Draw::getSdlRenderer()`: the GBA renderer is too specialised for a general library. Uses SDL2 core calls only (`SDL_RenderGeometry`, render targets, `SDL_RenderSetClipRect`, blend modes, `SDL_RenderReadPixels`). |
| G6 | VSync toggle | `SDL_RENDERER_PRESENTVSYNC` always on. | This repository: `SDL_RenderSetVSync` on the renderer; no change. |
| G7 | Start-up delay | `startRenderLoop` runs an init callback for 500 ms before the loop callback. | This repository: `setInitTimeMax(0)`; no change. |
| G8 | Web saves | IDBFS mounted at `/sdl2wdata` with sync on load; no public "persist now". | **Decided: sdl2w, in the web phase.** A public sync call after writing saves, states and settings. |
| G9 | Logging | Own `Logger`. | This repository keeps `Port_Log`; no change. |

## Phases

Phases 1 to 5 are Windows x86-64 only. Each has a scenario gate.

1. **Build foundation (Windows).** sdl2w pinned and building with MSYS2
   SDL2; `windows` preset; an empty sdl2w window. Gate: builds and opens a
   window; existing headless build unaffected.
2. **Per-frame step.** `AgbInit`/`AgbStep`, `GameStep` with the reset and
   quit jumps, `Port_RunFrame` no longer presenting or waiting itself;
   headless keeps the blocking loop. Gate: every headless scenario passes
   unchanged, including suspend/resume chains and soft reset.
3. **sdl2w host, software PPU (Windows).** Everything in section 3, harness
   hooks first. Gate: the desktop parity checklist and all `sdl`-target
   scenarios pass on the new host. Then delete `host_sdl.c`, SDL3, the SDL3
   ImGui backends, the Android build and the second-screen code. The Vita build stays
   broken until phase 7.

   Through phases 1–3 the SDL3 host and its builds don't have to keep
   working: `host_sdl.c` stays as the read-only reference for porting, and
   only the headless build, its scenarios and the new presets must stay green.
4. **GPU renderer core.** Snapshot, bands, BG/sprite caches, priority
   composition, rectangle windows, common blending and fades, overlays,
   widescreen; classifier and software fallback; oracle mode in the harness.
   Gate: oracle-clean on all scenarios; map, menus and map battles on the GPU
   path.
5. **GPU renderer, full coverage (implemented in R10-04).** Affine BGs and sprites, HBlank-heavy
   effects, mosaic, OBJ window, remaining blending cases; magic and battle
   animation scenarios. Gate: oracle-clean, 100% GPU frames in every
   scenario, fallback removed from the frontend.
6. **Linux.** `linux` preset with distribution SDL2 packages. Gate: builds
   and passes the `sdl`-target scenarios.
7. **Vita.** `vita` preset modelled on vortexxe's; the existing Vita memory
   model, packaging, LiveArea art and `deploy.py`; `vita3k`/`vita-hw` harness
   targets on the new host. Gate: the Vita scenarios pass. Frame-rate work, if
   any is needed, is a separate decision after this phase.
8. **Web.** Translated-memory build for wasm, `wasm` preset, ROM picker and
   IndexedDB storage, audio unlock, a `web` harness target in a headless
   browser. Gate: boot to the map, a battle, save and reload.
9. **Cleanup and docs.** Remove dead code paths and flags, update
   `docs/PORT.md`, `docs/DESKTOP.md`, `packaging/vita/README.md`, add
   `docs/WEB.md`.

## Vita hardware measurements (phase 7)

The physical Vita passed 11 gameplay and display scenarios with 44,837 GPU
frames, 19 desktop frame comparisons and all 1,200 log stress lines verified.

On 2026-12-20 the freshly promoted EU test VPK used the SDL2 `VITA gxm`
backend with the shared sdl2w GPU renderer on a physical Vita. The paced
hardware runs targeted 59.73 Hz and drew every game frame on the GPU. The
prologue suspend scenario supplied the SRAM fixture. Its run was unpaced.

Stage columns are mean milliseconds per frame. Render includes the software
PPU work. Present includes GPU drawing, the sdl2w flip and the SDL event pump
between loop callbacks. Wait measures the frame pacer. The battle scenarios'
map rows combine the intervals before and after combat.

| Scenario and interval | Frames | Avg ms | Worst ms | Frames >20 ms | Audio underruns | Game | Render | APU | Present | Input | Wait |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `vita-perf-map`, map | 3881 | 16.859 | 17.60 | 0 | 18 | 0.055 | 12.623 | 0.995 | 3.128 | 0.016 | 0.006 |
| `vita-perf-battle-anim`, map | 636 | 18.864 | 54.61 | 32 | 16 | 0.062 | 12.589 | 0.997 | 5.162 | 0.016 | 0.008 |
| `vita-perf-battle-anim`, battle | 545 | 21.720 | 75.06 | 66 | 22 | 0.060 | 11.459 | 0.997 | 8.926 | 0.018 | 0.251 |
| `vita-perf-battle-map`, map | 828 | 17.031 | 18.88 | 0 | 10 | 0.058 | 12.629 | 0.996 | 3.291 | 0.016 | 0.009 |
| `vita-perf-battle-map`, battle | 353 | 20.303 | 71.80 | 32 | 9 | 0.058 | 11.426 | 0.999 | 6.649 | 0.016 | 1.146 |
| `vita-perf-save`, map with SRAM writes | 1841 | 16.874 | 19.93 | 0 | 9 | 0.054 | 12.632 | 0.999 | 3.128 | 0.019 | 0.006 |

Free memory is reported in bytes at the end of each run.

| Scenarios | User | CDRAM | Physically contiguous |
| --- | ---: | ---: | ---: |
| Map and SRAM writes | 54,525,952 | 0 | 27,262,976 |
| Animated and map-animation battle | 53,477,376 | 0 | 27,262,976 |

All listed underruns occurred after the first second. The mixer reported zero
dropped blocks in these intervals. Map play covered 65.43 seconds. The save
scenario recorded 13 successful SRAM commits during the timed frames and
verified the newest save on the card.

The harness collected complete timing windows and returned a failing
performance verdict. Both battle intervals exceeded the frame-time targets,
and each scenario recorded audio underruns. The map and save scenarios
stayed below 20 ms on every timed frame. The per-run `perf.json` and logs from
that baseline are under `build-eu/v11-03-final-perf/`.

### V11-04 60 fps optimization and GXM exact-path fix

Two changes brought all four paced scenarios to a passing 60 fps verdict on
physical PS Vita hardware (2026-12-20, `build-vita-test-eu/v1104-perf-final/`):

1. **Skip redundant 240×160 software PPU on GPU frames.** When oracle mode and
   raw frame captures are off (`Port_HostNeedsSoftwareFrame() == false`),
   `Port_WideRenderFrame` calls `virtuappu_mode1_render_frame_sides`, which
   still replays `PreLine(0..159)` and builds widescreen extra columns and the
   CPU overlay, but omits the 240 native columns on all scanlines except 8
   evenly spaced luma sample rows (`VPPU_LUMA_FIRST=8`, `VPPU_LUMA_STEP=20`)
   for `UpdateSideLevel`/`ShadeSides`. Desktop `FE8_WIDE_TRACE=1` sweeps on
   `wide-sweep-284` and `wide-sweep-320` (44,020 frames each) report 0 abrupt
   side jumps and 0 short dark blinks.
2. **Zero-target-switch exact-path resolve on Vita GXM.** On the Vita's
   deferred GXM renderer, updating a single `sMask` texture per recipe within a
   frame corrupted earlier draws (black glitchy backgrounds and silhouettes
   during cutscene blends), and switching render targets to `sAux[0..2]` stalled
   40–60 ms per exact-path frame. Under `#ifdef FE8_VITA`, `DrawBandExact`
   resolves exact bands directly from the cached BG/sprite pixels (`SpriteTex::pix`)
   into a double-buffered `240×160` streaming texture (`sExactTex[2]`) with one
   `SDL_UpdateTexture` + `SDL_RenderCopy` per band, using a fast linear scanline
   path with per-pixel early exit, `rowHasSemi`, and packed R+B 5-bit blend math.
   Non-Vita builds keep the existing D3D11/desktop `sMask` recipe path unchanged.

| Scenario and interval | Frames | Avg ms | Worst ms | Frames >20 ms | Audio underruns | Game | Render | PPU | APU | Present | Input | Wait |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `vita-perf-map`, map | 3881 | 16.743 | 16.79 | 0 | 0 | 0.053 | 2.982 | 0.924 | 1.000 | 3.091 | 0.015 | 9.565 |
| `vita-perf-battle-anim`, map | 636 | 16.743 | 18.51 | 0 | 0 | 0.059 | 2.997 | 0.923 | 0.998 | 3.711 | 0.016 | 8.932 |
| `vita-perf-battle-anim`, battle | 545 | 16.743 | 19.12 | 0 | 0 | 0.059 | 3.019 | 0.900 | 1.000 | 4.971 | 0.018 | 7.667 |
| `vita-perf-battle-map`, map | 828 | 16.743 | 16.79 | 0 | 0 | 0.056 | 2.983 | 0.924 | 1.004 | 3.251 | 0.016 | 9.401 |
| `vita-perf-battle-map`, battle | 353 | 16.743 | 18.95 | 0 | 0 | 0.054 | 2.982 | 0.884 | 0.999 | 3.751 | 0.016 | 8.931 |
| `vita-perf-save`, map with SRAM writes | 1841 | 16.743 | 16.81 | 0 | 0 | 0.053 | 3.009 | 0.940 | 1.001 | 3.100 | 0.019 | 9.522 |

Every scenario reported 54,525,952 bytes free user memory, 0 CDRAM, and
27,262,976 bytes physically contiguous memory at `run_end` (1 MiB more free
user RAM in battles than V11-03 because `sAux[0..2]` are not allocated on
Vita). All four scenarios passed with 0 frames >20 ms, 0 audio underruns, and
0 dropped blocks (`vita-perf-save` committed 13 real SRAM writes). On the same
build, `vita-cutscene-blend` and all four `vita-display-*` parity scenarios
passed 5/5 against the desktop reference (`build-vita-test-eu/v1104-parity-final/`).

## Risks

- **Effects the fixed-function renderer cannot express exactly** (blends
  involving the GBA's 5-bit truncation). The oracle measures the difference
  on the affected pixels and enforces their documented tolerance.
- **Frame boundary assumptions.** The step model relies on frame waits being
  the last statement of a main-update routine. A check (build-time grep or a
  runtime assert that `Port_RunFrame` is never re-entered mid-step) keeps
  future changes from breaking it.
- **Vita build broken from phase 3 to phase 7.** Accepted; the Vita releases
  already on hardware are unaffected, and only vortexxe-proven pieces are
  used so the port back stays mechanical.
- **Web memory model.** The translated model was proven only on the Vita;
  wasm adds a different linker and no absolute symbols. Budget an
  investigation task before phase 8.
- **Browser autoplay restrictions.**
- **Regression surface.** Every V5 parity feature moves to new code; the
  existing scenarios are the safety net, so the harness hooks are ported
  first, not last.
- **sdl2w changes.** It is the owner's library; changes must not break
  vortexxe. Pin and version them.

## sdl2w baseline and changes

- 2026-12-17 to 18 (P8-01 to P8-04): the port started on sdl2w `main`
  (`d75745d`, the std-type line vortexxe uses). G1, G3 and G4 were made on
  branch `fe8-port` and merged to `main` as `7c42e29` (PR #2).
- 2026-12-18: the owner moved the port to the **bmin version** of sdl2w, the
  `experiment/cpp-modules` line (bmin types such as `bmin::String` in the
  public API, shipped as classic headers and as named modules). This game
  consumes only the classic headers and static libraries (`libsdl2w.a`,
  `libbmin.a`), never modules, like carcer-wayward-world, whose CMake and
  `deps.lock` are the model.
- P8-08 merges `main` (the Vita target, GameController support, lazy fonts,
  the bezel and the fe8 port changes) into a branch `fe8-bmin` made from
  `experiment/cpp-modules` (`8ac603a`), in both the header and module forms.
  The owner reviews and pushes it, and it is merged to sdl2w `main`.
- P8-09 builds this repository against it: sdl2w and bmin pinned by commit
  (bmin at `e60f65b`, the head of its `experiment/cpp-modules`), with
  `FE8_SDL2W_DIR` and `FE8_BMIN_DIR` selecting local checkouts during
  development.
  Implemented: the CMake builds `libbmin.a` and `libsdl2w.a` directly from
  those sources (no dependency Makefiles); the sdl2w pin is
  `main` at `9e37cc5`, where PR #3 merged `fe8-bmin`.
- Other users of sdl2w: vortexxe, zag2000 and scoundrel use the std-type API
  and are pinned to `d75745d` so a bmin `main` doesn't break them.
  carcer-wayward-world pins `experiment/cpp-modules` by commit and must keep
  building when it moves its pin to the merged line. Agents never edit those
  projects or bmin.
- The Vita and Web phases also need bmin to build with VitaSDK and Emscripten;
  that is checked when those phases start.
