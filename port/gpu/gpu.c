// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — GPU renderer core: snapshot, bands, classifier,
// oracle comparison and statistics. See gpu.h.
#include "gpu.h"

#include <stdlib.h>
#include <string.h>

static bool sEnabled;
static GpuSnapshot sSnapshot;
static GpuStats sStats;

void Gpu_SnapshotSetEnabled(bool enabled)
{
    sEnabled = enabled;
    sSnapshot.valid = false;
}

bool Gpu_SnapshotEnabled(void)
{
    return sEnabled;
}

void Gpu_SnapshotBegin(const uint8_t *io)
{
    sSnapshot.frameDispcnt = (uint16_t)(io[0] | (io[1] << 8));
    sSnapshot.frameRefX = (uint32_t)io[0x28] | ((uint32_t)io[0x29] << 8) | ((uint32_t)io[0x2A] << 16) | ((uint32_t)io[0x2B] << 24);
    sSnapshot.frameRefY = (uint32_t)io[0x2C] | ((uint32_t)io[0x2D] << 8) | ((uint32_t)io[0x2E] << 16) | ((uint32_t)io[0x2F] << 24);
    sSnapshot.valid = false;
    sSnapshot.linesSeen = 0;
    memset(sSnapshot.objTint, 0, sizeof(sSnapshot.objTint));
}

void Gpu_SnapshotObjTint(const bool *tinted)
{
    memcpy(sSnapshot.objTint, tinted, sizeof(sSnapshot.objTint));
}

// DISPSTAT (0x04) and VCOUNT (0x06) are not part of the picture.
void Gpu_SnapshotLine(int line, const uint8_t *io, const uint8_t *palette)
{
    if (line < 0 || line >= GPU_LINES)
        return;
    GpuLineRegs *l = &sSnapshot.line[line];
    memcpy(l->io, io, GPU_IO_BYTES);
    memset(l->io + 4, 0, 4);
    l->backdrop = (uint16_t)(palette[0] | (palette[1] << 8));
    sSnapshot.linesSeen++;
}

void Gpu_SnapshotEnd(const uint8_t *vram, const uint8_t *palette, const uint8_t *oam)
{
    memcpy(sSnapshot.vram, vram, GPU_VRAM_BYTES);
    memcpy(sSnapshot.palette, palette, GPU_PALETTE_BYTES);
    memcpy(sSnapshot.oam, oam, GPU_OAM_BYTES);
    // A frame the PPU did not scan (forced blank) has no per-line records.
    sSnapshot.valid = sSnapshot.linesSeen == GPU_LINES;
}

const GpuSnapshot *Gpu_Snapshot(void)
{
    return &sSnapshot;
}

int Gpu_BuildBands(const GpuLineRegs *lines, int lineCount, GpuBand *out, int maxBands)
{
    int count = 0;

    for (int y = 0; y < lineCount; y++) {
        if (count > 0 && memcmp(&lines[y], &out[count - 1].regs, sizeof(GpuLineRegs)) == 0) {
            out[count - 1].count++;
            continue;
        }
        if (count == maxBands)
            return count;
        out[count].first = y;
        out[count].count = 1;
        out[count].regs = lines[y];
        count++;
    }
    return count;
}

uint32_t Gpu_Rgb555ToAbgr(uint16_t color)
{
    return 0xFF000000u | ((uint32_t)((color >> 10) & 0x1F) << 3 << 16) | ((uint32_t)((color >> 5) & 0x1F) << 3 << 8) |
           (uint32_t)((color & 0x1F) << 3);
}

static uint16_t Reg16(const GpuBand *band, int offset)
{
    return (uint16_t)(band->regs.io[offset] | (band->regs.io[offset + 1] << 8));
}

const char *Gpu_FallbackName(int reason)
{
    static const char *const names[GPU_FB_COUNT] = {
        "none",         "no_snapshot", "cpu_composed", "forced_blank", "obj_window",
        "bg_mosaic",    "sprite_mode", "renderer",
    };
    return reason >= 0 && reason < GPU_FB_COUNT ? names[reason] : "unknown";
}

