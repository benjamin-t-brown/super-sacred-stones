// SPDX-License-Identifier: GPL-3.0-or-later
// GPU renderer drawing test (no ROM needed): runs the real text-BG path of
// port/gpu/gpu_render.cpp on SDL's software renderer and checks it against an
// independent per-pixel reference, and checks the layer cache counters: a
// scrolling BG-only map (with wrap-around) converts and uploads nothing once
// warm, an unused palette entry converts nothing, a used one does.
// Built as fe8_gpu_render_test in the sdl2w harness build.
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>

#include <stdio.h>
#include <string.h>

#include <vector>

#include "gpu_render.h"

static int sFailures;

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

void Put16(uint8_t* p, int offset, uint16_t v)
{
    p[offset] = (uint8_t)v;
    p[offset + 1] = (uint8_t)(v >> 8);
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
    Gpu_SnapshotBegin();
    for (int line = 0; line < GPU_LINES; line++) {
        const bool lower = splitH >= 0 && line >= 80;
        Put16(io, 0, 0x0100);  // mode 0, BG0
        // 64x32, screen base 8 (or 32x32, screen base 12), char base 0, 4bpp, priority 0
        Put16(io, 8, lower ? (uint16_t)(12 << 8) : (uint16_t)(0x4000 | (8 << 8)));
        Put16(io, 0x10, (uint16_t)(lower ? splitH : hofs));
        Put16(io, 0x12, (uint16_t)(lower ? splitV : vofs));
        Gpu_SnapshotLine(line, io, sPalette);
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
// pillars hold a CPU-composed base picture.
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
    if (width != 240 && !gpu::UploadSoftware(r, width, base.data())) {
        printf("FAIL %s: upload: %s\n", what, SDL_GetError());
        sFailures++;
        return false;
    }
    if (!gpu::Draw(r, width, origin, *Gpu_Snapshot(), plan, false)) {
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
            const uint32_t want =
                inside ? Expected(x - origin, y, hofs, vofs, splitH, splitV) : base[(size_t)y * width + x];
            if (px[(size_t)y * width + x] != want && bad++ == 0)
                printf("  %s: first difference at %d,%d: gpu %08X want %08X\n", what, x, y,
                       px[(size_t)y * width + x], want);
        }
    if (bad)
        printf("FAIL %s: %d pixels differ\n", what, bad);
    sFailures += bad != 0;
    return bad == 0;
}

}  // namespace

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
        Gpu_SnapshotBegin();
        for (int line = 0; line < GPU_LINES; line++) {
            Put16(io, 0, 0x3140);                                   // mode 0, BG0, OBJ 1D, OBJ, WIN0
            Put16(io, 8, (uint16_t)(0x4000 | (8 << 8) | 1));        // BG0 priority 1
            Put16(io, 0x40, (uint16_t)((96 << 8) | 120));           // WIN0 x 96..120
            Put16(io, 0x44, (uint16_t)((56 << 8) | 80));            // WIN0 y 56..80
            Put16(io, 0x48, 0x0010);                                // inside WIN0: OBJ only
            Put16(io, 0x4A, 0x003F);                                // outside: everything
            Gpu_SnapshotLine(line, io, sPalette);
        }
        Gpu_SnapshotEnd(sVram, sPalette, sOam);
        CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
        const bool drawn = gpu::Draw(r, 240, 0, *Gpu_Snapshot(), plan, false);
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

    gpu::Shutdown();
    SDL_DestroyRenderer(r);
    SDL_FreeSurface(surface);
    SDL_Quit();
    printf(sFailures ? "FAILED (%d)\n" : "OK\n", sFailures);
    return sFailures ? 1 : 0;
}
