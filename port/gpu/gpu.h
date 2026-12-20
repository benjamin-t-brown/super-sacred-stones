// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — GPU renderer core, platform-independent part
// (docs/DESIGN-SDL2W-PORT.md section 4): the frame snapshot, bands, the
// classifier, the oracle comparison and the per-run statistics. No SDL here;
// port/gpu/gpu_render.cpp draws the bands on the SDL2 renderer.
#ifndef PORT_GPU_H
#define PORT_GPU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    GPU_LINES = 160,
    GPU_IO_BYTES = 0x58, // DISPCNT .. BLDY (0x54) + padding: the display registers
    GPU_VRAM_BYTES = 0x18000,
    GPU_PALETTE_BYTES = 0x400,
    GPU_OAM_BYTES = 0x400,
    GPU_MAX_BANDS = GPU_LINES,
    GPU_TOLERANCE = 1, // oracle: max |software - gpu| per colour channel
    // Pixels a colour effect can change (Gpu_BlendMask): the software PPU blends
    // on 5-bit channels with truncation (a result is a multiple of 8 that is up
    // to 7 below the exact value); the GPU blends in 8 bits with two passes and
    // 8-bit alpha. One 5-bit step plus the rounding of the alphas. Every other
    // pixel keeps GPU_TOLERANCE.
    GPU_TOLERANCE_BLEND = 10,
    GPU_PICTURE_WIDTH = 240,
};

// What a scanline looks like to the picture: the display registers (without
// DISPSTAT/VCOUNT, which change on every line) and the backdrop colour.
typedef struct {
    uint8_t io[GPU_IO_BYTES];
    uint16_t backdrop; // BGR555 palette entry 0 at the start of the line
} GpuLineRegs;

typedef struct {
    int first, count; // lines [first, first + count)
    GpuLineRegs regs;
} GpuBand;

// The frame as the renderer sees it: written by Port_RunFrame, read-only for
// the renderer, never part of a save state.
typedef struct {
    bool valid; // all 160 lines and the end-of-frame memory were captured
    int linesSeen;
    // DISPCNT and the BG2 reference points as they are when the frame starts,
    // before any scanline callback: the software PPU latches them there.
    uint16_t frameDispcnt;
    uint32_t frameRefX, frameRefY;
    GpuLineRegs line[GPU_LINES];
    uint8_t vram[GPU_VRAM_BYTES];
    uint8_t palette[GPU_PALETTE_BYTES];
    uint8_t oam[GPU_OAM_BYTES];
    // Sprites the host tints (the threat indicators' effective-weapon highlight):
    // the PPU swaps their palette for a tinted one, so the GPU must too.
    bool objTint[128];
} GpuSnapshot;

// Why a frame stays on the software picture (the first reason found).
enum {
    GPU_FB_NONE,
    GPU_FB_NO_SNAPSHOT,     // no scanned frame (forced blank before the scan)
    GPU_FB_CPU_COMPOSED,    // host overlays (unit panel, pillars, battle readout)
    GPU_FB_FORCED_BLANK,
    GPU_FB_OBJ_WINDOW,
    GPU_FB_COLOR_EFFECT,    // blending or a fade that changes pixels
    GPU_FB_BG_MOSAIC,
    GPU_FB_SPRITE_MODE,     // OBJ-window or mosaic sprite
    GPU_FB_SPRITE_ORDER,    // overlapping sprites in the PPU's priority quirk
    GPU_FB_RENDERER,        // an SDL call failed
    GPU_FB_COUNT,
};
const char *Gpu_FallbackName(int reason);

// Bands of one frame and how the classifier sees them.
typedef struct {
    int bandCount;
    GpuBand band[GPU_MAX_BANDS];
    uint32_t backdrop[GPU_MAX_BANDS]; // ABGR8888 backdrop colour of each band
    bool supported[GPU_MAX_BANDS];
    bool allSupported; // every band is drawn by the GPU path
    int reason;        // GPU_FB_*: why not (the first band that is not supported)
    int tolerance;     // the oracle's per-channel tolerance outside colour-effect pixels (GPU_TOLERANCE)
    // The software PPU draws GBA modes 1 and 2 with BG2 as an affine map (BG3
    // draws nothing) and latches DISPCNT once for the frame; in mode 0 (and the
    // bitmap modes, which it draws as mode 0) DISPCNT is per line. The bands'
    // `regs` are normalised to exactly what the PPU uses: that DISPCNT and the
    // end-of-frame palette's backdrop.
    bool affine;
    // BG2's internal reference point (1/256 texel) at the start of each line, as
    // the PPU accumulates it (a changed BG2X/BG2Y register reloads it, PB/PD advance it).
    int32_t bg2RefX[GPU_LINES], bg2RefY[GPU_LINES];
} GpuPlan;