// The sprites of a band must be regular or semi-transparent ones: no affine or
// double-size, no OBJ-window mode, no mosaic. Only sprites that touch one
// of the band's lines count.
static bool ObjSupported(const GpuSnapshot *snapshot, const GpuBand *band)
{
    static const uint8_t heights[3][4] = { { 8, 16, 32, 64 }, { 8, 8, 16, 32 }, { 16, 32, 32, 64 } };
    static const uint8_t widths[3][4] = { { 8, 16, 32, 64 }, { 16, 32, 32, 64 }, { 8, 8, 16, 32 } };
    const uint16_t mosaic = Reg16(band, 0x4C);
    const bool mosaicOn = ((mosaic >> 8) & 0xF) != 0 || ((mosaic >> 12) & 0xF) != 0;

    for (int i = 0; i < 128; i++) {
        const uint8_t *e = snapshot->oam + i * 8;
        const uint16_t attr0 = (uint16_t)(e[0] | (e[1] << 8)), attr1 = (uint16_t)(e[2] | (e[3] << 8));
        const bool affine = (attr0 & 0x100) != 0;
        const int shape = (attr0 >> 14) & 3;

        if (!affine && (attr0 & 0x200))
            continue; // hidden
        if (shape == 3)
            continue; // prohibited: the software PPU skips it too
        int h = heights[shape][(attr1 >> 14) & 3];
        if (affine && (attr0 & 0x200))
            h *= 2;
        int w = widths[shape][(attr1 >> 14) & 3];
        if (affine && (attr0 & 0x200))
            w *= 2;
        int y = attr0 & 0xFF;
        if (y >= GPU_LINES)
            y -= 256;
        if (y >= band->first + band->count || y + h <= band->first)
            continue;
        int x = attr1 & 0x1FF;
        if (x >= 240)
            x -= 512;
        if (x + w <= 0)
            continue; // entirely off the left edge (x >= 240 wrapped negative above)
        if (((attr0 >> 10) & 3) >= 2)
            return false; // OBJ window (affine and semi-transparent sprites are drawn)
        if (mosaicOn && (attr0 & 0x1000))
            return false;
    }
    return true;
}

// GPU_FB_NONE when the GPU path draws this band, else why not.
static int ClassifyBand(const GpuBand *band, uint32_t *backdropAbgr)
{
    enum { FORCED_BLANK = 1 << 7, BGS = 0xF << 8, OBJWIN = 1 << 15, LAYERS = 0x1F << 8 };
    const uint16_t dispcnt = Reg16(band, 0);

    if (dispcnt & FORCED_BLANK)
        return GPU_FB_FORCED_BLANK;
    if (dispcnt & LAYERS) {
        // Text BGs, and in mode 1/2 the affine BG2 (the renderer draws it); no
        // OBJ window and no BG mosaic. Sprites (checked against the OAM by
        // Gpu_PlanFrame), the WIN0/WIN1 rectangles and the colour effects are
        // drawn (gpu_render.cpp decides per window region whether the effect is
        // one it can draw exactly).
        if (dispcnt & OBJWIN)
            return GPU_FB_OBJ_WINDOW;
        for (int bg = 0; bg < 4; bg++)
            if ((dispcnt & BGS & (0x100 << bg)) && (Reg16(band, 8 + bg * 2) & (1 << 6)))
                return GPU_FB_BG_MOSAIC;
    }
    *backdropAbgr = Gpu_Rgb555ToAbgr(band->regs.backdrop);
    return GPU_FB_NONE;
}

bool Gpu_ClassifyBand(const GpuBand *band, uint32_t *backdropAbgr)
{
    return ClassifyBand(band, backdropAbgr) == GPU_FB_NONE;
}

static int32_t SignExtend28(uint32_t v)
{
    int32_t r = (int32_t)(v & 0x0FFFFFFFu);
    return (v & 0x08000000u) ? (int32_t)(r | (int32_t)0xF0000000u) : r;
}

