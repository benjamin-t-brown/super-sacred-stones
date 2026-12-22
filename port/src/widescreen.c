// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — widescreen (more of the battle map on the sides
// instead of bars).
//
// The game keeps running exactly as on the GBA: its camera, its 240 px
// screen and its logic don't change. Only the picture is wider: the PPU draws
// the GBA screen at column `origin` of a wider frame and keeps going on both
// sides (port/ppu: ws_origin, ws_obj, ws_world). For that to show real map:
//
//   - the game side (port/game/widescreen_game.c) hands over the whole map
//     as tilemaps for the terrain (BG3) and the movement/attack range (BG2),
//     draws the units that are in the extra columns and tags their OAM
//     entries, and tags the weather (which wraps every 256 px, so it is
//     repeated across the frame); everything else (windows, menus, the
//     cursor, effects) stays on the GBA screen;
//   - here, the frame is placed inside the map: normally the GBA screen is
//     centered, near an edge of the map the picture stops at the edge and
//     the GBA screen slides off-center, and on a map narrower than the frame
//     it is centered with black on the sides.
//
// Frames away from the battle map (title, menus, battle scenes, the world
// map, cutscenes) are drawn at 240 px and centered.
#include "port.h"

#include <stdlib.h>
#include <string.h>
#ifdef __vita__
#include <arm_neon.h>
#endif

#include "../gpu/gpu.h"
#include "unit_panel.h"
#include "../../include/port/screen2.h"
#include "../../include/port/unit_panel_assets.h"
#include "../../include/port/mapbattle.h"
#include "../../include/port/support_hearts.h"
#include "../ppu/include/cpu/mode1.h"
#include "../ppu/include/virtuappu.h"

static int sWidth = GBA_SCREEN_WIDTH;
static bool sUnitPanel;
static bool sReference;

// Reported by the game for the frame being drawn.
static bool sFrameSet;
static struct PortWideFrame sFrame;

// Placement of the last wide frame (-1: the last frame wasn't wide).
static int sOrigin = -1;
static int sMapWidth = GBA_SCREEN_WIDTH;
static PortWideLayout sLayout;
static bool sOverlayDrawn; // the map battle overlay is in this frame
static struct PortS2Detail sLastDetail;
static bool sHasLastDetail;

static uint32_t sWide[PORT_MAX_SCREEN_WIDTH * GBA_SCREEN_HEIGHT];

// The GPU renderer draws the GBA picture's 240 columns itself. Everything the
// CPU composes goes into this transparent overlay (frame width x 160, alpha 0
// where the GPU picture shows through), which is drawn last: the widescreen
// extra columns, the unit panel, the pillars and portraits, and what the CPU
// draws over the picture (threat arrows, danger badges, map battle stats).
// Coverage over the picture's columns is explicit: CapturePicture marks every
// picture pixel with alpha PICTURE_UNTOUCHED, the CPU drawers write opaque
// colours, and a pixel that is opaque again afterwards was drawn over (even
// when it ended up the colour the PPU had put there).
enum { PICTURE_UNTOUCHED = 0xFE000000u };
static uint32_t sOverlay[PORT_MAX_SCREEN_WIDTH * GBA_SCREEN_HEIGHT];
static bool sPictureValid, sOverlayValid, sOverlayHas, sOverlayWide;
static char sBranch; // which layout RenderLayout drew (FE8_WIDE_TRACE)

void Port_WideSetWidth(int width)
{
    if (width < GBA_SCREEN_WIDTH)
        width = GBA_SCREEN_WIDTH;
    if (width > PORT_MAX_SCREEN_WIDTH)
        width = PORT_MAX_SCREEN_WIDTH;
    width &= ~1;
    if (width != sWidth)
        sOrigin = -1;
    sWidth = width;
}

int Port_WideWidth(void)
{
    return sWidth;
}

void Port_WideSetUnitPanel(bool enabled)
{
    sUnitPanel = enabled;
}

PortWideLayout Port_WideLastLayout(void)
{
    PortWideLayout l = sLayout;
    l.overlay = sOverlayDrawn;
    return l;
}

static void ResetSideLevel(void);

void Port_WideResetLayout(void)
{
    sOrigin = -1;
    sFrameSet = false;
    sHasLastDetail = false;
    Port_WidePanelReset();
    Port_MapBattleReset();
    Port_SupportHeartsReset();
    // Restored OAM has no matching host tags until the game syncs it again.
    Port_WideResetOamTags();
    sLayout = (PortWideLayout){ .resetSerial = sLayout.resetSerial + 1 };
    ResetSideLevel();
}

