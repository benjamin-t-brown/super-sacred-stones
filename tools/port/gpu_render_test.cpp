// SPDX-License-Identifier: GPL-3.0-or-later
// GPU renderer drawing test (no ROM needed): runs the real text-BG path of
// port/gpu/gpu_render.cpp on SDL's software renderer and checks it against an
// independent per-pixel reference, and checks the layer cache counters: a
// scrolling BG-only map (with wrap-around) converts and uploads nothing once
// warm, an unused palette entry converts nothing, a used one does.
// Built as fe8_gpu_render_test in the sdl2w harness build.
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>

#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include "gpu_render.h"

static int sFailures;
static bool sPrecise = true;  // the renderer samples at sub-pixel precision (not SDL's software renderer)

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                     \
            sFailures++;                                                                                               \
        }                                                                                                              \
    } while (0)

namespace {

constexpr int kScreenBase = 8 * 0x800;  // map at 0x4000, tiles at 0 (char base 0)
constexpr int kScreenBaseB = 12 * 0x800;  // second map (32x32) at 0x6000 for the two-band test
constexpr int kTiles = 12;              // tiles 1..11 hold pixels; colour indices used are 1..11

uint8_t sVram[GPU_VRAM_BYTES];
uint8_t sPalette[GPU_PALETTE_BYTES];
uint8_t sOam[GPU_OAM_BYTES];

int sBldcnt, sBldy;  // colour effect registers of the recorded frames (0: none)

void Put16(uint8_t* p, int offset, uint16_t v)
{
    p[offset] = (uint8_t)v;
    p[offset + 1] = (uint8_t)(v >> 8);
}

// Starts the frame at line 0 from that line's registers (the frame-start latch), then records the line.
void SnapLine(int line, const uint8_t* io, const uint8_t* palette)
{
    if (line == 0)
        Gpu_SnapshotBegin(io);
    Gpu_SnapshotLine(line, io, palette);
}

// A 64x32 4bpp map: entry (cx, cy) shows tile 1 + (cx * 7 + cy * 3) % 11 in palette bank cx & 3, with flips.
void Fill()
{
    memset(sVram, 0, sizeof(sVram));
    for (int t = 1; t < kTiles; t++)
        for (int i = 0; i < 32; i++) {
            const int a = (t + i) % 11 + 1, b = (t * 3 + i * 5) % 11 + 1;  // colours 1..11
            sVram[t * 32 + i] = (uint8_t)(a | (b << 4));
        }
    for (int cy = 0; cy < 32; cy++)
        for (int cx = 0; cx < 64; cx++) {
            const int block = cx >> 5;
            const int addr = kScreenBase + block * 0x800 + ((cy & 31) * 32 + (cx & 31)) * 2;
            const uint16_t entry = (uint16_t)((1 + (cx * 7 + cy * 3) % 11) | ((cx & 4) ? 0x400 : 0) |
                                              ((cy & 4) ? 0x800 : 0) | ((cx & 3) << 12));
            Put16(sVram, addr, entry);
        }
    for (int cy = 0; cy < 32; cy++)
        for (int cx = 0; cx < 32; cx++)
            Put16(sVram, kScreenBaseB + (cy * 32 + cx) * 2,
                  (uint16_t)((1 + (cx * 5 + cy * 7) % 11) | ((cy & 2) ? 0x400 : 0) | ((cy & 3) << 12)));
    for (int i = 0; i < 256; i++)
        Put16(sPalette, i * 2, (uint16_t)((i * 2237 + 11) & 0x7FFF));
    Put16(sPalette, 0, 0x2345);
}

// splitH >= 0: lines 80..159 show the second map (32x32 at screen base 12) on
// the same BG0, scrolled by (splitH, splitV): two layer configurations.
void Record(int hofs, int vofs, int splitH = -1, int splitV = 0)
{
    uint8_t io[0x400] = { 0 };
    for (int line = 0; line < GPU_LINES; line++) {
        const bool lower = splitH >= 0 && line >= 80;
        Put16(io, 0, 0x0100);  // mode 0, BG0
        // 64x32, screen base 8 (or 32x32, screen base 12), char base 0, 4bpp, priority 0
        Put16(io, 8, lower ? (uint16_t)(12 << 8) : (uint16_t)(0x4000 | (8 << 8)));
        Put16(io, 0x10, (uint16_t)(lower ? splitH : hofs));
        Put16(io, 0x12, (uint16_t)(lower ? splitV : vofs));
        Put16(io, 0x50, (uint16_t)sBldcnt);
        Put16(io, 0x54, (uint16_t)sBldy);
        SnapLine(line, io, sPalette);
    }
    Gpu_SnapshotEnd(sVram, sPalette, sOam);
}

uint32_t Abgr(int index)
{
    return Gpu_Rgb555ToAbgr((uint16_t)(sPalette[index * 2] | (sPalette[index * 2 + 1] << 8)));
}

// The picture the software PPU would draw for this BG0 (independent of gpu_render.cpp).
uint32_t Expected(int x, int y, int hofs, int vofs, int splitH = -1, int splitV = 0)
{
    const bool lower = splitH >= 0 && y >= 80;
    const int mapMask = lower ? 255 : 511;
    const int mx = (x + (lower ? splitH : hofs)) & mapMask, my = (y + (lower ? splitV : vofs)) & 255;
    const int cx = mx >> 3, cy = my >> 3;
    const int addr = (lower ? kScreenBaseB : kScreenBase) + (cx >> 5) * 0x800 + ((cy & 31) * 32 + (cx & 31)) * 2;
    const uint16_t entry = (uint16_t)(sVram[addr] | (sVram[addr + 1] << 8));
    int px = mx & 7, py = my & 7;
    if (entry & 0x400)
        px = 7 - px;
    if (entry & 0x800)
        py = 7 - py;
    const uint8_t byte = sVram[(entry & 0x3FF) * 32 + py * 4 + px / 2];
    const int color = (px & 1) ? byte >> 4 : byte & 15;
    return color ? Abgr((entry >> 12) * 16 + color) : Abgr(0);
}

// A brighten fade (BLDCNT mode 2) of an ABGR pixel on 5-bit channels, like the PPU.
uint32_t Brighten(uint32_t c, int evy)
{
    uint32_t out = 0xFF000000u;
    for (int ch = 0; ch < 3; ch++) {
        const int v = (int)((c >> (ch * 8)) & 255) >> 3;
        out |= (uint32_t)(v + (((31 - v) * evy) >> 4)) << 3 << (ch * 8);
    }
    return out;
}

bool Near(uint32_t a, uint32_t b, int tolerance)
{
    for (int ch = 0; ch < 24; ch += 8)
        if (std::abs((int)((a >> ch) & 255) - (int)((b >> ch) & 255)) > tolerance)
            return false;
    return true;
}

struct Counters {
    uint64_t converted, uploads, checks, hits;
};

Counters Now()
{
    const GpuStats* s = Gpu_Stats();
    return { s->bgCellsConverted, s->bgUploads, s->bgLayerChecks, s->bgLayerHits };
}

// Draws the recorded frame and compares it with the reference; the planned
// frame must be GPU-drawn. width > 240 draws into a widescreen target whose
// pillars come from the overlay.
bool DrawAndCheck(SDL_Renderer* r, int hofs, int vofs, int width, int origin, const char* what, int splitH = -1,
                  int splitV = 0)
{
    static GpuPlan plan;
    Record(hofs, vofs, splitH, splitV);
    if (!Gpu_PlanFrame(Gpu_Snapshot(), false, &plan)) {
        printf("FAIL %s: frame not planned for the GPU\n", what);
        sFailures++;
        return false;
    }
    std::vector<uint32_t> base((size_t)width * GPU_LINES, 0xFF123456u);
    // The CPU-composed columns around the picture are the overlay.
    std::vector<uint32_t> overlay((size_t)width * GPU_LINES, 0);
    for (int y = 0; y < GPU_LINES; y++)
        for (int x = 0; x < width; x++)
            if (x < origin || x >= origin + 240)
                overlay[(size_t)y * width + x] = base[(size_t)y * width + x];
    if (!gpu::Draw(r, width, origin, *Gpu_Snapshot(), plan, false, width != 240 ? overlay.data() : nullptr)) {
        printf("FAIL %s: draw: %s\n", what, SDL_GetError());
        sFailures++;
        return false;
    }
    std::vector<uint32_t> px;
    int w = 0;
    if (!gpu::ReadBack(r, &px, &w) || w != width) {
        printf("FAIL %s: readback: %s\n", what, SDL_GetError());
        sFailures++;
        return false;
    }
    gpu::Publish();
    int bad = 0;
    for (int y = 0; y < GPU_LINES; y++)
        for (int x = 0; x < width; x++) {
            const bool inside = x >= origin && x < origin + 240;
            uint32_t want =
                inside ? Expected(x - origin, y, hofs, vofs, splitH, splitV) : base[(size_t)y * width + x];
            if (inside && sBldy)
                want = Brighten(want, sBldy);
            if (!(sBldy && inside ? Near(px[(size_t)y * width + x], want, 10) : px[(size_t)y * width + x] == want) &&
                bad++ == 0)
                printf("  %s: first difference at %d,%d: gpu %08X want %08X\n", what, x, y,
                       px[(size_t)y * width + x], want);
        }
    if (bad)
        printf("FAIL %s: %d pixels differ\n", what, bad);
    sFailures += bad != 0;
    return bad == 0;
}

void CheckRejectedDraw(SDL_Renderer* r, const GpuPlan& plan, int reason, const uint32_t* overlay = nullptr)
{
    SDL_Texture* current = gpu::Target();
    SDL_Texture* previous = gpu::Previous();
    CHECK(!gpu::Draw(r, 240, 0, *Gpu_Snapshot(), plan, false, overlay));
    CHECK(gpu::DrawFallbackReason() == reason);
    std::vector<uint32_t> pixels;
    int width = 0;
    CHECK(!gpu::ReadBack(r, &pixels, &width));
    gpu::Publish();
    CHECK(gpu::Target() == current && gpu::Previous() == previous);
}

void CheckLayerTextureState(SDL_Renderer* r)
{
    static GpuPlan plan;
    Fill();
    CHECK(DrawAndCheck(r, 0, 0, 240, 0, "layer before setter failure"));
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    gpu::FailTextureStateAfter(3);  // alpha reset on the warm layer
    CheckRejectedDraw(r, plan, GPU_FB_RENDERER);
    const Counters beforeRetry = Now();
    CHECK(DrawAndCheck(r, 0, 0, 240, 0, "layer after setter failure"));
    CHECK(Now().uploads > beforeRetry.uploads);
}

// Draws the planned frame and returns the red channel of its first pixel (-1 on a failed draw).
int DrawTintedRed(SDL_Renderer* r, const GpuPlan& plan)
{
    std::vector<uint32_t> pixels;
    int width = 0;
    if (!gpu::Draw(r, 240, 0, *Gpu_Snapshot(), plan, false, nullptr) || !gpu::ReadBack(r, &pixels, &width) ||
        pixels.empty())
        return -1;
    gpu::Publish();
    return (int)(pixels[0] & 255);
}

void CheckTintAndTextureState(SDL_Renderer* r)
{
    static GpuPlan plan;
    static const std::vector<uint32_t> overlay(240 * GPU_LINES, 0);
    uint8_t io[0x400] = {};
    bool tinted[128] = { true };
    memset(sVram + 0x10000, 0x11, 32);
    Put16(sPalette, 0x202, 17);  // tint gives red 159 before PPU effect quantization
    for (int k = 1; k < 128; k++)
        Put16(sOam, k * 8, 0x0200);
    Put16(sOam, 2, 0);
    Put16(sOam, 4, 0);

    const auto record = [&] {
        for (int line = 0; line < GPU_LINES; line++)
            SnapLine(line, io, sPalette);
        Gpu_SnapshotEnd(sVram, sPalette, sOam);
        Gpu_SnapshotObjTint(tinted);
        CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    };
    Put16(io, 0, 0x1000);  // OBJ only
    Put16(sOam, 0, 0x0400);  // semi-transparent OBJ
    Put16(io, 0x50, 0x2000);  // backdrop is a second target
    Put16(io, 0x52, 16);      // EVA=16, EVB=0 still quantizes the tinted first target
    record();
    CHECK(DrawTintedRed(r, plan) == 152);  // quantized tint (159 -> 152), blended 16/16 with the backdrop

    Put16(sOam, 0, 0);
    Put16(io, 0x50, 0x0090);  // brighten OBJ
    Put16(io, 0x54, 1);
    record();
    CHECK(std::abs(DrawTintedRed(r, plan) - 152) <= 10);  // EVY 1/16 of white over the quantized tint
    Put16(io, 0x54, 0);  // the PPU still quantizes the tinted target of a zero-strength fade
    record();
    CHECK(DrawTintedRed(r, plan) == 152);

    // The same tinted OBJ can draw if its window disables effects.
    Put16(io, 0x54, 1);
    Put16(io, 0, 0x3000);
    Put16(io, 0x40, 8);
    Put16(io, 0x44, 8);
    Put16(io, 0x48, 0x10);
    Put16(io, 0x4A, 0x2F);  // OBJ hidden outside WIN0
    record();
    CHECK(gpu::Draw(r, 240, 0, *Gpu_Snapshot(), plan, false, nullptr));
    std::vector<uint32_t> pixels;
    int width = 0;
    CHECK(gpu::ReadBack(r, &pixels, &width) && width == 240 && !pixels.empty() && (pixels[0] & 255) == 159);
    gpu::Publish();

    // A cached sprite: inject failure at each pass and reset setter. A
    // successful retry must recreate any texture whose state was uncertain.
    for (int calls = 0; calls < 4; calls++) {
        gpu::FailTextureStateAfter(calls);
        CheckRejectedDraw(r, plan, GPU_FB_RENDERER);
        CHECK(gpu::Draw(r, 240, 0, *Gpu_Snapshot(), plan, false, nullptr));
        CHECK(gpu::ReadBack(r, &pixels, &width) && !pixels.empty() && (pixels[0] & 255) == 159);
        gpu::Publish();
    }

    // No layers. The only texture setter is overlay creation, so the second
    // injected failure proves the first attempt did not cache that texture.
    Put16(io, 0, 0);
    Put16(io, 0x50, 0);
    record();
    for (int retry = 0; retry < 2; retry++) {
        gpu::FailTextureStateAfter(0);
        CheckRejectedDraw(r, plan, GPU_FB_RENDERER, overlay.data());
    }
    CHECK(gpu::Draw(r, 240, 0, *Gpu_Snapshot(), plan, false, overlay.data()));
    CHECK(gpu::ReadBack(r, &pixels, &width) && !pixels.empty() && pixels[0] == Abgr(0));
}


// ---- affine BG2, affine and double-size sprites, per-band palette ------------------
// The reference is the software PPU formulas (port/ppu/src/mode1.c) written
// out per pixel, independent of gpu_render.cpp.

struct AffineCase {
    const char* name;
    int pa, pb, pc, pd;
    int32_t refX, refY;  // 1/256 texel at line 0
    int sizeBits;        // BG2CNT size 0..3 (128..1024)
    bool wrap;
};

uint32_t Bg2Ref(const AffineCase& c, int x, int y)
{
    const int map = 128 << c.sizeBits;
    int sx = ((c.refX + c.pb * y) + c.pa * x) >> 8, sy = ((c.refY + c.pd * y) + c.pc * x) >> 8;
    if (c.wrap) {
        sx &= map - 1;
        sy &= map - 1;
    } else if (sx < 0 || sx >= map || sy < 0 || sy >= map) {
        return Abgr(0);
    }
    const int tile = sVram[8 * 0x800 + (sy >> 3) * (map >> 3) + (sx >> 3)];
    const int ci = sVram[tile * 64 + (sy & 7) * 8 + (sx & 7)];
    return ci ? Abgr(ci) : Abgr(0);
}

void FillAffine()
{
    memset(sVram, 0, sizeof(sVram));
    for (int t = 1; t < 40; t++)
        for (int i = 0; i < 64; i++)
            sVram[t * 64 + i] = (uint8_t)(((i * 3 + t * 7) % 13 == 0) ? 0 : 1 + (i * 5 + t * 11) % 200);
    for (int i = 0; i < 16 * 16; i++)
        sVram[8 * 0x800 + i] = (uint8_t)((i * 7 + i / 16 * 3) % 40);  // tile 0 stays transparent
    for (int i = 0; i < 256; i++)
        Put16(sPalette, i * 2, (uint16_t)((i * 2237 + 11) & 0x7FFF));
    Put16(sPalette, 0, 0x2345);
    memset(sOam, 0, sizeof(sOam));
    for (int k = 0; k < 128; k++)
        Put16(sOam, k * 8, 0x0200);
}

// Draws the recorded frame and counts the pixels that differ from `want(x, y)`.
template <class F>
int CountDiff(SDL_Renderer* r, const GpuPlan& plan, F want, const char* what)
{
    if (!gpu::Draw(r, 240, 0, *Gpu_Snapshot(), plan, false, nullptr)) {
        printf("FAIL %s: draw refused (reason %d): %s\n", what, gpu::DrawFallbackReason(), SDL_GetError());
        sFailures++;
        return -1;
    }
    std::vector<uint32_t> px;
    int w = 0;
    if (!gpu::ReadBack(r, &px, &w) || w != 240) {
        printf("FAIL %s: readback\n", what);
        sFailures++;
        return -1;
    }
    gpu::Publish();
    int bad = 0;
    for (int y = 0; y < GPU_LINES; y++)
        for (int x = 0; x < 240; x++)
            if (px[(size_t)y * 240 + x] != want(x, y) && bad++ == 0)
                printf("  %s: first difference at %d,%d: gpu %08X want %08X\n", what, x, y, px[(size_t)y * 240 + x],
                       want(x, y));
    if (bad)
        printf("  %s: %d of %d pixels differ\n", what, bad, 240 * GPU_LINES);
    // Without sub-pixel sampling only a gross error (a wrong quad) is detectable.
    return sPrecise ? bad : (bad < 240 * GPU_LINES / 3 ? 0 : bad);
}

void RecordAffineLine(uint8_t* io, const AffineCase& c)
{
    Put16(io, 0, 0x0401);  // mode 1, BG2
    Put16(io, 0x0C, (uint16_t)((8 << 8) | (c.sizeBits << 14) | (c.wrap ? 0x2000 : 0)));
    Put16(io, 0x20, (uint16_t)c.pa);
    Put16(io, 0x22, (uint16_t)c.pb);
    Put16(io, 0x24, (uint16_t)c.pc);
    Put16(io, 0x26, (uint16_t)c.pd);
    Put16(io, 0x28, (uint16_t)c.refX);
    Put16(io, 0x2A, (uint16_t)(((uint32_t)c.refX >> 16) & 0x0FFF));
    Put16(io, 0x2C, (uint16_t)c.refY);
    Put16(io, 0x2E, (uint16_t)(((uint32_t)c.refY >> 16) & 0x0FFF));
}

// A half-transparent wrapped BG2 over the backdrop: every pixel is blended once,
// including along the seams between wrapped copies of the map.
void CheckAffineBlendSeams(SDL_Renderer* r)
{
    static GpuPlan plan;
    const AffineCase cases[] = {
        { "rotated", 222, -128, 128, 222, 20 * 256, 100 * 256, 0, true },
        { "zoom out x1.5", 384, 0, 0, 384, 0, 0, 0, true },
    };
    for (const AffineCase& c : cases) {
        FillAffine();
        uint8_t io[0x400] = { 0 };
        for (int line = 0; line < GPU_LINES; line++) {
            RecordAffineLine(io, c);
            Put16(io, 0x50, 0x2044);  // alpha: BG2 first target, backdrop second
            Put16(io, 0x52, 0x0808);  // 8/16 + 8/16
            SnapLine(line, io, sPalette);
        }
        Gpu_SnapshotEnd(sVram, sPalette, sOam);
        CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan) && plan.affine);
        if (!gpu::Draw(r, 240, 0, *Gpu_Snapshot(), plan, false, nullptr)) {
            printf("FAIL blended affine BG2 (%s): draw refused\n", c.name);
            sFailures++;
            continue;
        }
        std::vector<uint32_t> px;
        int w = 0;
        CHECK(gpu::ReadBack(r, &px, &w) && w == 240);
        gpu::Publish();
        int bad = 0;
        const uint32_t back = Abgr(0);
        for (int y = 0; y < GPU_LINES && !px.empty(); y++)
            for (int x = 0; x < 240; x++) {
                const uint32_t bg = Bg2Ref(c, x, y);
                uint32_t want = 0xFF000000u;
                for (int ch = 0; ch < 24; ch += 8)
                    want |= (((bg >> ch) & 255) + ((back >> ch) & 255)) / 2 << ch;
                if (!Near(px[(size_t)y * 240 + x], want, sPrecise ? 10 : 255) && bad++ == 0)
                    printf("  blended %s: first difference at %d,%d: gpu %08X want %08X\n", c.name, x, y,
                           px[(size_t)y * 240 + x], want);
            }
        if (bad)
            printf("FAIL blended affine BG2 (%s): %d pixels differ\n", c.name, bad);
        CHECK(bad == 0);
    }
}