static uint32_t LineReg32(const GpuLineRegs *l, int offset)
{
    return (uint32_t)l->io[offset] | ((uint32_t)l->io[offset + 1] << 8) | ((uint32_t)l->io[offset + 2] << 16) |
           ((uint32_t)l->io[offset + 3] << 24);
}

bool Gpu_PlanFrame(const GpuSnapshot *snapshot, bool overlay, GpuPlan *plan)
{
    static GpuLineRegs lines[GPU_LINES];

    plan->bandCount = 0;
    plan->allSupported = false;
    plan->reason = GPU_FB_NO_SNAPSHOT;
    plan->tolerance = GPU_TOLERANCE;
    plan->affine = false;
    if (!snapshot->valid)
        return false;
    // The software PPU builds its colours from the palette as it is at the end
    // of the frame (so every line's backdrop is that palette's entry 0) and
    // picks the BG mode once, at the start of the frame (captured by
    // Gpu_SnapshotBegin before any scanline callback runs). GBA modes 1 and 2 are drawn by its
    // affine path, which also latches the whole DISPCNT for the frame; the other
    // modes are drawn as text BGs and read DISPCNT (layers, windows, OBJ
    // mapping) per line. The bands are built from those values, so an HBlank
    // palette or DISPCNT change draws exactly the inputs the PPU uses.
    const uint16_t frameBackdrop = (uint16_t)(snapshot->palette[0] | (snapshot->palette[1] << 8));
    const uint16_t frameDispcnt = snapshot->frameDispcnt;
    const int frameMode = frameDispcnt & 7;
    plan->affine = frameMode == 1 || frameMode == 2;
    for (int y = 0; y < GPU_LINES; y++) {
        lines[y] = snapshot->line[y];
        uint16_t dispcnt = (uint16_t)(lines[y].io[0] | (lines[y].io[1] << 8));
        dispcnt = plan->affine ? frameDispcnt : (uint16_t)((dispcnt & 0xFF40) | (frameDispcnt & 0x00BF));
        lines[y].io[0] = (uint8_t)dispcnt;
        lines[y].io[1] = (uint8_t)(dispcnt >> 8);
        lines[y].backdrop = frameBackdrop;
    }
    plan->bandCount = Gpu_BuildBands(lines, GPU_LINES, plan->band, GPU_MAX_BANDS);
    plan->allSupported = !overlay;
    plan->reason = overlay ? GPU_FB_CPU_COMPOSED : GPU_FB_NONE;
    if (plan->affine && (frameDispcnt & 0x400)) {
        int32_t refX = SignExtend28(snapshot->frameRefX);
        int32_t refY = SignExtend28(snapshot->frameRefY);
        int32_t prevX = refX, prevY = refY;
        for (int y = 0; y < GPU_LINES; y++) {
            const GpuLineRegs *l = &snapshot->line[y];
            const int32_t rx = SignExtend28(LineReg32(l, 0x28)), ry = SignExtend28(LineReg32(l, 0x2C));
            if (rx != prevX)
                refX = rx;
            if (ry != prevY)
                refY = ry;
            prevX = rx;
            prevY = ry;
            plan->bg2RefX[y] = refX;
            plan->bg2RefY[y] = refY;
            refX += (int16_t)(l->io[0x22] | (l->io[0x23] << 8));
            refY += (int16_t)(l->io[0x26] | (l->io[0x27] << 8));
        }
    }
    for (int i = 0; i < plan->bandCount; i++) {
        GpuBand *band = &plan->band[i];
        int reason = ClassifyBand(band, &plan->backdrop[i]);
        if (reason == GPU_FB_NONE && (Reg16(band, 0) & 0x1000) && !ObjSupported(snapshot, band))
            reason = GPU_FB_SPRITE_MODE;
        plan->supported[i] = reason == GPU_FB_NONE;
        if (reason != GPU_FB_NONE && plan->reason == GPU_FB_NONE)
            plan->reason = reason;
        plan->allSupported = plan->allSupported && plan->supported[i];
    }
    return plan->allSupported;
}

