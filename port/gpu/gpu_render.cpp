// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — GPU renderer: drawing on the SDL2 renderer.
// See gpu_render.h and docs/DESIGN-SDL2W-PORT.md section 4.
#include "gpu_render.h"

#include <string.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>
#ifdef FE8_VITA
#include <arm_neon.h>
#endif

namespace gpu {

namespace {

// ---- text BG layers -------------------------------------------------------
// Each text BG whole tile map (256 or 512 pixels square) is converted to an
// ABGR texture (palette lookup at conversion, colour 0 transparent). A cell
// (map entry) is converted again only when its entry, the tile bytes it shows
// or its palette bank change (compared by hash each frame); only the changed
// rows of the texture are uploaded. Scrolling is a source rectangle change.

constexpr int kMaxTiles = 128;  // map cells per side (affine BG2 maps reach 1024 pixels)
constexpr int kScreenWidth = 240;

#ifdef FE8_GPU_RENDER_TEST
int sTextureStateCountdown = -1;

bool RejectTextureState()
{
    return sTextureStateCountdown >= 0 && sTextureStateCountdown-- == 0;
}
#endif

bool SetTextureBlend(SDL_Texture* tex, SDL_BlendMode mode)
{
#ifdef FE8_GPU_RENDER_TEST
    if (RejectTextureState())
        return false;
#endif
    return SDL_SetTextureBlendMode(tex, mode) == 0;
}

bool SetTextureAlpha(SDL_Texture* tex, Uint8 alpha)
{
#ifdef FE8_GPU_RENDER_TEST
    if (RejectTextureState())
        return false;
#endif
    return SDL_SetTextureAlphaMod(tex, alpha) == 0;
}

void DiscardTexture(SDL_Texture*& tex)
{
    SDL_DestroyTexture(tex);
    tex = nullptr;
}

struct BgCfg {
    int charBase, screenBase, wTiles, hTiles;
    bool bpp8;
    bool affine = false;  // BG2 of GBA mode 1/2: one byte per map cell, 8bpp, no flips or palette banks
    bool wrap = false;    // affine only: area overflow wraps (the texture border repeats the opposite edge)
    bool operator==(const BgCfg& o) const
    {
        return charBase == o.charBase && screenBase == o.screenBase && wTiles == o.wTiles && hTiles == o.hTiles &&
               bpp8 == o.bpp8 && affine == o.affine && wrap == o.wrap;
    }
};

struct Cell {
    uint16_t entry;
    bool ok;
    uint64_t tile, pal;
    bool full = false;  // every pixel of the cell is opaque (colour index not 0)
};

struct Layer {
    SDL_Texture* tex = nullptr;
    BgCfg cfg = {};
    bool cfgValid = false;
    uint64_t frame = 0;    // last frame this layer was checked in (with cfg)
    uint64_t lastUse = 0;  // for eviction
    uint64_t pinned = 0;   // region number that still draws this layer: not evictable
    int border = 0;        // texels around the map (affine BG2: one, so quads can overlap at a seam)
    bool dirty = false;
    bool borderDirty = false;
    int dirtyX0 = 0, dirtyY0 = 0, dirtyX1 = 0, dirtyY1 = 0;
    bool lastPalValid = false;
    uint8_t lastPal[512] = {};
    uint32_t lastVramGen = 0;
    uint32_t lastPalGen = 0;
#ifdef FE8_VITA
    // Text maps have at most 64 tiles per row. Keep uploads pending until
    // the corresponding tiles enter the GPU viewport.
    uint64_t pendingText[kMaxTiles] = {};
#endif
    std::vector<uint32_t> pix;
    std::vector<Cell> cells;
};

uint8_t sPrevBgVram[0x10000];
uint8_t sPrevBgPal[512];
bool sPrevBgValid = false;
uint32_t sBgVramGen = 1;
uint32_t sBgPalGen = 1;

// Layer textures are cached per configuration (tile and map base, size,
// colour depth), not per BG number: two bands that show different maps on the
// same BG (or one map on two BGs) each keep their texture across frames.
constexpr int kLayerSlots = 8;
Layer sLayer[kLayerSlots];
uint64_t sFrameNo;
uint64_t sRegionNo; // changes per drawn region; layers prepared for it are pinned
uint32_t sBgLut[256];  // BG palette as ABGR, this frame
uint32_t sBgLut4[256]; // transparent entry zero in each 4bpp bank

uint16_t Io16(const GpuBand& band, int offset)
{
    return (uint16_t)(band.regs.io[offset] | (band.regs.io[offset + 1] << 8));
}

BgCfg CfgOf(const GpuBand& band, int bg)
{
    const uint16_t cnt = Io16(band, 8 + bg * 2);
    const int size = cnt >> 14;
    return { ((cnt >> 2) & 3) * 0x4000, ((cnt >> 8) & 0x1F) * 0x800, (size & 1) ? 64 : 32, (size & 2) ? 64 : 32,
             (cnt & 0x80) != 0 };
}

// The affine BG2's map: a square of 128..1024 pixels, 8bpp tiles, byte entries.
BgCfg AffineCfgOf(const GpuBand& band)
{
    const uint16_t cnt = Io16(band, 0x0C);
    const int tiles = 16 << (cnt >> 14);
    return { ((cnt >> 2) & 3) * 0x4000, ((cnt >> 8) & 0x1F) * 0x800, tiles, tiles, true, true, (cnt & 0x2000) != 0 };
}

uint64_t Fnv(uint64_t h, const uint8_t* p, size_t n)
{
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x100000001B3ull;
    }
    for (; i < n; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

// Bytes of the VRAM snapshot at [addr, addr + n), zero outside it (the software
// PPU reads nothing outside VRAM either).
void VramBytes(const GpuSnapshot& snap, uint32_t addr, uint8_t* out, size_t n)
{
    if (addr + n <= (uint32_t)GPU_VRAM_BYTES)
        memcpy(out, snap.vram + addr, n);
    else
        for (size_t i = 0; i < n; i++)
            out[i] = addr + i < (uint32_t)GPU_VRAM_BYTES ? snap.vram[addr + i] : 0;
}

void ConvertCell(Layer& l, const GpuSnapshot& snap, int cx, int cy, uint16_t entry)
{
    const int width = l.cfg.wTiles * 8 + 2 * l.border;
    const bool hflip = (entry & 0x400) != 0, vflip = (entry & 0x800) != 0;
    const uint32_t tile = entry & 0x3FF;
    const uint32_t bank = l.cfg.bpp8 ? 0u : (uint32_t)(entry >> 12) * 16u;
    const uint32_t* lut = l.cfg.bpp8 ? sBgLut : sBgLut4 + bank;
    const uint32_t tileSize = l.cfg.bpp8 ? 64u : 32u;
    const uint32_t tileAddr = (uint32_t)l.cfg.charBase + tile * tileSize;
    uint32_t* dst0 = &l.pix[(size_t)(cy * 8 + l.border) * width + (size_t)cx * 8 + l.border];
    if (!l.cfg.bpp8 && tileAddr + 32u <= (uint32_t)GPU_VRAM_BYTES) {
        const uint8_t* src = snap.vram + tileAddr;
        if (!hflip) {
            for (int py = 0; py < 8; py++, dst0 += width) {
                const uint8_t* row = src + (vflip ? 7 - py : py) * 4;
                for (int i = 0; i < 4; i++) {
                    const uint8_t b = row[i];
                    dst0[i * 2] = lut[b & 0x0F];
                    dst0[i * 2 + 1] = lut[b >> 4];
                }
            }
        } else {
            for (int py = 0; py < 8; py++, dst0 += width) {
                const uint8_t* row = src + (vflip ? 7 - py : py) * 4;
                for (int i = 0; i < 4; i++) {
                    const uint8_t b = row[i];
                    dst0[7 - i * 2] = lut[b & 0x0F];
                    dst0[6 - i * 2] = lut[b >> 4];
                }
            }
        }
        return;
    }
    for (int py = 0; py < 8; py++) {
        const int row = vflip ? 7 - py : py;
        uint8_t ci[8];
        if (l.cfg.bpp8) {
            VramBytes(snap, tileAddr + (uint32_t)row * 8u, ci, 8);
        } else {
            uint8_t packed[4];
            VramBytes(snap, tileAddr + (uint32_t)row * 4u, packed, 4);
            for (int i = 0; i < 4; i++) {
                ci[i * 2] = packed[i] & 0x0F;
                ci[i * 2 + 1] = packed[i] >> 4;
            }
        }
        uint32_t* dst = dst0 + (size_t)py * width;
        for (int px = 0; px < 8; px++) {
            const uint8_t c = ci[hflip ? 7 - px : px];
            dst[px] = lut[c];
        }
    }
}

// The cache slot for `cfg`: the one that holds it, else an empty slot, else
// the least recently used one (never one already used in this frame while a
// colder slot exists). A reassigned slot starts over.
Layer& SlotFor(const BgCfg& cfg)
{
    Layer* victim = &sLayer[0];
    for (Layer& l : sLayer) {
        if (l.cfgValid && l.cfg == cfg)
            return l;
        if (l.pinned == sRegionNo && sRegionNo != 0)
            continue; // prepared for the region being built: keep until it is drawn
        if (victim->pinned == sRegionNo && sRegionNo != 0)
            victim = &l;
        else if (!l.cfgValid && victim->cfgValid)
            victim = &l;
        else if (l.cfgValid && victim->cfgValid && l.lastUse < victim->lastUse)
            victim = &l;
    }
    victim->cfgValid = false;
    return *victim;
}

// Brings the layer texture for `cfg` up to date with the snapshot. Returns
// null on a renderer error.
Layer* PrepareLayer(SDL_Renderer* renderer, const BgCfg& cfg, const GpuSnapshot& snap)
{
    Layer& l = SlotFor(cfg);
#ifdef FE8_VITA
    const bool reuseTexture = l.lastUse != sFrameNo && l.tex && l.cfg.wTiles == cfg.wTiles &&
                              l.cfg.hTiles == cfg.hTiles && l.cfg.affine == cfg.affine;
#endif
    l.lastUse = sFrameNo;
    l.pinned = sRegionNo;
    if (l.cfgValid && l.cfg == cfg && l.frame == sFrameNo)
        return &l;
    const int w = cfg.wTiles, h = cfg.hTiles;
    const uint32_t screenBytes = cfg.affine ? (uint32_t)(w * h) : (uint32_t)(w * h * 2);
    const uint32_t charRange = cfg.bpp8 ? 65536u : 32768u;
    if (l.tex && l.cfgValid && l.cfg == cfg && l.lastVramGen == sBgVramGen && l.lastPalGen == sBgPalGen &&
        (uint32_t)cfg.screenBase + screenBytes <= 0x10000u && (uint32_t)cfg.charBase + charRange <= 0x10000u) {
        l.frame = sFrameNo;
        Gpu_StatsBgLayer(w * h, 0, 0);
        return &l;
    }
    if (!l.tex || !l.cfgValid || l.cfg.wTiles != w || l.cfg.hTiles != h) {
        l.border = cfg.affine ? 1 : 0;
        l.cfgValid = false;
#ifdef FE8_VITA
        if (!reuseTexture)
#endif
        {
            if (l.tex)
                SDL_DestroyTexture(l.tex);
            l.tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
                                      w * 8 + 2 * l.border, h * 8 + 2 * l.border);
            if (!l.tex)
                return nullptr;
            if (!SetTextureBlend(l.tex, SDL_BLENDMODE_BLEND)) {
                DiscardTexture(l.tex);
                return nullptr;
            }
        }
        l.pix.resize((size_t)(w * 8 + 2 * l.border) * (h * 8 + 2 * l.border));
        l.cells.assign((size_t)w * h, Cell{ 0, false, 0, 0 });
        l.dirty = l.borderDirty = l.lastPalValid = false;
#ifdef FE8_VITA
        std::fill_n(l.pendingText, h, 0);
#endif
    }
    const bool palSame = l.lastPalValid && memcmp(l.lastPal, snap.palette, sizeof(l.lastPal)) == 0;
    l.cfg = cfg;
    l.cfgValid = true;
    l.frame = sFrameNo;

    // Per tile (hashed when first used in this call): the bytes and the set of
    // colour indices it uses. A cell's palette hash covers only the palette
    // entries of those indices (colour 0 is transparent), so editing an entry
    // the cell does not show converts nothing.
    struct TileInfo {
        uint64_t hash;
        uint64_t used[4];
    };
    static TileInfo tileInfo[1024];
    static uint32_t tileStamp[1024];
    static uint64_t palHash[16][1024];
    static uint32_t palStamp[16][1024];
#ifdef FE8_VITA
    // Repeated map entries share a decoded tile, including its palette and
    // flips. During a palette fade, reuse the first converted cell in this
    // layer instead of decoding all the copies of its tile.
    struct DecodedCell {
        uint32_t stamp;
        int x, y;
    };
    static DecodedCell decoded[65536];
#endif
    static uint32_t stamp;
    if (++stamp == 0) {
        memset(tileStamp, 0, sizeof(tileStamp));
        memset(palStamp, 0, sizeof(palStamp));
#ifdef FE8_VITA
        memset(decoded, 0, sizeof(decoded));
#endif
        stamp = 1;
    }
    const uint64_t seed = 0xCBF29CE484222325ull ^ (cfg.bpp8 ? 0x8Bu : 0x4Bu);
    auto fastHash = [](uint64_t h, const uint8_t* data, size_t len) -> uint64_t {
        size_t i = 0;
        for (; i + 8 <= len; i += 8) {
            uint64_t w;
            memcpy(&w, data + i, 8);
            h = (h ^ w) * 0x100000001B3ull;
        }
        for (; i < len; i++)
            h = (h ^ data[i]) * 0x100000001B3ull;
        return h;
    };

    const int blocksPerRow = w / 32;
    int rowMin[kMaxTiles], rowMax[kMaxTiles];
    int converted = 0;
    for (int cy = 0; cy < h; cy++) {
        rowMin[cy] = -1;
        rowMax[cy] = -1;
        for (int cx = 0; cx < w; cx++) {
            uint16_t entry;
            if (cfg.affine) {
                const uint32_t addr = (uint32_t)cfg.screenBase + (uint32_t)(cy * w + cx);
                entry = addr < (uint32_t)GPU_VRAM_BYTES ? snap.vram[addr] : (uint16_t)0;
            } else {
                const uint32_t addr = (uint32_t)cfg.screenBase +
                                      (uint32_t)((cx >> 5) + (cy >> 5) * blocksPerRow) * 0x800u +
                                      (uint32_t)((cy & 31) * 32 + (cx & 31)) * 2u;
                entry = addr + 1 < (uint32_t)GPU_VRAM_BYTES ? (uint16_t)(snap.vram[addr] | (snap.vram[addr + 1] << 8))
                                                            : (uint16_t)0;
            }
            const uint32_t tile = entry & 0x3FF;
            if (tileStamp[tile] != stamp) {
                tileStamp[tile] = stamp;
                uint8_t bytes[64];
                const size_t n = cfg.bpp8 ? 64 : 32;
                VramBytes(snap, (uint32_t)cfg.charBase + tile * (uint32_t)n, bytes, n);
                TileInfo& t = tileInfo[tile];
                t.hash = fastHash(seed, bytes, n);
                t.used[0] = t.used[1] = t.used[2] = t.used[3] = 0;
                if (cfg.bpp8) {
                    for (size_t i = 0; i < n; i++)
                        t.used[bytes[i] >> 6] |= 1ull << (bytes[i] & 63);
                } else {
                    uint64_t u = 0;
                    for (size_t i = 0; i < n; i++) {
                        u |= 1ull << (bytes[i] & 0x0F);
                        u |= 1ull << (bytes[i] >> 4);
                    }
                    t.used[0] = u;
                }
            }
            const uint32_t bank = cfg.bpp8 ? 0u : (uint32_t)(entry >> 12);
            Cell& c = l.cells[(size_t)cy * w + cx];
            if (palSame && c.ok && c.entry == entry && c.tile == tileInfo[tile].hash)
                continue;
            if (palStamp[bank][tile] != stamp) {
                palStamp[bank][tile] = stamp;
                uint64_t hval = seed;
                const uint32_t base = bank * 16;
                const int words = cfg.bpp8 ? 4 : 1;
                for (int wi = 0; wi < words; wi++) {
                    uint64_t mask = tileInfo[tile].used[wi] & (wi == 0 ? ~1ull : ~0ull);
                    while (mask) {
                        const int bit = __builtin_ctzll(mask);
                        mask &= mask - 1;
                        const uint32_t idx = (uint32_t)(wi * 64 + bit);
                        const uint8_t* p = snap.palette + (base + idx) * 2;
                        const uint64_t cv = (uint64_t)(p[0] | ((uint32_t)p[1] << 8));
                        hval = (hval ^ (cv | (idx << 16))) * 0x100000001B3ull;
                    }
                }
                palHash[bank][tile] = hval;
            }
            const uint64_t pal = palHash[bank][tile];
            if (c.ok && c.entry == entry && c.tile == tileInfo[tile].hash && c.pal == pal)
                continue;
            c = Cell{ entry, true, tileInfo[tile].hash, pal, !(tileInfo[tile].used[0] & 1) };
#ifdef FE8_VITA
            const uint16_t decodeKey = cfg.bpp8 ? entry & 0x0FFFu : entry;
            DecodedCell& cached = decoded[decodeKey];
            if (cached.stamp == stamp) {
                const int pitch = w * 8 + 2 * l.border;
                const uint32_t* src = l.pix.data() + (cached.y * 8 + l.border) * pitch + cached.x * 8 + l.border;
                uint32_t* dst = l.pix.data() + (cy * 8 + l.border) * pitch + cx * 8 + l.border;
                for (int row = 0; row < 8; row++) {
                    vst1q_u32(dst + row * pitch, vld1q_u32(src + row * pitch));
                    vst1q_u32(dst + row * pitch + 4, vld1q_u32(src + row * pitch + 4));
                }
            } else {
                ConvertCell(l, snap, cx, cy, entry);
                cached = {stamp, cx, cy};
            }
#else
            ConvertCell(l, snap, cx, cy, entry);
#endif
            converted++;
#ifdef FE8_VITA
            if (!cfg.affine)
                l.pendingText[cy] |= UINT64_C(1) << cx;
            else
#endif
            {
                if (rowMin[cy] < 0)
                    rowMin[cy] = cx;
                rowMax[cy] = cx;
            }
        }
    }

    int uploads = 0;
    const int b = l.border;
    for (int cy = 0; cy < h; ) {
        if (rowMin[cy] < 0) {
            cy++;
            continue;
        }
        int endCy = cy + 1;
        int minX = rowMin[cy], maxX = rowMax[cy];
        while (endCy < h && rowMin[endCy] >= 0) {
            if (rowMin[endCy] < minX) minX = rowMin[endCy];
            if (rowMax[endCy] > maxX) maxX = rowMax[endCy];
            endCy++;
        }
        if (!l.dirty) {
            l.dirty = true;
            l.dirtyX0 = minX;
            l.dirtyY0 = cy;
            l.dirtyX1 = maxX;
            l.dirtyY1 = endCy - 1;
        } else {
            if (minX < l.dirtyX0) l.dirtyX0 = minX;
            if (cy < l.dirtyY0) l.dirtyY0 = cy;
            if (maxX > l.dirtyX1) l.dirtyX1 = maxX;
            if (endCy - 1 > l.dirtyY1) l.dirtyY1 = endCy - 1;
        }
        cy = endCy;
    }
    if (l.border && converted > 0) {
        // The border repeats the opposite edge of the map (overflow wraps) or is transparent.
        const int S = w * 8, stride = S + 2;
        const auto at = [&](int x, int y) -> uint32_t& { return l.pix[(size_t)(y + 1) * stride + (size_t)(x + 1)]; };
        for (int x = -1; x <= S; x++) {
            const int wx = (x + S) % S;
            at(x, -1) = cfg.wrap ? at(wx, S - 1) : 0u;
            at(x, S) = cfg.wrap ? at(wx, 0) : 0u;
        }
        for (int y = 0; y < S; y++) {
            at(-1, y) = cfg.wrap ? at(S - 1, y) : 0u;
            at(S, y) = cfg.wrap ? at(0, y) : 0u;
        }
        l.borderDirty = true;
    }
    if (!palSame) {
        memcpy(l.lastPal, snap.palette, sizeof(l.lastPal));
        l.lastPalValid = true;
    }
    l.lastVramGen = sBgVramGen;
    l.lastPalGen = sBgPalGen;
    (void)b;
    Gpu_StatsBgLayer(w * h, converted, uploads);
    return &l;
}

#ifdef FE8_VITA
uint64_t TileColumns(int first, int end)
{
    return (UINT64_MAX >> (64 - (end - first))) << first;
}

// Upload the dirty subset of a visible tile rectangle. Keep dirty tiles
// outside the upload pending, so a scroll can reveal them in a later band.
bool FlushTextCells(Layer& l, int x0, int x1, int y0, int y1)
{
    const uint64_t wanted = TileColumns(x0, x1);
    uint64_t columns = 0;
    int first = y1, end = y0;
    for (int y = y0; y < y1; y++) {
        const uint64_t dirty = l.pendingText[y] & wanted;
        if (dirty) {
            first = std::min(first, y);
            end = y + 1;
            columns |= dirty;
        }
    }
    if (!columns)
        return true;

    const int left = __builtin_ctzll(columns), right = 64 - __builtin_clzll(columns);
    const SDL_Rect rect = {left * 8, first * 8, (right - left) * 8, (end - first) * 8};
    const int pitch = l.cfg.wTiles * 8;
    if (SDL_UpdateTexture(l.tex, &rect, l.pix.data() + (size_t)rect.y * pitch + rect.x, pitch * 4) != 0) {
        l.cfgValid = false;
        return false;
    }
    const uint64_t uploaded = TileColumns(left, right);
    for (int y = first; y < end; y++)
        l.pendingText[y] &= ~uploaded;
    Gpu_StatsBgUploads(1);
    return true;
}

bool FlushVisibleTextLayer(Layer& l, const GpuBand& band, int bg)
{
    const int w = l.cfg.wTiles * 8, h = l.cfg.hTiles * 8;
    const int sx = Io16(band, 0x10 + bg * 4) & (w - 1);
    const int sy = (band.first + Io16(band, 0x12 + bg * 4)) & (h - 1);
    for (int y = sy, remainingRows = band.count; remainingRows > 0; y = 0) {
        const int rows = std::min(remainingRows, h - y);
        for (int x = sx, remainingCols = kScreenWidth; remainingCols > 0; x = 0) {
            const int cols = std::min(remainingCols, w - x);
            if (!FlushTextCells(l, x / 8, (x + cols + 7) / 8, y / 8, (y + rows + 7) / 8))
                return false;
            remainingCols -= cols;
        }
        remainingRows -= rows;
    }
    return true;
}
#endif

bool FlushLayer(Layer& l)
{
#ifdef FE8_VITA
    if (!l.cfg.affine)
        return FlushTextCells(l, 0, l.cfg.wTiles, 0, l.cfg.hTiles);
#endif
    if (!l.dirty && !l.borderDirty)
        return true;
    const int w = l.cfg.wTiles, b = l.border, stride = w * 8 + 2 * b;
    bool ok = true;
    int uploads = 0;
    if (l.dirty) {
        const SDL_Rect r = { l.dirtyX0 * 8 + b, l.dirtyY0 * 8 + b,
                             (l.dirtyX1 - l.dirtyX0 + 1) * 8, (l.dirtyY1 - l.dirtyY0 + 1) * 8 };
        ok = SDL_UpdateTexture(l.tex, &r, &l.pix[(size_t)(l.dirtyY0 * 8 + b) * stride + (size_t)l.dirtyX0 * 8 + b],
                               stride * 4) == 0;
        uploads++;
        l.dirty = false;
    }
    if (ok && l.borderDirty) {
        const int S = w * 8;
        const SDL_Rect top = { 0, 0, S + 2, 1 }, bottom = { 0, S + 1, S + 2, 1 }, left = { 0, 1, 1, S },
                       right = { S + 1, 1, 1, S };
        ok = SDL_UpdateTexture(l.tex, &top, &l.pix[0], stride * 4) == 0 &&
             SDL_UpdateTexture(l.tex, &bottom, &l.pix[(size_t)(S + 1) * stride], stride * 4) == 0 &&
             SDL_UpdateTexture(l.tex, &left, &l.pix[(size_t)stride], stride * 4) == 0 &&
             SDL_UpdateTexture(l.tex, &right, &l.pix[(size_t)stride + S + 1], stride * 4) == 0;
        uploads += 4;
        l.borderDirty = false;
    }
    if (uploads)
        Gpu_StatsBgUploads(uploads);
    if (!ok)
        l.cfgValid = false;
    return ok;
}

// Copies the visible part of a layer for a band: the source rectangle starts at
// (sx0, sy0) for the band's first line and wraps around the map, in up to four pieces.
bool DrawWrapped(SDL_Renderer* renderer, const Layer& l, int sx0, int sy0, const GpuBand& band, int origin)
{
    const int mapW = l.cfg.wTiles * 8, mapH = l.cfg.hTiles * 8;
    const int drawW = kScreenWidth;
    for (int y = 0, sy = sy0; y < band.count;) {
        const int rows = band.count - y < mapH - sy ? band.count - y : mapH - sy;
        for (int x = 0, sx = sx0; x < drawW;) {
            const int cols = drawW - x < mapW - sx ? drawW - x : mapW - sx;
            const SDL_Rect src = { sx + l.border, sy + l.border, cols, rows };
            const SDL_Rect dst = { origin + x, band.first + y, cols, rows };
            if (SDL_RenderCopy(renderer, l.tex, &src, &dst) != 0)
                return false;
            x += cols;
            sx = 0;
        }
        y += rows;
        sy = 0;
    }
    return true;
}

// Match the text PPU's screen-aligned mosaic blocks, including blocks split
// by a band or window edge. The renderer stretches a single cached map texel.
bool DrawTextMosaic(SDL_Renderer* renderer, const Layer& l, const GpuBand& band, int origin,
                    int scrollX, int scrollY, int mh, int mv)
{
    const int mapW = l.cfg.wTiles * 8, mapH = l.cfg.hTiles * 8;
    for (int y = band.first; y < band.first + band.count;) {
        const int sy = y - y % mv;
        const int endY = std::min(sy + mv, band.first + band.count);
        for (int x = 0; x < kScreenWidth; x += mh) {
            const SDL_Rect src = { (x + scrollX) & (mapW - 1), (sy + scrollY) & (mapH - 1), 1, 1 };
            const SDL_Rect dst = { origin + x, y, std::min(mh, kScreenWidth - x), endY - y };
            if (SDL_RenderCopy(renderer, l.tex, &src, &dst) != 0)
                return false;
        }
        y = endY;
    }
    return true;
}

bool DrawLayer(SDL_Renderer* renderer, const Layer& l, int bg, const GpuBand& band, int origin)
{
    const int mapW = l.cfg.wTiles * 8, mapH = l.cfg.hTiles * 8;
    const uint16_t mosaic = Io16(band, 0x4C);
    if ((Io16(band, 8 + bg * 2) & 0x40) && (mosaic & 0xFF))
        return DrawTextMosaic(renderer, l, band, origin, Io16(band, 0x10 + bg * 4),
                              Io16(band, 0x12 + bg * 4), (mosaic & 15) + 1, ((mosaic >> 4) & 15) + 1);
    return DrawWrapped(renderer, l, Io16(band, 0x10 + bg * 4) & (mapW - 1),
                       (band.first + (Io16(band, 0x12 + bg * 4) & 0x1FF)) & (mapH - 1), band, origin);
}

// True when every pixel the band shows of this layer (a wrapped window of the
// map starting at sx0, sy0) is opaque, so nothing under the layer is ever
// visible there.
bool WrappedCovers(const Layer& l, int sx0, int sy0, int count)
{
    const int w = l.cfg.wTiles, h = l.cfg.hTiles;
    const int first = sx0 >> 3;
    const int end = ((sx0 + kScreenWidth - 1) >> 3) + 1;
    const int rows = ((sy0 + count - 1) >> 3) - (sy0 >> 3) + 1;
    for (int row = 0, y = sy0 >> 3; row < rows; row++, y = (y + 1) & (h - 1)) {
        const Cell* cells = l.cells.data() + (size_t)y * w;
        for (int x = first; x < std::min(end, w); x++)
            if (!cells[x].full)
                return false;
        for (int x = 0; x < end - w; x++)
            if (!cells[x].full)
                return false;
    }
    return true;
}

bool LayerCovers(const Layer& l, int bg, const GpuBand& band)
{
    const int mapW = l.cfg.wTiles * 8, mapH = l.cfg.hTiles * 8;
    return WrappedCovers(l, Io16(band, 0x10 + bg * 4) & (mapW - 1),
                         (band.first + (Io16(band, 0x12 + bg * 4) & 0x1FF)) & (mapH - 1), band.count);
}

// ---- affine maps (BG2 of modes 1/2, affine sprites) ----------------------------
// The PPU samples texel floor(F(x, y)) for the pixel whose top-left corner is
// (x, y), F affine in the pixel coordinates:
//   u = pa/256 * X + pb/256 * Y + cu,  v = pc/256 * X + pd/256 * Y + cv.
// A renderer samples at the pixel centre, so the texture coordinate assigned at a
// screen point s is F(s - 0.5) + kBias. F is a multiple of 1/256 texel at a
// pixel, and samplers quantize coordinates to 1/256 texel (truncating or
// rounding), so a quarter step of bias lands every sample safely inside its
// texel. A quad is the whole texture (one wrapped copy of a map, or the sprite's
// texture) transformed by the inverse, with a border of one texel (a sprite:
// transparent; a map: the opposite edge when overflow wraps, so adjacent copies
// overlap and no seam shows, else transparent); the caller clips it to the band
// and bounds. The vertices sit on a 1/64 pixel grid and carry the texture
// coordinate F gives for their position, so the rasterizer's own snapping
// changes nothing.

struct Affine {
    double pa, pb, pc, pd, cu, cv;
};

constexpr double kBias = 1.0 / 1024;
constexpr int kMaxCopies = 64;  // wrapped copies of one map per band
constexpr double kMaxCoord = 16000;  // quad vertices further out than this are left to the software PPU

bool AffineInvertible(const Affine& a)
{
    return a.pa * a.pd - a.pb * a.pc != 0.0;
}

// The matrix entries beyond which a quad's one-texel border is no longer a safe margin
// for the rasterizer's sub-pixel snapping: such maps are drawn texel by texel.
bool AffineTooSteep(const Affine& a)
{
    if (std::max(std::max(std::fabs(a.pa), std::fabs(a.pb)), std::max(std::fabs(a.pc), std::fabs(a.pd))) > 16.0)
        return true;
    // A near-singular matrix (a huge or ill-conditioned inverse) loses the rasterizer's interpolation
    // precision across its enormous quad: the singular values bound that.
    const double f2 = a.pa * a.pa + a.pb * a.pb + a.pc * a.pc + a.pd * a.pd, det = std::fabs(a.pa * a.pd - a.pb * a.pc);
    const double root = std::sqrt(std::max(0.0, f2 * f2 - 4 * det * det));
    const double smax = std::sqrt((f2 + root) / 2), smin = smax > 0 ? det / smax : 0;
    return smin < 0.125 || smax > 8 * smin;
}

// The four vertices of copy (copyI, copyJ) of the texture; the screen position of (X, Y) is
// (ox + X, oy + Y). The texture holds texW x texH texels of the map or sprite plus `pad`
// transparent (a map that wraps: the opposite edge) texels all around. `inset` pulls the
// quad edges that far into the padding: a sprite's quad starts half a texel into it; a
// map's (inset = pad) is the texture proper, and its copies meet exactly on their shared edges (identical vertices, so each pixel is drawn, and
// blended, once). SDL_RenderGeometry ignores the texture's alpha modulation (checked on
// the Direct3D 11, OpenGL and software renderers), so the vertices carry `alpha`.
// Returns false when a vertex lies beyond kMaxCoord.
bool QuadVerts(const Affine& a, int texW, int texH, int pad, double inset, double ox, double oy, int copyI, int copyJ,
               Uint8 alpha, SDL_Vertex v[4])
{
    const double det = a.pa * a.pd - a.pb * a.pc;
    const double u0 = (double)copyI * texW, v0 = (double)copyJ * texH;
    for (int k = 0; k < 4; k++) {
        const double cu = u0 + ((k & 1) ? texW + pad - inset : -pad + inset),
                     cv = v0 + ((k & 2) ? texH + pad - inset : -pad + inset);
        const double du = cu - kBias - a.cu, dv = cv - kBias - a.cv;
        const double X = (a.pd * du - a.pb * dv) / det + 0.5, Y = (a.pa * dv - a.pc * du) / det + 0.5;
        // The rasterizer snaps vertices to a sub-pixel grid and interpolates from the snapped
        // positions. Put the vertices on a coarser grid first and derive their texture
        // coordinates from the positions actually used: the interpolated coordinate at a pixel
        // centre is then exactly F(centre - 0.5) + bias, whatever the rasterizer does.
        if (!(std::fabs(X) < kMaxCoord && std::fabs(Y) < kMaxCoord))
            return false;
        const double sx = std::round((ox + X) * 64.0) / 64.0, sy = std::round((oy + Y) * 64.0) / 64.0;
        const double rx = sx - ox - 0.5, ry = sy - oy - 0.5;
        const double tu = a.pa * rx + a.pb * ry + a.cu + kBias - u0 + pad;
        const double tv = a.pc * rx + a.pd * ry + a.cv + kBias - v0 + pad;
        v[k].position = SDL_FPoint{ (float)sx, (float)sy };
        v[k].color = SDL_Color{ 255, 255, 255, alpha };
        v[k].tex_coord = SDL_FPoint{ std::min(1.0f, std::max(0.0f, (float)(tu / (texW + 2 * pad)))),
                                     std::min(1.0f, std::max(0.0f, (float)(tv / (texH + 2 * pad)))) };
    }
    return true;
}

bool DrawQuadVerts(SDL_Renderer* renderer, SDL_Texture* tex, SDL_Vertex v[4])
{
    static const int idx[6] = { 0, 1, 2, 2, 1, 3 };
    return SDL_RenderGeometry(renderer, tex, v, 4, idx, 6) == 0;  // Vita phase: SDL_RenderGeometry (affine quads)
}

Uint8 TextureAlpha(SDL_Texture* tex)
{
    Uint8 alpha = 255;
    SDL_GetTextureAlphaMod(tex, &alpha);
    return alpha;
}

// The title and ending wobble BG2 with a horizontal scroll update per line.
// If that is the only raster change, the other layers share one draw order.
bool CanBatchBg2Scroll(SDL_Renderer* renderer, const GpuPlan& plan)
{
    if (plan.bandCount < 2)
        return false;
    constexpr int scroll = 0x18;
    const GpuBand& first = plan.band[0];
    const uint16_t dispcnt = Io16(first, 0);
    if ((dispcnt & 0xE087) || !(dispcnt & 0x0400) ||
        ((Io16(first, 0x0C) & 0x40) && (Io16(first, 0x4C) & 0xFF)))
        return false;
    // The software renderer rounds geometry texture coordinates differently
    // from its copy path, which changes texels in narrow wrapped strips.
    SDL_RendererInfo info{};
    if (SDL_GetRendererInfo(renderer, &info) != 0 || !(info.flags & SDL_RENDERER_ACCELERATED))
        return false;
    return std::all_of(plan.band + 1, plan.band + plan.bandCount, [&](const GpuBand& band) {
        return first.regs.backdrop == band.regs.backdrop &&
               memcmp(first.regs.io, band.regs.io, scroll) == 0 &&
               memcmp(first.regs.io + scroll + 2, band.regs.io + scroll + 2, GPU_IO_BYTES - scroll - 2) == 0;
    });
}

bool DrawBg2ScrollBands(SDL_Renderer* renderer, const Layer& layer, const GpuPlan& plan, int origin)
{
    // The source can wrap once on either axis within each band.
    static SDL_Vertex vertices[GPU_MAX_BANDS * 4 * 4];
    static int indices[GPU_MAX_BANDS * 4 * 6];
    int nverts = 0, nindices = 0;
    const int w = layer.cfg.wTiles * 8, h = layer.cfg.hTiles * 8;
    const SDL_Color color{255, 255, 255, TextureAlpha(layer.tex)};
    for (int i = 0; i < plan.bandCount; i++) {
        const GpuBand& band = plan.band[i];
        const int sx0 = Io16(band, 0x18) & (w - 1);
        const int sy0 = (band.first + Io16(band, 0x1A)) & (h - 1);
        for (int y = 0, sy = sy0; y < band.count; sy = 0) {
            const int rows = std::min(band.count - y, h - sy);
            for (int x = 0, sx = sx0; x < kScreenWidth; sx = 0) {
                const int cols = std::min(kScreenWidth - x, w - sx);
                const float left = (float)(origin + x), top = (float)(band.first + y);
                const float u0 = (float)sx / w, v0 = (float)sy / h;
                const float u1 = (float)(sx + cols) / w, v1 = (float)(sy + rows) / h;
                vertices[nverts + 0] = {{left, top}, color, {u0, v0}};
                vertices[nverts + 1] = {{left + cols, top}, color, {u1, v0}};
                vertices[nverts + 2] = {{left, top + rows}, color, {u0, v1}};
                vertices[nverts + 3] = {{left + cols, top + rows}, color, {u1, v1}};
                for (int j : {0, 1, 2, 2, 1, 3})
                    indices[nindices++] = nverts + j;
                nverts += 4;
                x += cols;
            }
            y += rows;
        }
    }
    return SDL_RenderGeometry(renderer, layer.tex, vertices, nverts, indices, nindices) == 0;
}

// Draws one texel per run of equal source texels: the exact (slow) path for the matrices
// a quad cannot draw: singular, very steep or reaching beyond the vertex range. `texelAt`
// returns false for a pixel that shows nothing, else its texel in the texture.
template <class F>
bool DrawTexels(SDL_Renderer* renderer, SDL_Texture* tex, int x0, int x1, int y0, int y1, int ox, int oy, F texelAt)
{
    for (int y = y0; y < y1; y++) {
        int runX = 0, runTx = 0, runTy = 0, runLen = 0;
        for (int x = x0; x <= x1; x++) {
            int tx = 0, ty = 0;
            const bool has = x < x1 && texelAt(x, y, &tx, &ty);
            if (runLen && has && tx == runTx && ty == runTy) {
                runLen++;
                continue;
            }
            if (runLen) {
                const SDL_Rect src = { runTx, runTy, 1, 1 }, dst = { ox + runX, oy + y, runLen, 1 };
                if (SDL_RenderCopy(renderer, tex, &src, &dst) != 0)
                    return false;
                runLen = 0;
            }
            if (has) {
                runX = x;
                runTx = tx;
                runTy = ty;
                runLen = 1;
            }
        }
    }
    return true;
}

// The affine BG2 of a band, from the plan's per-line reference points.
struct AffineBg {
    int pa, pb, pc, pd, size;
    int32_t refX, refY;
    bool wrap;
    bool translation() const { return pa == 256 && pb == 0 && pc == 0 && pd == 256; }
};

AffineBg AffineBgOf(const GpuBand& band, const GpuPlan& plan)
{
    const uint16_t cnt = Io16(band, 0x0C);
    return { (int16_t)Io16(band, 0x20), (int16_t)Io16(band, 0x22), (int16_t)Io16(band, 0x24),
             (int16_t)Io16(band, 0x26), 128 << (cnt >> 14), plan.bg2RefX[band.first], plan.bg2RefY[band.first],
             (cnt & 0x2000) != 0 };
}

// A pure translation (the usual case) is a source-rectangle copy, as for text BGs.
bool AffineCovers(const Layer& l, const GpuBand& band, const GpuPlan& plan)
{
    const AffineBg a = AffineBgOf(band, plan);
    if (!a.translation())
        return false;
    const int tx = a.refX >> 8, ty = a.refY >> 8;
    if (a.wrap)
        return WrappedCovers(l, tx & (a.size - 1), ty & (a.size - 1), band.count);
    // The sampled source rectangle must lie inside the map (DrawAffineBg clips what lies outside).
    return tx >= 0 && ty >= 0 && tx + kScreenWidth <= a.size && ty + band.count <= a.size &&
           WrappedCovers(l, tx, ty, band.count);
}

// Returns false on a renderer error. Quads draw the usual matrices; a singular or
// very steep one, a band that reaches more than kMaxCopies wrapped copies of the map
// or vertices beyond kMaxCoord are drawn texel by texel (exact, slower).
bool DrawAffineBg(SDL_Renderer* renderer, const Layer& l, const GpuBand& band, const GpuPlan& plan, int origin)
{
    const AffineBg a = AffineBgOf(band, plan);
    const int S = a.size;
    if (a.translation()) {
        const int tx = a.refX >> 8, ty = a.refY >> 8;
        if (a.wrap)
            return DrawWrapped(renderer, l, tx & (S - 1), ty & (S - 1), band, origin);
        const int xa = std::max(0, -tx), xb = std::min(kScreenWidth, S - tx);
        const int ya = std::max(0, -ty), yb = std::min(band.count, S - ty);
        if (xa >= xb || ya >= yb)
            return true;
        const SDL_Rect src = { tx + xa + l.border, ty + ya + l.border, xb - xa, yb - ya };
        const SDL_Rect dst = { origin + xa, band.first + ya, xb - xa, yb - ya };
        return SDL_RenderCopy(renderer, l.tex, &src, &dst) == 0;
    }
    const Affine f = { a.pa / 256.0, a.pb / 256.0, a.pc / 256.0, a.pd / 256.0, a.refX / 256.0, a.refY / 256.0 };
    int i0 = 0, i1 = 0, j0 = 0, j1 = 0;
    bool quads = AffineInvertible(f) && !AffineTooSteep(f);
    if (quads && a.wrap) {
        // The copies the band's corners can reach.
        double umin = 1e18, umax = -1e18, vmin = 1e18, vmax = -1e18;
        for (int k = 0; k < 4; k++) {
            const double X = (k & 1) ? kScreenWidth : 0, Y = (k & 2) ? band.count : 0;
            const double u = f.pa * X + f.pb * Y + f.cu, v = f.pc * X + f.pd * Y + f.cv;
            umin = std::min(umin, u);
            umax = std::max(umax, u);
            vmin = std::min(vmin, v);
            vmax = std::max(vmax, v);
        }
        i0 = (int)std::floor((umin - 1) / S);
        i1 = (int)std::floor((umax + 1) / S);
        j0 = (int)std::floor((vmin - 1) / S);
        j1 = (int)std::floor((vmax + 1) / S);
        quads = (int64_t)(i1 - i0 + 1) * (j1 - j0 + 1) <= kMaxCopies;
    }
    // A wrapping map's copies meet exactly on the texture proper; a clipped map's quad reaches half a
    // texel into its transparent border (as a sprite's), so texels at a fractional edge keep their pixels.
    const double inset = a.wrap ? l.border : 0.5;
    SDL_Vertex v[4];
    if (quads)  // the extreme vertices are those of the corner copies
        for (int k = 0; k < 4 && quads; k++)
            quads = QuadVerts(f, S, S, l.border, inset, origin, band.first, (k & 1) ? i1 : i0, (k & 2) ? j1 : j0, 255, v);
    if (quads) {
        const Uint8 alpha = TextureAlpha(l.tex);
        for (int j = j0; j <= j1; j++)
            for (int i = i0; i <= i1; i++)
                if (!QuadVerts(f, S, S, l.border, inset, origin, band.first, i, j, alpha, v) ||
                    !DrawQuadVerts(renderer, l.tex, v))
                    return false;
        return true;
    }
    return DrawTexels(renderer, l.tex, 0, kScreenWidth, band.first, band.first + band.count, origin, 0,
                      [&](int x, int y, int* tx, int* ty) {
                          int sx = (int)(((int64_t)plan.bg2RefX[y] + (int64_t)a.pa * x) >> 8),
                              sy = (int)(((int64_t)plan.bg2RefY[y] + (int64_t)a.pc * x) >> 8);
                          if (a.wrap) {
                              sx &= S - 1;
                              sy &= S - 1;
                          } else if (sx < 0 || sx >= S || sy < 0 || sy >= S) {
                              return false;
                          }
                          *tx = sx + l.border;
                          *ty = sy + l.border;
                          return true;
                      });
}

// ---- regular sprites --------------------------------------------------------
// Each non-affine OAM entry becomes a texture of its size (tiles gathered in the
// 1D/2D mapping, 4bpp/8bpp, palette bank applied, colour 0 transparent), cached
// by content: size, depth, the tile bytes it shows and the palette entries it
// can show. Flips are SDL_RenderCopyEx flags; position is the destination rect.

struct SpriteTex {
    SDL_Texture* tex = nullptr;
    int w = 0, h = 0;
    int pad = 0;                  // transparent texels around the picture (affine sprites)
    std::vector<uint8_t> opaque;  // w * h, unflipped
#ifdef FE8_VITA
    std::vector<uint32_t> pix;    // w * h, unflipped ABGR8888 (for zero-target-switch exact resolve on GXM)
#endif
    uint64_t lastUse = 0;
};

std::unordered_map<uint64_t, SpriteTex> sSprites;
uint32_t sObjLut[256];      // OBJ palette as ABGR, this frame
uint32_t sObjLutTint[256];  // the same with the host's tint (a fifth of 255, 48, 40)
uint32_t sObjLutTintQ[256]; // the tinted colours cut to five bits per channel, as the PPU does before an effect

struct Obj {
    bool present = false;    // not hidden, not the prohibited shape
    bool window = false;     // mode 2 contributes only coverage
    int mosaicW = 1, mosaicH = 1, mosaicOrigin = 0;
    bool mosaic = false;
    bool semi = false;       // semi-transparent (attr0 mode 1): a forced first target
    int x = 0, y = 0, w = 0, h = 0, prio = 0;  // w, h: the bounds (doubled for a double-size sprite)
    int tw = 0, th = 0;                        // the texture (the sprite's own size)
    bool affine = false;
    int pa = 256, pb = 0, pc = 0, pd = 256;    // affine matrix (8.8 fixed point)
    bool bpp8 = false, hflip = false, vflip = false, tint = false;
    int baseTile = 0, bank = 0;
    SpriteTex* tex[4] = {};  // by DISPCNT 1D mapping flag; 2 and 3: tinted colours quantized to five bits
    bool prepared[4] = {};
};
Obj sObj[128];

constexpr uint8_t kObjWidth[3][4] = { { 8, 16, 32, 64 }, { 16, 32, 32, 64 }, { 8, 8, 16, 32 } };
constexpr uint8_t kObjHeight[3][4] = { { 8, 16, 32, 64 }, { 8, 8, 16, 32 }, { 16, 32, 32, 64 } };

void ParseOam(const GpuSnapshot& snap)
{
    for (int i = 0; i < 128; i++) {
        const uint8_t* e = snap.oam + i * 8;
        const uint16_t a0 = (uint16_t)(e[0] | (e[1] << 8)), a1 = (uint16_t)(e[2] | (e[3] << 8)),
                       a2 = (uint16_t)(e[4] | (e[5] << 8));
        Obj& o = sObj[i];
        o = Obj();
        const bool affine = (a0 & 0x100) != 0;
        const int shape = (a0 >> 14) & 3;
        if ((!affine && (a0 & 0x200)) || shape == 3)
            continue;
        o.present = true;
        o.window = ((a0 >> 10) & 3) == 2;
        o.mosaic = (a0 & 0x1000) != 0;
        o.semi = ((a0 >> 10) & 3) == 1;
        o.affine = affine;
        o.tw = o.w = kObjWidth[shape][(a1 >> 14) & 3];
        o.th = o.h = kObjHeight[shape][(a1 >> 14) & 3];
        if (affine) {
            const uint8_t* m = snap.oam + ((a1 >> 9) & 0x1F) * 32;
            o.pa = (int16_t)(m[6] | (m[7] << 8));
            o.pb = (int16_t)(m[14] | (m[15] << 8));
            o.pc = (int16_t)(m[22] | (m[23] << 8));
            o.pd = (int16_t)(m[30] | (m[31] << 8));
            if (a0 & 0x200) {
                o.w *= 2;
                o.h *= 2;
            }
        }
        o.y = a0 & 0xFF;
        if (o.y >= GPU_LINES)
            o.y -= 256;
        o.x = a1 & 0x1FF;
        if (o.x >= kScreenWidth)
            o.x -= 512;
        o.bpp8 = (a0 & 0x2000) != 0;
        o.hflip = !affine && (a1 & 0x1000);
        o.vflip = !affine && (a1 & 0x2000);
        o.tint = snap.objTint[i];
        o.baseTile = a2 & 0x3FF;
        o.bank = (a2 >> 12) & 0xF;
        o.prio = (a2 >> 10) & 3;
    }
}

SpriteTex* PrepareSprite(SDL_Renderer* renderer, const GpuSnapshot& snap, Obj& o, bool obj1d, bool quant = false)
{
    if (quant && !o.tint)
        return PrepareSprite(renderer, snap, o, obj1d, false);
    const int variant = (obj1d ? 1 : 0) + (quant ? 2 : 0);
    if (o.prepared[variant])
        return o.tex[variant];
    o.prepared[variant] = true;

    const int tw = o.tw / 8, th = o.th / 8;
    const size_t cellBytes = o.bpp8 ? 64 : 32;
    const size_t rowBytes = (size_t)tw * cellBytes;
    static uint8_t bytes[64 * 64];  // populated only on cache miss
    uint64_t key = 0xCBF29CE484222325ull ^
                   (uint64_t)(o.tw * 131 + o.th * 7 + (o.bpp8 ? 1 : 0) + (o.affine ? 1000003 : 0));
    const uint32_t baseAddr = 0x10000u + (uint32_t)(uint16_t)o.baseTile * 32u;
    const size_t totalBytes = (size_t)th * rowBytes;
    if (obj1d && baseAddr + totalBytes <= (uint32_t)GPU_VRAM_BYTES) {
        key = Fnv(key, snap.vram + baseAddr, totalBytes);
    } else if (!obj1d && baseAddr + (size_t)(th - 1) * 1024u + rowBytes <= (uint32_t)GPU_VRAM_BYTES) {
        for (int cy = 0; cy < th; cy++)
            key = Fnv(key, snap.vram + baseAddr + (size_t)cy * 1024u, rowBytes);
    } else {
        for (int cy = 0; cy < th; cy++) {
            for (int cx = 0; cx < tw; cx++) {
                int ti;
                if (obj1d)
                    ti = o.bpp8 ? o.baseTile + (cy * tw + cx) * 2 : o.baseTile + cy * tw + cx;
                else
                    ti = o.bpp8 ? o.baseTile + cy * 32 + cx * 2 : o.baseTile + cy * 32 + cx;
                uint8_t cell[64];
                VramBytes(snap, 0x10000u + (uint32_t)(uint16_t)ti * 32u, cell, cellBytes);
                key = Fnv(key, cell, cellBytes);
            }
        }
    }
    const uint8_t* pal = snap.palette + 0x200 + (o.bpp8 ? 0 : o.bank * 32);
    key = Fnv(key, pal, o.bpp8 ? 512 : 32) ^ (o.tint ? 0x7A1D5EEDull : 0) ^ (quant ? 0x51A7C0DEull : 0);
    const auto found = sSprites.find(key);
    SpriteTex* st;
    if (found != sSprites.end() && found->second.w == o.tw && found->second.h == o.th
#ifndef FE8_VITA
        && found->second.tex
#endif
    ) {
        st = &found->second;
    } else {
        if (obj1d && baseAddr + totalBytes <= (uint32_t)GPU_VRAM_BYTES) {
            memcpy(bytes, snap.vram + baseAddr, totalBytes);
        } else {
            for (int cy = 0; cy < th; cy++) {
                for (int cx = 0; cx < tw; cx++) {
                    int ti;
                    if (obj1d)
                        ti = o.bpp8 ? o.baseTile + (cy * tw + cx) * 2 : o.baseTile + cy * tw + cx;
                    else
                        ti = o.bpp8 ? o.baseTile + cy * 32 + cx * 2 : o.baseTile + cy * 32 + cx;
                    VramBytes(snap, 0x10000u + (uint32_t)(uint16_t)ti * 32u,
                              bytes + (size_t)(cy * tw + cx) * cellBytes, cellBytes);
                }
            }
        }
        SpriteTex fresh;
        fresh.w = o.tw;
        fresh.h = o.th;
        const int pad = o.affine ? 1 : 0;
        fresh.pad = pad;
        fresh.opaque.assign((size_t)o.tw * o.th, 0);
#ifdef FE8_VITA
        (void)renderer;
        fresh.pix.assign((size_t)o.tw * o.th, 0u);
#else
        const int pw = o.tw + 2 * pad, ph = o.th + 2 * pad;
        fresh.tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, pw, ph);
        if (!fresh.tex)
            return nullptr;
        if (!SetTextureBlend(fresh.tex, SDL_BLENDMODE_BLEND)) {
            SDL_DestroyTexture(fresh.tex);
            return nullptr;
        }
        std::vector<uint32_t> pix((size_t)pw * ph, 0u);
#endif
        for (int y = 0; y < o.th; y++) {
            for (int x = 0; x < o.tw; x++) {
                const uint8_t* cell = bytes + (size_t)((y / 8) * tw + x / 8) * cellBytes;
                const int px = x & 7, py = y & 7;
                uint8_t ci;
                if (o.bpp8) {
                    ci = cell[py * 8 + px];
                } else {
                    const uint8_t packed = cell[py * 4 + px / 2];
                    ci = (px & 1) ? (uint8_t)(packed >> 4) : (uint8_t)(packed & 0x0F);
                }
                const size_t at = (size_t)y * o.tw + x;
                if (ci) {
                    const uint32_t col = (o.tint ? (quant ? sObjLutTintQ : sObjLutTint) : sObjLut)[o.bpp8 ? ci : o.bank * 16 + ci];
#ifdef FE8_VITA
                    fresh.pix[at] = col;
#else
                    pix[(size_t)(y + pad) * pw + x + pad] = col;
#endif
                    fresh.opaque[at] = 1;
                }
            }
        }
#ifndef FE8_VITA
        if (SDL_UpdateTexture(fresh.tex, nullptr, pix.data(), pw * 4) != 0) {
            SDL_DestroyTexture(fresh.tex);
            return nullptr;
        }
#endif
        SpriteTex& slot = sSprites[key];
        if (slot.tex)
            SDL_DestroyTexture(slot.tex);
        slot = std::move(fresh);
        st = &slot;
    }
    st->lastUse = sFrameNo;
    o.tex[variant] = st;
    return st;
}

#ifdef FE8_VITA
// Opacity tests and the exact compositor can use the decoded sprite without
// creating a GXM texture. Upload only when the layer path actually draws it.
bool EnsureSpriteTexture(SDL_Renderer* renderer, SpriteTex& sprite)
{
    if (sprite.tex)
        return true;
    const int w = sprite.w + 2 * sprite.pad, h = sprite.h + 2 * sprite.pad;
    sprite.tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!sprite.tex)
        return false;