int Port_WideLeft(void)
{
    return sOrigin >= 0 ? sOrigin : 0;
}

int Port_WideRight(void)
{
    return sOrigin >= 0 ? sMapWidth - GBA_SCREEN_WIDTH - sOrigin : 0;
}

void Port_WideSetFrame(const struct PortWideFrame* frame)
{
    sFrame = *frame;
    sFrameSet = true;
}

static int Clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void CapturePicture(uint32_t* frame, int pitch, int origin)
{
    if (!Gpu_SnapshotEnabled())
        return;
    for (int y = 0; y < GBA_SCREEN_HEIGHT; y++) {
        uint32_t* row = frame + (size_t)y * pitch + origin;
#ifdef __vita__
        const uint32x4_t mask = vdupq_n_u32(0x00FFFFFFu);
        const uint32x4_t marker = vdupq_n_u32(PICTURE_UNTOUCHED);
        for (int x = 0; x < GBA_SCREEN_WIDTH; x += 4)
            vst1q_u32(row + x, vorrq_u32(vandq_u32(vld1q_u32(row + x), mask), marker));
#else
        for (int x = 0; x < GBA_SCREEN_WIDTH; x++)
            row[x] = (row[x] & 0x00FFFFFFu) | PICTURE_UNTOUCHED;
#endif
    }
    sPictureValid = true;
    if (virtuappu_mode1_ws_active)
        Gpu_SnapshotObjMosaicOrigin(origin);
    if (virtuappu_mode1_obj_highlights)
        Gpu_SnapshotObjTint(virtuappu_mode1_obj_highlights->tinted);
}

// Builds the overlay from the finished frame and restores the picture
// columns' alpha: columns outside the picture are all CPU-composed (opaque);
// inside it only the pixels the CPU drawers wrote, with their original alpha.
static void BuildOverlay(uint32_t* frame, int pitch, int origin)
{
    sOverlayValid = sOverlayHas = false;
    if (!sPictureValid || origin < 0 || origin + GBA_SCREEN_WIDTH > pitch)
        return;
    const int end = origin + GBA_SCREEN_WIDTH;
#ifdef __vita__
    const uint32x4_t alpha = vdupq_n_u32(0xFF000000u);
    const uint32x4_t marker = vdupq_n_u32(PICTURE_UNTOUCHED);
    uint32x4_t anyDrawn = vdupq_n_u32(0);
#endif
    for (int y = 0; y < GBA_SCREEN_HEIGHT; y++) {
        uint32_t* row = frame + (size_t)y * pitch;
        uint32_t* out = sOverlay + (size_t)y * pitch;
        memcpy(out, row, (size_t)origin * sizeof(*out));
        memcpy(out + end, row + end, (size_t)(pitch - end) * sizeof(*out));
#ifdef __vita__
        for (int x = origin; x < end; x += 4) {
            const uint32x4_t pixels = vld1q_u32(row + x);
            const uint32x4_t untouched = vceqq_u32(vandq_u32(pixels, alpha), marker);
            const uint32x4_t drawn = vbicq_u32(pixels, untouched);
            vst1q_u32(out + x, drawn);
            vst1q_u32(row + x, vorrq_u32(pixels, alpha));
            anyDrawn = vorrq_u32(anyDrawn, vmvnq_u32(untouched));
        }
#else
        for (int x = origin; x < end; x++) {
            const bool drawn = (row[x] & 0xFF000000u) != PICTURE_UNTOUCHED;
            out[x] = drawn ? row[x] : 0u;
            row[x] |= 0xFF000000u;
            sOverlayHas |= drawn;
        }
#endif
    }
#ifdef __vita__
    const uint32x2_t drawn = vorr_u32(vget_low_u32(anyDrawn), vget_high_u32(anyDrawn));
    sOverlayHas = vget_lane_u32(drawn, 0) || vget_lane_u32(drawn, 1);
#endif
    sOverlayValid = true;
    sOverlayWide = pitch > GBA_SCREEN_WIDTH;
}

const uint32_t* Port_WideOverlay(void)
{
    return sOverlayValid && (sOverlayWide || sOverlayHas) ? sOverlay : NULL;
}