typedef struct {
    uint64_t frames, gpuFrames, fallbackFrames;
    uint64_t bands, multiBandFrames;
    int maxBands;
    uint64_t oracleFrames, oracleMismatches;
    uint64_t oracleFallbackFrames; // of oracleFrames: software frames sent through the target (exact check)
    uint64_t fallbackReason[GPU_FB_COUNT]; // fallback frames by reason
    // Text BG layer caches (R9-02): a layer check happens once per layer and
    // frame; it is a hit when no tile had to be converted again.
    uint64_t bgLayerChecks, bgLayerHits;
    uint64_t bgCells, bgCellsConverted; // map cells checked / converted again
    uint64_t bgUploads;                 // SDL_UpdateTexture calls for layer textures
} GpuStats;

// ---- snapshot (called by port/src/frame.c) ---------------------------------
void Gpu_SnapshotSetEnabled(bool enabled);
bool Gpu_SnapshotEnabled(void);
void Gpu_SnapshotBegin(const uint8_t *io);
void Gpu_SnapshotLine(int line, const uint8_t *io, const uint8_t *palette);
void Gpu_SnapshotObjTint(const bool *tinted); // 128 entries, this frame
void Gpu_SnapshotEnd(const uint8_t *vram, const uint8_t *palette, const uint8_t *oam);
const GpuSnapshot *Gpu_Snapshot(void);

// ---- bands and classifier ---------------------------------------------------
// Groups consecutive lines with identical registers; returns the band count.
int Gpu_BuildBands(const GpuLineRegs *lines, int lineCount, GpuBand *out, int maxBands);
// True when the GPU path may draw this band: the backdrop colour alone, or
// text BGs and (mode 1/2) the affine BG2, plus (Gpu_PlanFrame) regular, affine and
// semi-transparent sprites, WIN0/WIN1 and colour effects (no OBJ-window
// sprites, no OBJ window, no mosaic). The effect itself is checked by the renderer,
// per window region (GPU_FB_COLOR_EFFECT when it cannot draw it exactly). Fills
// `*backdropAbgr`.
bool Gpu_ClassifyBand(const GpuBand *band, uint32_t *backdropAbgr);
// Builds and classifies the bands of the snapshot. `overlay` is true when CPU
// overlays (unit panel, arrows, badges, battle stats) are in the software
// frame: those frames stay on the software path until the overlay texture
// exists. Returns plan->allSupported.
bool Gpu_PlanFrame(const GpuSnapshot *snapshot, bool overlay, GpuPlan *plan);
uint32_t Gpu_Rgb555ToAbgr(uint16_t color);

// ---- oracle ---------------------------------------------------------------
typedef struct {
    uint64_t pixelsOff; // pixels outside the tolerance
    int maxDelta;       // largest per-channel difference seen
    int firstX, firstY;
} GpuDiff;

// Compares two ABGR frames (RGB only; a pixel is off when a channel differs by
// more than `tolerance`) and fills `diff` (may be NULL) with black where they
// agree and a red ramp where they do not.
void Gpu_CompareFrames(const uint32_t *software, const uint32_t *gpu, int width, int height, int tolerance,
                       uint32_t *diff, GpuDiff *result);

// Fills `mask` (240 x 160, picture coordinates) with 1 where a colour effect of
// the plan's bands (blend or fade mode on the lines, in a window that has the
// effect flag) or a semi-transparent sprite can change the pixel; returns how
// many. Those pixels get GPU_TOLERANCE_BLEND in Gpu_CompareFramesMasked.
int Gpu_BlendMask(const GpuSnapshot *snapshot, const GpuPlan *plan, uint8_t *mask);
// Like Gpu_CompareFrames; the picture's 240 columns start at column `origin`
// and `blend` (may be NULL) raises the tolerance for the marked pixels.
void Gpu_CompareFramesMasked(const uint32_t *software, const uint32_t *gpu, int width, int height, int tolerance,
                            int origin, const uint8_t *blend, uint32_t *diff, GpuDiff *result);

// ---- statistics ------------------------------------------------------------
// `reason`: why a frame the plan supports was still not drawn (GPU_FB_*).
void Gpu_StatsFrame(const GpuPlan *plan, bool gpuRendered, int drawReason);
void Gpu_StatsOracle(bool mismatch, bool fallbackCheck);
void Gpu_StatsBgLayer(int cells, int converted, int uploads);
const GpuStats *Gpu_Stats(void);

#ifdef __cplusplus
}
#endif

#endif