    const uint32_t* pixels = sprite.pix.data();
    if (sprite.pad) {
        static uint32_t padded[66 * 66];
        std::fill_n(padded, w * h, 0);
        for (int y = 0; y < sprite.h; y++)
            memcpy(padded + (y + 1) * w + 1, pixels + y * sprite.w, (size_t)sprite.w * sizeof(*pixels));
        pixels = padded;
    }
    if (!SetTextureBlend(sprite.tex, SDL_BLENDMODE_BLEND) ||
        SDL_UpdateTexture(sprite.tex, nullptr, pixels, w * 4) != 0) {
        DiscardTexture(sprite.tex);
        return false;
    }
    return true;
}
#endif

// Drops sprite textures that have not been drawn for a while.
// On Vita GXM destroying many textures in one frame stalls the GPU pipeline,
// so spread evictions across frames (with an emergency cap).
void TrimSprites()
{
    if (sSprites.size() < 1024)
        return;
#ifdef FE8_VITA
    int limit = sSprites.size() >= 4096 ? (int)sSprites.size() : 4;
#else
    int limit = (int)sSprites.size();
#endif
    for (auto it = sSprites.begin(); it != sSprites.end() && limit > 0;) {
        if (it->second.lastUse + 120 < sFrameNo) {
            if (it->second.tex)
                SDL_DestroyTexture(it->second.tex);
            it = sSprites.erase(it);
            limit--;
        } else {
            ++it;
        }
    }
}

