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

#include "unit_panel.h"
#include "../../include/port/screen2.h"
#include "../../include/port/unit_panel_assets.h"
#include "../../include/port/mapbattle.h"
#include "../ppu/include/cpu/mode1.h"
#include "../ppu/include/virtuappu.h"

static int sWidth = GBA_SCREEN_WIDTH;
static bool sUnitPanel;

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

void Port_WideResetLayout(void)
{
    sOrigin = -1;
    sFrameSet = false;
    sHasLastDetail = false;
    Port_WidePanelReset();
    Port_MapBattleReset();
    // Restored OAM has no matching host tags until the game syncs it again.
    Port_WideResetOamTags();
    sLayout = (PortWideLayout){ .resetSerial = sLayout.resetSerial + 1 };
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
    uint32_t* frame = (uint32_t*)Port_PpuRenderFrame(w);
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
    Port_ThreatDraw(frame, w, origin);
    if (overlay)
        sOverlayDrawn |= Port_MapBattleDraw(frame, w, origin);
    return frame;
}

static const uint32_t* RenderNative(bool overlay)
{
    Port_ThreatPrepare();
    uint32_t* frame = (uint32_t*)Port_PpuRenderFrame(GBA_SCREEN_WIDTH);
    Port_ThreatDraw(frame, GBA_SCREEN_WIDTH, 0);
    if (overlay)
        sOverlayDrawn |= Port_MapBattleDraw(frame, GBA_SCREEN_WIDTH, 0);
    return frame;
}

// Host-drawn borders (sidebar, pillars) sit outside the GBA layers, so the
// game's whole-screen brightness fades (BLDCNT darken/brighten on every
// layer and the backdrop) would skip them. Apply the same fade so they fade
// in and out together with the picture.
static void FadeLikeScreen(uint32_t* px, int pitch, int x0, int x1)
{
    const uint16_t bldcnt = Port_IoRead16(0x50);
    const int effect = (bldcnt >> 6) & 3;
    if ((effect != 2 && effect != 3) || (bldcnt & 0x3F) != 0x3F || x1 <= x0)
        return;
    int y = Port_IoRead16(0x54) & 31;
    if (y > 16)
        y = 16;
    if (y == 0)
        return;
    for (int row = 0; row < GBA_SCREEN_HEIGHT; row++) {
        uint32_t* p = px + (size_t)row * pitch;
        for (int x = x0; x < x1; x++) {
            uint32_t c = p[x], out = 0xFF000000u;
            for (int sh = 0; sh < 24; sh += 8) {
                const int v = (c >> sh) & 0xFF;
                const int f = effect == 3 ? v - v * y / 16 : v + (255 - v) * y / 16;
                out |= (uint32_t)f << sh;
            }
            p[x] = out;
        }
    }
}

// Map-frame docking, debounced: scene fades toggle BG3 for single dark frames,
// which would blink between the pillars and the docked layout. Switch at once
// out of a black frame, otherwise only after a few frames in a row agree.
static bool sMapDock;
static int sMapDockRun;
static bool sPrevBlack;
enum { MAP_DOCK_FRAMES = 3 };

static bool MapDockDebounced(bool want)
{
    if (want == sMapDock || sPrevBlack) {
        sMapDock = want;
        sMapDockRun = 0;
    } else if (++sMapDockRun >= MAP_DOCK_FRAMES) {
        sMapDock = want;
        sMapDockRun = 0;
    }
    return sMapDock;
}

#if defined(__vita__) && defined(FE8_VITA_TEST)
// Advances the dock state for a frame whose pixels are not rendered (the Vita
// scenario harness skips them between captures), so the debounce and dock
// decisions on the next rendered frame are what a fully rendered run has.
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
#endif

static const uint32_t* RenderLayout(int* width);

const uint32_t* Port_WideRenderFrame(int* width)
{
    const uint32_t* frame = RenderLayout(width);
    bool black = true;
    for (int i = 0; i < *width * GBA_SCREEN_HEIGHT && black; i++)
        black = (frame[i] & 0xFFFFFFu) == 0;
    sPrevBlack = black;
    return frame;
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
        return RenderNative(true);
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
        sLayout.nativeOrigin = sOrigin;
        sLayout.panelWidth = sWidth - sMapWidth;
        sLayout.mode = Port_UnitPanelDraw(sWide + sMapWidth, sWidth, sLayout.panelWidth, &view);
        FadeLikeScreen(sWide, sWidth, sMapWidth, sWidth);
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
        if (Port_MapBattleCard(&card, &cardColor)) {
            blank.forecast = card;
            blank.windowColor = cardColor;
        }
        sLayout.nativeOrigin = pad;
        sLayout.panelWidth = sWidth - sMapWidth;
        sLayout.mode = Port_UnitPanelDraw(sWide + sMapWidth, sWidth, sLayout.panelWidth, &blank);
        FadeLikeScreen(sWide, sWidth, sMapWidth, sWidth);
        return sWide;
    }

    // Away from the battle map: the GBA picture centered with matching textured bevel pillars.
    sOrigin = -1;
    sLayout.plain = true;
    const uint32_t* gba = RenderNative(false);
    const int extra = (sWidth - GBA_SCREEN_WIDTH) / 2;

    // A fully black picture is a fade or forced blank, often between map
    // frames (e.g. skipping a chapter intro toggles BG3 for a few frames).
    // Keep it all black rather than flashing the pillars in and out.
    bool black = true;
    for (int i = 0; i < GBA_SCREEN_WIDTH * GBA_SCREEN_HEIGHT && black; i++)
        black = (gba[i] & 0xFFFFFFu) == 0;
    if (black) {
        for (int i = 0; i < sWidth * GBA_SCREEN_HEIGHT; i++)
            sWide[i] = 0xFF000000u;
        return sWide;
    }
    const int winColor = Port_UnitPanelWindowColor();
    Port_UnitPanelDrawPillar(sWide, sWidth, extra, winColor, true);
    Port_UnitPanelDrawPillar(sWide + extra + GBA_SCREEN_WIDTH, sWidth, sWidth - extra - GBA_SCREEN_WIDTH, winColor, false);
    FadeLikeScreen(sWide, sWidth, 0, extra);
    FadeLikeScreen(sWide, sWidth, extra + GBA_SCREEN_WIDTH, sWidth);
    for (int y = 0; y < GBA_SCREEN_HEIGHT; y++) {
        uint32_t* row = sWide + (size_t)y * sWidth;
        memcpy(row + extra, gba + (size_t)y * GBA_SCREEN_WIDTH, GBA_SCREEN_WIDTH * sizeof(uint32_t));
    }
    sOverlayDrawn |= Port_MapBattleDraw(sWide, sWidth, extra);
    return sWide;
}