// Window flags (WININ/WINOUT bits) of pixel (x, y) in a band; 0x3F without windows.
static uint16_t WindowFlags(const GpuBand *band, int x, int y)
{
    const uint16_t dispcnt = Reg16(band, 0);
    const bool win0 = (dispcnt & 0x2000) != 0, win1 = (dispcnt & 0x4000) != 0;

    if (!(win0 || win1 || (dispcnt & 0x8000)))
        return 0x3F;
    const uint16_t winin = Reg16(band, 0x48);
    uint16_t flags = Reg16(band, 0x4A);
    for (int w = 1; w >= 0; w--) { // WIN0 has priority over WIN1
        if (!(w ? win1 : win0))
            continue;
        const uint16_t h = Reg16(band, 0x40 + w * 2), v = Reg16(band, 0x44 + w * 2);
        const int x1 = h >> 8, x2 = h & 0xFF, y1 = v >> 8, y2 = v & 0xFF;
        const bool xin = x1 <= x2 ? (x >= x1 && x < x2) : (x >= x1 || x < x2);
        const bool yin = y1 <= y2 ? (y >= y1 && y < y2) : (y >= y1 || y < y2);
        if (xin && yin)
            flags = (uint16_t)(winin >> (w * 8));
    }
    return flags;
}

// True when the OBJ pixel (column sx, row sy of the sprite, before flips) is opaque.
static bool SpriteOpaque(const GpuSnapshot *snapshot, uint16_t attr0, uint16_t attr1, uint16_t attr2, int w, int h,
                         int dispcnt, int sx, int sy)
{
    if (!(attr0 & 0x100)) { // affine sprites have no flips (attr1 bits 9..13 are the matrix)
        if (attr1 & 0x1000)
            sx = w - 1 - sx;
        if (attr1 & 0x2000)
            sy = h - 1 - sy;
    }
    const bool eight = (attr0 & 0x2000) != 0;
    const int tile = attr2 & 0x3FF, tw = w / 8;
    const int row = sy / 8, col = sx / 8;
    const int stride = (dispcnt & 0x40) ? tw * (eight ? 2 : 1) : 32;
    const int index = tile + row * stride + col * (eight ? 2 : 1);
    const uint32_t base = 0x10000u + (uint32_t)(index & 0x3FF) * 32u;
    const int px = sx & 7, py = sy & 7;
    uint32_t addr = eight ? base + (uint32_t)(py * 8 + px) : base + (uint32_t)(py * 4 + px / 2);

    if (addr >= GPU_VRAM_BYTES)
        return false;
    const uint8_t v = snapshot->vram[addr];
    return eight ? v != 0 : (((px & 1) ? v >> 4 : v & 0xF) != 0);
}

// True when the text BG `bg` has an opaque pixel at screen position (x, y) of
// the band (scroll applied).
static bool BgOpaque(const GpuSnapshot *snapshot, const GpuBand *band, int bg, int x, int y)
{
    const uint16_t cnt = Reg16(band, 0x08 + bg * 2);
    const int px = (x + (Reg16(band, 0x10 + bg * 4) & 0x1FF)) & ((cnt & 0x4000) ? 511 : 255);
    const int py = (y + (Reg16(band, 0x12 + bg * 4) & 0x1FF)) & ((cnt & 0x8000) ? 511 : 255);
    const int size = cnt >> 14;
    int block = (cnt >> 8) & 0x1F;
    if (size == 1)
        block += px >> 8;
    else if (size == 2)
        block += py >> 8;
    else if (size == 3)
        block += (px >> 8) + ((py >> 8) << 1);
    const uint32_t mapAddr = (uint32_t)block * 0x800u + (uint32_t)(((py & 255) >> 3) * 32 + ((px & 255) >> 3)) * 2u;
    if (mapAddr + 1 >= GPU_VRAM_BYTES)
        return false;
    const uint16_t entry = (uint16_t)(snapshot->vram[mapAddr] | (snapshot->vram[mapAddr + 1] << 8));
    int tx = px & 7, ty = py & 7;
    if (entry & 0x400)
        tx = 7 - tx;
    if (entry & 0x800)
        ty = 7 - ty;
    const bool eight = (cnt & 0x80) != 0;
    const uint32_t base = (uint32_t)((cnt >> 2) & 3) * 0x4000u + (uint32_t)(entry & 0x3FF) * (eight ? 64u : 32u);
    const uint32_t addr = eight ? base + (uint32_t)(ty * 8 + tx) : base + (uint32_t)(ty * 4 + tx / 2);
    if (addr >= GPU_VRAM_BYTES)
        return false;
    const uint8_t v = snapshot->vram[addr];
    return eight ? v != 0 : (((tx & 1) ? v >> 4 : v & 0xF) != 0);
}