bool ObjTexel(const Obj& o, int sx, int sy, int* tx, int* ty)
{
    int x = (o.mosaicW == 1) ? (sx - o.x) : (sx - (sx + o.mosaicOrigin) % o.mosaicW - o.x);
    int y = (o.mosaicH == 1) ? (sy - o.y) : (sy - sy % o.mosaicH - o.y);
    if (x < 0 || y < 0)
        return false;
    if (o.affine) {
        const int rx = x - o.w / 2, ry = y - o.h / 2;
        x = ((o.pa * rx + o.pb * ry) >> 8) + o.tw / 2;
        y = ((o.pc * rx + o.pd * ry) >> 8) + o.th / 2;
        if (x < 0 || x >= o.tw || y < 0 || y >= o.th)
            return false;
    } else {
        x = o.hflip ? o.w - 1 - x : x;
        y = o.vflip ? o.h - 1 - y : y;
    }
    *tx = x;
    *ty = y;
    return true;
}

bool ObjOpaque(const Obj& o, const SpriteTex& t, int sx, int sy)
{
    int x, y;
    return ObjTexel(o, sx, sy, &x, &y) && t.opaque[(size_t)y * o.tw + x] != 0;
}

// ---- windows -----------------------------------------------------------------
// WIN0/WIN1 split a band into line segments (the window's vertical span starts
// or ends inside the band) and each segment into column spans with one control
// byte (WININ/WINOUT layer enables). A layer is drawn once per run of spans
// that show it, inside that run's clip rectangle.

struct Span {
    int x0, x1;
    uint8_t ctrl;
    bool outside;
};
struct Seg {
    int y0, y1, n;
    Span span[6];
};
struct BandWin {
    int n;
    Seg seg[6];
    const uint8_t* objMask = nullptr;
    uint8_t objCtrl = 0;
};

void BuildWindows(const GpuBand& band, BandWin* bw)
{
    const uint16_t dispcnt = Io16(band, 0);
    const bool on[2] = { (dispcnt & 0x2000) != 0, (dispcnt & 0x4000) != 0 };
    const uint16_t winin = Io16(band, 0x48), winout = Io16(band, 0x4A);
    const int end = band.first + band.count;
    bw->n = 0;
    if (!on[0] && !on[1]) {
        Seg& s = bw->seg[bw->n++];
        s.y0 = band.first;
        s.y1 = end;
        s.n = 1;
        s.span[0] = Span{ 0, kScreenWidth, (uint8_t)((dispcnt & 0x8000) ? winout & 0x3F : 0x3F), true };
        return;
    }
    int left[2], right[2], top[2], bottom[2];
    bool hwrap[2], vwrap[2];
    const uint8_t ctrl[2] = { (uint8_t)(winin & 0x3F), (uint8_t)((winin >> 8) & 0x3F) };
    for (int w = 0; w < 2; w++) {
        const uint16_t h = Io16(band, 0x40 + w * 2), v = Io16(band, 0x44 + w * 2);
        left[w] = h >> 8;
        right[w] = std::min<int>(h & 0xFF, kScreenWidth);
        top[w] = v >> 8;
        bottom[w] = std::min<int>(v & 0xFF, GPU_LINES);
        hwrap[w] = left[w] > right[w];
        vwrap[w] = top[w] > bottom[w];
    }
    int ys[10], ny = 0;
    ys[ny++] = band.first;
    ys[ny++] = end;
    for (int w = 0; w < 2; w++) {
        if (!on[w])
            continue;
        if (top[w] > band.first && top[w] < end)
            ys[ny++] = top[w];
        if (bottom[w] > band.first && bottom[w] < end)
            ys[ny++] = bottom[w];
    }
    std::sort(ys, ys + ny);
    ny = (int)(std::unique(ys, ys + ny) - ys);
    for (int k = 0; k + 1 < ny; k++) {
        Seg& s = bw->seg[bw->n++];
        s.y0 = ys[k];
        s.y1 = ys[k + 1];
        s.n = 0;
        const int line = s.y0;
        bool active[2];
        int xs[8], nx = 0;
        xs[nx++] = 0;
        xs[nx++] = kScreenWidth;
        for (int w = 0; w < 2; w++) {
            active[w] = on[w] && (vwrap[w] ? (line >= top[w] || line < bottom[w])
                                           : (line >= top[w] && line < bottom[w]));
            if (active[w]) {
                xs[nx++] = std::min(left[w], kScreenWidth);
                xs[nx++] = right[w];
            }
        }
        std::sort(xs, xs + nx);
        nx = (int)(std::unique(xs, xs + nx) - xs);
        for (int j = 0; j + 1 < nx; j++) {
            const int x = xs[j];
            uint8_t c = (uint8_t)(winout & 0x3F);
            bool outside = true;
            for (int w = 1; w >= 0; w--) {  // WIN0 wins over WIN1
                if (!active[w])
                    continue;
                const bool in = hwrap[w] ? (x >= left[w] || x < right[w]) : (x >= left[w] && x < right[w]);
                if (in) {
                    c = ctrl[w];
                    outside = false;
                }
            }
            s.span[s.n++] = Span{ xs[j], xs[j + 1], c, outside };
        }
    }
}