static const uint32_t* RenderWide(int w, bool overlay)
{
    const int extra = (w - GBA_SCREEN_WIDTH) / 2;
    const int cam = sFrame.cameraX;
    // The part of the map that may be shown always contains the GBA screen.
    const int left = sFrame.left < cam ? sFrame.left : cam;
    const int right = sFrame.right > cam + GBA_SCREEN_WIDTH ? sFrame.right : cam + GBA_SCREEN_WIDTH;
    int origin;

    if (right - left >= w)
        origin = Clamp(extra, cam + w - right, cam - left);
    else
        origin = cam - left + (w - (right - left)) / 2; // narrow: center it
    origin = Clamp(origin, 0, 2 * extra);
    sOrigin = origin;

    const int visL = Clamp(left - cam + origin, 0, w);
    const int visR = Clamp(right - cam + origin, visL, w);

    virtuappu_mode1_ws_active = 1;
    virtuappu_mode1_ws_origin = origin;
    virtuappu_mode1_ws_bg_clip = 0;
    for (int i = 0; i < 4; i++) {
        const struct PortWideBg* bg = &sFrame.bg[i];
        VirtuaPPUMode1WsWorld* world = &virtuappu_mode1_ws_world[i];
        world->map = bg->map;
        world->w = bg->w;
        world->h = bg->h;
        world->x = bg->x;
        world->y = bg->y;
        world->reg_x = bg->regX;
        world->reg_y = bg->regY;
        if (bg->map == NULL)
            virtuappu_mode1_ws_bg_clip |= 1 << i;
    }
    for (int i = 0; i < 128; i++) {
        VirtuaPPUMode1WsObj* o = &virtuappu_mode1_ws_obj[i];
        o->shift = (int16_t)origin;
        o->repeat = 0;
        if (sFrame.oamTags[i] == PORT_WIDE_OAM_WORLD || Port_WideOamIsEnemy(sFrame.oamTags[i])) {
            o->wrap = (int16_t)(w - origin);
            o->clip_l = (int16_t)visL;
            o->clip_r = (int16_t)visR;
        } else if (sFrame.oamTags[i] == PORT_WIDE_OAM_WEATHER) {
            o->wrap = 256;
            o->repeat = 256;
            o->clip_l = (int16_t)visL;
            o->clip_r = (int16_t)visR;
        } else {
            o->wrap = GBA_SCREEN_WIDTH;
            o->clip_l = (int16_t)origin;
            o->clip_r = (int16_t)(origin + GBA_SCREEN_WIDTH);
        }
    }

    Port_ThreatPrepare();
    uint32_t* frame = (uint32_t*)Port_PpuRenderFrame(w, sReference ? -1 : origin);
    CapturePicture(frame, w, origin);
    virtuappu_mode1_ws_active = 0;
    virtuappu_mode1_ws_bg_clip = 0;
    for (int i = 0; i < 4; i++)
        virtuappu_mode1_ws_world[i].map = NULL;

    // Outside the map: black, like the bars it replaces.
    if (visL > 0 || visR < w) {
        for (int y = 0; y < GBA_SCREEN_HEIGHT; y++) {
            uint32_t* row = frame + (size_t)y * w;
            for (int x = 0; x < visL; x++)
                row[x] = 0xFF000000u;
            for (int x = visR; x < w; x++)
                row[x] = 0xFF000000u;
        }
    }
    Port_ThreatDraw(frame, w, origin, sReference);
    Port_SupportHeartsDraw(frame, w, origin, sReference);
    if (overlay)
        sOverlayDrawn |= Port_MapBattleDraw(frame, w, origin);
    return frame;
}

static const uint32_t* RenderNative(bool overlay)
{
    Port_ThreatPrepare();
    uint32_t* frame = (uint32_t*)Port_PpuRenderFrame(GBA_SCREEN_WIDTH, sReference ? -1 : 0);
    CapturePicture(frame, GBA_SCREEN_WIDTH, 0);
    Port_ThreatDraw(frame, GBA_SCREEN_WIDTH, 0, sReference);
    Port_SupportHeartsDraw(frame, GBA_SCREEN_WIDTH, 0, sReference);
    if (overlay)
        sOverlayDrawn |= Port_MapBattleDraw(frame, GBA_SCREEN_WIDTH, 0);
    return frame;
}