// True when the affine BG2 has an opaque pixel at screen position (x, y).
static bool AffineBgOpaque(const GpuSnapshot *snapshot, const GpuPlan *plan, const GpuBand *band, int x, int y)
{
    const uint16_t cnt = Reg16(band, 0x0C);
    const int map = 128 << (cnt >> 14);
    const int pa = (int16_t)Reg16(band, 0x20), pc = (int16_t)Reg16(band, 0x24);
    int sx = (plan->bg2RefX[y] + pa * x) >> 8, sy = (plan->bg2RefY[y] + pc * x) >> 8;

    if (cnt & 0x2000) {
        sx &= map - 1;
        sy &= map - 1;
    } else if (sx < 0 || sx >= map || sy < 0 || sy >= map) {
        return false;
    }
    const uint32_t mapAddr = (uint32_t)((cnt >> 8) & 0x1F) * 0x800u + (uint32_t)((sy >> 3) * (map >> 3) + (sx >> 3));
    const uint32_t tile = mapAddr < GPU_VRAM_BYTES ? snapshot->vram[mapAddr] : 0u;
    const uint32_t addr = (uint32_t)((cnt >> 2) & 3) * 0x4000u + tile * 64u + (uint32_t)((sy & 7) * 8 + (sx & 7));
    return addr < GPU_VRAM_BYTES && snapshot->vram[addr] != 0;
}