// The window control byte (layers shown) at this pixel of the band.
int CtrlAt(const BandWin& bw, int x, int y)
{
    for (int k = 0; k < bw.n; k++) {
        const Seg& s = bw.seg[k];
        if (y < s.y0 || y >= s.y1)
            continue;
        for (int j = 0; j < s.n; j++)
            if (x >= s.span[j].x0 && x < s.span[j].x1)
                return s.span[j].outside && bw.objMask && bw.objMask[y * kScreenWidth + x]
                           ? bw.objCtrl : s.span[j].ctrl;
    }
    return -1;
}

// Calls `f` once per run of spans whose control byte is `ctrl` (one window
// region), with the clip rectangle of that run set.
template <class F>
bool ForRegion(SDL_Renderer* renderer, const BandWin& bw, int origin, uint8_t ctrl, F f)
{
    for (int k = 0; k < bw.n; k++) {
        const Seg& s = bw.seg[k];
        for (int j = 0; j < s.n;) {
            if (s.span[j].ctrl != ctrl) {
                j++;
                continue;
            }
            const int x0 = s.span[j].x0;
            int x1 = s.span[j].x1;
            for (j++; j < s.n && s.span[j].ctrl == ctrl; j++)
                x1 = s.span[j].x1;
            const SDL_Rect clip = { origin + x0, s.y0, x1 - x0, s.y1 - s.y0 };
            if (SDL_RenderSetClipRect(renderer, &clip) != 0 || !f())  // Vita phase: window clip rectangle
                return false;
        }
    }
    return true;
}

// ---- colour effects -----------------------------------------------------------
// Per window region (a control byte) the effect in BLDCNT is mapped to blend
// modes only where the result is exactly what the software PPU computes:
//  - alpha blend: a first-target layer is blended with the layer *below it* when
//    that one is a second target. It is drawn as one SDL blend pass with the
//    alpha (1 - EVB/16) plus one additive pass with (EVA + EVB - 16)/16: the sum
//    is A*EVA/16 + below*EVB/16. That is only right when every layer below
//    (backdrop included) is a second target (the blend then applies to every
//    pixel of the layer) or none is (it applies to none); a mix, EVA + EVB < 16,
//    or two blended layers (the upper one would blend with a blended colour
//    instead of the raw pixel below) stay on the software path;
//  - semi-transparent sprites are forced first targets, with the same rule;
//  - brightness fades: a black or white rectangle at EVY/16 right after the
//    topmost first-target layer, when every layer under it that can show
//    (down to the highest one covering the whole band, else the backdrop too)
//    is a first target (the rectangle then fades exactly the pixels the PPU
//    fades); semi-transparent sprites with a fade stay software;
//  - the backdrop as first and second target blends with itself (its colour is
//    computed).

struct Item {
    int bg;  // 0..3 a BG, 4 the sprite group of `prio`
    bool semi;
    int prio;
};

struct RegionFx {
    bool real[8] = {};      // the item is blended (passes)
    int eva = 16, evb = 0, evy = 0;
    bool objFirst = false;  // every sprite is a first target
    bool backdrop = false;  // the backdrop colour of this region is backdropAbgr
    uint32_t backdropAbgr = 0;
    int fadeAfter = -2;     // -2 none, -1 after the backdrop, else after that item
    bool white = false;
};

// With EVA 0 and EVB 16 a first-target BG shows the layer under it unchanged, and
// itself only over the backdrop (not a second target): the same picture as that BG
// drawn first, with no blending (the CC screen before Ch1: BG2 over BG0 and BG1).
void SinkInvisibleBg(const GpuBand& band, uint8_t ctrl, Item* items, int n)
{
    const uint16_t bldcnt = Io16(band, 0x50), alpha = Io16(band, 0x52);
    const int first = bldcnt & 0x3F, second = (bldcnt >> 8) & 0x3F;
    if (!(ctrl & 0x20) || ((bldcnt >> 6) & 3) != 1 || (alpha & 0x1F) != 0 || ((alpha >> 8) & 0x1F) < 16 ||
        (first & 0x10) || (second & 0x20))
        return;
    int target = -1;
    for (int i = 0; i < n; i++) {
        if (items[i].semi)
            return;
        if (items[i].bg < 4 && (first & (1 << items[i].bg))) {
            if (target >= 0)
                return;
            target = i;
        }
    }
    for (int i = 0; i < target; i++)
        if (!(second & (1 << items[i].bg)))
            return;
    if (target > 0)
        std::rotate(items, items + target, items + target + 1);
}

// The rows [*y0, *y1) where two sprites may hit the priority quirk (the lower OAM
// index wins although a BG sits between their priorities), by their rectangles.
void QuirkRows(uint16_t dispcnt, const GpuBand& band, int bgMask, int* y0, int* y1)
{
    *y0 = GPU_LINES;
    *y1 = 0;
    for (int a = 0; a < 128; a++) {
        const Obj& lo = sObj[a];
        if (!lo.present || lo.window || !lo.prio)
            continue;
        for (int b = a + 1; b < 128; b++) {
            const Obj& hi = sObj[b];
            if (!hi.present || hi.window || hi.prio >= lo.prio)
                continue;
            const int x0 = std::max(std::max(lo.x, hi.x), 0),
                      x1 = std::min(std::min(lo.x + lo.w, hi.x + hi.w), kScreenWidth);
            const int top = std::max(std::max(lo.y, hi.y), 0),
                      bottom = std::min(std::min(lo.y + lo.h, hi.y + hi.h), (int)GPU_LINES);
            if (x0 >= x1 || top >= bottom)
                continue;
            for (int bg = 0; bg < 4; bg++) {
                const int prio = Io16(band, 8 + bg * 2) & 3;
                if ((dispcnt & bgMask & (1 << (8 + bg))) && prio >= hi.prio && prio < lo.prio) {
                    *y0 = std::min(*y0, top);
                    *y1 = std::max(*y1, bottom);
                    break;
                }
            }
        }
    }
}

bool PlanRegion(const GpuBand& band, uint8_t ctrl, const Item* items, int n, const bool* covers, RegionFx* fx)
{
    const uint16_t bldcnt = Io16(band, 0x50), alpha = Io16(band, 0x52), ey = Io16(band, 0x54);
    const int effect = (bldcnt >> 6) & 3, first = bldcnt & 0x3F, second = (bldcnt >> 8) & 0x3F;
    fx->eva = std::min(alpha & 0x1F, 16);
    fx->evb = std::min((alpha >> 8) & 0x1F, 16);
    fx->evy = std::min(ey & 0x1F, 16);
    if (!(ctrl & 0x20))
        return true;  // the window shows no effects here
    bool semiAny = false;
    for (int i = 0; i < n; i++)
        semiAny = semiAny || (items[i].bg == 4 && items[i].semi);
    if (effect >= 2) {
        if (semiAny)
            return false;
        if (fx->evy == 0)
            return true;
        int k = -2;
        for (int i = n - 1; i >= 0 && k == -2; i--)
            if (first & (1 << items[i].bg))
                k = i;
        if (k == -2 && (first & 0x20))
            k = -1;
        if (k == -2)
            return true;
        // The rectangle fades everything drawn so far: the layers down to the
        // highest one that covers the whole band (it hides what is below it), or
        // down to the backdrop. Those must all be first targets.
        int start = 0;
        bool toBackdrop = k >= 0;
        for (int j = k; j >= 0; j--)
            if (covers[j]) {
                start = j;
                toBackdrop = false;
                break;
            }
        if (toBackdrop && !(first & 0x20))
            return false;
        for (int j = start; j < k; j++)
            if (!(first & (1 << items[j].bg)))
                return false;
        fx->fadeAfter = k;
        fx->white = effect == 2;
        return true;
    }
    fx->objFirst = effect == 1 && (first & 0x10);
    int reals = 0;
    bool blendsOverBackdrop = false;
    for (int i = 0; i < n; i++) {
        const bool candidate = items[i].bg == 4 ? (fx->objFirst || items[i].semi)
                                                : (effect == 1 && (first & (1 << items[i].bg)));
        if (!candidate)
            continue;
        // The layers that can show below it: down to the highest one that covers
        // the whole band (it hides everything under it), else down to the backdrop.
        int start = 0;
        for (int j = i - 1; j >= 0; j--)
            if (covers[j]) {
                start = j;
                break;
            }
        const bool toBackdrop = start == 0 && !(i > 0 && covers[0]);
        int seconds = toBackdrop && (second & 0x20) ? 1 : 0;
        for (int j = start; j < i; j++)
            seconds += (second & (1 << items[j].bg)) ? 1 : 0;
        if (seconds == i - start + (toBackdrop ? 1 : 0)) {
            fx->real[i] = true;
            blendsOverBackdrop |= toBackdrop && fx->evb != 0;
            reals++;
        } else if (seconds != 0) {
            return false;
        }
    }
    if (reals > 1 || (reals == 1 && fx->eva + fx->evb < 16))
        return false;
    if (effect == 1 && (first & 0x20) && (second & 0x20)) {
        const uint16_t c = band.regs.backdrop;
        uint32_t out = 0xFF000000u;
        for (int ch = 0; ch < 3; ch++) {
            const int v = (c >> (ch * 5)) & 0x1F;
            out |= (uint32_t)(std::min(31, (v * fx->eva + v * fx->evb) >> 4) << 3) << (ch * 8);
        }
        // Only exposed backdrop pixels self-blend. The recipe path uses the raw
        // backdrop as the second contribution when another layer covers it.
        if (blendsOverBackdrop && out != Gpu_Rgb555ToAbgr(c))
            return false;
        fx->backdrop = true;
        fx->backdropAbgr = out;
    }
    return true;
}

bool TintedEffect(const GpuBand& band, const BandWin& bw, uint8_t ctrl, const Item* items, const bool* covers, int n,
                  const RegionFx& fx, const int* vis, int nvis, const int* gprio, int variant)
{
    if (!(ctrl & 0x20))
        return false;
    const uint16_t bldcnt = Io16(band, 0x50);
    const bool fadeObj = ((bldcnt >> 6) & 3) >= 2 && (bldcnt & 0x10);
    bool blendAbove = false;
    for (int i = n - 1; i >= 0; i--) {
        if (items[i].bg == 4) {
            const bool second = blendAbove && fx.evb != 0 && (bldcnt & 0x1000);
            for (int k = 0; k < nvis; k++) {
                const int index = vis[k];
                const Obj& o = sObj[index];
                if (!o.tint || gprio[index] != items[i].prio ||
                    !(fadeObj || second || (fx.real[i] && (o.semi || fx.objFirst))))
                    continue;
                // Even identity coefficients quantize a tinted first target.
                for (int y = std::max(o.y, band.first); y < std::min(o.y + o.h, band.first + band.count); y++)
                    for (int x = std::max(o.x, 0); x < std::min(o.x + o.w, kScreenWidth); x++)
                        if (CtrlAt(bw, x, y) == ctrl && ObjOpaque(o, *o.tex[variant], x, y))
                            return true;
            }
        }
        if (covers[i] && (!fx.real[i] || fx.evb == 0))
            break;
        blendAbove = blendAbove || fx.real[i];
    }
    return false;
}

Uint8 AlphaOf(int sixteenths)
{
    return (Uint8)(sixteenths >= 16 ? 255 : (sixteenths * 255 + 8) / 16);
}

// Pass 0 blends with alpha 1 - EVB/16; pass 1 adds (EVA + EVB - 16)/16.
// A plain copy uses pass 0 only. A failed setter invalidates the cache entry.
template <class DrawPass>
bool Passes(SDL_Texture*& tex, bool real, int eva, int evb, DrawPass draw)
{
    const int blend = real ? 16 - evb : 16;
    const int add = real ? eva + evb - 16 : 0;
    if (blend > 0 && (!SetTextureBlend(tex, SDL_BLENDMODE_BLEND) || !SetTextureAlpha(tex, AlphaOf(blend)) || !draw())) {
        DiscardTexture(tex);
        return false;
    }
    if (add > 0 && (!SetTextureBlend(tex, SDL_BLENDMODE_ADD) || !SetTextureAlpha(tex, AlphaOf(add)) || !draw())) {
        DiscardTexture(tex);
        return false;
    }
    return true;
}

bool ResetTexture(SDL_Texture*& tex)
{
    if (SetTextureBlend(tex, SDL_BLENDMODE_BLEND) && SetTextureAlpha(tex, 255))
        return true;
    DiscardTexture(tex);
    return false;
}

// The fade rectangle over this region: black or white (31 << 3, the PPU's
// brightest) at EVY/16.
bool DrawFade(SDL_Renderer* renderer, const BandWin& bw, int origin, uint8_t ctrl, const RegionFx& fx)
{
    const Uint8 c = fx.white ? 248 : 0;
    bool ok = SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND) == 0 &&
              SDL_SetRenderDrawColor(renderer, c, c, c, AlphaOf(fx.evy)) == 0;
    ok = ok && ForRegion(renderer, bw, origin, ctrl, [&] { return SDL_RenderFillRect(renderer, nullptr) == 0; });
    return SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE) == 0 && ok;
}

// The CPU-composed overlay (frame width x 160, alpha 0 where the picture shows
// through) goes on top of everything.
SDL_Texture* sOverlayTex;
int sOverlayW;

bool DrawOverlay(SDL_Renderer* renderer, int width, const uint32_t* pixels)
{
    if (!sOverlayTex || sOverlayW != width) {
        if (sOverlayTex)
            DiscardTexture(sOverlayTex);
        sOverlayTex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, width, GPU_LINES);
        sOverlayW = 0;
        if (!sOverlayTex)
            return false;
        if (!SetTextureBlend(sOverlayTex, SDL_BLENDMODE_BLEND)) {
            DiscardTexture(sOverlayTex);
            return false;
        }
        sOverlayW = width;
    }
    return SDL_RenderSetClipRect(renderer, nullptr) == 0 &&
           SDL_UpdateTexture(sOverlayTex, nullptr, pixels, width * 4) == 0 &&
           SDL_RenderCopy(renderer, sOverlayTex, nullptr, nullptr) == 0;
}

// Draws one sprite's texture (a copy with flips, or the affine quad) in the current blend state,
// inside the current clip rectangle.
bool DrawObjCopy(SDL_Renderer* renderer, const Obj& o, SDL_Texture* tex, int origin)
{
    if (o.mosaicW > 1 || o.mosaicH > 1) {
        SDL_Rect clip;
        SDL_RenderGetClipRect(renderer, &clip);  // Vita phase: mosaic sprite clip
        const int pad = o.affine ? 1 : 0;
        return DrawTexels(renderer, tex, std::max({0, o.x, clip.x - origin}),
                          std::min({kScreenWidth, o.x + o.w, clip.x + clip.w - origin}),
                          std::max(o.y, clip.y), std::min(o.y + o.h, clip.y + clip.h), origin, 0,
                          [&](int x, int y, int* tx, int* ty) {
                              if (!ObjTexel(o, x, y, tx, ty))
                                  return false;
                              *tx += pad;
                              *ty += pad;
                              return true;
                          });
    }
    const bool identity = o.affine && o.pa == 256 && o.pb == 0 && o.pc == 0 && o.pd == 256;
    // A double-size sprite's texture sits in the middle of its bounds.
    const SDL_Rect dst = o.affine ? SDL_Rect{ origin + o.x + (o.w - o.tw) / 2, o.y + (o.h - o.th) / 2, o.tw, o.th }
                                  : SDL_Rect{ origin + o.x, o.y, o.w, o.h };
    const int flip = (o.hflip ? SDL_FLIP_HORIZONTAL : 0) | (o.vflip ? SDL_FLIP_VERTICAL : 0);
    if (!o.affine || identity) {
        const SDL_Rect inner = { 1, 1, o.tw, o.th };  // inside the padding
        return SDL_RenderCopyEx(renderer, tex, o.affine ? &inner : nullptr, &dst, 0.0,
                                nullptr, (SDL_RendererFlip)flip) == 0;
    }
    // A transformed sprite: a quad, clipped to the sprite's bounds.
    if (!o.pa && !o.pb && !o.pc && !o.pd) {
        // Every pixel samples the centre texel: stretch it over the bounds.
        const SDL_Rect centre = { 1 + o.tw / 2, 1 + o.th / 2, 1, 1 };
        const SDL_Rect all = { origin + o.x, o.y, o.w, o.h };
        return SDL_RenderCopy(renderer, tex, &centre, &all) == 0;
    }
    SDL_Rect cur, clip;
    const SDL_Rect bounds = { origin + o.x, o.y, o.w, o.h };
    SDL_RenderGetClipRect(renderer, &cur);  // Vita phase: clip rect
    if (!SDL_IntersectRect(&cur, &bounds, &clip))
        return true;
    const double cx = o.x + o.w / 2, cy = o.y + o.h / 2;
    const Affine f = { o.pa / 256.0, o.pb / 256.0, o.pc / 256.0, o.pd / 256.0,
                       o.tw / 2.0 - (o.pa * cx + o.pb * cy) / 256.0,
                       o.th / 2.0 - (o.pc * cx + o.pd * cy) / 256.0 };
    SDL_Vertex vq[4];
    // A rank-1 or very steep matrix, or a quad beyond kMaxCoord: texel by texel.
    const bool quad = AffineInvertible(f) && !AffineTooSteep(f) &&
                      QuadVerts(f, o.tw, o.th, 1, 0.5, origin, 0, 0, 0,
                                TextureAlpha(tex), vq);
    // Vita phase: SDL_RenderSetClipRect (affine sprite bounds)
    bool drawn = SDL_RenderSetClipRect(renderer, &clip) == 0;
    if (drawn && quad) {
        drawn = DrawQuadVerts(renderer, tex, vq);
    } else if (drawn) {
        const int x0 = std::max(0, -o.x), x1 = std::min(o.w, kScreenWidth - o.x);
        const int y0 = std::max(0, -o.y), y1 = std::min(o.h, GPU_LINES - o.y);
        drawn = DrawTexels(renderer, tex, x0, x1, y0, y1, origin + o.x, o.y,
                           [&](int bx, int by, int* tx, int* ty) {
                               const int rx = bx - o.w / 2, ry = by - o.h / 2;
                               const int sx = ((o.pa * rx + o.pb * ry) >> 8) + o.tw / 2,
                                         sy = ((o.pc * rx + o.pd * ry) >> 8) + o.th / 2;
                               if (sx < 0 || sx >= o.tw || sy < 0 || sy >= o.th)
                                   return false;
                               *tx = sx + 1;
                               *ty = sy + 1;
                               return true;
                           });
    }
    return SDL_RenderSetClipRect(renderer, &cur) == 0 && drawn;
}

int sDrawFallback;  // why the last Draw returned false (GPU_FB_*)

// Three native-resolution targets (see gpu_render.h): roles rotate on Publish.
SDL_Texture* sTarget[3];
int sPending, sCurrent = 1, sPrevious = 2;
int sPublished;  // 0, 1 or 2+: how many of current/previous hold a picture
bool sPendingDrawn;
int sTargetW;

void DestroyTargets()
{
    for (SDL_Texture*& t : sTarget) {
        if (t)
            SDL_DestroyTexture(t);
        t = nullptr;
    }
    sTargetW = 0;
    sPending = 0;
    sCurrent = 1;
    sPrevious = 2;
    sPublished = 0;
    sPendingDrawn = false;
}

bool EnsureTargets(SDL_Renderer* renderer, int width)
{
    if (sTarget[0] && sTarget[1] && sTarget[2] && sTargetW == width)
        return true;
    DestroyTargets();
    for (SDL_Texture*& t : sTarget) {
        t = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, width, GPU_LINES);
        if (!t) {
            DestroyTargets();
            return false;
        }
    }
    sTargetW = width;
    return true;
}

// Renders into the pending target (the current and previous pictures stay).
bool Begin(SDL_Renderer* renderer, int width)
{
    sPendingDrawn = false;
    if (!EnsureTargets(renderer, width))
        return false;
    return SDL_SetRenderTarget(renderer, sTarget[sPending]) == 0;
}

// Leaves the renderer in its default state; true when the frame is good.
bool End(SDL_Renderer* renderer, bool ok)
{
    ok = SDL_RenderSetClipRect(renderer, nullptr) == 0 && ok;
    ok = SDL_SetRenderTarget(renderer, nullptr) == 0 && ok;
    sPendingDrawn = ok;
    return ok;
}

