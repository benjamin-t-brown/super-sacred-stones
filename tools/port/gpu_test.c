// SPDX-License-Identifier: GPL-3.0-or-later
// GPU renderer core test (no ROM needed): snapshot, bands, classifier and the
// oracle comparison. Built as fe8_gpu_test in the headless build.
#include "gpu.h"

#include <stdio.h>
#include <string.h>

static int sFailures;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                     \
            sFailures++;                                                                                               \
        }                                                                                                              \
    } while (0)

static void Put16(uint8_t *io, int offset, uint16_t v)
{
    io[offset] = (uint8_t)v;
    io[offset + 1] = (uint8_t)(v >> 8);
}

// Feeds a 160 line frame into the snapshot like Port_RunFrame does. `hscroll`
// (if not NULL) gives BG0HOFS per line; VCOUNT/DISPSTAT change on every line.
static void RecordFrame(uint16_t dispcnt, const uint16_t *hscroll, uint16_t backdrop)
{
    static uint8_t vram[GPU_VRAM_BYTES];
    static uint8_t oam[GPU_OAM_BYTES];
    uint8_t io[0x400] = { 0 };
    uint8_t palette[GPU_PALETTE_BYTES] = { 0 };

    Put16(palette, 0, backdrop);
    Gpu_SnapshotBegin();
    for (int line = 0; line < GPU_LINES; line++) {
        Put16(io, 0, dispcnt);
        Put16(io, 6, (uint16_t)line); // VCOUNT
        Put16(io, 4, (uint16_t)(line & 3)); // DISPSTAT flags change per line
        Put16(io, 0x10, hscroll ? hscroll[line] : 0);
        Gpu_SnapshotLine(line, io, palette);
    }
    Gpu_SnapshotEnd(vram, palette, oam);
}

// A frame with one extra register value (offset in the I/O block) on every line.
static void RecordFrameRegs(uint16_t dispcnt, int offset, uint16_t value, uint16_t backdrop)
{
    static uint8_t vram[GPU_VRAM_BYTES];
    static uint8_t oam[GPU_OAM_BYTES];
    uint8_t io[0x400] = { 0 };
    uint8_t palette[GPU_PALETTE_BYTES] = { 0 };

    Put16(palette, 0, backdrop);
    Gpu_SnapshotBegin();
    for (int line = 0; line < GPU_LINES; line++) {
        Put16(io, 0, dispcnt);
        Put16(io, offset, value);
        Gpu_SnapshotLine(line, io, palette);
    }
    Gpu_SnapshotEnd(vram, palette, oam);
}