// In mode 2 the software PPU leaves the affine BG3 transparent (port/ppu/src/mode1.c
// clears it): only the backdrop shows, and the GPU path does the same.
void CheckMode2Bg3(SDL_Renderer* r)
{
    static GpuPlan plan;
    FillAffine();
    uint8_t io[0x400] = { 0 };
    for (int line = 0; line < GPU_LINES; line++) {
        Put16(io, 0, 0x0802);  // mode 2, BG3
        Put16(io, 0x0E, (uint16_t)(8 << 8));
        Put16(io, 0x30, 256);
        Put16(io, 0x36, 256);
        SnapLine(line, io, sPalette);
    }
    Gpu_SnapshotEnd(sVram, sPalette, sOam);
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan) && plan.affine);
    CHECK(CountDiff(r, plan, [&](int, int) { return Abgr(0); }, "mode 2 BG3 stays transparent") == 0);
}

// A line-zero callback clears the BG2 enable after the PPU latched DISPCNT at the start of the
// frame: the affine path keeps drawing BG2 from the latch (the GPU plan uses the same one).
void CheckLineZeroDispcnt(SDL_Renderer* r)
{
    static GpuPlan plan;
    const AffineCase c = { "", 256, 0, 0, 256, 0, 0, 0, true };
    FillAffine();
    uint8_t io[0x400] = { 0 };
    RecordAffineLine(io, c);
    Gpu_SnapshotBegin(io);  // frame start: BG2 on
    for (int line = 0; line < GPU_LINES; line++) {
        RecordAffineLine(io, c);
        Put16(io, 0, 0x0001);  // the callback cleared the BG2 enable
        Gpu_SnapshotLine(line, io, sPalette);
    }
    Gpu_SnapshotEnd(sVram, sPalette, sOam);
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan) && plan.affine);
    CHECK(CountDiff(r, plan, [&](int x, int y) { return Bg2Ref(c, x, y); }, "line-zero DISPCNT change") == 0);
}