// ---- the exact path: per-pixel recipes --------------------------------------------
// A band the layered passes cannot draw exactly (mixed second targets, two blended
// layers, EVA + EVB < 16, brightness fades over non-target layers, tinted sprites in
// an effect, sprites that overlap across priorities) is resolved per pixel. The CPU only
// decides *which layers* a pixel shows (the PPU's walk over the layers' opacity, the
// lowest OAM index winning the sprite layer) and groups the pixels by recipe: top layer,
// the layer below and the effect. The colours are made by the renderer: each layer is
// drawn as an image (a BG from its cached texture, the sprites in OAM order into their
// own target) and added into the picture through the recipe's mask texture, white on the
// recipe's pixels, with a colour-mod and alpha-mod scale: a plain pixel copies its layer,
// a blend adds the top at EVA/16 and the one below at EVB/16, a fade scales the layer
// and adds white. Every pixel belongs to one recipe, so the sum is exact apart from the
// 5-bit truncation of the effect (the oracle's blend tolerance). Tinted sprites come from
// a second sprite target with the tint cut to five bits, as the PPU does before an effect.

struct Recipe {
    int top, below, op;  // layers: 0..3 BG, 4 sprites, 5 backdrop (below -1: none); op: 0 plain, 1 blend, 2 brighten, 3 darken
};

#ifndef FE8_VITA
SDL_Texture* sAux[3];  // scratch, sprites, sprites with quantized tint (frame width x 160 targets)
SDL_Texture* sMask;    // recipe mask (240 x 160)
int sAuxW;

void DestroyAux()
{
    for (SDL_Texture*& t : sAux) {
        if (t)
            SDL_DestroyTexture(t);
        t = nullptr;
    }
    if (sMask)
        SDL_DestroyTexture(sMask);
    sMask = nullptr;
    sAuxW = 0;
}

bool EnsureAux(SDL_Renderer* renderer, int width)
{
    if (sAux[0] && sAux[1] && sAux[2] && sMask && sAuxW == width)
        return true;
    DestroyAux();
    for (SDL_Texture*& t : sAux) {
        t = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, width, GPU_LINES);
        if (!t || SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND) != 0) {
            DestroyAux();
            return false;
        }
    }
    sMask = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, kScreenWidth, GPU_LINES);
    if (!sMask) {
        DestroyAux();
        return false;
    }
    sAuxW = width;
    return true;
}

bool FillTarget(SDL_Renderer* renderer, const SDL_Rect& rect, Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{
    return SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE) == 0 &&
           SDL_SetRenderDrawColor(renderer, r, g, b, a) == 0 && SDL_RenderFillRect(renderer, &rect) == 0;
}

// Selects `target` for drawing inside the band's clip rectangle.
bool SelectTarget(SDL_Renderer* renderer, SDL_Texture* target, const SDL_Rect& clip)
{
    // Vita phase: render target switches within a frame
    return SDL_SetRenderTarget(renderer, target) == 0 && SDL_RenderSetClipRect(renderer, &clip) == 0;
}
#endif

#ifdef FE8_VITA
// On PS Vita's deferred GXM renderer, switching render targets stalls for 40-60 ms
// and updating a single mask texture per recipe within a frame corrupts earlier
// draws (black glitchy backgrounds / silhouettes during cutscene blends). Resolve
// exact-path bands from the cached layer/sprite pixels. Upload all resolved
// rows together, before issuing any draws that sample the staging texture.
SDL_Texture* sExactTex[2];
int sExactTexIdx;
uint32_t sExactPixels[kScreenWidth * GPU_LINES];
bool sExactRows[GPU_LINES];
int sExactFirst, sExactEnd;

void DestroyExact()
{
    for (SDL_Texture*& t : sExactTex) {
        if (t)
            SDL_DestroyTexture(t);
        t = nullptr;
    }
}

bool EnsureExact(SDL_Renderer* renderer)
{
    for (SDL_Texture*& t : sExactTex) {
        if (!t) {
            t = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, kScreenWidth,
                                  GPU_LINES);
            if (!t || SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE) != 0) {
                DestroyExact();
                return false;
            }
        }
    }
    return true;
}

