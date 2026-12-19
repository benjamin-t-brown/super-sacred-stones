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
    GpuLineRegs line[GPU_LINES];
    uint8_t vram[GPU_VRAM_BYTES];
    uint8_t palette[GPU_PALETTE_BYTES];
    uint8_t oam[GPU_OAM_BYTES];
} GpuSnapshot;

// Why a frame stays on the software picture (the first reason found).
enum {
    GPU_FB_NONE,
    GPU_FB_NO_SNAPSHOT,     // no scanned frame (forced blank before the scan)
    GPU_FB_CPU_COMPOSED,    // host overlays (unit panel, pillars, battle readout)
    GPU_FB_MIDFRAME,        // an HBlank palette or DISPCNT change
    GPU_FB_FORCED_BLANK,
    GPU_FB_MODE,            // bitmap or affine BG mode / affine BG enabled
    GPU_FB_OBJ_WINDOW,
    GPU_FB_COLOR_EFFECT,    // blending or a fade that changes pixels
    GPU_FB_BG_MOSAIC,
    GPU_FB_SPRITE_MODE,     // affine, double-size, semi-transparent or mosaic sprite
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
void Gpu_SnapshotBegin(void);
void Gpu_SnapshotLine(int line, const uint8_t *io, const uint8_t *palette);
void Gpu_SnapshotEnd(const uint8_t *vram, const uint8_t *palette, const uint8_t *oam);
const GpuSnapshot *Gpu_Snapshot(void);

// ---- bands and classifier ---------------------------------------------------
// Groups consecutive lines with identical registers; returns the band count.
int Gpu_BuildBands(const GpuLineRegs *lines, int lineCount, GpuBand *out, int maxBands);
// True when the GPU path draws this band: the backdrop colour alone, or mode 0
// with text BGs only plus (Gpu_PlanFrame) regular sprites and WIN0/WIN1 (no
// affine, semi-transparent or OBJ-window sprites, no mosaic or colour effects). Fills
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