// A clipped identity BG2 scrolled left by eight texels under a BG2-only darken: the exposed
// left columns show the undarkened backdrop, never a darkened one.
void CheckAffineClippedFade(SDL_Renderer* r, bool backdropToo)
{
    static GpuPlan plan;
    const AffineCase c = { "", 256, 0, 0, 256, -2048, 0, 0, false };
    FillAffine();
    uint8_t io[0x400] = { 0 };
    for (int line = 0; line < GPU_LINES; line++) {
        RecordAffineLine(io, c);
        Put16(io, 0x50, backdropToo ? 0x00E4 : 0x00C4);  // darken, BG2 (and the backdrop) first target
        Put16(io, 0x54, 8);       // by 8/16
        SnapLine(line, io, sPalette);
    }
    Gpu_SnapshotEnd(sVram, sPalette, sOam);
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan) && plan.affine);
    if (!gpu::Draw(r, 240, 0, *Gpu_Snapshot(), plan, false, nullptr)) {
        if (true) {
            printf("FAIL clipped affine fade: draw refused (reason %d)\n", gpu::DrawFallbackReason());
            sFailures++;
        }
        return;
    }
    std::vector<uint32_t> px;
    int w = 0;
    CHECK(gpu::ReadBack(r, &px, &w) && w == 240);
    gpu::Publish();
    int bad = 0;
    for (int y = 0; y < GPU_LINES && !px.empty(); y++)
        for (int x = 0; x < 240; x++) {
            uint32_t want = Abgr(0);
            if (backdropToo || Bg2Ref(c, x, y) != Abgr(0)) {
                want = 0xFF000000u;
                for (int ch = 0; ch < 24; ch += 8)
                    want |= (((Bg2Ref(c, x, y) >> ch) & 255) / 2) << ch;
            }
            if (!Near(px[(size_t)y * 240 + x], want, 12) && bad++ == 0)
                printf("  clipped fade: first difference at %d,%d: gpu %08X want %08X\n", x, y,
                       px[(size_t)y * 240 + x], want);
        }
    if (bad)
        printf("FAIL clipped affine fade: %d pixels differ\n", bad);
    CHECK(bad == 0);
}

