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

bool Gpu_ClassifyBand(const GpuBand *band, uint32_t *backdropAbgr)
{
    enum { FORCED_BLANK = 1 << 7, BGS = 0xF << 8, OBJ_AND_WINDOWS = 0xF << 12, LAYERS = 0x1F << 8, BLDCNT = 0x50 };
    const uint16_t dispcnt = Reg16(band, 0);
    const uint16_t bldcnt = Reg16(band, BLDCNT);

    if (dispcnt & FORCED_BLANK)
        return false;
    if (!(dispcnt & LAYERS)) {
        // Nothing but the backdrop: no BG, no OBJ. A fade or blend with the
        // backdrop as first target changes its colour: not done yet.
        if ((bldcnt & 0xC0) != 0 && (bldcnt & (1 << 5)) != 0)
            return false;
    } else {
        // Text BGs only: mode 0, or mode 1 with its affine BG2 off (BG3 does
        // not exist in mode 1, so an enabled BG3 there stays on the software
        // path); no sprites, windows or visible colour effect, and no BG mosaic.
        const int mode = dispcnt & 7;
        if (mode > 1 || (mode == 1 && (dispcnt & (0x400 | 0x800))))
            return false;
        if ((dispcnt & OBJ_AND_WINDOWS) || !EffectIsNoOp(band))
            return false;
        for (int bg = 0; bg < 4; bg++)
            if ((dispcnt & BGS & (0x100 << bg)) && (Reg16(band, 8 + bg * 2) & (1 << 6)))
                return false;
    }
    *backdropAbgr = Gpu_Rgb555ToAbgr(band->regs.backdrop);
    return true;
}

bool Gpu_PlanFrame(const GpuSnapshot *snapshot, bool overlay, GpuPlan *plan)
{
    enum { MODE_AND_LAYERS = 0x1F07 };

    plan->bandCount = 0;
    plan->allSupported = false;
    if (!snapshot->valid)
        return false;
    plan->bandCount = Gpu_BuildBands(snapshot->line, GPU_LINES, plan->band, GPU_MAX_BANDS);
    plan->allSupported = !overlay;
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
        plan->supported[i] = sameInputs && Gpu_ClassifyBand(band, &plan->backdrop[i]);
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

void Gpu_StatsFrame(const GpuPlan *plan, bool gpuRendered)
{
    sStats.frames++;
    if (gpuRendered)
        sStats.gpuFrames++;
    else
        sStats.fallbackFrames++;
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