// ---- side bar brightness ------------------------------------------------------
// Host-drawn side bars (the unit panel, the pillars) sit outside the GBA layers,
// so the game's fades would skip them. They follow the picture instead:
//   - hardware darken fades (BLDY on every layer and the backdrop): exactly;
//   - palette fades: the brightness of the hardware palette against the
//     brightness it had when it last settled, so the bars dim and return with
//     it (the palette, not the picture: menus sliding in or the camera moving
//     over darker terrain change the picture but not the palette); drops of
//     up to 10 % are ignored so palette loads do not make the bars dip;
//   - cuts (the palette or the hardware fade jumps in one frame, forced
//     blanks between screens): the bars keep their level, so they stay on
//     screen across a transition instead of blinking, and do not drop again
//     while the next scene fades in up to them;
//   - once the palette is steady again the reference resets and the level
//     eases back to full, but never while the picture itself is (nearly) black;
//   - during the chapter-start animation (chapter number and name) there are
//     no bars: they fade out and come back with the scene that follows.
// Every change is rate-limited, so the bars never pop. Brighten fades (to
// white) are applied on top, easing across abrupt changes to the effect.
enum {
    LEVEL_FULL = 256,
    LEVEL_STEP = 32,    // max change per frame (a full fade over 8+ frames)
    WHITE_STEP = 2,     // max change per frame in the white overlay (0..16)
    CUT_DELTA = 24,     // a one-frame change of the palette brightness this large is a cut
    DARK_MEAN = 2,      // a picture (or palette) this dark counts as black
    DIM_MEAN = 16,      // the bars do not brighten over a picture this dim
    STABLE_FRAMES = 8,  // frames of a steady mean before the reference resets
    CUT_BLDY = 4,       // a one-frame change of BLDY this large is a cut
};
static int sLevel;             // 0 .. LEVEL_FULL; boot starts black like the picture
static int sWhite;             // applied brighten coefficient, 0 .. 16
static int sRefMean = 64;      // the settled palette brightness
static int sPrevMean = -1;     // -1: no previous frame (start, reset)
static int sStableRun;
static bool sPictureDark;      // the last picture was black (docking debounce)
static bool sPictureDim;       // the last picture was (nearly) black
static int sPrevBldy = -1;     // last frame's darken fade (-1: none)
static bool sHeld;             // after a cut: the level does not drop until the target reaches it

// Mean brightness (0..255) of a column range of the picture, sampled on a
// 2 x 2 grid.
static int PictureMean(const uint32_t* px, int pitch, int x0, int x1)
{
    if (x1 <= x0)
        return 0;
    uint64_t sum = 0;
    uint32_t n = 0;
    const int first = sReference ? 0 : VPPU_LUMA_FIRST;
    const int step = sReference ? 2 : VPPU_LUMA_STEP;
    for (int y = first; y < GBA_SCREEN_HEIGHT; y += step) {
        const uint32_t* row = px + (size_t)y * pitch;
        for (int x = x0; x < x1; x += 2) {
            const uint32_t c = row[x];
            sum += (c & 255) + (c >> 8 & 255) + (c >> 16 & 255);
            n += 3;
        }
    }
    return (int)(sum / n);
}

// A reset (save state load) takes the next picture as it is.
static void ResetSideLevel(void)
{
    sWhite = 0;
    sPrevMean = -1;
    sPrevBldy = -1;
    sHeld = false;
}

// Mean brightness (0..255) of the 512 hardware palette colours.
static int PaletteMean(void)
{
    uint32_t sum = 0;
    for (int i = 0; i < 0x200; i++) {
        const unsigned c = (unsigned)(gPortPalram[i * 2] | (gPortPalram[i * 2 + 1] << 8));
        sum += (c & 31) + ((c >> 5) & 31) + ((c >> 10) & 31);
    }
    return (int)(sum * 255u / (0x200u * 3u * 31u));
}

static int Abs(int v)
{
    return v < 0 ? -v : v;
}

// Whole-screen hardware fade: 3 darken, 2 brighten, 0 none; `y` 0..16.
static int HardwareFade(int* y)
{
    const uint16_t bldcnt = Port_IoRead16(0x50);
    const int effect = (bldcnt >> 6) & 3;
    *y = Port_IoRead16(0x54) & 31;
    if (*y > 16)
        *y = 16;
    if ((effect != 2 && effect != 3) || (bldcnt & 0x3F) != 0x3F || *y == 0)
        return 0;
    return effect;
}