void CheckAffineBg(SDL_Renderer* r)
{
    static GpuPlan plan;
    const AffineCase cases[] = {
        { "identity", 256, 0, 0, 256, 0, 0, 1, true },
        { "identity, scrolled", 256, 0, 0, 256, 37 * 256, 11 * 256 + 128, 1, true },
        { "identity, clipped (overflow off)", 256, 0, 0, 256, -30 * 256, -20 * 256, 1, false },
        { "identity, 128 map wrapping", 256, 0, 0, 256, 5 * 256, 3 * 256, 0, true },
        { "zoom in x2", 128, 0, 0, 128, 3 * 256, 5 * 256, 1, true },
        { "zoom out x1.5", 384, 0, 0, 384, 0, 0, 2, true },
        { "zoom out x4, small map", 1024, 0, 0, 1024, 0, 0, 0, true },
        { "mirrored", -256, 0, 0, 256, 239 * 256, 0, 1, true },
        { "rotated", 222, -128, 128, 222, 20 * 256, 100 * 256, 1, true },
        { "rotated, clipped", 222, -128, 128, 222, 20 * 256, 100 * 256, 1, false },
        { "shear with fractions", 300, 77, -41, 200, 1234, -4321, 1, true },
        { "1024 map, rotated", 181, 181, -181, 181, 500 * 256, 500 * 256, 3, true },
        { "singular (rank 1)", 256, 256, 256, 256, 3 * 256, 5 * 256, 1, true },
        { "singular, clipped", 256, 256, 256, 256, 3 * 256, 5 * 256, 1, false },
        { "zero matrix", 0, 0, 0, 0, 77 * 256, 33 * 256, 1, true },
        { "near singular: vertices out of range", 256, 256, 256, 257, 10 * 256, 10 * 256, 1, true },
        { "zoom out x11.7: hundreds of wrapped copies", 3000, 0, 0, 3000, 0, 0, 0, true },
        { "very steep, rotated", 20000, -9000, 9000, 20000, 0, 0, 2, true },
        { "right edge: fractional, clipped", 256, 0, 0, 255, -1, 0, 0, false },
        { "bottom edge: fractional, clipped", 255, 0, 0, 256, 0, -1, 0, false },
        { "right edge: fractional X reference", 256, 0, 0, 256, -1, 0, 0, false },
        { "near singular, clipped 128", 2405, 819, 2380, 816, -158314, -181803, 0, false },
        { "near singular, wrapped 512", 2208, 1762, -52, -19, 189608, 136657, 2, true },
    };
    for (const AffineCase& c : cases) {
        FillAffine();
        uint8_t io[0x400] = { 0 };
        for (int line = 0; line < GPU_LINES; line++) {
            RecordAffineLine(io, c);
            SnapLine(line, io, sPalette);
        }
        Gpu_SnapshotEnd(sVram, sPalette, sOam);
        CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan) && plan.affine);
        char name[96];
        snprintf(name, sizeof(name), "affine BG2 (%s)", c.name);
        CHECK(CountDiff(r, plan, [&](int x, int y) { return Bg2Ref(c, x, y); }, name) == 0);
    }

    CheckAffineBlendSeams(r);
    CheckAffineClippedFade(r, false);
    CheckAffineClippedFade(r, true);
    CheckMode2Bg3(r);
    CheckLineZeroDispcnt(r);

    // An HBlank matrix change: three bands with different matrices; the internal
    // reference advances by PB/PD within a band and is reloaded by a BG2X/BG2Y write.
    FillAffine();
    uint8_t io[0x400] = { 0 };
    const AffineCase band[3] = {
        { "", 256, 0, 0, 256, 10 * 256, 0, 1, true },
        { "", 200, -60, 60, 200, 30 * 256, 70 * 256, 1, true },
        { "", 512, 0, 0, 512, 0, 90 * 256, 1, true },
    };
    const int first[3] = { 0, 50, 110 };
    for (int line = 0; line < GPU_LINES; line++) {
        RecordAffineLine(io, band[line >= 110 ? 2 : line >= 50 ? 1 : 0]);
        SnapLine(line, io, sPalette);
    }
    Gpu_SnapshotEnd(sVram, sPalette, sOam);
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan) && plan.bandCount == 3);
    CHECK(CountDiff(r, plan, [&](int x, int y) {
              const int b = y >= 110 ? 2 : y >= 50 ? 1 : 0;
              return Bg2Ref(band[b], x, y - first[b]);
          }, "affine BG2, three bands") == 0);
}