bool DrawBandExact(SDL_Renderer* renderer, int width, int origin, const GpuSnapshot& snap, const GpuPlan& plan,
                   const GpuBand& band, SDL_Texture* mainTarget, const BandWin& bw, const int* vis, int nvis,
                   bool obj1d, bool scrollBands = false)
{
    (void)width;
    (void)origin;
    (void)mainTarget;
    const uint16_t dispcnt = Io16(band, 0), bldcnt = Io16(band, 0x50), alpha = Io16(band, 0x52);
    const bool objOn = (dispcnt & 0x1000) != 0;
    const int effect = (bldcnt >> 6) & 3, first = bldcnt & 0x3F, second = (bldcnt >> 8) & 0x3F;
    const int eva = std::min(alpha & 0x1F, 16), evb = std::min((alpha >> 8) & 0x1F, 16),
              evy = std::min(Io16(band, 0x54) & 0x1F, 16);
    const int variant = obj1d ? 1 : 0;
    sRegionNo++;
    Layer* layers[4] = {};
    int bgPrio[4];
    for (int bg = 0; bg < 4; bg++) {
        bgPrio[bg] = Io16(band, 8 + bg * 2) & 3;
        if (!(dispcnt & (0x100 << bg)) || (plan.affine && bg == 3))
            continue;
        layers[bg] = PrepareLayer(renderer, plan.affine && bg == 2 ? AffineCfgOf(band) : CfgOf(band, bg), snap);
        if (!layers[bg])
            return false;
    }
    int order[4];
    int norder = 0;
    int bgMapW[4] = {}, bgMaskW[4] = {}, bgMaskH[4] = {}, bgHofs[4] = {}, bgVofs[4] = {};
    bool bgMosaic[4] = {};
    const uint32_t* bgPix[4] = {};
    for (int bg = 0; bg < 4; bg++) {
        if (!layers[bg])
            continue;
        order[norder++] = bg;
        const Layer* l = layers[bg];
        bgPix[bg] = l->pix.data();
        bgMapW[bg] = l->cfg.wTiles * 8;
        bgMaskW[bg] = bgMapW[bg] - 1;
        bgMaskH[bg] = l->cfg.hTiles * 8 - 1;
        bgHofs[bg] = Io16(band, 0x10 + bg * 4);
        bgVofs[bg] = Io16(band, 0x12 + bg * 4);
        bgMosaic[bg] = (Io16(band, 8 + bg * 2) & 0x40) != 0;
    }
    std::stable_sort(order, order + norder, [&](int a, int b) { return bgPrio[a] < bgPrio[b]; });

    const uint16_t mosaicReg = Io16(band, 0x4C);
    const int mosX = (mosaicReg & 15) + 1;
    const int mosY = ((mosaicReg >> 4) & 15) + 1;
    const bool hasAffBg2 = plan.affine && layers[2] != nullptr;
    const AffineBg aff = hasAffBg2 ? AffineBgOf(band, plan) : AffineBg();
    const int affBorder = hasAffBg2 ? layers[2]->border : 0;
    const int affPitch = hasAffBg2 ? aff.size + 2 * affBorder : 0;

    static int16_t winner[kScreenWidth * GPU_LINES];
    static uint32_t winCol[kScreenWidth * GPU_LINES];
    static uint8_t rowHasObj[GPU_LINES];
    static uint8_t rowHasSemi[GPU_LINES];
    static uint8_t rowMinObjPrio[GPU_LINES];
    static int16_t rowObjX0[GPU_LINES], rowObjX1[GPU_LINES];
    const bool useObj = objOn && nvis > 0;
    if (useObj) {
        memset(winner + band.first * kScreenWidth, 0xFF, (size_t)band.count * kScreenWidth * sizeof(int16_t));
        memset(rowHasObj + band.first, 0, (size_t)band.count);
        memset(rowHasSemi + band.first, 0, (size_t)band.count);
        memset(rowMinObjPrio + band.first, 4, (size_t)band.count);
        for (int k = 0; k < nvis; k++) {
            const Obj& o = sObj[vis[k]];
            const SpriteTex& st = *o.tex[variant];
            const int y0 = std::max(o.y, band.first);
            const int y1 = std::min(o.y + o.h, band.first + band.count);
            const int x0 = std::max(o.x, 0);
            const int x1 = std::min(o.x + o.w, kScreenWidth);
            if (x0 >= x1 || y0 >= y1)
                continue;
            const bool simpleSprite = !o.affine && o.mosaicW == 1 && o.mosaicH == 1;
            const uint32_t* pixBase = st.pix.data();
            const uint8_t* opqBase = st.opaque.data();
            const int16_t objIdx = (int16_t)vis[k];
            for (int y = y0; y < y1; y++) {
                int16_t* wrow = winner + y * kScreenWidth;
                uint32_t* crow = winCol + y * kScreenWidth;
                int minX = kScreenWidth, maxX = 0;
                if (simpleSprite) {
                    const int ty = o.vflip ? (o.h - 1 - (y - o.y)) : (y - o.y);
                    const uint32_t* pr = pixBase + (size_t)ty * o.tw;
                    const uint8_t* opr = opqBase + (size_t)ty * o.tw;
                    if (!o.hflip) {
                        const int tx0 = x0 - o.x;
                        for (int x = x0, tx = tx0; x < x1; x++, tx++) {
                            if (wrow[x] < 0 && opr[tx]) {
                                wrow[x] = objIdx;
                                crow[x] = pr[tx];
                                if (x < minX) minX = x;
                                maxX = x + 1;
                            }
                        }
                    } else {
                        const int tx0 = o.w - 1 - (x0 - o.x);
                        for (int x = x0, tx = tx0; x < x1; x++, tx--) {
                            if (wrow[x] < 0 && opr[tx]) {
                                wrow[x] = objIdx;
                                crow[x] = pr[tx];
                                if (x < minX) minX = x;
                                maxX = x + 1;
                            }
                        }
                    }
                } else {
                    for (int x = x0; x < x1; x++) {
                        int tx = 0, ty = 0;
                        if (wrow[x] < 0 && ObjTexel(o, x, y, &tx, &ty)) {
                            const size_t idx = (size_t)ty * o.tw + tx;
                            if (opqBase[idx]) {
                                wrow[x] = objIdx;
                                crow[x] = pixBase[idx];
                                if (x < minX) minX = x;
                                maxX = x + 1;
                            }
                        }
                    }
                }
                if (maxX > minX) {
                    if (o.semi)
                        rowHasSemi[y] = 1;
                    if (o.prio < rowMinObjPrio[y])
                        rowMinObjPrio[y] = (uint8_t)o.prio;
                    if (!rowHasObj[y]) {
                        rowHasObj[y] = 1;
                        rowObjX0[y] = (int16_t)minX;
                        rowObjX1[y] = (int16_t)maxX;
                    } else {
                        if (minX < rowObjX0[y]) rowObjX0[y] = (int16_t)minX;
                        if (maxX > rowObjX1[y]) rowObjX1[y] = (int16_t)maxX;
                    }
                }
            }
        }
    }

    const uint32_t backdrop = Gpu_Rgb555ToAbgr(band.regs.backdrop);
    uint8_t ctrlRow[kScreenWidth];
    int lastSeg = -1;
    const bool hasWin = bw.n > 0;
    bool rowConstCtrl = !bw.objMask && !hasWin;
    uint8_t rowCtrl = 0x3F;
    if (!hasWin)
        memset(ctrlRow, 0x3F, sizeof(ctrlRow));

    int scrollBand = 0;
    for (int y = band.first; y < band.first + band.count; y++) {
        if (scrollBands) {
            if (y >= plan.band[scrollBand].first + plan.band[scrollBand].count)
                scrollBand++;
            bgHofs[2] = Io16(plan.band[scrollBand], 0x18);
        }
        if (bw.objMask) {
            rowConstCtrl = false;
            for (int x = 0; x < kScreenWidth; x++) {
                const int c = CtrlAt(bw, x, y);
                ctrlRow[x] = (uint8_t)(c < 0 ? 0x3F : c);
            }
        } else if (hasWin) {
            int segIdx = lastSeg;
            if (segIdx < 0 || y < bw.seg[segIdx].y0 || y >= bw.seg[segIdx].y1) {
                segIdx = -1;
                for (int i = 0; i < bw.n; i++) {
                    if (y >= bw.seg[i].y0 && y < bw.seg[i].y1) {
                        segIdx = i;
                        break;
                    }
                }
                if (segIdx != lastSeg) {
                    lastSeg = segIdx;
                    if (segIdx < 0) {
                        rowConstCtrl = true;
                        rowCtrl = 0x3F;
                        memset(ctrlRow, 0x3F, sizeof(ctrlRow));
                    } else {
                        const Seg& seg = bw.seg[segIdx];
                        rowConstCtrl = (seg.n == 1 && seg.span[0].x0 <= 0 && seg.span[0].x1 >= kScreenWidth);
                        rowCtrl = rowConstCtrl ? seg.span[0].ctrl : 0x3F;
                        for (int s = 0; s < seg.n; s++) {
                            const int x0 = std::max(0, seg.span[s].x0);
                            const int x1 = std::min(kScreenWidth, seg.span[s].x1);
                            if (x1 > x0)
                                memset(ctrlRow + x0, seg.span[s].ctrl, (size_t)(x1 - x0));
                        }
                    }
                }
            }
        }

        const uint32_t* bgRow[4] = {};
        const int mosBaseY = (mosY > 1) ? (y - (y % mosY)) : y;
        for (int oi = 0; oi < norder; oi++) {
            const int bg = order[oi];
            if (hasAffBg2 && bg == 2)
                continue;
            const int sy = ((bgMosaic[bg] ? mosBaseY : y) + bgVofs[bg]) & bgMaskH[bg];
            bgRow[bg] = bgPix[bg] + (size_t)sy * bgMapW[bg];
        }

        const bool lineObj = useObj && rowHasObj[y];
        const int16_t* wrow = lineObj ? (winner + y * kScreenWidth) : nullptr;
        const uint32_t* crow = lineObj ? (winCol + y * kScreenWidth) : nullptr;
        uint32_t* out = &sExactPixels[y * kScreenWidth];
        const int32_t affY0 = hasAffBg2 ? plan.bg2RefY[y] : 0;
        const int32_t affX0 = hasAffBg2 ? plan.bg2RefX[y] : 0;
        int mxBase = 0, mxRem = mosX;

        if (!hasAffBg2 && mosX == 1) {
            const bool fullCtrl = rowConstCtrl && rowCtrl == 0x3F;
            const bool noClamp = (eva + evb <= 16);
            const bool blendOn = (rowCtrl & 0x20) != 0;
            // True when no non-semi-transparent layer can blend on this row:
            // either no effect, window disables effects, first==0, or alpha
            // with a single non-backdrop layer in first that only targets itself.
            const bool noBgObjBlend = (effect == 0) || !blendOn ||
                (effect == 1 && (first == 0 || second == 0 ||
                    ((first & 0x20) == 0 && (first & (first - 1)) == 0 && first == second)));
            if (rowConstCtrl && noBgObjBlend) {
                // Without BG-on-BG blending, paint enabled BGs back to front with
                // NEON, packing (prio << 3) | layerId into priorities[], then
                // overlay winning sprites (alpha-blending semi-transparent ones
                // against the layer below).
                const bool rowObj = lineObj && ((rowCtrl & 0x10) != 0);
                uint32_t priorities[kScreenWidth];
                std::fill_n(out, kScreenWidth, backdrop);
                if (rowObj)
                    std::fill_n(priorities, kScreenWidth, (4u << 3) | 5u);
                for (int oi = norder - 1; oi >= 0; oi--) {
                    const int bg = order[oi];
                    if (!(rowCtrl & (1 << bg)))
                        continue;
                    const int sx0 = bgHofs[bg] & bgMaskW[bg];
                    const int firstRun = std::min(kScreenWidth, bgMapW[bg] - sx0);
                    const uint32_t prioTag = ((uint32_t)bgPrio[bg] << 3) | (uint32_t)bg;
                    const uint32x4_t prio = vdupq_n_u32(prioTag);
                    const auto paint = [&](int x, int count, const uint32_t* pixels) {
                        int i = 0;
                        for (; i + 4 <= count; i += 4) {
                            const uint32x4_t pixel = vld1q_u32(pixels + i);
                            const uint32x4_t mask =
                                vreinterpretq_u32_s32(vshrq_n_s32(vreinterpretq_s32_u32(pixel), 31));
                            vst1q_u32(out + x + i, vbslq_u32(mask, pixel, vld1q_u32(out + x + i)));
                            if (rowObj)
                                vst1q_u32(priorities + x + i, vbslq_u32(mask, prio, vld1q_u32(priorities + x + i)));
                        }
                        for (; i < count; i++) {
                            if (pixels[i] >> 24) {
                                out[x + i] = pixels[i];
                                if (rowObj)
                                    priorities[x + i] = prioTag;
                            }
                        }
                    };
                    paint(0, firstRun, bgRow[bg] + sx0);
                    paint(firstRun, kScreenWidth - firstRun, bgRow[bg]);
                }
                if (rowObj) {
                    const bool rowSemi = rowHasSemi[y] && blendOn && second != 0;
                    const int ox0 = rowObjX0[y], ox1 = rowObjX1[y];
                    if (!rowSemi) {
                        for (int x = ox0; x < ox1; x++)
                            if (wrow[x] >= 0 && (uint32_t)sObj[wrow[x]].prio <= (priorities[x] >> 3))
                                out[x] = crow[x];
                    } else {
                        for (int x = ox0; x < ox1; x++) {
                            const int w = wrow[x];
                            if (w < 0 || (uint32_t)sObj[w].prio > (priorities[x] >> 3))
                                continue;
                            const uint32_t topCol = crow[x];
                            if (sObj[w].semi && (second & (1 << (priorities[x] & 7)))) {
                                const uint32_t belowCol = out[x];
                                if (noClamp) {
                                    const uint32_t rb = ((((topCol >> 3) & 0x001F001Fu) * (uint32_t)eva +
                                                          ((belowCol >> 3) & 0x001F001Fu) * (uint32_t)evb) >>
                                                         4) &
                                                        0x001F001Fu;
                                    const uint32_t gg = ((((topCol >> 11) & 0x1Fu) * (uint32_t)eva +
                                                          ((belowCol >> 11) & 0x1Fu) * (uint32_t)evb) >>
                                                         4);
                                    out[x] = 0xFF000000u | (rb << 3) | (gg << 11);
                                } else {
                                    const uint32_t r1 = (topCol & 0xFFu) >> 3, g1 = ((topCol >> 8) & 0xFFu) >> 3,
                                                   b1 = ((topCol >> 16) & 0xFFu) >> 3;
                                    const uint32_t r2 = (belowCol & 0xFFu) >> 3, g2 = ((belowCol >> 8) & 0xFFu) >> 3,
                                                   b2 = ((belowCol >> 16) & 0xFFu) >> 3;
                                    const uint32_t rr = std::min(31u, (r1 * (uint32_t)eva + r2 * (uint32_t)evb) >> 4);
                                    const uint32_t gg = std::min(31u, (g1 * (uint32_t)eva + g2 * (uint32_t)evb) >> 4);
                                    const uint32_t bb = std::min(31u, (b1 * (uint32_t)eva + b2 * (uint32_t)evb) >> 4);
                                    out[x] = 0xFF000000u | (bb << 19) | (gg << 11) | (rr << 3);
                                }
                            } else {
                                out[x] = topCol;
                            }
                        }
                    }
                }
                continue;
            }
            if (fullCtrl && effect == 1 && first == 0x3F && second == 0x3F) {
                // Single-pass register compositor for full-screen alpha blend (all layers
                // are both first and second targets). Specializes norder, splits the sprite
                // span [ox0, ox1), and uses a branchless 5-bit blend for the common (16, 1) case.
                const uint32_t* const p0 = norder > 0 ? bgRow[order[0]] : nullptr;
                const uint32_t* const p1 = norder > 1 ? bgRow[order[1]] : nullptr;
                const uint32_t* const p2 = norder > 2 ? bgRow[order[2]] : nullptr;
                const uint32_t* const p3 = norder > 3 ? bgRow[order[3]] : nullptr;
                const int m0 = norder > 0 ? bgMaskW[order[0]] : 0;
                const int m1 = norder > 1 ? bgMaskW[order[1]] : 0;
                const int m2 = norder > 2 ? bgMaskW[order[2]] : 0;
                const int m3 = norder > 3 ? bgMaskW[order[3]] : 0;
                const int h0 = norder > 0 ? bgHofs[order[0]] : 0;
                const int h1 = norder > 1 ? bgHofs[order[1]] : 0;
                const int h2 = norder > 2 ? bgHofs[order[2]] : 0;
                const int h3 = norder > 3 ? bgHofs[order[3]] : 0;
                const int bp0 = norder > 0 ? bgPrio[order[0]] : 4;
                const int bp1 = norder > 1 ? bgPrio[order[1]] : 4;
                const int bp2 = norder > 2 ? bgPrio[order[2]] : 4;
                const int bp3 = norder > 3 ? bgPrio[order[3]] : 4;
                const uint32_t uEva = (uint32_t)eva, uEvb = (uint32_t)evb;
                const bool is16_1 = (eva == 16 && evb == 1);
                const auto blendPx = [&](uint32_t topCol, uint32_t belowCol) -> uint32_t {
                    if (is16_1) {
                        const uint32_t t = topCol & 0x00F8F8F8u;
                        const uint32_t inc = (belowCol >> 4) & 0x00080808u;
                        const uint32_t sat = ((t + 0x00080808u) >> 5) & 0x00080808u;
                        return 0xFF000000u | (t + (inc & ~sat));
                    }
                    if (noClamp) {
                        const uint32_t rb = ((((topCol >> 3) & 0x001F001Fu) * uEva +
                                              ((belowCol >> 3) & 0x001F001Fu) * uEvb) >>
                                             4) &
                                            0x001F001Fu;
                        const uint32_t gg = ((((topCol >> 11) & 0x1Fu) * uEva +
                                              ((belowCol >> 11) & 0x1Fu) * uEvb) >>
                                             4);
                        return 0xFF000000u | (rb << 3) | (gg << 11);
                    }
                    const uint32_t r1 = (topCol & 0xFFu) >> 3, g1 = ((topCol >> 8) & 0xFFu) >> 3,
                                   b1 = ((topCol >> 16) & 0xFFu) >> 3;
                    const uint32_t r2 = (belowCol & 0xFFu) >> 3, g2 = ((belowCol >> 8) & 0xFFu) >> 3,
                                   b2 = ((belowCol >> 16) & 0xFFu) >> 3;
                    const uint32_t rr = std::min(31u, (r1 * uEva + r2 * uEvb) >> 4);
                    const uint32_t gg = std::min(31u, (g1 * uEva + g2 * uEvb) >> 4);
                    const uint32_t bb = std::min(31u, (b1 * uEva + b2 * uEvb) >> 4);
                    return 0xFF000000u | (bb << 19) | (gg << 11) | (rr << 3);
                };

                const auto runBgOnly = [&](int xStart, int xEnd) {
                    if (norder == 4) {
                        int x = xStart;
                        while (x < xEnd) {
                            const int s0 = (x + h0) & m0;
                            const int s1 = (x + h1) & m1;
                            const int s2 = (x + h2) & m2;
                            const int s3 = (x + h3) & m3;
                            int len = xEnd - x;
                            const int r0 = m0 + 1 - s0, r1 = m1 + 1 - s1, r2 = m2 + 1 - s2, r3 = m3 + 1 - s3;
                            if (r0 < len) len = r0;
                            if (r1 < len) len = r1;
                            if (r2 < len) len = r2;
                            if (r3 < len) len = r3;
                            const uint32_t* q0 = p0 + s0;
                            const uint32_t* q1 = p1 + s1;
                            const uint32_t* q2 = p2 + s2;
                            const uint32_t* q3 = p3 + s3;
                            uint32_t* dst = out + x;
                            if (is16_1) {
                                // Branchless bottom-to-top compositing: each layer's alpha is
                                // 0x00 or 0xFF, so (int32_t)v >> 31 is a full-word opacity mask.
                                int i = 0;
                                const uint32x4_t base = vdupq_n_u32(backdrop);
                                const uint32x4_t rgb5 = vdupq_n_u32(0x00F8F8F8u);
                                const uint32x4_t step = vdupq_n_u32(0x00080808u);
                                const uint32x4_t opaque = vdupq_n_u32(0xFF000000u);
                                for (; i + 4 <= len; i += 4) {
                                    uint32x4_t top = base, below = base;
                                    for (const uint32_t* row : {q3, q2, q1, q0}) {
                                        const uint32x4_t pixel = vld1q_u32(row + i);
                                        const uint32x4_t mask =
                                            vreinterpretq_u32_s32(vshrq_n_s32(vreinterpretq_s32_u32(pixel), 31));
                                        below = vbslq_u32(mask, top, below);
                                        top = vbslq_u32(mask, pixel, top);
                                    }
                                    top = vandq_u32(top, rgb5);
                                    const uint32x4_t inc = vandq_u32(vshrq_n_u32(below, 4), step);
                                    const uint32x4_t sat = vandq_u32(vshrq_n_u32(vaddq_u32(top, step), 5), step);
                                    vst1q_u32(dst + i, vorrq_u32(opaque, vaddq_u32(top, vbicq_u32(inc, sat))));
                                }
                                for (; i < len; i++) {
                                    uint32_t top = backdrop, bel = backdrop;
                                    uint32_t v = q3[i];
                                    uint32_t m = (uint32_t)((int32_t)v >> 31);
                                    bel = (bel & ~m) | (top & m);
                                    top = (top & ~m) | (v & m);
                                    v = q2[i];
                                    m = (uint32_t)((int32_t)v >> 31);
                                    bel = (bel & ~m) | (top & m);
                                    top = (top & ~m) | (v & m);
                                    v = q1[i];
                                    m = (uint32_t)((int32_t)v >> 31);
                                    bel = (bel & ~m) | (top & m);
                                    top = (top & ~m) | (v & m);
                                    v = q0[i];
                                    m = (uint32_t)((int32_t)v >> 31);
                                    bel = (bel & ~m) | (top & m);
                                    top = (top & ~m) | (v & m);
                                    const uint32_t t = top & 0x00F8F8F8u;
                                    const uint32_t inc = (bel >> 4) & 0x00080808u;
                                    const uint32_t sat = ((t + 0x00080808u) >> 5) & 0x00080808u;
                                    dst[i] = 0xFF000000u | (t + (inc & ~sat));
                                }
                            } else {
                                for (int i = 0; i < len; i++) {
                                    uint32_t top, bel;
                                    uint32_t c = q0[i];
                                    if (c >> 24) {
                                        top = c;
                                        c = q1[i];
                                        if (c >> 24) {
                                            bel = c;
                                        } else {
                                            c = q2[i];
                                            if (c >> 24) {
                                                bel = c;
                                            } else {
                                                c = q3[i];
                                                bel = (c >> 24) ? c : backdrop;
                                            }
                                        }
                                    } else {
                                        c = q1[i];
                                        if (c >> 24) {
                                            top = c;
                                            c = q2[i];
                                            if (c >> 24) {
                                                bel = c;
                                            } else {
                                                c = q3[i];
                                                bel = (c >> 24) ? c : backdrop;
                                            }
                                        } else {
                                            c = q2[i];
                                            if (c >> 24) {
                                                top = c;
                                                c = q3[i];
                                                bel = (c >> 24) ? c : backdrop;
                                            } else {
                                                c = q3[i];
                                                top = (c >> 24) ? c : backdrop;
                                                bel = backdrop;
                                            }
                                        }
                                    }
                                    dst[i] = blendPx(top, bel);
                                }
                            }
                            x += len;
                        }
                    } else {
                        for (int x = xStart; x < xEnd; x++) {
                            uint32_t top = 0, bel = 0;
                            int found = 0;
                            if (norder > 0) {
                                const uint32_t c = p0[(x + h0) & m0];
                                if (c >> 24) { top = c; found = 1; }
                            }
                            if (norder > 1) {
                                const uint32_t c = p1[(x + h1) & m1];
                                if (c >> 24) { if (found == 0) { top = c; found = 1; } else { bel = c; found = 2; } }
                            }
                            if (norder > 2 && found < 2) {
                                const uint32_t c = p2[(x + h2) & m2];
                                if (c >> 24) { if (found == 0) { top = c; found = 1; } else { bel = c; found = 2; } }
                            }
                            if (norder > 3 && found < 2) {
                                const uint32_t c = p3[(x + h3) & m3];
                                if (c >> 24) { if (found == 0) { top = c; found = 1; } else { bel = c; found = 2; } }
                            }
                            if (found == 0) { top = backdrop; bel = backdrop; }
                            else if (found == 1) { bel = backdrop; }
                            out[x] = blendPx(top, bel);
                        }
                    }
                };

                if (!lineObj) {
                    runBgOnly(0, kScreenWidth);
                } else {
                    const int ox0 = rowObjX0[y];
                    const int ox1 = rowObjX1[y];
                    if (ox0 > 0)
                        runBgOnly(0, ox0);
                    for (int x = ox0; x < ox1;) {
                        const int w = wrow[x];
                        if (w < 0) {
                            const int start = x++;
                            while (x < ox1 && wrow[x] < 0)
                                x++;
                            runBgOnly(start, x);
                            continue;
                        }
                        const int objP = sObj[w].prio;
                        const uint32_t objCol = crow[x];
                        bool objPending = true;
                        uint32_t top = 0, bel = 0;
                        int found = 0;
                        auto push = [&](uint32_t c) {
                            if (found == 0) { top = c; found = 1; }
                            else { bel = c; found = 2; }
                        };
                        if (norder > 0) {
                            if (objPending && objP <= bp0) { push(objCol); objPending = false; }
                            if (found < 2) { const uint32_t c = p0[(x + h0) & m0]; if (c >> 24) push(c); }
                        }
                        if (norder > 1 && found < 2) {
                            if (objPending && objP <= bp1) { push(objCol); objPending = false; }
                            if (found < 2) { const uint32_t c = p1[(x + h1) & m1]; if (c >> 24) push(c); }
                        }
                        if (norder > 2 && found < 2) {
                            if (objPending && objP <= bp2) { push(objCol); objPending = false; }
                            if (found < 2) { const uint32_t c = p2[(x + h2) & m2]; if (c >> 24) push(c); }
                        }
                        if (norder > 3 && found < 2) {
                            if (objPending && objP <= bp3) { push(objCol); objPending = false; }
                            if (found < 2) { const uint32_t c = p3[(x + h3) & m3]; if (c >> 24) push(c); }
                        }
                        if (objPending && found < 2)
                            push(objCol);
                        if (found == 0) { top = backdrop; bel = backdrop; }
                        else if (found == 1) { bel = backdrop; }
                        out[x] = blendPx(top, bel);
                        x++;
                    }
                    if (ox1 < kScreenWidth)
                        runBgOnly(ox1, kScreenWidth);
                }
                continue;
            }
            // Fast scanline path: no affine, no horizontal mosaic.
            // Streams each BG row linearly in L1 cache, early-exits as soon as a
            // pixel's top layer cannot blend (or both layers are found), and only
            // touches sprites inside [ox0, ox1).
            uint32_t topC[kScreenWidth], belC[kScreenWidth];
            uint8_t topL[kScreenWidth], belL[kScreenWidth], fnd[kScreenWidth];
            uint8_t objDone[kScreenWidth];
            memset(fnd, 0, sizeof(fnd));
            const int ox0 = lineObj ? rowObjX0[y] : kScreenWidth;
            const int ox1 = lineObj ? rowObjX1[y] : 0;
            if (lineObj)
                memset(objDone + ox0, 0, (size_t)(ox1 - ox0));
            const bool lineSemi = lineObj && rowHasSemi[y] && (second != 0);
            const bool needBelow = (effect == 1 && first != 0 && second != 0) || lineSemi;
            const uint8_t want = needBelow ? 2 : 1;
            int rem = kScreenWidth;
            for (int oi = 0; oi < norder && rem > 0; oi++) {
                const int bg = order[oi];
                const int bp = bgPrio[bg];
                const bool bgCanBlend = (effect == 1) && ((first & (1 << bg)) != 0) && (second != 0);
                if (lineObj && rowMinObjPrio[y] <= bp) {
                    for (int x = ox0; x < ox1; x++) {
                        if (objDone[x] || fnd[x] >= want)
                            continue;
                        const int w = wrow[x];
                        if (w >= 0 && (fullCtrl || (ctrlRow[x] & 0x10)) && sObj[w].prio <= bp) {
                            const uint32_t col = crow[x];
                            if (fnd[x] == 0) {
                                topL[x] = 4;
                                topC[x] = col;
                                const bool objNeedBelow = (sObj[w].semi && second != 0) || (effect == 1 && (first & 0x10) && second != 0);
                                fnd[x] = objNeedBelow ? 1 : want;
                            } else {
                                belL[x] = 4;
                                belC[x] = col;
                                fnd[x] = want;
                            }
                            objDone[x] = 1;
                            if (fnd[x] == want)
                                rem--;
                        }
                    }
                    if (rem == 0)
                        break;
                }
                const uint8_t bit = (uint8_t)(1u << bg);
                const uint32_t* row = bgRow[bg];
                const int mapW = bgMapW[bg];
                const int sx0 = bgHofs[bg] & (mapW - 1);
                const int seg1 = std::min(kScreenWidth, mapW - sx0);
                const uint8_t firstDone = bgCanBlend ? 1 : want;
                if (fullCtrl) {
                    const uint32_t* p = row + sx0;
                    for (int x = 0; x < seg1; x++) {
                        const uint8_t f = fnd[x];
                        if (f < want) {
                            const uint32_t px = p[x];
                            if (px >> 24) {
                                if (f == 0) {
                                    topL[x] = (uint8_t)bg;
                                    topC[x] = px;
                                    fnd[x] = firstDone;
                                } else {
                                    belL[x] = (uint8_t)bg;
                                    belC[x] = px;
                                    fnd[x] = want;
                                }
                                if (fnd[x] == want)
                                    rem--;
                            }
                        }
                    }
                    p = row - seg1;
                    for (int x = seg1; x < kScreenWidth; x++) {
                        const uint8_t f = fnd[x];
                        if (f < want) {
                            const uint32_t px = p[x];
                            if (px >> 24) {
                                if (f == 0) {
                                    topL[x] = (uint8_t)bg;
                                    topC[x] = px;
                                    fnd[x] = firstDone;
                                } else {
                                    belL[x] = (uint8_t)bg;
                                    belC[x] = px;
                                    fnd[x] = want;
                                }
                                if (fnd[x] == want)
                                    rem--;
                            }
                        }
                    }
                } else {
                    const uint32_t* p = row + sx0;
                    for (int x = 0; x < seg1; x++) {
                        const uint8_t f = fnd[x];
                        if (f < want && (ctrlRow[x] & bit)) {
                            const uint32_t px = p[x];
                            if (px >> 24) {
                                if (f == 0) {
                                    topL[x] = (uint8_t)bg;
                                    topC[x] = px;
                                    fnd[x] = firstDone;
                                } else {
                                    belL[x] = (uint8_t)bg;
                                    belC[x] = px;
                                    fnd[x] = want;
                                }
                                if (fnd[x] == want)
                                    rem--;
                            }
                        }
                    }
                    p = row - seg1;
                    for (int x = seg1; x < kScreenWidth; x++) {
                        const uint8_t f = fnd[x];
                        if (f < want && (ctrlRow[x] & bit)) {
                            const uint32_t px = p[x];
                            if (px >> 24) {
                                if (f == 0) {
                                    topL[x] = (uint8_t)bg;
                                    topC[x] = px;
                                    fnd[x] = firstDone;
                                } else {
                                    belL[x] = (uint8_t)bg;
                                    belC[x] = px;
                                    fnd[x] = want;
                                }
                                if (fnd[x] == want)
                                    rem--;
                            }
                        }
                    }
                }
            }
            if (lineObj && rem > 0) {
                for (int x = ox0; x < ox1; x++) {
                    if (objDone[x] || fnd[x] >= want)
                        continue;
                    const int w = wrow[x];
                    if (w >= 0 && (fullCtrl || (ctrlRow[x] & 0x10))) {
                        const uint32_t col = crow[x];
                        if (fnd[x] == 0) {
                            topL[x] = 4;
                            topC[x] = col;
                        } else {
                            belL[x] = 4;
                            belC[x] = col;
                        }
                        fnd[x] = want;
                        rem--;
                    }
                }
            }
            if (rem > 0) {
                for (int x = 0; x < kScreenWidth; x++) {
                    const uint8_t f = fnd[x];
                    if (f == 0) {
                        topL[x] = 5;
                        topC[x] = backdrop;
                        belL[x] = 5;
                        belC[x] = backdrop;
                    } else if (f == 1 && needBelow) {
                        belL[x] = 5;
                        belC[x] = backdrop;
                    }
                }
            }

            if (effect == 0 && !lineSemi) {
                memcpy(out, topC, sizeof(topC));
            } else if (effect == 1 && first == 0 && !lineSemi) {
                memcpy(out, topC, sizeof(topC));
            } else if (!lineObj && effect == 1) {
                for (int x = 0; x < kScreenWidth; x++) {
                    const uint32_t topCol = topC[x];
                    if ((fullCtrl || (ctrlRow[x] & 0x20)) && (first & (1 << topL[x])) && (second & (1 << belL[x]))) {
                        const uint32_t belowCol = belC[x];
                        if (noClamp) {
                            const uint32_t rb = ((((topCol >> 3) & 0x001F001Fu) * (uint32_t)eva +
                                                  ((belowCol >> 3) & 0x001F001Fu) * (uint32_t)evb) >>
                                                 4) &
                                                0x001F001Fu;
                            const uint32_t gg = ((((topCol >> 11) & 0x1Fu) * (uint32_t)eva +
                                                  ((belowCol >> 11) & 0x1Fu) * (uint32_t)evb) >>
                                                 4);
                            out[x] = 0xFF000000u | (rb << 3) | (gg << 11);
                        } else {
                            const uint32_t r1 = (topCol & 0xFFu) >> 3, g1 = ((topCol >> 8) & 0xFFu) >> 3,
                                           b1 = ((topCol >> 16) & 0xFFu) >> 3;
                            const uint32_t r2 = (belowCol & 0xFFu) >> 3, g2 = ((belowCol >> 8) & 0xFFu) >> 3,
                                           b2 = ((belowCol >> 16) & 0xFFu) >> 3;
                            const uint32_t rr = std::min(31u, (r1 * (uint32_t)eva + r2 * (uint32_t)evb) >> 4);
                            const uint32_t gg = std::min(31u, (g1 * (uint32_t)eva + g2 * (uint32_t)evb) >> 4);
                            const uint32_t bb = std::min(31u, (b1 * (uint32_t)eva + b2 * (uint32_t)evb) >> 4);
                            out[x] = 0xFF000000u | (bb << 19) | (gg << 11) | (rr << 3);
                        }
                    } else {
                        out[x] = topCol;
                    }
                }
            } else {
                for (int x = 0; x < kScreenWidth; x++) {
                    const uint32_t topCol = topC[x];
                    int op = 0;
                    if (fullCtrl || (ctrlRow[x] & 0x20)) {
                        const uint8_t tl = topL[x];
                        if (tl == 4 && sObj[wrow[x]].semi) {
                            if (second & (1 << belL[x]))
                                op = 1;
                            else if (effect >= 2)
                                op = effect;
                        } else if (first & (1 << tl)) {
                            if (effect == 1 && (second & (1 << belL[x])))
                                op = 1;
                            else if (effect >= 2)
                                op = effect;
                        }
                    }
                    if (op == 0) {
                        out[x] = topCol;
                    } else if (op == 1) {
                        const uint32_t belowCol = belC[x];
                        if (noClamp) {
                            const uint32_t rb = ((((topCol >> 3) & 0x001F001Fu) * (uint32_t)eva +
                                                  ((belowCol >> 3) & 0x001F001Fu) * (uint32_t)evb) >>
                                                 4) &
                                                0x001F001Fu;
                            const uint32_t gg = ((((topCol >> 11) & 0x1Fu) * (uint32_t)eva +
                                                  ((belowCol >> 11) & 0x1Fu) * (uint32_t)evb) >>
                                                 4);
                            out[x] = 0xFF000000u | (rb << 3) | (gg << 11);
                        } else {
                            const uint32_t r1 = (topCol & 0xFFu) >> 3, g1 = ((topCol >> 8) & 0xFFu) >> 3,
                                           b1 = ((topCol >> 16) & 0xFFu) >> 3;
                            const uint32_t r2 = (belowCol & 0xFFu) >> 3, g2 = ((belowCol >> 8) & 0xFFu) >> 3,
                                           b2 = ((belowCol >> 16) & 0xFFu) >> 3;
                            const uint32_t rr = std::min(31u, (r1 * (uint32_t)eva + r2 * (uint32_t)evb) >> 4);
                            const uint32_t gg = std::min(31u, (g1 * (uint32_t)eva + g2 * (uint32_t)evb) >> 4);
                            const uint32_t bb = std::min(31u, (b1 * (uint32_t)eva + b2 * (uint32_t)evb) >> 4);
                            out[x] = 0xFF000000u | (bb << 19) | (gg << 11) | (rr << 3);
                        }
                    } else if (op == 2) {
                        const uint32_t r1 = (topCol & 0xFFu) >> 3, g1 = ((topCol >> 8) & 0xFFu) >> 3,
                                       b1 = ((topCol >> 16) & 0xFFu) >> 3;
                        const uint32_t rr = r1 + (((31u - r1) * (uint32_t)evy) >> 4);
                        const uint32_t gg = g1 + (((31u - g1) * (uint32_t)evy) >> 4);
                        const uint32_t bb = b1 + (((31u - b1) * (uint32_t)evy) >> 4);
                        out[x] = 0xFF000000u | (bb << 19) | (gg << 11) | (rr << 3);
                    } else {
                        const uint32_t r1 = (topCol & 0xFFu) >> 3, g1 = ((topCol >> 8) & 0xFFu) >> 3,
                                       b1 = ((topCol >> 16) & 0xFFu) >> 3;
                        const uint32_t rr = r1 - ((r1 * (uint32_t)evy) >> 4);
                        const uint32_t gg = g1 - ((g1 * (uint32_t)evy) >> 4);
                        const uint32_t bb = b1 - ((b1 * (uint32_t)evy) >> 4);
                        out[x] = 0xFF000000u | (bb << 19) | (gg << 11) | (rr << 3);
                    }
                }
            }
            continue;
        }

        for (int x = 0; x < kScreenWidth; x++) {
            const uint8_t ctrl = ctrlRow[x];
            const int w = (lineObj && (ctrl & 0x10)) ? wrow[x] : -1;
            int top = 5, below = 5, found = 0;
            uint32_t topCol = backdrop, belowCol = backdrop;
            const int objPrio = w >= 0 ? sObj[w].prio : 99;
            bool emitted = false;

            for (int oi = 0; oi < norder && found < 2; oi++) {
                const int bg = order[oi];
                if (!emitted && bgPrio[bg] >= objPrio) {
                    const uint32_t col = crow[x];
                    if (found == 0) {
                        top = 4;
                        topCol = col;
                    } else {
                        below = 4;
                        belowCol = col;
                    }
                    found++;
                    emitted = true;
                    if (found >= 2)
                        break;
                }
                if (!(ctrl & (1 << bg)))
                    continue;
                uint32_t px = 0;
                if (hasAffBg2 && bg == 2) {
                    int sx = (int)(((int64_t)affX0 + (int64_t)aff.pa * x) >> 8);
                    int sy = (int)(((int64_t)affY0 + (int64_t)aff.pc * x) >> 8);
                    if (aff.wrap) {
                        sx &= aff.size - 1;
                        sy &= aff.size - 1;
                    }
                    if ((unsigned)sx < (unsigned)aff.size && (unsigned)sy < (unsigned)aff.size)
                        px = bgPix[2][(size_t)(sy + affBorder) * affPitch + (size_t)(sx + affBorder)];
                } else {
                    const int sx = ((bgMosaic[bg] ? mxBase : x) + bgHofs[bg]) & bgMaskW[bg];
                    px = bgRow[bg][sx];
                }
                if (px >> 24) {
                    if (found == 0) {
                        top = bg;
                        topCol = px;
                    } else {
                        below = bg;
                        belowCol = px;
                    }
                    found++;
                }
            }
            if (w >= 0 && !emitted && found < 2) {
                const uint32_t col = crow[x];
                if (found == 0) {
                    top = 4;
                    topCol = col;
                } else {
                    below = 4;
                    belowCol = col;
                }
            }

            if (--mxRem == 0) {
                mxBase = x + 1;
                mxRem = mosX;
            }

            int op = 0;
            if (ctrl & 0x20) {
                if (top == 4 && sObj[w].semi) {
                    if (second & (1 << below))
                        op = 1;
                    else if (effect >= 2)
                        op = effect;
                } else if (first & (1 << top)) {
                    if (effect == 1 && (second & (1 << below)))
                        op = 1;
                    else if (effect >= 2)
                        op = effect;
                }
            }
            uint32_t res = topCol;
            if (op == 1) {
                const uint32_t r1 = (topCol & 0xFFu) >> 3, g1 = ((topCol >> 8) & 0xFFu) >> 3,
                               b1 = ((topCol >> 16) & 0xFFu) >> 3;
                const uint32_t r2 = (belowCol & 0xFFu) >> 3, g2 = ((belowCol >> 8) & 0xFFu) >> 3,
                               b2 = ((belowCol >> 16) & 0xFFu) >> 3;
                const uint32_t rr = std::min(31u, (r1 * (uint32_t)eva + r2 * (uint32_t)evb) >> 4);
                const uint32_t gg = std::min(31u, (g1 * (uint32_t)eva + g2 * (uint32_t)evb) >> 4);
                const uint32_t bb = std::min(31u, (b1 * (uint32_t)eva + b2 * (uint32_t)evb) >> 4);
                res = 0xFF000000u | (bb << 19) | (gg << 11) | (rr << 3);
            } else if (op == 2) {
                const uint32_t r1 = (topCol & 0xFFu) >> 3, g1 = ((topCol >> 8) & 0xFFu) >> 3,
                               b1 = ((topCol >> 16) & 0xFFu) >> 3;
                const uint32_t rr = r1 + (((31u - r1) * (uint32_t)evy) >> 4);
                const uint32_t gg = g1 + (((31u - g1) * (uint32_t)evy) >> 4);
                const uint32_t bb = b1 + (((31u - b1) * (uint32_t)evy) >> 4);
                res = 0xFF000000u | (bb << 19) | (gg << 11) | (rr << 3);
            } else if (op == 3) {
                const uint32_t r1 = (topCol & 0xFFu) >> 3, g1 = ((topCol >> 8) & 0xFFu) >> 3,
                               b1 = ((topCol >> 16) & 0xFFu) >> 3;
                const uint32_t rr = r1 - ((r1 * (uint32_t)evy) >> 4);
                const uint32_t gg = g1 - ((g1 * (uint32_t)evy) >> 4);
                const uint32_t bb = b1 - ((b1 * (uint32_t)evy) >> 4);
                res = 0xFF000000u | (bb << 19) | (gg << 11) | (rr << 3);
            }
            out[x] = res;
        }
    }

    std::fill_n(sExactRows + band.first, band.count, true);
    sExactFirst = std::min(sExactFirst, band.first);
    sExactEnd = std::max(sExactEnd, band.first + band.count);
    return true;
}

