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

void Gpu_SnapshotBegin(void)
{
    sSnapshot.valid = false;
    sSnapshot.linesSeen = 0;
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

// True when BLDCNT cannot change a pixel of this band (no sprites, no windows):
// no effect, no first target on screen, or an alpha blend whose first-target
// layers have no second target below them.
static bool EffectIsNoOp(const GpuBand *band)
{
    const uint16_t dispcnt = Reg16(band, 0), bldcnt = Reg16(band, 0x50);
    const int effect = (bldcnt >> 6) & 3, first = bldcnt & 0x3F, second = (bldcnt >> 8) & 0x3F;
    int prio[4];

    if (effect == 0)
        return true;
    if (effect != 1 && (Reg16(band, 0x54) & 0x1F) == 0)
        return true; // brighten/darken by 0
    if (dispcnt & 0x1000) {
        // Sprites sit at a priority of their own per pixel: only an effect with
        // no enabled first target at all (and no backdrop one) is a no-op.
        if ((first & (1 << 4)) || (first & (1 << 5)))
            return false;
        if (effect == 1 && (second & (1 << 4)))
            return false;
    }
    for (int bg = 0; bg < 4; bg++)
        prio[bg] = Reg16(band, 8 + bg * 2) & 3;
    for (int a = 0; a < 4; a++) {
        if (!(dispcnt & (0x100 << a)) || !(first & (1 << a)))
            continue;
        if (effect != 1)
            return false;
        if (second & (1 << 5))
            return false; // the backdrop is below everything
        for (int b = 0; b < 4; b++) {
            const bool below = prio[b] > prio[a] || (prio[b] == prio[a] && b > a);
            if (below && (dispcnt & (0x100 << b)) && (second & (1 << b)))
                return false;
        }
    }
    // The backdrop as a first target is blended wherever no BG pixel covers it
    // (and, for an alpha blend, with itself as the second target): not done yet.
    return !(first & (1 << 5));
}

const char *Gpu_FallbackName(int reason)
{
    static const char *const names[GPU_FB_COUNT] = {
        "none",         "no_snapshot", "cpu_composed", "midframe",     "forced_blank",  "mode",
        "obj_window",   "color_effect", "bg_mosaic",  "sprite_mode",  "sprite_order", "renderer",
    };
    return reason >= 0 && reason < GPU_FB_COUNT ? names[reason] : "unknown";
}

// The sprites of a band must be regular ones: no affine or double-size, no
// semi-transparent or OBJ-window mode, no mosaic. Only sprites that touch one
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
        if (affine || ((attr0 >> 10) & 3) != 0)
            return false;
        if (mosaicOn && (attr0 & 0x1000))
            return false;
    }
    return true;
}

// GPU_FB_NONE when the GPU path draws this band, else why not.
static int ClassifyBand(const GpuBand *band, uint32_t *backdropAbgr)
{
    enum { FORCED_BLANK = 1 << 7, BGS = 0xF << 8, OBJWIN = 1 << 15, LAYERS = 0x1F << 8, BLDCNT = 0x50 };
    const uint16_t dispcnt = Reg16(band, 0);
    const uint16_t bldcnt = Reg16(band, BLDCNT);

    if (dispcnt & FORCED_BLANK)
        return GPU_FB_FORCED_BLANK;
    if (!(dispcnt & LAYERS)) {
        // Nothing but the backdrop: no BG, no OBJ. A fade or blend with the
        // backdrop as first target changes its colour: not done yet.
        if ((bldcnt & 0xC0) != 0 && (bldcnt & (1 << 5)) != 0)
            return GPU_FB_COLOR_EFFECT;
    } else {
        // Text BGs only: mode 0, or mode 1 with its affine BG2 off (BG3 does
        // not exist in mode 1, so an enabled BG3 there stays on the software
        // path); no OBJ window or visible colour effect, and no BG mosaic.
        // Sprites (checked against the OAM by Gpu_PlanFrame) and the WIN0/WIN1
        // rectangles are drawn.
        const int mode = dispcnt & 7;
        if (mode > 1 || (mode == 1 && (dispcnt & (0x400 | 0x800))))
            return GPU_FB_MODE;
        if (dispcnt & OBJWIN)
            return GPU_FB_OBJ_WINDOW;
        if (!EffectIsNoOp(band))
            return GPU_FB_COLOR_EFFECT;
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

bool Gpu_PlanFrame(const GpuSnapshot *snapshot, bool overlay, GpuPlan *plan)
{
    enum { MODE_AND_LAYERS = 0x1F07 };

    plan->bandCount = 0;
    plan->allSupported = false;
    plan->reason = GPU_FB_NO_SNAPSHOT;
    if (!snapshot->valid)
        return false;
    plan->bandCount = Gpu_BuildBands(snapshot->line, GPU_LINES, plan->band, GPU_MAX_BANDS);
    plan->allSupported = !overlay;
    plan->reason = overlay ? GPU_FB_CPU_COMPOSED : GPU_FB_NONE;
    // The software PPU builds its colours from the palette as it is at the end
    // of the frame, and latches the mode and layer enables at the start of the
    // frame (line 0 is recorded before any scanline callback runs). A band
    // whose own values differ from those (an HBlank palette or DISPCNT change)
    // is left to the software path rather than drawn from different inputs.
    const uint16_t frameBackdrop = (uint16_t)(snapshot->palette[0] | (snapshot->palette[1] << 8));
    const uint16_t frameDispcnt = (uint16_t)(snapshot->line[0].io[0] | (snapshot->line[0].io[1] << 8));
    for (int i = 0; i < plan->bandCount; i++) {
        GpuBand *band = &plan->band[i];
        const bool sameInputs = band->regs.backdrop == frameBackdrop &&
                                (Reg16(band, 0) & MODE_AND_LAYERS) == (frameDispcnt & MODE_AND_LAYERS);
        int reason = sameInputs ? ClassifyBand(band, &plan->backdrop[i]) : GPU_FB_MIDFRAME;
        if (reason == GPU_FB_NONE && (Reg16(band, 0) & 0x1000) && !ObjSupported(snapshot, band))
            reason = GPU_FB_SPRITE_MODE;
        plan->supported[i] = reason == GPU_FB_NONE;
        if (reason != GPU_FB_NONE && plan->reason == GPU_FB_NONE)
            plan->reason = reason;
        plan->allSupported = plan->allSupported && plan->supported[i];
    }
    return plan->allSupported;
}

void Gpu_CompareFrames(const uint32_t *software, const uint32_t *gpu, int width, int height, int tolerance,
                       uint32_t *diff, GpuDiff *result)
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
            if (worst > r.maxDelta)
                r.maxDelta = worst;
            if (worst > tolerance) {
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