// A 16x16 4bpp sprite (1D mapping, tiles 0..3, bank 1) with an affine matrix.
struct SpriteCase {
    const char* name;
    int pa, pb, pc, pd;
    bool doubleSize;
    int x, y;
};

void CheckAffineSprites(SDL_Renderer* r)
{
    static GpuPlan plan;
    const SpriteCase cases[] = {
        { "identity", 256, 0, 0, 256, false, 100, 60 },
        { "identity, double-size", 256, 0, 0, 256, true, 100, 60 },
        { "zoom in x2, double-size", 128, 0, 0, 128, true, 90, 50 },
        { "zoom out x2", 512, 0, 0, 512, false, 100, 60 },
        { "rotated 30 degrees, double-size", 222, -128, 128, 222, true, 100, 60 },
        { "rotated 30 degrees, clipped to the bounds", 222, -128, 128, 222, false, 100, 60 },
        { "mirrored", -256, 0, 0, 256, false, 100, 60 },
        { "shear", 256, 100, -50, 256, true, 100, 60 },
        { "partly off the left edge", 200, 90, -90, 200, true, -12, 60 },
        { "zero matrix: one texel over the bounds", 0, 0, 0, 0, false, 100, 60 },
        { "zero matrix, double-size", 0, 0, 0, 0, true, 100, 60 },
        { "magnified x64", 4, 0, 0, 4, true, 100, 60 },
        { "rank 1 (a line)", 256, 256, 256, 256, false, 100, 60 },
        { "rank 1, double-size", 128, -128, -64, 64, true, 100, 60 },
        { "near singular: vertices out of range", 256, 256, 256, 257, true, 100, 60 },
        { "very steep", 20000, -9000, 9000, 20000, true, 100, 60 },
        { "rank 1, partly off the left edge", 256, 256, 256, 256, true, -12, 60 },
        { "near singular A", 1982, -598, 3450, -1042, false, 100, 60 },
        { "near singular B, double-size", 3057, -1753, 3860, -2214, true, 100, 60 },
    };
    for (const SpriteCase& c : cases) {
        FillAffine();
        for (int t = 0; t < 4; t++)
            for (int i = 0; i < 32; i++)
                sVram[0x10000 + t * 32 + i] =
                    (uint8_t)(((i + t) % 5 == 0) ? 0 : (1 + (i * 3 + t) % 15) | ((1 + (i + t * 2) % 15) << 4));
        for (int i = 0; i < 16; i++)
            Put16(sPalette, 0x200 + (16 + i) * 2, (uint16_t)((i * 4001 + 5) & 0x7FFF));
        const int tw = 16, th = 16, bw = c.doubleSize ? 32 : 16, bh = bw;
        Put16(sOam, 0, (uint16_t)((c.y & 0xFF) | 0x100 | (c.doubleSize ? 0x200 : 0)));  // affine, 16x16 square
        Put16(sOam, 2, (uint16_t)((c.x & 0x1FF) | (1 << 14)));
        Put16(sOam, 4, (uint16_t)(0 | (1 << 12)));
        Put16(sOam, 6, (uint16_t)c.pa);
        Put16(sOam, 14, (uint16_t)c.pb);
        Put16(sOam, 22, (uint16_t)c.pc);
        Put16(sOam, 30, (uint16_t)c.pd);
        uint8_t io[0x400] = { 0 };
        for (int line = 0; line < GPU_LINES; line++) {
            Put16(io, 0, 0x1040);  // OBJ, 1D mapping
            SnapLine(line, io, sPalette);
        }
        Gpu_SnapshotEnd(sVram, sPalette, sOam);
        CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
        char name[96];
        snprintf(name, sizeof(name), "affine sprite (%s)", c.name);
        CHECK(CountDiff(r, plan, [&](int x, int y) {
                  const int bx = x - c.x, by = y - c.y;
                  if (bx < 0 || bx >= bw || by < 0 || by >= bh)
                      return Abgr(0);
                  const int rx = bx - bw / 2, ry = by - bh / 2;
                  const int sx = ((c.pa * rx + c.pb * ry) >> 8) + tw / 2, sy = ((c.pc * rx + c.pd * ry) >> 8) + th / 2;
                  if (sx < 0 || sx >= tw || sy < 0 || sy >= th)
                      return Abgr(0);
                  const uint8_t byte = sVram[0x10000 + ((sy >> 3) * 2 + (sx >> 3)) * 32 + (sy & 7) * 4 + (sx & 7) / 2];
                  const int ci = (sx & 1) ? byte >> 4 : byte & 15;
                  return ci ? Abgr(256 + 16 + ci) : Abgr(0);
              }, name) == 0);
    }
}