bool DrawExactRows(SDL_Renderer* renderer, int origin)
{
    if (sExactFirst >= sExactEnd)
        return true;
    if (!EnsureExact(renderer))
        return false;
    SDL_Texture* tex = sExactTex[sExactTexIdx];
    const SDL_Rect upload = { 0, sExactFirst, kScreenWidth, sExactEnd - sExactFirst };
    if (SDL_UpdateTexture(tex, &upload, sExactPixels + sExactFirst * kScreenWidth, kScreenWidth * 4) != 0 ||
        SDL_RenderSetClipRect(renderer, nullptr) != 0)
        return false;
    const bool* const end = sExactRows + sExactEnd;
    const bool* row = sExactRows + sExactFirst;
    while (row != end) {
        const bool* next = std::find(row, end, false);
        const SDL_Rect src = { 0, (int)(row - sExactRows), kScreenWidth, (int)(next - row) };
        const SDL_Rect dst = { origin, src.y, src.w, src.h };
        if (SDL_RenderCopy(renderer, tex, &src, &dst) != 0)
            return false;
        row = std::find(next, end, true);
    }
    return true;
}
#else
bool DrawBandExact(SDL_Renderer* renderer, int width, int origin, const GpuSnapshot& snap, const GpuPlan& plan,
                   const GpuBand& band, SDL_Texture* mainTarget, const BandWin& bw, const int* vis, int nvis,
                   bool obj1d)
{
    const uint16_t dispcnt = Io16(band, 0), bldcnt = Io16(band, 0x50), alpha = Io16(band, 0x52);
    const bool objOn = (dispcnt & 0x1000) != 0;
    const int effect = (bldcnt >> 6) & 3, first = bldcnt & 0x3F, second = (bldcnt >> 8) & 0x3F;
    const int eva = std::min(alpha & 0x1F, 16), evb = std::min((alpha >> 8) & 0x1F, 16),
              evy = std::min(Io16(band, 0x54) & 0x1F, 16);
    const int variant = obj1d ? 1 : 0;
    if (!EnsureAux(renderer, width))
        return false;

    // The BG layers' textures, kept for this band.
    sRegionNo++;
    Layer* layers[4] = {};
    int bgPrio[4];
    for (int bg = 0; bg < 4; bg++) {
        bgPrio[bg] = Io16(band, 8 + bg * 2) & 3;
        if (!(dispcnt & (0x100 << bg)) || (plan.affine && bg == 3))
            continue;
        layers[bg] = PrepareLayer(renderer, plan.affine && bg == 2 ? AffineCfgOf(band) : CfgOf(band, bg), snap);
        if (!layers[bg] || !FlushLayer(*layers[bg]))
            return false;
    }
    int order[4] = { 0, 1, 2, 3 };  // by priority, then BG number
    std::stable_sort(order, order + 4, [&](int a, int b) { return bgPrio[a] < bgPrio[b]; });

    // The sprite layer: the lowest OAM index with an opaque pixel wins.
    static int16_t winner[kScreenWidth * GPU_LINES];
    bool tinted = false;
    for (int y = band.first; y < band.first + band.count; y++)
        for (int x = 0; x < kScreenWidth; x++)
            winner[y * kScreenWidth + x] = -1;
    for (int k = nvis - 1; k >= 0; k--) {
        const Obj& o = sObj[vis[k]];
        tinted = tinted || o.tint;
        for (int y = std::max(o.y, band.first); y < std::min(o.y + o.h, band.first + band.count); y++)
            for (int x = std::max(o.x, 0); x < std::min(o.x + o.w, kScreenWidth); x++)
                if (ObjOpaque(o, *o.tex[variant], x, y))
                    winner[y * kScreenWidth + x] = (int16_t)vis[k];
    }

    // Per pixel: the PPU's walk over the layers (its top two) and the effect it applies.
    static uint8_t recipeAt[kScreenWidth * GPU_LINES];
    std::vector<Recipe> recipes;
    bool usesObj = false;
    for (int y = band.first; y < band.first + band.count; y++) {
        for (int x = 0; x < kScreenWidth; x++) {
            const int c = CtrlAt(bw, x, y);
            const int ctrl = c < 0 ? 0x3F : c;
            const int w = objOn && (ctrl & 0x10) ? winner[y * kScreenWidth + x] : -1;
            int top = 5, below = 5, found = 0;
            const auto consider = [&](int layer) {
                if (found == 0)
                    top = layer;
                else if (found == 1)
                    below = layer;
                found++;
            };
            bool emitted = false;
            for (int oi = 0; oi < 4 && found < 2; oi++) {
                const int bg = order[oi];
                if (w >= 0 && !emitted && bgPrio[bg] >= sObj[w].prio) {
                    consider(4);
                    emitted = true;
                    if (found >= 2)
                        break;
                }
                const Layer* l = layers[bg];
                if (!l || !(ctrl & (1 << bg)))
                    continue;
                bool opaque;
                if (plan.affine && bg == 2) {
                    const AffineBg a = AffineBgOf(band, plan);
                    int sx = (int)(((int64_t)plan.bg2RefX[y] + (int64_t)a.pa * x) >> 8),
                        sy = (int)(((int64_t)plan.bg2RefY[y] + (int64_t)a.pc * x) >> 8);
                    if (a.wrap) {
                        sx &= a.size - 1;
                        sy &= a.size - 1;
                    }
                    opaque = sx >= 0 && sx < a.size && sy >= 0 && sy < a.size &&
                             (l->pix[(size_t)(sy + l->border) * (a.size + 2 * l->border) + (size_t)(sx + l->border)] >> 24);
                } else {
                    const int mapW = l->cfg.wTiles * 8, mapH = l->cfg.hTiles * 8;
                    const uint16_t mosaic = (Io16(band, 8 + bg * 2) & 0x40) ? Io16(band, 0x4C) : 0;
                    const int sx = (x - x % ((mosaic & 15) + 1) + Io16(band, 0x10 + bg * 4)) & (mapW - 1),
                              sy = (y - y % (((mosaic >> 4) & 15) + 1) + Io16(band, 0x12 + bg * 4)) & (mapH - 1);
                    opaque = (l->pix[(size_t)sy * mapW + (size_t)sx] >> 24) != 0;
                }
                if (opaque)
                    consider(bg);
            }
            if (w >= 0 && !emitted && found < 2)
                consider(4);
            int op = 0, u = -1;
            if (ctrl & 0x20) {
                if (top == 4 && sObj[w].semi) {
                    if (second & (1 << below)) {
                        op = 1;
                        u = below;
                    } else if (effect >= 2) {
                        op = effect;
                    }
                } else if (first & (1 << top)) {
                    if (effect == 1 && (second & (1 << below))) {
                        op = 1;
                        u = below;
                    } else if (effect >= 2) {
                        op = effect;
                    }
                }
            }
            const Recipe r = { top, u, op };
            size_t id = 0;
            while (id < recipes.size() &&
                   (recipes[id].top != r.top || recipes[id].below != r.below || recipes[id].op != r.op))
                id++;
            if (id == recipes.size())
                recipes.push_back(r);
            recipeAt[y * kScreenWidth + x] = (uint8_t)id;
            usesObj = usesObj || top == 4 || u == 4;
        }
    }

    // Images of the sprite layer, in OAM order (the lowest index drawn last), raw and with
    // the tint cut to five bits.
    const SDL_Rect clip = { origin, band.first, kScreenWidth, band.count };
    const SDL_Rect strip = { 0, band.first, width, band.count };
    if (usesObj) {
        for (int q = 0; q < (tinted ? 2 : 1); q++) {
            if (!SelectTarget(renderer, sAux[1 + q], clip) || !FillTarget(renderer, clip, 0, 0, 0, 0))
                return false;
            for (int k = nvis - 1; k >= 0; k--) {
                Obj& o = sObj[vis[k]];
                SpriteTex* st = q ? PrepareSprite(renderer, snap, o, obj1d, true) : o.tex[variant];
                if (!st || SDL_SetTextureBlendMode(st->tex, SDL_BLENDMODE_BLEND) != 0 ||
                    SDL_SetTextureAlphaMod(st->tex, 255) != 0 || !DrawObjCopy(renderer, o, st->tex, origin))
                    return false;
            }
        }
    }

    if (!SelectTarget(renderer, mainTarget, clip) || !FillTarget(renderer, clip, 0, 0, 0, 255))
        return false;
    static uint32_t maskPixels[kScreenWidth * GPU_LINES];
    const SDL_Rect maskRows = { 0, band.first, kScreenWidth, band.count };
    const SDL_Rect maskDst = { origin, band.first, kScreenWidth, band.count };
    const uint32_t backdrop = Gpu_Rgb555ToAbgr(band.regs.backdrop);

    // Adds `scale`/16 of a layer's image (layer 5: the backdrop, 6: the flat colour) on the recipe's pixels.
    const auto contribute = [&](int layer, bool quant, int scale, uint32_t flat) -> bool {
        if (scale <= 0)
            return true;
        if (layer >= 5) {
            const uint32_t c = layer == 5 ? backdrop : flat;
            const bool ok = SDL_SetTextureBlendMode(sMask, SDL_BLENDMODE_ADD) == 0 &&
                            SDL_SetTextureColorMod(sMask, (Uint8)c, (Uint8)(c >> 8), (Uint8)(c >> 16)) == 0 &&
                            SDL_SetTextureAlphaMod(sMask, AlphaOf(scale)) == 0 &&
                            SDL_RenderCopy(renderer, sMask, &maskRows, &maskDst) == 0;
            // Always back to neutral, so a failure here cannot tint the cached mask's next use.
            return SDL_SetTextureColorMod(sMask, 255, 255, 255) == 0 && ok;
        }
        // The layer's image over black, kept to the recipe's pixels, then added.
        if (!SelectTarget(renderer, sAux[0], clip) || !FillTarget(renderer, clip, 0, 0, 0, 255))
            return false;
        if (layer == 4) {
            if (SDL_RenderCopy(renderer, sAux[quant && tinted ? 2 : 1], &strip, &strip) != 0)
                return false;
        } else if (plan.affine && layer == 2) {
            if (!DrawAffineBg(renderer, *layers[layer], band, plan, origin))
                return false;
        } else if (!DrawLayer(renderer, *layers[layer], layer, band, origin)) {
            return false;
        }
        if (SDL_SetTextureBlendMode(sMask, SDL_BLENDMODE_MOD) != 0 || SDL_SetTextureAlphaMod(sMask, 255) != 0 ||
            SDL_RenderCopy(renderer, sMask, &maskRows, &maskDst) != 0 || !SelectTarget(renderer, mainTarget, clip))
            return false;
        return SDL_SetTextureBlendMode(sAux[0], SDL_BLENDMODE_ADD) == 0 &&
               SDL_SetTextureAlphaMod(sAux[0], AlphaOf(scale)) == 0 &&
               SDL_RenderCopy(renderer, sAux[0], &strip, &strip) == 0 &&
               SDL_SetTextureBlendMode(sAux[0], SDL_BLENDMODE_BLEND) == 0 && SDL_SetTextureAlphaMod(sAux[0], 255) == 0;
    };

    for (size_t id = 0; id < recipes.size(); id++) {
        const Recipe& r = recipes[id];
        for (int y = band.first; y < band.first + band.count; y++)
            for (int x = 0; x < kScreenWidth; x++)
                maskPixels[y * kScreenWidth + x] = recipeAt[y * kScreenWidth + x] == id ? 0xFFFFFFFFu : 0u;
        if (SDL_UpdateTexture(sMask, &maskRows, &maskPixels[band.first * kScreenWidth], kScreenWidth * 4) != 0)
            return false;
        if (SDL_SetTextureColorMod(sMask, 255, 255, 255) != 0)
            return false;
        bool ok;
        switch (r.op) {
        case 0:
            ok = contribute(r.top, false, 16, 0);
            break;
        case 1:
            ok = contribute(r.top, true, eva, 0) && contribute(r.below, true, evb, 0);
            break;
        case 2:
            ok = contribute(r.top, true, 16 - evy, 0) && contribute(6, false, evy, 0xFFF8F8F8u);
            break;
        default:
            ok = contribute(r.top, true, 16 - evy, 0);
            break;
        }
        if (!ok)
            return false;
    }
    return SDL_SetTextureBlendMode(sMask, SDL_BLENDMODE_BLEND) == 0 && SDL_SetRenderTarget(renderer, mainTarget) == 0;
}
#endif

}  // namespace

#ifdef FE8_GPU_RENDER_TEST
void FailTextureStateAfter(int successfulCalls)
{
    sTextureStateCountdown = successfulCalls;
}
#endif