// Advances the side bar level for this frame (`pictureMean`: the GBA
// picture's mean brightness, for the docking debounce).
static void UpdateSideLevel(int pictureMean)
{
    int y;
    const int fade = HardwareFade(&y);
    sPictureDark = pictureMean <= DARK_MEAN;
    sPictureDim = pictureMean < DIM_MEAN;
    const int mean = PaletteMean();
    const bool dark = mean <= DARK_MEAN;
    const int titleFade = Port_WideTitleExitFadeLevel();
    const bool chapterIntro = Port_WideChapterIntroActive();
    // The game can switch straight from full white to alpha blending.
    // Carry the applied coefficient across that handoff and ease it to zero.
    int white = fade == 2 && !chapterIntro && titleFade < 0 ? y : 0;
    if (sPictureDim && white > sWhite)
        white = sWhite;
    sWhite = Clamp(white, sWhite - WHITE_STEP, sWhite + WHITE_STEP);

    int target = sLevel;
    if (chapterIntro) {
        target = 0;
        sHeld = false;
        sPrevBldy = -1;
        sStableRun = 0;
    } else if (titleFade >= 0) {
        // Palette colours clip to black at different points in this fade.
        // Follow the fade timer through the final blank instead.
        target = titleFade;
        sHeld = false;
        sPrevBldy = -1;
        sStableRun = 0;
    } else if (fade == 3) {
        // Darken fade: its own level, unless it jumped (a cut to black).
        const int bldy = y;
        if (sPrevBldy >= 0 && Abs(bldy - sPrevBldy) > CUT_BLDY)
            sHeld = true;
        else if (sPrevBldy < 0 && bldy > CUT_BLDY)
            sHeld = true;
        target = (16 - bldy) * LEVEL_FULL / 16;
        sPrevBldy = bldy;
        sStableRun = 0;
        sPrevMean = mean;
    } else if (fade == 2) { // to white: applied on top in ShadeSides
        sPrevBldy = -1;
        sStableRun = 0;
        sPrevMean = mean;
    } else if (sPrevMean < 0) {
        sPrevBldy = -1;
        // First frame after a start or reset: take the picture as it is.
        if (!dark)
            sRefMean = mean;
        target = dark ? sLevel : LEVEL_FULL;
        sStableRun = 0;
    } else if (Abs(mean - sPrevMean) >= CUT_DELTA || sPrevBldy >= 0) {
        // A cut (or the end of a darken fade): hold the bars; a new scene
        // becomes the reference.
        if (sPrevBldy < 0 || dark)
            sHeld = true;
        if (!dark)
            sRefMean = mean;
        sPrevBldy = -1;
        sStableRun = 0;
    } else if (dark && sPrevMean <= DARK_MEAN) {
        // Still black: the bars stay where the fade or cut left them.
        sStableRun = 0;
    } else {
        sStableRun = Abs(mean - sPrevMean) <= 1 ? sStableRun + 1 : 0;
        if (mean > sRefMean)
            sRefMean = mean;
        if (sStableRun >= STABLE_FRAMES && !dark)
            sRefMean = mean;
        // Full down to 90 % of the reference, then linear to black.
        target = sRefMean > 0 ? mean * LEVEL_FULL * 10 / (sRefMean * 9) : LEVEL_FULL;
        if (target > LEVEL_FULL)
            target = LEVEL_FULL;
    }
    if (sHeld) {
        if (target >= sLevel)
            sHeld = false;
        else
            target = sLevel;
    }
    // Never brighten over a (nearly) black picture: after a fade-out the next
    // scene can keep the screen black with other fade settings (or a normal
    // palette) for a while, and the bars must wait for its picture.
    if (sPictureDim && target > sLevel)
        target = sLevel;
    if (target > sLevel + LEVEL_STEP)
        target = sLevel + LEVEL_STEP;
    else if (target < sLevel - LEVEL_STEP)
        target = sLevel - LEVEL_STEP;
    sLevel = target;
    sPrevMean = mean;
}

// Applies the side bar level (and a whole-screen fade to white) to columns
// [x0, x1) of the frame.
static void ShadeSides(uint32_t* px, int pitch, int x0, int x1)
{
    if (x1 <= x0 || (sLevel >= LEVEL_FULL && !sWhite))
        return;
    for (int row = 0; row < GBA_SCREEN_HEIGHT; row++) {
        uint32_t* p = px + (size_t)row * pitch;
        int x = x0;
#ifdef __vita__
        // LEVEL_FULL is 256. Both fixed-point multiplies fit in 16 bits.
        const uint16x8_t max = vdupq_n_u16(255);
        const uint32x4_t alpha = vdupq_n_u32(0xFF000000u);
        for (; x + 4 <= x1; x += 4) {
            const uint8x16_t c = vreinterpretq_u8_u32(vld1q_u32(p + x));
            uint16x8_t lo = vshrq_n_u16(vmulq_n_u16(vmovl_u8(vget_low_u8(c)), sLevel), 8);
            uint16x8_t hi = vshrq_n_u16(vmulq_n_u16(vmovl_u8(vget_high_u8(c)), sLevel), 8);
            lo = vaddq_u16(lo, vshrq_n_u16(vmulq_n_u16(vsubq_u16(max, lo), sWhite), 4));
            hi = vaddq_u16(hi, vshrq_n_u16(vmulq_n_u16(vsubq_u16(max, hi), sWhite), 4));
            const uint32x4_t shaded = vreinterpretq_u32_u8(vcombine_u8(vmovn_u16(lo), vmovn_u16(hi)));
            vst1q_u32(p + x, vorrq_u32(shaded, alpha));
        }
#endif
        for (; x < x1; x++) {
            const uint32_t c = p[x];
            uint32_t out = 0xFF000000u;
            for (int sh = 0; sh < 24; sh += 8) {
                int v = (int)((c >> sh) & 0xFF) * sLevel / LEVEL_FULL;
                v += (255 - v) * sWhite / 16;
                out |= (uint32_t)v << sh;
            }
            p[x] = out;
        }
    }
}