// Mid-frame changes: the backdrop of every band is the end-of-frame palette
// entry 0 (the PPU converts the palette once), and in mode 0 the layers follow
// DISPCNT per line while the BG map and scroll registers follow the band.
void CheckMidFrame(SDL_Renderer* r)
{
    static GpuPlan plan;
    FillAffine();
    memset(sVram, 0, sizeof(sVram));
    for (int i = 0; i < 32; i++)
        sVram[32 + i] = 0x11;  // tile 1: colour 1
    for (int i = 0; i < 32; i++)
        sVram[64 + i] = 0x22;  // tile 2: colour 2
    for (int c = 0; c < 32 * 32; c++) {
        Put16(sVram, 8 * 0x800 + c * 2, (uint16_t)((c & 1) ? 1 : 0));
        Put16(sVram, 9 * 0x800 + c * 2, 2);
    }
    for (int i = 0; i < 256; i++)
        Put16(sPalette, i * 2, 0);
    Put16(sPalette, 2, 0x001F);
    Put16(sPalette, 4, 0x7C00);
    Put16(sPalette, 0, 0x03E0);  // the palette at the end of the frame: backdrop green
    uint8_t io[0x400] = { 0 };
    for (int line = 0; line < GPU_LINES; line++) {
        uint8_t pal[GPU_PALETTE_BYTES];
        memcpy(pal, sPalette, sizeof(pal));
        Put16(pal, 0, (uint16_t)(line < 40 ? 0x001F : 0x2345));  // changed by an HBlank palette write
        Put16(io, 0, (uint16_t)(line < 80 ? 0x0100 : 0x0200));   // BG0 on the first half, BG1 on the second
        Put16(io, 8, (uint16_t)(8 << 8));
        Put16(io, 10, (uint16_t)(9 << 8));
        SnapLine(line, io, pal);
    }
    Gpu_SnapshotEnd(sVram, sPalette, sOam);
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan) && plan.bandCount == 2);
    CHECK(CountDiff(r, plan, [&](int x, int y) {
              if (y >= 80)
                  return Abgr(2);  // BG1: tile 2 everywhere
              return (x >> 3) & 1 ? Abgr(1) : Abgr(0);  // BG0: odd map cells show tile 1, even ones the backdrop
          }, "mid-frame palette and DISPCNT") == 0);
}

void CheckBg2ScrollBatch(SDL_Renderer* r, bool accelerated)
{
    static GpuPlan plan;
    Fill();
    constexpr int vofs = 253;
    const auto scroll = [](int y) { return (511 - (y / 6) * 13) & 511; };
    const uint64_t before = Gpu_Stats()->bg2ScrollBatchedFrames;
    for (bool mosaic : {false, true}) {
        uint8_t io[0x400] = {};
        Put16(io, 0, 0x0400);
        Put16(io, 0x0C, (uint16_t)(0x4000 | (8 << 8) | (mosaic ? 0x40 : 0)));
        Put16(io, 0x1A, vofs);
        Put16(io, 0x4C, 0x30);  // four-row vertical mosaic
        for (int y = 0; y < GPU_LINES; y++) {
            Put16(io, 0x18, (uint16_t)scroll(y));
            SnapLine(y, io, sPalette);
        }
        Gpu_SnapshotEnd(sVram, sPalette, sOam);
        CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
        CHECK(CountDiff(r, plan, [&](int x, int y) {
                  return Expected(x, mosaic ? y & ~3 : y, scroll(y), vofs);
              }, mosaic ? "BG2 scroll with vertical mosaic" : "batched BG2 scroll with wrap") == 0);
        CHECK(Gpu_Stats()->bg2ScrollBatchedFrames == before + (accelerated ? 1 : 0));
    }
}

}  // namespace

#include "../../port/gpu/test_exact.inc"

void CheckMosaicAndObjWindow(SDL_Renderer* r)
{
    for (int variant = 0; variant < 4; variant++) {
        const bool window = (variant & 1) != 0, affine = (variant & 2) != 0;
        uint8_t io[0x400] = {};
        memset(sVram, 0, sizeof(sVram));
        memset(sPalette, 0, sizeof(sPalette));
        memset(sOam, 0, sizeof(sOam));
        for (int i = 0; i < 128; i++)
            Put16(sOam, i * 8, 0x0200);

        const uint16_t colors[] = { 0, 0x001F, 0x03E0, 0x7C00 };
        for (int i = 1; i < 4; i++)
            Put16(sPalette, 2 * i, colors[i]);
        Put16(sPalette, 0x202, colors[3]);
        const auto bgIndex = [](int x, int y) { return (x + y) % 3 + 1; };
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x += 2)
                sVram[4 * y + x / 2] = (uint8_t)(bgIndex(x, y) | (bgIndex(x + 1, y) << 4));

        // An OBJ with alternating solid and transparent texels. Vertical and
        // horizontal snap both cross its leading edge. The affine variant
        // uses a horizontal reflection, as does the regular variant's flip.
        for (int y = 0; y < 8; y++)
            for (int col = 0; col < 4; col++)
                sVram[0x10000 + 4 * y + col] = (y & 1) ? 0x01 : 0x10;
        Put16(sOam, 0, (uint16_t)(2 | 0x1000 | (window ? 0x0800 : 0) | (affine ? 0x0100 : 0)));
        Put16(sOam, 2, (uint16_t)(2 | (affine ? 0 : 0x1000)));
        Put16(sOam, 6, 0xFF00); // PA = -256
        Put16(sOam, 30, 0x0100); // PD = 256

        Put16(io, 0, (uint16_t)(0x1100 | (window ? 0xE000 : 0)));
        Put16(io, 8, 0x0840);
        Put16(io, 0x10, 254);
        Put16(io, 0x12, 7);
        // WIN0 hides BG0 even inside WIN1 and the OBJ window. WIN1 shows BG0
        // even through the holes in the OBJ window. Outside hides everything.
        Put16(io, 0x40, 0x0507);
        Put16(io, 0x42, 0x060C);
        Put16(io, 0x44, 0x0009);
        Put16(io, 0x46, 0x0008);
        Put16(io, 0x48, 0x0100);
        Put16(io, 0x4A, 0x0100);
        for (int y = 0; y < GPU_LINES; y++) {
            // Change the BG mosaic width in the middle of its vertical block.
            Put16(io, 0x4C, (uint16_t)(y < 5 ? 0x2224 : 0x2223));
            SnapLine(y, io, sPalette);
        }
        Gpu_SnapshotEnd(sVram, sPalette, sOam);
        static GpuPlan plan;
        CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan) && plan.bandCount == 2);
        std::vector<uint32_t> px;
        int width = 0;
        if (!gpu::Draw(r, 240, 0, *Gpu_Snapshot(), plan, false, nullptr) ||
            !gpu::ReadBack(r, &px, &width) || width != 240) {
            printf("FAIL mosaic/window variant %d: %s\n", variant, SDL_GetError());
            sFailures++;
            continue;
        }
        int bad = 0;
        for (int y = 0; y < GPU_LINES; y++) {
            for (int x = 0; x < width; x++) {
                const int bx = x - x % 3 - 2, by = y - y % 3 - 2;
                const int tx = (affine ? 8 : 7) - bx;
                const bool obj = x < 10 && y < 10 && bx >= 0 && by >= 0 && tx < 8 && ((tx ^ by) & 1);
                const bool win0 = y < 9 && x >= 5 && x < 7, win1 = y < 8 && x >= 6 && x < 12;
                const int mh = y < 5 ? 5 : 4;
                const int color = obj && !window ? 3 : (!window || (!win0 && (win1 || obj)))
                                      ? bgIndex((x - x % mh + 254) & 7, (y - y % 3 + 7) & 7) : 0;
                if (px[(size_t)y * width + x] != Gpu_Rgb555ToAbgr(colors[color]) && bad++ == 0)
                    printf("  mosaic/window variant %d: first difference at %d,%d\n", variant, x, y);
            }
        }
        CHECK(bad == 0);
    }
}