// Marks the pixels a colour effect can actually change: per pixel, the visible
// layers (enabled, shown by the window, opaque) are ordered like the PPU does;
// the top one must be a first target (or a semi-transparent sprite) and, for
// alpha, the one below a second target; fades need a non-zero EVY. The sprite layer
// is the lowest OAM index's opaque pixel, as in the PPU. Pixels in a
// window without the effect flag are exact.
int Gpu_BlendMask(const GpuSnapshot *snapshot, const GpuPlan *plan, uint8_t *mask)
{
    static const uint8_t heights[3][4] = { { 8, 16, 32, 64 }, { 8, 8, 16, 32 }, { 16, 32, 32, 64 } };
    static const uint8_t widths[3][4] = { { 8, 16, 32, 64 }, { 16, 32, 32, 64 }, { 8, 8, 16, 32 } };

    memset(mask, 0, (size_t)GPU_PICTURE_WIDTH * GPU_LINES);
    for (int i = 0; i < plan->bandCount; i++) {
        const GpuBand *band = &plan->band[i];
        const uint16_t dispcnt = Reg16(band, 0), bldcnt = Reg16(band, 0x50), alpha = Reg16(band, 0x52);
        const int mode = (bldcnt >> 6) & 3, first = bldcnt & 0x3F, second = (bldcnt >> 8) & 0x3F;
        int eva = alpha & 0x1F, evb = (alpha >> 8) & 0x1F, evy = Reg16(band, 0x54) & 0x1F;
        if (eva > 16)
            eva = 16;
        if (evb > 16)
            evb = 16;
        if (evy > 16)
            evy = 16;
        const bool alphaOn = !(eva == 16 && evb == 0);
        const bool objOn = (dispcnt & 0x1000) != 0;
        if (mode == 0 && !objOn)
            continue;

        for (int y = band->first; y < band->first + band->count; y++) {
            uint8_t objPrio[GPU_PICTURE_WIDTH], objSemi[GPU_PICTURE_WIDTH];
            memset(objPrio, 255, sizeof(objPrio));
            memset(objSemi, 0, sizeof(objSemi));
            for (int s = 0; objOn && s < 128; s++) {
                const uint8_t *e = snapshot->oam + s * 8;
                const uint16_t attr0 = (uint16_t)(e[0] | (e[1] << 8)), attr1 = (uint16_t)(e[2] | (e[3] << 8));
                const uint16_t attr2 = (uint16_t)(e[4] | (e[5] << 8));
                const int shape = (attr0 >> 14) & 3, gfx = (attr0 >> 10) & 3;
                const bool affine = (attr0 & 0x100) != 0;
                if ((!affine && (attr0 & 0x200)) || shape == 3 || gfx == 2)
                    continue;
                const int h = heights[shape][(attr1 >> 14) & 3], w = widths[shape][(attr1 >> 14) & 3];
                const int bw = affine && (attr0 & 0x200) ? w * 2 : w, bh = affine && (attr0 & 0x200) ? h * 2 : h;
                int pa = 0, pb = 0, pc = 0, pd = 0;
                if (affine) {
                    const uint8_t *m = snapshot->oam + ((attr1 >> 9) & 0x1F) * 32;
                    pa = (int16_t)(m[6] | (m[7] << 8));
                    pb = (int16_t)(m[14] | (m[15] << 8));
                    pc = (int16_t)(m[22] | (m[23] << 8));
                    pd = (int16_t)(m[30] | (m[31] << 8));
                }
                int y0 = attr0 & 0xFF, x0 = attr1 & 0x1FF;
                if (y0 >= GPU_LINES)
                    y0 -= 256;
                if (x0 >= GPU_PICTURE_WIDTH)
                    x0 -= 512;
                if (y < y0 || y >= y0 + bh)
                    continue;
                const int prio = (attr2 >> 10) & 3;
                for (int x = x0 < 0 ? 0 : x0; x < x0 + bw && x < GPU_PICTURE_WIDTH; x++) {
                    if (objPrio[x] != 255) // the lowest OAM index with an opaque pixel wins, whatever the priorities
                        continue;
                    int sx = x - x0, sy = y - y0;
                    if (affine) {
                        const int rx = sx - bw / 2, ry = sy - bh / 2;
                        sx = ((pa * rx + pb * ry) >> 8) + w / 2;
                        sy = ((pc * rx + pd * ry) >> 8) + h / 2;
                        if (sx < 0 || sx >= w || sy < 0 || sy >= h)
                            continue;
                    }
                    if (SpriteOpaque(snapshot, attr0, attr1, attr2, w, h, dispcnt, sx, sy)) {
                        objPrio[x] = (uint8_t)prio;
                        objSemi[x] = gfx == 1;
                    }
                }
            }
            for (int x = 0; x < GPU_PICTURE_WIDTH; x++) {
                const uint16_t flags = WindowFlags(band, x, y);
                if (!(flags & 0x20))
                    continue;
                // Visible layers as (key, id); id 0-3 BG, 4 OBJ, 5 backdrop.
                int topKey = 1000, topId = 5, belowKey = 1000, belowId = -1;
                for (int l = 0; l < 5; l++) {
                    int key;
                    if (l < 4) {
                        if (!(dispcnt & (0x100 << l)) || !(flags & (1 << l)))
                            continue;
                        if (plan->affine && l == 3)
                            continue; // the PPU draws nothing for BG3 in the affine modes
                        if (!(plan->affine && l == 2 ? AffineBgOpaque(snapshot, plan, band, x, y)
                                                     : BgOpaque(snapshot, band, l, x, y)))
                            continue;
                        key = (Reg16(band, 0x08 + l * 2) & 3) * 8 + 1 + l;
                    } else {
                        if (objPrio[x] == 255 || !(flags & 0x10))
                            continue;
                        key = objPrio[x] * 8;
                    }
                    if (key < topKey) {
                        belowKey = topKey;
                        belowId = topId == 5 ? 5 : topId;
                        topKey = key;
                        topId = l;
                    } else if (key < belowKey) {
                        belowKey = key;
                        belowId = l;
                    }
                }
                if (topId == 5)
                    belowId = 5; // the PPU blends a backdrop first target with itself
                else if (belowId < 0)
                    belowId = 5; // the backdrop
                const bool blendBelow = belowId >= 0 && (second & (1 << belowId)) != 0;
                bool changes = false;
                if (topId == 4 && objSemi[x]) {
                    // A semi-transparent sprite is a forced first target: it blends with a second
                    // target below it, else a brightness effect applies.
                    if (blendBelow)
                        changes = alphaOn;
                    else if (mode >= 2)
                        changes = evy != 0;
                } else if (first & (1 << topId)) {
                    if (mode == 1)
                        changes = blendBelow && alphaOn;
                    else if (mode == 2 || mode == 3)
                        changes = evy != 0;
                }
                if (changes)
                    mask[y * GPU_PICTURE_WIDTH + x] = 1;
            }
        }
    }
    int n = 0;
    for (int i = 0; i < GPU_PICTURE_WIDTH * GPU_LINES; i++)
        n += mask[i];
    return n;
}