int main(void)
{
    static GpuPlan plan;
    uint16_t scroll[GPU_LINES];
    uint32_t color = 0;

    Gpu_SnapshotSetEnabled(true);

    // A normal frame (BG0 + OBJ on) is one band, however DISPSTAT/VCOUNT move.
    RecordFrame(0x1100, NULL, 0x1234);
    CHECK(Gpu_Snapshot()->valid);
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan)); // BG0 + regular sprites
    CHECK(plan.bandCount == 1);
    CHECK(plan.band[0].first == 0 && plan.band[0].count == GPU_LINES);

    // An HBlank effect (per-line scroll) gives one band per distinct run.
    for (int i = 0; i < GPU_LINES; i++)
        scroll[i] = (uint16_t)(i / 40);
    RecordFrame(0x1100, scroll, 0);
    Gpu_PlanFrame(Gpu_Snapshot(), false, &plan);
    CHECK(plan.bandCount == 4);
    CHECK(plan.band[3].first == 120 && plan.band[3].count == 40);
    for (int i = 0; i < GPU_LINES; i++)
        scroll[i] = (uint16_t)i;
    RecordFrame(0x1100, scroll, 0);
    Gpu_PlanFrame(Gpu_Snapshot(), false, &plan);
    CHECK(plan.bandCount == 160);

    // Mode 1 with only its text BGs (BG0, BG1) is supported; its affine BG2
    // (and BG3, which mode 1 does not have) still falls back.
    RecordFrame(0x0101, NULL, 0);
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrame(0x0301, NULL, 0);
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrame(0x0501, NULL, 0);
    CHECK(!Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrame(0x0901, NULL, 0);
    CHECK(!Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrame(0x0102, NULL, 0); // mode 2: affine only
    CHECK(!Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));

    // Backdrop only: supported, with the colour from the palette.
    RecordFrame(0x0000, NULL, 0x7C1F); // magenta: r=31, b=31
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    CHECK(plan.bandCount == 1 && plan.supported[0]);
    CHECK(plan.backdrop[0] == 0xFFF800F8u);
    CHECK(!Gpu_PlanFrame(Gpu_Snapshot(), true, &plan)); // CPU overlay: fallback
    CHECK(Gpu_ClassifyBand(&plan.band[0], &color) && color == 0xFFF800F8u);

    // Text BGs only (mode 0, no sprites, windows, mosaic or colour effects).
    RecordFrame(0x0100, NULL, 0x1234); // BG0
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan) && plan.supported[0]);
    RecordFrame(0x0F00, NULL, 0x1234); // BG0-BG3
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrame(0x0501, NULL, 0x1234); // mode 1 with its affine BG2
    CHECK(!Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrame(0x2100, NULL, 0x1234); // window 0: drawn as a clip rectangle
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrame(0x6100, NULL, 0x1234); // windows 0 and 1
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrame(0x9100, NULL, 0x1234); // OBJ window
    CHECK(!Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrame(0x1100, NULL, 0x1234); // OBJ (OAM all zero: regular 8x8 sprites)
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    {
        // Affine, semi-transparent and mosaic sprites on screen fall back; hidden ones do not.
        static uint8_t vram[GPU_VRAM_BYTES], oam[GPU_OAM_BYTES];
        uint8_t io[0x400] = { 0 }, palette[GPU_PALETTE_BYTES] = { 0 };
        const uint16_t attr0[] = { 0x0100, 0x0400, 0x0200, 0x1000, 0x0108, 0x0108 };
        const uint16_t attr1[] = { 0, 0, 0, 0, 0x0100, 0x0010 }; // x=256 is off screen
        const uint16_t mosaic[] = { 0, 0, 0, 0x0100, 0, 0 };
        const bool expect[] = { false, false, true, false, true, false };
        for (int i = 0; i < 6; i++) {
            memset(oam, 0, sizeof(oam));
            Put16(oam, 0, attr0[i]);
            Put16(oam, 2, attr1[i]);
            Gpu_SnapshotBegin();
            for (int line = 0; line < GPU_LINES; line++) {
                Put16(io, 0, 0x1100);
                Put16(io, 0x4C, mosaic[i]);
                Gpu_SnapshotLine(line, io, palette);
            }
            Gpu_SnapshotEnd(vram, palette, oam);
            CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan) == expect[i]);
        }
    }
    RecordFrameRegs(0x0100, 0x08, 0x0040, 0); // BG0 mosaic
    CHECK(!Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrameRegs(0x0300, 0x50, 0x0241, 0); // alpha: BG0 over BG1 blends
    CHECK(!Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrameRegs(0x0300, 0x50, 0x0142, 0); // alpha: BG1 first, BG0 above it: no pixel changes
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrameRegs(0x0100, 0x50, 0x2060, 0x7FFF); // alpha: the backdrop blends with itself where BG0 is transparent
    CHECK(!Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrameRegs(0x0100, 0x50, 0x0060, 0x7FFF); // alpha: backdrop first, no second target
    CHECK(!Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrameRegs(0x0100, 0x50, 0x0081, 0); // brighten BG0 by EVY 0: no pixel changes
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    RecordFrameRegs(0x0100, 0x08, 0x0003, 0); // BG0 priority 3: still supported
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    for (int i = 0; i < GPU_LINES; i++)
        scroll[i] = (uint16_t)(i / 80);
    RecordFrame(0x0100, scroll, 0); // HBlank scroll: two supported bands
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan) && plan.bandCount == 2);

    // Forced blank: the PPU skips the scanline loop, frame.c records the
    // constant registers for all 160 lines. One band, classified as fallback.
    RecordFrame(0x0080, NULL, 0x7C1F);
    CHECK(Gpu_Snapshot()->valid);
    CHECK(!Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    CHECK(plan.bandCount == 1 && !plan.supported[0]);

    // A frame with no per-line records at all (never captured) is invalid.
    Gpu_SnapshotBegin();
    Gpu_SnapshotEnd(Gpu_Snapshot()->vram, Gpu_Snapshot()->palette, Gpu_Snapshot()->oam);
    CHECK(!Gpu_Snapshot()->valid);
    CHECK(!Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));

    // Oracle comparison: exact and +/-1 pass, anything else is reported.
    static uint32_t a[240 * 160], b[240 * 160], d[240 * 160];
    GpuDiff diff;
    for (int i = 0; i < 240 * 160; i++)
        a[i] = b[i] = 0xFF204060u;
    b[5] = 0xFF214061u;
    Gpu_CompareFrames(a, b, 240, 160, GPU_TOLERANCE, d, &diff);
    CHECK(diff.pixelsOff == 0 && diff.maxDelta == 1);
    Gpu_CompareFrames(a, b, 240, 160, 0, d, &diff); // software uploads: exact
    CHECK(diff.pixelsOff == 1 && diff.maxDelta == 1);
    b[7 + 3 * 240] = 0xFF204063u;
    Gpu_CompareFrames(a, b, 240, 160, GPU_TOLERANCE, d, &diff);
    CHECK(diff.pixelsOff == 1 && diff.maxDelta == 3 && diff.firstX == 7 && diff.firstY == 3);

    if (sFailures) {
        printf("%d failure(s)\n", sFailures);
        return 1;
    }
    printf("gpu test: PASS\n");
    return 0;
}