#ifdef __vita__
static void DrawCachedPillars(uint32_t* frame, int pitch, int left, int color)
{
    const int sides = pitch - GBA_SCREEN_WIDTH;
    const int right = sides - left;
    static uint32_t pixels[(PORT_MAX_SCREEN_WIDTH - GBA_SCREEN_WIDTH) * GBA_SCREEN_HEIGHT];
    static int cachedWidth, cachedColor;
    if (sides != cachedWidth || color != cachedColor) {
        Port_UnitPanelDrawPillar(pixels, sides, left, color, true);
        Port_UnitPanelDrawPillar(pixels + left, sides, right, color, false);
        cachedWidth = sides;
        cachedColor = color;
    }
    for (int y = 0; y < GBA_SCREEN_HEIGHT; y++) {
        uint32_t* row = frame + (size_t)y * pitch;
        const uint32_t* src = pixels + (size_t)y * sides;
        memcpy(row, src, (size_t)left * sizeof(*row));
        memcpy(row + left + GBA_SCREEN_WIDTH, src + left, (size_t)right * sizeof(*row));
    }
}
#endif

// Scene transitions can briefly restore the map while the picture is black.
// Wait for consecutive map frames if the bars are still visible, since
// switching to the panel removes the left pillar even on a black picture.
static bool sMapDock;
static int sMapDockRun;
static bool sPrevBlack;
enum { MAP_DOCK_FRAMES = 3 };

static bool MapDockDebounced(bool want)
{
    if (want == sMapDock || (sPrevBlack && sLevel == 0) || (!want && Port_StatScreenActive())) {
        sMapDock = want;
        sMapDockRun = 0;
    } else if (++sMapDockRun >= MAP_DOCK_FRAMES) {
        sMapDock = want;
        sMapDockRun = 0;
    }
    return sMapDock;
}

// Advances the dock state for a frame whose pixels are not rendered (enemy-phase
// skip or Vita harness skip), so the debounce and dock decisions on the next
// rendered frame match a fully rendered run.
int Port_WideSideLevel(void)
{
    if (sLevel <= 0)
        return 0;
    return sLevel >= LEVEL_FULL ? 255 : sLevel;
}

int Port_WideSideColor(void)
{
    return Port_UnitPanelWindowColor();
}

void Port_WideSkipFrame(void)
{
    if (sWidth == GBA_SCREEN_WIDTH)
        return;
    sFrameSet = false;
    Port_WideGameFrame();
    const bool mapDock = MapDockDebounced(sFrameSet && Port_WidePanelMapDockable());
    const bool keepDocked = sUnitPanel && sWidth >= 284 && (Port_WidePanelDocked() || mapDock);
    if (keepDocked && sFrameSet && sFrame.panelEligible) {
        // The panel keeps the last unit shown while the cursor has none
        // (a selected unit leaves the map's unit grid).
        const struct PortS2State* panel = Port_S2UnitSnapshot();
        if (panel && panel->onMap && panel->detail.valid) {
            sLastDetail = panel->detail;
            sHasLastDetail = true;
        }
    } else {
        sHasLastDetail = false;
    }
    sPrevBlack = false;
}

static const uint32_t* RenderLayout(int* width);

// FE8_WIDE_TRACE (debugging the side bars): mean brightness of a column range.
static int MeanLuma(const uint32_t* f, int pitch, int x0, int x1)
{
    if (x1 <= x0)
        return -1;
    uint64_t sum = 0;
    for (int y = 0; y < GBA_SCREEN_HEIGHT; y++)
        for (int x = x0; x < x1; x++) {
            const uint32_t c = f[(size_t)y * pitch + x];
            sum += ((c & 255) + (c >> 8 & 255) + (c >> 16 & 255)) / 3;
        }
    return (int)(sum / ((uint64_t)GBA_SCREEN_HEIGHT * (x1 - x0)));
}