void Gpu_CompareFramesMasked(const uint32_t *software, const uint32_t *gpu, int width, int height, int tolerance,
                            int origin, const uint8_t *blend, uint32_t *diff, GpuDiff *result)
{
    GpuDiff r = { 0, 0, -1, -1 };

    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            const uint32_t a = software[y * width + x], b = gpu[y * width + x];
            int worst = 0;
            for (int shift = 0; shift < 24; shift += 8) {
                const int d = abs((int)((a >> shift) & 0xFF) - (int)((b >> shift) & 0xFF));
                if (d > worst)
                    worst = d;
            }
            const int px = x - origin;
            const bool blended = blend && px >= 0 && px < GPU_PICTURE_WIDTH && blend[y * GPU_PICTURE_WIDTH + px];
            if (worst > r.maxDelta)
                r.maxDelta = worst;
            if (worst > (blended && tolerance < GPU_TOLERANCE_BLEND ? GPU_TOLERANCE_BLEND : tolerance)) {
                if (r.pixelsOff++ == 0) {
                    r.firstX = x;
                    r.firstY = y;
                }
            }
            if (diff)
                diff[y * width + x] = 0xFF000000u | (worst ? (uint32_t)(worst > 127 ? 255 : 128 + worst) : 0u);
        }
    }
    if (result)
        *result = r;
}

void Gpu_CompareFrames(const uint32_t *software, const uint32_t *gpu, int width, int height, int tolerance,
                       uint32_t *diff, GpuDiff *result)
{
    Gpu_CompareFramesMasked(software, gpu, width, height, tolerance, 0, NULL, diff, result);
}

void Gpu_StatsFrame(const GpuPlan *plan, bool gpuRendered, int drawReason)
{
    sStats.frames++;
    if (gpuRendered) {
        sStats.gpuFrames++;
    } else {
        sStats.fallbackFrames++;
        const int reason = plan->allSupported ? drawReason : plan->reason;
        sStats.fallbackReason[reason > 0 && reason < GPU_FB_COUNT ? reason : GPU_FB_RENDERER]++;
    }
    sStats.bands += (uint64_t)plan->bandCount;
    if (plan->bandCount > 1)
        sStats.multiBandFrames++;
    if (plan->bandCount > sStats.maxBands)
        sStats.maxBands = plan->bandCount;
}

void Gpu_StatsOracle(bool mismatch, bool fallbackCheck)
{
    sStats.oracleFrames++;
    if (fallbackCheck)
        sStats.oracleFallbackFrames++;
    if (mismatch)
        sStats.oracleMismatches++;
}

void Gpu_StatsBgLayer(int cells, int converted, int uploads)
{
    sStats.bgLayerChecks++;
    if (converted == 0)
        sStats.bgLayerHits++;
    sStats.bgCells += (uint64_t)cells;
    sStats.bgCellsConverted += (uint64_t)converted;
    sStats.bgUploads += (uint64_t)uploads;
}

const GpuStats *Gpu_Stats(void)
{
    return &sStats;
}