bool Draw(SDL_Renderer* renderer, int width, int origin, const GpuSnapshot& snapshot, const GpuPlan& plan, bool corrupt,
          const uint32_t* overlay)
{
    sDrawFallback = GPU_FB_RENDERER;
    if (!Begin(renderer, width))
        return false;
    sFrameNo++;
#ifdef FE8_VITA
    sExactTexIdx ^= 1;
    std::fill_n(sExactRows, GPU_LINES, false);
    sExactFirst = GPU_LINES;
    sExactEnd = 0;
#endif
    if (!sPrevBgValid || memcmp(sPrevBgVram, snapshot.vram, sizeof(sPrevBgVram)) != 0) {
        memcpy(sPrevBgVram, snapshot.vram, sizeof(sPrevBgVram));
        sBgVramGen++;
    }
    if (!sPrevBgValid || memcmp(sPrevBgPal, snapshot.palette, sizeof(sPrevBgPal)) != 0) {
        memcpy(sPrevBgPal, snapshot.palette, sizeof(sPrevBgPal));
        sBgPalGen++;
    }
    sPrevBgValid = true;
    for (int i = 0; i < 256; i++) {
        const uint32_t color = Gpu_Rgb555ToAbgr((uint16_t)(snapshot.palette[i * 2] | (snapshot.palette[i * 2 + 1] << 8)));
        sBgLut[i] = i ? color : 0;
        sBgLut4[i] = (i & 15) ? color : 0;
    }
    for (int i = 0; i < 256; i++)
        sObjLut[i] = Gpu_Rgb555ToAbgr(
            (uint16_t)(snapshot.palette[0x200 + i * 2] | (snapshot.palette[0x201 + i * 2] << 8)));
    for (int i = 0; i < 256; i++) {
        const uint32_t c = sObjLut[i];
        sObjLutTint[i] = 0xFF000000u | (((4 * ((c >> 16) & 255u) + 40u) / 5) << 16) |
                         (((4 * ((c >> 8) & 255u) + 48u) / 5) << 8) | ((4 * (c & 255u) + 255u) / 5);
        sObjLutTintQ[i] = sObjLutTint[i] & 0xFFF8F8F8u;
    }
    ParseOam(snapshot);
    bool ok = SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE) == 0;
    if (width != kScreenWidth) {
        // The columns around the picture belong to the overlay: black under it.
        ok = ok && SDL_RenderSetClipRect(renderer, nullptr) == 0 && SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255) == 0 &&
             SDL_RenderClear(renderer) == 0;
    }

    // A band is drawn inside the clip rectangle of its lines. (Vita phase: the
    // clip rectangle and, later, SDL_RenderGeometry are the calls to check on
    // the Vita's renderer.)
    const bool mergeBg2 = !corrupt && CanBatchBg2Scroll(renderer, plan);
    const GpuBand whole = mergeBg2 ? GpuBand{0, GPU_LINES, plan.band[0].regs} : GpuBand{};
    const GpuBand* bandList = plan.band;
    const uint32_t* backdropList = plan.backdrop;
    int bandListCount = plan.bandCount;
#ifdef FE8_VITA
    GpuBand splitBands[3];
    uint32_t splitBackdrops[3];
    // When a single full-screen band has semi-transparent OBJ sprites (e.g.
    // Trade/Shop SysBrownBox name plates at rows 0..19) with first==0, isolate
    // the semi-transparent rows into their own sub-band so the rest of the
    // screen stays on the hardware GPU path instead of CPU DrawBandExact.
    if (!mergeBg2 && !corrupt && plan.bandCount == 1 && plan.band[0].first == 0 && plan.band[0].count == GPU_LINES) {
        const uint16_t d0 = Io16(plan.band[0], 0);
        const uint16_t b0 = Io16(plan.band[0], 0x50);
        if ((d0 & 0x1000) && !(d0 & 0x80) && (b0 & 0x3F) == 0 && (b0 & 0x3F00) != 0) {
            int sy0 = GPU_LINES, sy1 = 0;
            for (int k = 0; k < 128; k++) {
                const Obj& o = sObj[k];
                if (!o.present || !o.semi || o.x + o.w <= 0 || o.x >= kScreenWidth)
                    continue;
                const int y0 = std::max(0, o.y);
                const int y1 = std::min((int)GPU_LINES, o.y + o.h);
                if (y0 < y1) {
                    sy0 = std::min(sy0, y0);
                    sy1 = std::max(sy1, y1);
                }
            }
            if (sy0 < sy1 && (sy1 - sy0) < GPU_LINES / 2) {
                int n = 0;
                if (sy0 > 0) {
                    splitBands[n] = GpuBand{0, sy0, plan.band[0].regs};
                    splitBackdrops[n++] = plan.backdrop[0];
                }
                splitBands[n] = GpuBand{sy0, sy1 - sy0, plan.band[0].regs};
                splitBackdrops[n++] = plan.backdrop[0];
                if (sy1 < GPU_LINES) {
                    splitBands[n] = GpuBand{sy1, GPU_LINES - sy1, plan.band[0].regs};
                    splitBackdrops[n++] = plan.backdrop[0];
                }
                bandList = splitBands;
                backdropList = splitBackdrops;
                bandListCount = n;
            }
        }
    }
#endif
    // Only the rows with the sprite priority quirk need the per-pixel compositor:
    // give them their own band, so the rest of the picture stays on the GPU.
    GpuBand quirkBands[3];
    uint32_t quirkBackdrops[3];
    if (!mergeBg2 && !corrupt && bandListCount == 1 && plan.bandCount == 1 && plan.band[0].count == GPU_LINES) {
        const uint16_t d = Io16(plan.band[0], 0);
        if ((d & 0x1000) && !(d & 0x80)) {
            int y0, y1;
            QuirkRows(d, plan.band[0], plan.affine ? 0x700 : 0xF00, &y0, &y1);
            if (y0 < y1 && y1 - y0 < GPU_LINES / 2) {
                const int edge[4] = { 0, y0, y1, GPU_LINES };
                int n = 0;
                for (int k = 0; k < 3; k++)
                    if (edge[k] < edge[k + 1]) {
                        quirkBands[n] = GpuBand{ edge[k], edge[k + 1] - edge[k], plan.band[0].regs };
                        quirkBackdrops[n++] = plan.backdrop[0];
                    }
                bandList = quirkBands;
                backdropList = quirkBackdrops;
                bandListCount = n;
            }
        }
    }
    for (int i = mergeBg2 ? -1 : 0; i < bandListCount && ok; i++) {
        const bool mergeScroll = i < 0;
        const GpuBand& band = mergeScroll ? whole : bandList[i];
        const SDL_Rect clip = { origin, band.first, kScreenWidth, band.count };
        ok = SDL_RenderSetClipRect(renderer, &clip) == 0;  // Vita phase: per-band clip rectangle

        // Backdrop colour first; layers and sprites go over it in later tasks.
        uint32_t c = backdropList[mergeScroll ? 0 : i];
        if (corrupt)
            c ^= 0x00FF00FFu;  // test hook: visibly wrong output
        const SDL_Rect fill = { origin, band.first, kScreenWidth, band.count };
        ok = ok && SDL_SetRenderDrawColor(renderer, (Uint8)c, (Uint8)(c >> 8), (Uint8)(c >> 16), 255) == 0;
        ok = ok && SDL_RenderFillRect(renderer, &fill) == 0;

        // Text BGs and sprites by priority 3 to 0: within a priority BG3
        // first (the lower BG number is on top), then the sprites (higher OAM
        // index first, so the lowest index ends on top). The oracle's test hook
        // draws no layers.
        const uint16_t dispcnt = Io16(band, 0);
        if (corrupt || (dispcnt & 0x80))
            continue;
        const bool objOn = (dispcnt & 0x1000) != 0, obj1d = (dispcnt & 0x40) != 0;
        const int variant = obj1d ? 1 : 0;
        BandWin bw;
        BuildWindows(band, &bw);

        // The sprites of this band, lowest OAM index first.
        static uint8_t objMask[kScreenWidth * GPU_LINES];
        const uint16_t mosaic = Io16(band, 0x4C);
        int vis[128], nvis = 0;
        bool complex = false;
        for (int bg = 0; bg < 4; bg++)
            complex |= (mosaic & 0xFF) && (dispcnt & (0x100 << bg)) &&
                       (Io16(band, 8 + bg * 2) & 0x40) && !(plan.affine && bg >= 2);
        for (int k = 0; objOn && k < 128 && ok; k++) {
            Obj& o = sObj[k];
            if (!o.present || o.y >= band.first + band.count || o.y + o.h <= band.first || o.x + o.w <= 0 ||
                o.x >= kScreenWidth)
                continue;
            if (o.window && !(dispcnt & 0x8000))
                continue;
            o.mosaicW = o.mosaic ? ((mosaic >> 8) & 15) + 1 : 1;
            o.mosaicH = o.mosaic ? ((mosaic >> 12) & 15) + 1 : 1;
            o.mosaicOrigin = snapshot.objMosaicOrigin;
            const SpriteTex* st = PrepareSprite(renderer, snapshot, o, obj1d);
            if (!st) {
                ok = false;
                break;
            }
            if (o.window) {
                // Rasterize coverage from the same cached opacity used for
                // sprite priority. Recipe textures below apply WINOBJ only
                // where neither rectangular window takes precedence.
                if (!bw.objMask) {
                    std::fill_n(objMask + band.first * kScreenWidth, band.count * kScreenWidth, 0);
                    bw.objMask = objMask;
                    bw.objCtrl = (Io16(band, 0x4A) >> 8) & 0x3F;
                }
                for (int y = std::max(o.y, band.first); y < std::min(o.y + o.h, band.first + band.count); y++)
                    for (int x = std::max(o.x, 0); x < std::min(o.x + o.w, kScreenWidth); x++)
                        if (ObjOpaque(o, *st, x, y))
                            objMask[y * kScreenWidth + x] = 1;
                complex = true;
            } else {
                vis[nvis++] = k;
            }
        }
        // Each window region (a distinct WININ/WINOUT control byte) is composed
        // on its own, inside its spans, from the layers it shows.
        uint8_t ctrls[8];
        int nctrl = 0;
        for (int k = 0; k < bw.n; k++)
            for (int j = 0; j < bw.seg[k].n; j++) {
                const uint8_t c = bw.seg[k].span[j].ctrl;
                bool seen = false;
                for (int m = 0; m < nctrl; m++)
                    seen = seen || ctrls[m] == c;
                if (!seen && nctrl < 8)
                    ctrls[nctrl++] = c;
            }
        for (int m = 0; m < nctrl && ok && !complex; m++) {
            const uint8_t ctrl = ctrls[m];
            // BGs this region shows (the PPU draws nothing for BG3 in the affine modes).
            const int bgs = (dispcnt >> 8) & ctrl & (plan.affine ? 0x7 : 0xF);
            const bool objs = objOn && (ctrl & 0x10) != 0 && nvis > 0;

            // The software PPU lets the lowest OAM index win a pixel whatever
            // the priorities. Sprites that sit above and below the same BGs of
            // this region layer alike, so they share one group (drawn by OAM
            // index only); the layered drawing only differs from the PPU where
            // sprites of different groups overlap on a pixel of this region.
            int group[4];
            for (int p = 0; p < 4; p++) {
                int below = 0;  // BGs of this region under a sprite of priority p
                for (int bg = 0; bg < 4; bg++)
                    below += (bgs & (1 << bg)) && (Io16(band, 8 + bg * 2) & 3) >= p;
                group[p] = p;
                for (int q = 0; q < p; q++) {
                    int belowQ = 0;
                    for (int bg = 0; bg < 4; bg++)
                        belowQ += (bgs & (1 << bg)) && (Io16(band, 8 + bg * 2) & 3) >= q;
                    if (belowQ == below) {
                        group[p] = q;
                        break;
                    }
                }
            }
            int gprio[128];
            for (int k = 0; k < nvis; k++)
                gprio[vis[k]] = group[sObj[vis[k]].prio];
            const bool fullWinCtrl = !bw.objMask && bw.n == 1 && bw.seg[0].n == 1 && bw.seg[0].span[0].ctrl == ctrl;
            for (int a = 0; objs && a < nvis && ok && !complex; a++) {
                for (int b = a + 1; b < nvis && ok && !complex; b++) {
                    const Obj &lo = sObj[vis[a]], &hi = sObj[vis[b]];
                    if (gprio[vis[a]] <= gprio[vis[b]])
                        continue;
                    const int x0 = std::max(std::max(lo.x, hi.x), 0),
                              x1 = std::min(std::min(lo.x + lo.w, hi.x + hi.w), kScreenWidth);
                    const int y0 = std::max(std::max(lo.y, hi.y), band.first),
                              y1 = std::min(std::min(lo.y + lo.h, hi.y + hi.h), band.first + band.count);
                    for (int y = y0; y < y1 && !complex; y++)
                        for (int x = x0; x < x1; x++)
                            if ((fullWinCtrl || CtrlAt(bw, x, y) == ctrl) && ObjOpaque(lo, *lo.tex[variant], x, y) &&
                                ObjOpaque(hi, *hi.tex[variant], x, y)) {
                                complex = true;  // priority quirk: the lowest OAM index wins, resolved per pixel
                                break;
                            }
                }
            }

            // The layers of this region from the back: per priority 3 to 0 the
            // BGs (BG3 first), then the sprite group of that priority.
            Item items[8];
            int nitems = 0;
            for (int priority = 3; priority >= 0 && ok && !complex; priority--) {
                for (int bg = 3; bg >= 0; bg--)
                    if ((bgs & (1 << bg)) && (Io16(band, 8 + bg * 2) & 3) == priority)
                        items[nitems++] = Item{ bg, false, false };
                bool any = false, semi = false;
                for (int k = 0; objs && k < nvis; k++)
                    if (gprio[vis[k]] == priority) {
                        any = true;
                        semi = semi || sObj[vis[k]].semi;
                    }
                if (any)
                    items[nitems++] = Item{ 4, semi, priority };
            }
            SinkInvisibleBg(band, ctrl, items, nitems);
            sRegionNo++;
            Layer* layers[8] = {};
            bool covers[8] = {};
            for (int it = 0; it < nitems && ok && !complex; it++) {
                if (items[it].bg >= 4)
                    continue;
                const bool affineBg = plan.affine && items[it].bg == 2;
                layers[it] = PrepareLayer(renderer, affineBg ? AffineCfgOf(band) : CfgOf(band, items[it].bg), snapshot);
                ok = layers[it] != nullptr;
                covers[it] = ok && (affineBg ? AffineCovers(*layers[it], band, plan)
                                             : LayerCovers(*layers[it], items[it].bg, band));
                if (ok && mergeScroll && items[it].bg == 2) {
                    covers[it] = std::all_of(plan.band, plan.band + plan.bandCount, [&](const GpuBand& slice) {
                        return LayerCovers(*layers[it], 2, slice);
                    });
                }
            }
            RegionFx fx;
            if (ok && !complex && (!PlanRegion(band, ctrl, items, nitems, covers, &fx) ||
                                   TintedEffect(band, bw, ctrl, items, covers, nitems, fx, vis, nvis, gprio, variant)))
                complex = true;  // mixed targets, two blended layers, tinted sprites ...: resolved per pixel
            if (complex)
                break;
            // Blended sprites must not overlap other sprites: the PPU blends
            // the winning sprite with the layer below the sprite layer.
            for (int a = 0; ok && !complex && a < nitems; a++) {
                if (items[a].bg != 4 || !fx.real[a])
                    continue;
                for (int x = 0; !complex && x < nvis; x++)
                    for (int y = x + 1; !complex && y < nvis; y++) {
                        const Obj &p = sObj[vis[x]], &q = sObj[vis[y]];
                        if (!fx.objFirst && !p.semi && !q.semi)
                            continue;
                        if (p.x < q.x + q.w && q.x < p.x + p.w && p.y < q.y + q.h && q.y < p.y + p.h)
                            complex = true;
                    }
            }
            if (complex)
                break;
            if (ok && fx.backdrop) {
                const uint32_t bc = fx.backdropAbgr;
                ok = SDL_SetRenderDrawColor(renderer, (Uint8)bc, (Uint8)(bc >> 8), (Uint8)(bc >> 16), 255) == 0 &&
                     ForRegion(renderer, bw, origin, ctrl, [&] { return SDL_RenderFillRect(renderer, nullptr) == 0; });
            }
            if (ok && fx.fadeAfter == -1)
                ok = DrawFade(renderer, bw, origin, ctrl, fx);
            for (int it = 0; it < nitems && ok; it++) {
                const Item& item = items[it];
                if (item.bg < 4) {
                    Layer& layer = *layers[it];
                    const bool affineBg = plan.affine && item.bg == 2;
#ifdef FE8_VITA
                    // Upload once per layer if drawing separate bands. A
                    // later SDL_UpdateTexture could flush queued band draws.
                    const bool wholeLayer = affineBg || (mergeScroll ? item.bg == 2 : bandListCount > 1);
                    const bool uploaded = wholeLayer
                                              ? FlushLayer(layer)
                                              : FlushVisibleTextLayer(layer, band, item.bg);
#else
                    const bool uploaded = FlushLayer(layer);
#endif
                    ok = uploaded && Passes(layer.tex, fx.real[it], fx.eva, fx.evb, [&] {
                        return ForRegion(renderer, bw, origin, ctrl, [&] {
                            if (mergeScroll && item.bg == 2)
                                return DrawBg2ScrollBands(renderer, layer, plan, origin);
                            return affineBg ? DrawAffineBg(renderer, layer, band, plan, origin)
                                            : DrawLayer(renderer, layer, item.bg, band, origin);
                        });
                    }) && ResetTexture(layer.tex);
                    if (!ok)
                        layer.cfgValid = false;
                } else {
                    ok = ForRegion(renderer, bw, origin, ctrl, [&] {
                        for (int k = nvis - 1; k >= 0; k--) {
                            const Obj& o = sObj[vis[k]];
                            if (gprio[vis[k]] != item.prio)
                                continue;
                            const bool blended = fx.real[it] && (o.semi || fx.objFirst);
                            SpriteTex& sprite = *o.tex[variant];
#ifdef FE8_VITA
                            if (!EnsureSpriteTexture(renderer, sprite))
                                return false;
#endif
                            SDL_Texture*& tex = sprite.tex;
                            if (!Passes(tex, blended, fx.eva, fx.evb, [&] { return DrawObjCopy(renderer, o, tex, origin); }) ||
                                !ResetTexture(tex))
                                return false;
                        }
                        return true;
                    });
                }
                if (ok && fx.fadeAfter == it)
                    ok = DrawFade(renderer, bw, origin, ctrl, fx);
            }
        }
        if (mergeScroll) {
            if (ok && !complex) {
                Gpu_StatsBg2ScrollBatch();
                break;
            }
#ifdef FE8_VITA
            // The exact compositor can reuse one sprite scan and one set of
            // layer preparations when only the BG2 horizontal scroll varies.
            if (ok) {
                ok = DrawBandExact(renderer, width, origin, snapshot, plan, band, sTarget[sPending],
                                   bw, vis, nvis, obj1d, true);
                break;
            }
#endif
            // The original bands redraw the full picture if the combined
            // blend has mixed targets or the driver rejects the geometry.
            ok = SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE) == 0;
        } else if (ok && complex) {
            ok = DrawBandExact(renderer, width, origin, snapshot, plan, band, sTarget[sPending], bw, vis, nvis, obj1d);
        }
    }
#ifdef FE8_VITA
    if (ok)
        ok = DrawExactRows(renderer, origin);
#endif
    if (ok && overlay && !corrupt)
        ok = DrawOverlay(renderer, width, overlay);
    TrimSprites();
    return End(renderer, ok);
}

int DrawFallbackReason()
{
    return sDrawFallback;
}

void Publish()
{
    if (!sPendingDrawn)
        return;
    const int freed = sPrevious;
    sPrevious = sCurrent;
    sCurrent = sPending;
    sPending = freed;
    sPendingDrawn = false;
    if (sPublished < 2)
        sPublished++;
}

SDL_Texture* Target()
{
    return sPublished >= 1 ? sTarget[sCurrent] : nullptr;
}

SDL_Texture* Previous()
{
    return sPublished >= 2 ? sTarget[sPrevious] : nullptr;
}

#ifndef FE8_VITA
bool ReadBack(SDL_Renderer* renderer, std::vector<uint32_t>* pixels, int* width, bool published)
{
    SDL_Texture* target = published ? Target() : (sPendingDrawn ? sTarget[sPending] : nullptr);
    if (!target || SDL_SetRenderTarget(renderer, target) != 0)
        return false;
    pixels->assign((size_t)sTargetW * GPU_LINES, 0);
    const int rc = SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_ABGR8888, pixels->data(), sTargetW * 4);
    const bool restored = SDL_SetRenderTarget(renderer, nullptr) == 0;
    *width = sTargetW;
    return rc == 0 && restored;
}
#endif

#ifdef FE8_VITA_TEST
SDL_Texture* PendingTarget()
{
    return sPendingDrawn ? sTarget[sPending] : nullptr;
}
#endif

void Shutdown()
{
    DestroyTargets();
#ifdef FE8_VITA
    DestroyExact();
#else
    DestroyAux();
#endif
    for (auto& kv : sSprites)
        if (kv.second.tex)
            SDL_DestroyTexture(kv.second.tex);
    sSprites.clear();
    for (Layer& l : sLayer) {
        if (l.tex)
            SDL_DestroyTexture(l.tex);
        l = Layer();
    }
    sPrevBgValid = false;
    sBgVramGen = 1;
    sBgPalGen = 1;
    if (sOverlayTex)
        SDL_DestroyTexture(sOverlayTex);
    sOverlayTex = nullptr;
}

}  // namespace gpu