const uint32_t* Port_WideRenderFrame(int* width, bool reference)
{
    sReference = reference;
    sPictureValid = false;
    const uint32_t* frame = RenderLayout(width);
    BuildOverlay((uint32_t*)frame, *width, sLayout.nativeOrigin >= 0 ? sLayout.nativeOrigin : 0);
    sPrevBlack = sPictureDark;
    static int trace = -1;
    if (trace < 0)
        trace = getenv("FE8_WIDE_TRACE") != NULL;
    if (trace && *width > GBA_SCREEN_WIDTH) {
        const int w = *width;
        int side;
        if (sLayout.panelWidth > 0)
            side = MeanLuma(frame, w, w - sLayout.panelWidth, w);
        else if (sBranch == 'P' || sBranch == 'K')
            side = (MeanLuma(frame, w, 0, (w - GBA_SCREEN_WIDTH) / 2) +
                    MeanLuma(frame, w, (w + GBA_SCREEN_WIDTH) / 2, w)) / 2;
        else
            side = -1;
        const int o = sLayout.nativeOrigin >= 0 ? sLayout.nativeOrigin : 0;
        Port_Log("WIDE f=%llu b=%c lvl=%d eff=%d y=%d side=%d gba=%d origin=%d panel=%d left=%d pal=%d white=%d",
                 (unsigned long long)Port_FrameCount(), sBranch,
                 sLevel,
                 (Port_IoRead16(0x50) >> 6) & 3, Port_IoRead16(0x54) & 31, side,
                 sReference ? MeanLuma(frame, w, o, o + GBA_SCREEN_WIDTH)
                            : PictureMean(frame, w, o, o + GBA_SCREEN_WIDTH),
                 sLayout.nativeOrigin, sLayout.panelWidth,
                 sBranch == 'P' ? MeanLuma(frame, w, 0, o) : -1, sPrevMean, sWhite);
    }
    return frame;
}

// The right bar: both fighters' portraits during a battle animation (when no
// live map battle card is shown), otherwise the unit panel for `view`.
static enum PortPanelMode DrawPanel(uint32_t* dst, int panelWidth, const struct PortS2State* view, bool live)
{
    const struct PortS2BattleFaces* faces = live ? NULL : Port_S2BattleFaces();
    if (faces) {
        Port_UnitPanelDrawBattleFaces(dst, sWidth, panelWidth, view->windowColor, faces);
        return PORT_PANEL_FORECAST;
    }
    return Port_UnitPanelDraw(dst, sWidth, panelWidth, view);
}