int main()
{
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        printf("SDL_Init failed: %s\n", SDL_GetError());
        return 2;
    }
    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, 64, 64, 32, SDL_PIXELFORMAT_ABGR8888);
    SDL_Renderer* r = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
    if (!r) {
        printf("no software renderer: %s\n", SDL_GetError());
        return 2;
    }
    Gpu_SnapshotSetEnabled(true);
    Fill();

    // The cold frame converts the whole map once.
    CHECK(DrawAndCheck(r, 0, 0, 240, 0, "cold"));
    const Counters c0 = Now();
    CHECK(c0.converted == 64 * 32);
    CHECK(c0.uploads > 0);

    // Scrolling (including the wrap around the 512x256 map) converts and uploads nothing.
    const int scrolls[][2] = { { 1, 0 },     { 8, 3 },     { 100, 17 }, { 273, 99 }, { 300, 200 },
                               { 400, 250 }, { 511, 255 }, { 7, 255 },  { 250, 128 } };
    for (const auto& s : scrolls) {
        char name[48];
        snprintf(name, sizeof(name), "scroll %d,%d", s[0], s[1]);
        CHECK(DrawAndCheck(r, s[0], s[1], 240, 0, name));
    }
    const Counters c1 = Now();
    CHECK(c1.converted == c0.converted);
    CHECK(c1.uploads == c0.uploads);
    CHECK(c1.checks - c0.checks == 9 && c1.hits - c0.hits == 9);

    // Widescreen: the 240 pixel picture sits inside host-composed pillars.
    CHECK(DrawAndCheck(r, 20, 5, 320, 40, "wide"));
    CHECK(DrawAndCheck(r, 21, 6, 400, 80, "wider"));
    const Counters c2 = Now();
    CHECK(c2.converted == c1.converted && c2.uploads == c1.uploads);

    // An unused palette entry (colour 15 is in no tile; bank 3 index 15) converts nothing.
    Put16(sPalette, (3 * 16 + 15) * 2, 0x7FFF);
    CHECK(DrawAndCheck(r, 30, 8, 240, 0, "unused palette entry"));
    const Counters c3 = Now();
    CHECK(c3.converted == c2.converted && c3.uploads == c2.uploads);

    // A used entry converts only the cells that show it (bank 2, colour 5).
    Put16(sPalette, (2 * 16 + 5) * 2, 0x03E0);
    CHECK(DrawAndCheck(r, 30, 8, 240, 0, "used palette entry"));
    const Counters c4 = Now();
    CHECK(c4.converted > c3.converted && c4.converted - c3.converted < 64 * 32);

    // A tile edit converts the cells that show that tile.
    sVram[5 * 32 + 3] ^= 0x31;
    CHECK(DrawAndCheck(r, 30, 8, 240, 0, "tile edit"));
    const Counters c5 = Now();
    CHECK(c5.converted > c4.converted && c5.converted - c4.converted < 64 * 32);

    // Two bands showing two different maps on the same BG0: once both are
    // warm, scrolling either converts and uploads nothing (each configuration
    // keeps its own cached texture).
    CHECK(DrawAndCheck(r, 0, 0, 240, 0, "two bands, cold", 0, 0));
    CHECK(DrawAndCheck(r, 3, 1, 240, 0, "two bands, warm", 5, 2));
    const Counters c6 = Now();
    const int twoBand[][4] = { { 40, 9, 17, 30 }, { 300, 200, 250, 255 }, { 511, 255, 7, 128 } };
    for (const auto& s : twoBand) {
        char name[64];
        snprintf(name, sizeof(name), "two bands, scroll %d,%d / %d,%d", s[0], s[1], s[2], s[3]);
        CHECK(DrawAndCheck(r, s[0], s[1], 240, 0, name, s[2], s[3]));
    }
    const Counters c7 = Now();
    CHECK(c7.converted == c6.converted);
    CHECK(c7.uploads == c6.uploads);

    // A brightness fade of an opaque target BG (BG0 covers the screen) over a
    // backdrop that is not a target: the fade rectangle cannot touch a visible
    // non-target pixel, so it is drawn.
    sBldcnt = 0x0081;
    sBldy = 8;
    CHECK(DrawAndCheck(r, 13, 4, 240, 0, "fade of an opaque target BG over a non-target backdrop"));
    sBldcnt = sBldy = 0;

    // Window regions: two overlapping opaque sprites (OAM 0 at priority 2,
    // OAM 1 at priority 0) with BG0 at priority 1 between them. Inside WIN0,
    // which hides BG0, the software PPU shows OAM 0 (the lowest index wins);
    // outside it BG0 separates them. The frame must stay on the GPU.
    {
        static GpuPlan plan;
        uint8_t io[0x400] = { 0 };
        for (int i = 0; i < 32; i++) {
            sVram[0x10000 + 32 + i] = 0x11;  // OBJ tile 1: colour 1
            sVram[0x10000 + 64 + i] = 0x22;  // OBJ tile 2: colour 2
        }
        Put16(sPalette, 0x200 + 1 * 2, 0x001F);  // OBJ colour 1: red
        Put16(sPalette, 0x200 + 2 * 2, 0x7C00);  // OBJ colour 2: blue
        memset(sOam, 0, sizeof(sOam));
        for (int k = 2; k < 128; k++)
            Put16(sOam, k * 8, 0x0200);  // hidden
        // OAM 0 at (100, 60), tile 1, priority 2; OAM 1 at (104, 64), tile 2, priority 0.
        Put16(sOam, 0, 60);
        Put16(sOam, 2, 100);
        Put16(sOam, 4, (uint16_t)(1 | (2 << 10)));
        Put16(sOam, 8, 64);
        Put16(sOam, 10, 104);
        Put16(sOam, 12, (uint16_t)(2 | (0 << 10)));
        for (int line = 0; line < GPU_LINES; line++) {
            Put16(io, 0, 0x3140);                                   // mode 0, BG0, OBJ 1D, OBJ, WIN0
            Put16(io, 8, (uint16_t)(0x4000 | (8 << 8) | 1));        // BG0 priority 1
            Put16(io, 0x40, (uint16_t)((96 << 8) | 120));           // WIN0 x 96..120
            Put16(io, 0x44, (uint16_t)((56 << 8) | 80));            // WIN0 y 56..80
            Put16(io, 0x48, 0x0010);                                // inside WIN0: OBJ only
            Put16(io, 0x4A, 0x003F);                                // outside: everything
            SnapLine(line, io, sPalette);
        }
        Gpu_SnapshotEnd(sVram, sPalette, sOam);
        CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
        const bool drawn = gpu::Draw(r, 240, 0, *Gpu_Snapshot(), plan, false, nullptr);
        CHECK(drawn);
        std::vector<uint32_t> px;
        int w = 0;
        if (drawn && gpu::ReadBack(r, &px, &w) && w == 240) {
            const uint32_t red = Gpu_Rgb555ToAbgr(0x001F), blue = Gpu_Rgb555ToAbgr(0x7C00);
            CHECK(px[(size_t)66 * 240 + 106] == red);   // overlap inside WIN0: OAM 0 on top
            CHECK(px[(size_t)70 * 240 + 110] == blue);  // OAM 1 alone
            CHECK(px[(size_t)61 * 240 + 101] == red);   // OAM 0 alone, BG0 hidden
        }
        gpu::Publish();
    }

    // Cache pinning: nine bands in one frame, each with its own transparent BG0
    // map over its own opaque BG1 map (18 configurations for 8 cache slots).
    // Preparing a later layer must not recycle one the same region still needs:
    // every pixel is the opaque BG1 colour.
    {
        static GpuPlan plan;
        uint8_t io[0x400] = { 0 };
        memset(sVram, 0, sizeof(sVram));
        memset(sOam, 0, sizeof(sOam));
        for (int k = 0; k < 128; k++)
            Put16(sOam, k * 8, 0x0200);
        for (int i = 0; i < 32; i++)
            sVram[0xC000 + 32 + i] = 0x11;  // char base 3: tile 1 is colour 1, tile 0 transparent
        for (int b = 0; b < 9; b++)
            for (int c = 0; c < 32 * 32; c++)
                Put16(sVram, b * 0x800 + c * 2, 1);  // BG1 maps (blocks 0..8): tile 1
        memset(sPalette, 0, sizeof(sPalette));
        Put16(sPalette, 2, 0x001F);  // BG colour 1: red
        Put16(sPalette, 0, 0x2345);
        for (int line = 0; line < GPU_LINES; line++) {
            const int band = line / 18;
            Put16(io, 0, 0x0300);                                            // mode 0, BG0 + BG1
            Put16(io, 8, (uint16_t)(((10 + band) << 8) | 0x0C));             // BG0: block 10+band, char base 3
            Put16(io, 10, (uint16_t)((band << 8) | 0x0C | 1));               // BG1: block band, priority 1
            SnapLine(line, io, sPalette);
        }
        Gpu_SnapshotEnd(sVram, sPalette, sOam);
        CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan) && plan.bandCount == 9);
        const bool drawn = gpu::Draw(r, 240, 0, *Gpu_Snapshot(), plan, false, nullptr);
        CHECK(drawn);
        std::vector<uint32_t> px;
        int w = 0;
        if (drawn && gpu::ReadBack(r, &px, &w) && w == 240) {
            const uint32_t red = Gpu_Rgb555ToAbgr(0x001F);
            int bad = 0;
            for (int y = 0; y < GPU_LINES; y++)
                for (int x = 0; x < 240; x++)
                    bad += px[(size_t)y * 240 + x] != red;
            if (bad)
                printf("  cache pinning: %d pixels are not the opaque BG1 colour\n", bad);
            CHECK(bad == 0);
        }
        gpu::Publish();
    }

    CheckLayerTextureState(r);
    CheckTintAndTextureState(r);
    CheckExactEffects(r);
    CheckMidFrame(r);
    CheckBg2ScrollBatch(r, false);
    gpu::Shutdown();
    SDL_DestroyRenderer(r);
    SDL_FreeSurface(surface);

    // Transformed quads need sub-pixel sampling that SDL's software renderer does
    // not have (it rasterizes triangles on whole pixels and texels): use the
    // platform's accelerated renderer on a hidden window when there is one.
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    SDL_setenv("SDL_VIDEODRIVER", "windows", 1);
    SDL_Window* window = nullptr;
    SDL_Renderer* hw = nullptr;
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) == 0) {
        window = SDL_CreateWindow("gpu_render_test", 0, 0, 64, 64, SDL_WINDOW_HIDDEN);
#ifdef _WIN32
        SDL_SetHintWithPriority(SDL_HINT_RENDER_DRIVER, "direct3d11", SDL_HINT_OVERRIDE);
#endif
        hw = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED) : nullptr;
    }
    SDL_Surface* surface2 = nullptr;
    if (!hw) {
        printf("no accelerated renderer (%s): affine sampling is checked loosely on the software renderer\n",
               SDL_GetError());
        SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
        SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_InitSubSystem(SDL_INIT_VIDEO);
        surface2 = SDL_CreateRGBSurfaceWithFormat(0, 64, 64, 32, SDL_PIXELFORMAT_ABGR8888);
        hw = surface2 ? SDL_CreateSoftwareRenderer(surface2) : nullptr;
        sPrecise = false;
    }
    if (!hw) {
        printf("FAIL: no renderer for the affine tests\n");
        return 1;
    }
    SDL_RendererInfo info;
    SDL_GetRendererInfo(hw, &info);
    printf("affine tests on the %s renderer\n", info.name);
    Gpu_SnapshotSetEnabled(true);
    if (sPrecise) {
        printf("colour-effect tests on the %s renderer\n", info.name);
        CheckExactEffects(hw);
        CheckBg2ScrollBatch(hw, true);
    }
    CheckMosaicAndObjWindow(hw);
    CheckAffineBg(hw);
    CheckAffineSprites(hw);
    gpu::Shutdown();
    SDL_DestroyRenderer(hw);
    if (window)
        SDL_DestroyWindow(window);
    if (surface2)
        SDL_FreeSurface(surface2);
    SDL_Quit();
    printf(sFailures ? "FAILED (%d)\n" : "OK\n", sFailures);
    return sFailures ? 1 : 0;
}