static const uint32_t* RenderLayout(int* width)
{
    *width = sWidth;
    sOverlayDrawn = false;
    sLayout.panelWidth = 0;
    sLayout.mode = PORT_PANEL_NONE;
    sLayout.plain = false;
    sLayout.nativeOrigin = (sWidth - GBA_SCREEN_WIDTH) / 2;
    if (sWidth == GBA_SCREEN_WIDTH) {
        sOrigin = -1;
        sLayout.plain = true;
        sBranch = 'N';
        const uint32_t* frame = RenderNative(true);
        sPictureDark = PictureMean(frame, GBA_SCREEN_WIDTH, 0, GBA_SCREEN_WIDTH) <= DARK_MEAN;
        return frame;
    }

    sFrameSet = false;
    Port_WideGameFrame();
    // Docked once the player has control, and on any frame that draws the
    // battle map (map cutscenes, the map fading in after a skipped intro).
    const bool mapDock = MapDockDebounced(sFrameSet && Port_WidePanelMapDockable());
    const bool keepDocked = sUnitPanel && sWidth >= 284 && (Port_WidePanelDocked() || mapDock);
    if (!keepDocked)
        sHasLastDetail = false;
    // With the panel on, a map frame is either docked or (while the dock
    // debounces) centered like the surrounding scene, never full width.
    const bool panelMap = sUnitPanel && sWidth >= 284 && Port_WidePanelMapDockable();
    if (sFrameSet && (keepDocked || !panelMap)) {
        if (!keepDocked) {
            sMapWidth = sWidth;
            const uint32_t* frame = RenderWide(sMapWidth, true);
            sLayout.nativeOrigin = sOrigin;
            UpdateSideLevel(PictureMean(frame, sMapWidth, 0, sMapWidth));
            sBranch = 'W';
            return frame;
        }

        const struct PortS2State* panel = NULL;
        struct PortS2State view = { 0 };
        if (sFrame.panelEligible)
            panel = Port_S2UnitSnapshot();
        else
            sHasLastDetail = false;

        struct PortS2Forecast card;
        unsigned char cardColor;
        const bool live = Port_MapBattleCard(&card, &cardColor);

        if (panel && panel->onMap) {
            view = *panel;
            if (view.detail.valid) {
                sLastDetail = view.detail;
                sHasLastDetail = true;
            } else if (!view.forecast.valid && sHasLastDetail) {
                view.detail = sLastDetail;
            }
        } else {
            view.windowColor = Port_UnitPanelWindowColor();
        }
        if (live) {
            view.forecast = card;
            view.windowColor = cardColor;
        }

        sMapWidth = Clamp(sWidth - 44, GBA_SCREEN_WIDTH, 248);
        sOrigin = 0;
        // The docked card summarises the matchup; the attached columns still
        // show on the map itself so HIT/MT/CRT sit next to the HP window.
        const uint32_t* map = sMapWidth == GBA_SCREEN_WIDTH
            ? RenderNative(true) : RenderWide(sMapWidth, true);
        for (int y = 0; y < GBA_SCREEN_HEIGHT; y++)
            memcpy(sWide + y * sWidth, map + y * sMapWidth, sMapWidth * sizeof(*map));
        UpdateSideLevel(PictureMean(map, sMapWidth, 0, sMapWidth));
        sLayout.nativeOrigin = sOrigin;
        sLayout.panelWidth = sWidth - sMapWidth;
        sLayout.mode = DrawPanel(sWide + sMapWidth, sLayout.panelWidth, &view, live);
        ShadeSides(sWide, sWidth, sMapWidth, sWidth);
        sBranch = 'D';
        return sWide;
    }

    if (keepDocked) {
        sHasLastDetail = false;
        // Once player control has started in a chapter, keep the viewport
        // anchored on the left with a blank sidebar during combat animations,
        // phase banners, and brief fades so it never pops in and out.
        sMapWidth = Clamp(sWidth - 44, GBA_SCREEN_WIDTH, 248);
        sOrigin = -1;
        const uint32_t* gba = RenderNative(true);
        UpdateSideLevel(PictureMean(gba, GBA_SCREEN_WIDTH, 0, GBA_SCREEN_WIDTH));
        const int pad = (sMapWidth - GBA_SCREEN_WIDTH) / 2;
        for (int y = 0; y < GBA_SCREEN_HEIGHT; y++) {
            uint32_t* row = sWide + (size_t)y * sWidth;
            for (int x = 0; x < pad; x++)
                row[x] = 0xFF000000u;
            memcpy(row + pad, gba + (size_t)y * GBA_SCREEN_WIDTH, GBA_SCREEN_WIDTH * sizeof(uint32_t));
            for (int x = pad + GBA_SCREEN_WIDTH; x < sMapWidth; x++)
                row[x] = 0xFF000000u;
        }
        struct PortS2State blank = { 0 };
        blank.windowColor = Port_UnitPanelWindowColor();
        struct PortS2Forecast card;
        unsigned char cardColor;
        const bool live = Port_MapBattleCard(&card, &cardColor);
        if (live) {
            blank.forecast = card;
            blank.windowColor = cardColor;
        }
        sLayout.nativeOrigin = pad;
        sLayout.panelWidth = sWidth - sMapWidth;
        sLayout.mode = DrawPanel(sWide + sMapWidth, sLayout.panelWidth, &blank, live);
        ShadeSides(sWide, sWidth, sMapWidth, sWidth);
        sBranch = 'B';
        return sWide;
    }

    // Away from the battle map: the GBA picture centered with matching textured bevel pillars.
    sOrigin = -1;
    sLayout.plain = true;
    const uint32_t* gba = RenderNative(false);
    const int extra = (sWidth - GBA_SCREEN_WIDTH) / 2;
    // Black pictures (fades, forced blanks between screens) need no special
    // case: the side bar level follows a fade down and holds across a cut.
    UpdateSideLevel(PictureMean(gba, GBA_SCREEN_WIDTH, 0, GBA_SCREEN_WIDTH));
    const int winColor = Port_UnitPanelWindowColor();
#ifdef __vita__
    DrawCachedPillars(sWide, sWidth, extra, winColor);
#else
    Port_UnitPanelDrawPillar(sWide, sWidth, extra, winColor, true);
    Port_UnitPanelDrawPillar(sWide + extra + GBA_SCREEN_WIDTH, sWidth, sWidth - extra - GBA_SCREEN_WIDTH, winColor, false);
#endif
    ShadeSides(sWide, sWidth, 0, extra);
    ShadeSides(sWide, sWidth, extra + GBA_SCREEN_WIDTH, sWidth);
    for (int y = 0; y < GBA_SCREEN_HEIGHT; y++) {
        uint32_t* row = sWide + (size_t)y * sWidth;
        memcpy(row + extra, gba + (size_t)y * GBA_SCREEN_WIDTH, GBA_SCREEN_WIDTH * sizeof(uint32_t));
    }
    sOverlayDrawn |= Port_MapBattleDraw(sWide, sWidth, extra);
    sBranch = 'P';
    return sWide;
}
