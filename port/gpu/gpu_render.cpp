// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — GPU renderer: drawing on the SDL2 renderer.
// See gpu_render.h and docs/DESIGN-SDL2W-PORT.md section 4.
#include "gpu_render.h"

#include <string.h>

#include <algorithm>
#include <unordered_map>

namespace gpu {

namespace {

// ---- text BG layers -------------------------------------------------------
// Each text BG whole tile map (256 or 512 pixels square) is converted to an
// ABGR texture (palette lookup at conversion, colour 0 transparent). A cell
// (map entry) is converted again only when its entry, the tile bytes it shows
// or its palette bank change (compared by hash each frame); only the changed
// rows of the texture are uploaded. Scrolling is a source rectangle change.

constexpr int kMaxTiles = 64;  // map cells per side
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
    bool operator==(const BgCfg& o) const
    {
        return charBase == o.charBase && screenBase == o.screenBase && wTiles == o.wTiles && hTiles == o.hTiles &&
               bpp8 == o.bpp8;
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
    std::vector<uint32_t> pix;
    std::vector<Cell> cells;
};

// Layer textures are cached per configuration (tile and map base, size,
// colour depth), not per BG number: two bands that show different maps on the
// same BG (or one map on two BGs) each keep their texture across frames.
constexpr int kLayerSlots = 8;
Layer sLayer[kLayerSlots];
uint64_t sFrameNo;
uint64_t sRegionNo; // changes per drawn region; layers prepared for it are pinned
uint32_t sBgLut[256];  // BG palette as ABGR, this frame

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

uint64_t Fnv(uint64_t h, const uint8_t* p, size_t n)
{
    for (size_t i = 0; i < n; i++)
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
    const int width = l.cfg.wTiles * 8;
    const bool hflip = (entry & 0x400) != 0, vflip = (entry & 0x800) != 0;
    const uint32_t tile = entry & 0x3FF;
    const uint32_t bank = l.cfg.bpp8 ? 0u : (uint32_t)(entry >> 12) * 16u;
    bool full = true;
    for (int py = 0; py < 8; py++) {
        const int row = vflip ? 7 - py : py;
        uint8_t ci[8];
        if (l.cfg.bpp8) {
            VramBytes(snap, (uint32_t)l.cfg.charBase + tile * 64u + (uint32_t)row * 8u, ci, 8);
        } else {
            uint8_t packed[4];
            VramBytes(snap, (uint32_t)l.cfg.charBase + tile * 32u + (uint32_t)row * 4u, packed, 4);
            for (int i = 0; i < 4; i++) {
                ci[i * 2] = packed[i] & 0x0F;
                ci[i * 2 + 1] = packed[i] >> 4;
            }
        }
        uint32_t* dst = &l.pix[(size_t)(cy * 8 + py) * width + (size_t)cx * 8];
        for (int px = 0; px < 8; px++) {
            const uint8_t c = ci[hflip ? 7 - px : px];
            dst[px] = c ? sBgLut[bank + c] : 0u;
            full = full && c != 0;
        }
    }
    l.cells[(size_t)cy * l.cfg.wTiles + cx].full = full;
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
    l.lastUse = sFrameNo;
    l.pinned = sRegionNo;
    if (l.cfgValid && l.cfg == cfg && l.frame == sFrameNo)
        return &l;
    const int w = cfg.wTiles, h = cfg.hTiles;
    if (!l.tex || !l.cfgValid || l.cfg.wTiles != w || l.cfg.hTiles != h) {
        if (l.tex)
            SDL_DestroyTexture(l.tex);
        l.tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w * 8, h * 8);
        l.cfgValid = false;
        if (!l.tex)
            return nullptr;
        if (!SetTextureBlend(l.tex, SDL_BLENDMODE_BLEND)) {
            DiscardTexture(l.tex);
            return nullptr;
        }
        l.pix.assign((size_t)w * 8 * h * 8, 0u);
        l.cells.assign((size_t)w * h, Cell{ 0, false, 0, 0 });
    }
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
    static uint32_t stamp;
    if (++stamp == 0) {
        memset(tileStamp, 0, sizeof(tileStamp));
        memset(palStamp, 0, sizeof(palStamp));
        stamp = 1;
    }
    const uint64_t seed = 0xCBF29CE484222325ull ^ (cfg.bpp8 ? 0x8Bu : 0x4Bu);

    const int blocksPerRow = w / 32;
    int rowMin[kMaxTiles], rowMax[kMaxTiles];
    int converted = 0;
    for (int cy = 0; cy < h; cy++) {
        rowMin[cy] = -1;
        rowMax[cy] = -1;
        for (int cx = 0; cx < w; cx++) {
            const uint32_t addr = (uint32_t)cfg.screenBase +
                                  (uint32_t)((cx >> 5) + (cy >> 5) * blocksPerRow) * 0x800u +
                                  (uint32_t)((cy & 31) * 32 + (cx & 31)) * 2u;
            const uint16_t entry = addr + 1 < (uint32_t)GPU_VRAM_BYTES
                                       ? (uint16_t)(snap.vram[addr] | (snap.vram[addr + 1] << 8))
                                       : (uint16_t)0;
            const uint32_t tile = entry & 0x3FF;
            if (tileStamp[tile] != stamp) {
                tileStamp[tile] = stamp;
                uint8_t bytes[64];
                const size_t n = cfg.bpp8 ? 64 : 32;
                VramBytes(snap, (uint32_t)cfg.charBase + tile * (uint32_t)n, bytes, n);
                TileInfo& t = tileInfo[tile];
                t.hash = Fnv(seed, bytes, n);
                memset(t.used, 0, sizeof(t.used));
                for (size_t i = 0; i < n; i++) {
                    if (cfg.bpp8) {
                        t.used[bytes[i] >> 6] |= 1ull << (bytes[i] & 63);
                    } else {
                        t.used[0] |= 1ull << (bytes[i] & 0x0F);
                        t.used[0] |= 1ull << (bytes[i] >> 4);
                    }
                }
                t.used[0] &= ~1ull;
            }
            const uint32_t bank = cfg.bpp8 ? 0u : (uint32_t)(entry >> 12);
            if (palStamp[bank][tile] != stamp) {
                palStamp[bank][tile] = stamp;
                uint64_t h = seed;
                for (int i = 1; i < (cfg.bpp8 ? 256 : 16); i++)
                    if (tileInfo[tile].used[i >> 6] & (1ull << (i & 63)))
                        h = Fnv(h, snap.palette + (bank * 16 + (uint32_t)i) * 2, 2);
                palHash[bank][tile] = h;
            }
            const uint64_t pal = palHash[bank][tile];
            Cell& c = l.cells[(size_t)cy * w + cx];
            if (c.ok && c.entry == entry && c.tile == tileInfo[tile].hash && c.pal == pal)
                continue;
            c = Cell{ entry, true, tileInfo[tile].hash, pal, false };
            ConvertCell(l, snap, cx, cy, entry);
            converted++;
            if (rowMin[cy] < 0)
                rowMin[cy] = cx;
            rowMax[cy] = cx;
        }
    }

    int uploads = 0;
    bool ok = true;
    for (int cy = 0; cy < h && ok; cy++) {
        if (rowMin[cy] < 0)
            continue;
        const SDL_Rect r = { rowMin[cy] * 8, cy * 8, (rowMax[cy] - rowMin[cy] + 1) * 8, 8 };
        ok = SDL_UpdateTexture(l.tex, &r, &l.pix[(size_t)cy * 8 * w * 8 + (size_t)rowMin[cy] * 8], w * 8 * 4) == 0;
        uploads++;
    }
    Gpu_StatsBgLayer(w * h, converted, uploads);
    if (!ok)
        l.cfgValid = false;
    return ok ? &l : nullptr;
}

// Copies the visible part of a layer for a band: the source rectangle follows
// the scroll registers and wraps around the map, in up to four pieces.
bool DrawLayer(SDL_Renderer* renderer, const Layer& l, int bg, const GpuBand& band, int origin)
{
    const int mapW = l.cfg.wTiles * 8, mapH = l.cfg.hTiles * 8;
    const int sx0 = Io16(band, 0x10 + bg * 4) & (mapW - 1);
    const int sy0 = (band.first + (Io16(band, 0x12 + bg * 4) & 0x1FF)) & (mapH - 1);
    const int drawW = kScreenWidth;
    for (int y = 0, sy = sy0; y < band.count;) {
        const int rows = band.count - y < mapH - sy ? band.count - y : mapH - sy;
        for (int x = 0, sx = sx0; x < drawW;) {
            const int cols = drawW - x < mapW - sx ? drawW - x : mapW - sx;
            const SDL_Rect src = { sx, sy, cols, rows };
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

// True when every pixel the band shows of this layer is opaque, so nothing
// under the layer is ever visible there.
bool LayerCovers(const Layer& l, int bg, const GpuBand& band)
{
    const int mapW = l.cfg.wTiles * 8, mapH = l.cfg.hTiles * 8;
    const int sx0 = Io16(band, 0x10 + bg * 4) & (mapW - 1);
    const int sy0 = (band.first + (Io16(band, 0x12 + bg * 4) & 0x1FF)) & (mapH - 1);
    for (int y = sy0 >> 3; y <= ((sy0 + band.count - 1) >> 3); y++)
        for (int x = sx0 >> 3; x <= ((sx0 + kScreenWidth - 1) >> 3); x++)
            if (!l.cells[(size_t)(y % l.cfg.hTiles) * l.cfg.wTiles + (x % l.cfg.wTiles)].full)
                return false;
    return true;
}

// ---- regular sprites --------------------------------------------------------
// Each non-affine OAM entry becomes a texture of its size (tiles gathered in the
// 1D/2D mapping, 4bpp/8bpp, palette bank applied, colour 0 transparent), cached
// by content: size, depth, the tile bytes it shows and the palette entries it
// can show. Flips are SDL_RenderCopyEx flags; position is the destination rect.

struct SpriteTex {
    SDL_Texture* tex = nullptr;
    int w = 0, h = 0;
    std::vector<uint8_t> opaque;  // w * h, unflipped
    uint64_t lastUse = 0;
};

std::unordered_map<uint64_t, SpriteTex> sSprites;
uint32_t sObjLut[256];      // OBJ palette as ABGR, this frame
uint32_t sObjLutTint[256];  // the same with the host's tint (a fifth of 255, 48, 40)

struct Obj {
    bool present = false;    // not hidden, not the prohibited shape
    bool supported = false;  // a regular or semi-transparent sprite
    bool semi = false;       // semi-transparent (attr0 mode 1): a forced first target
    int x = 0, y = 0, w = 0, h = 0, prio = 0;
    bool bpp8 = false, hflip = false, vflip = false, tint = false;
    int baseTile = 0, bank = 0;
    SpriteTex* tex[2] = {};  // by DISPCNT 1D mapping flag
    bool prepared[2] = {};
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
        o.supported = !affine && ((a0 >> 10) & 3) < 2;
        o.semi = !affine && ((a0 >> 10) & 3) == 1;
        o.w = kObjWidth[shape][(a1 >> 14) & 3];
        o.h = kObjHeight[shape][(a1 >> 14) & 3];
        if (affine && (a0 & 0x200)) {
            o.w *= 2;
            o.h *= 2;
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

SpriteTex* PrepareSprite(SDL_Renderer* renderer, const GpuSnapshot& snap, Obj& o, bool obj1d)
{
    const int variant = obj1d ? 1 : 0;
    if (o.prepared[variant])
        return o.tex[variant];
    o.prepared[variant] = true;

    const int tw = o.w / 8, th = o.h / 8;
    const size_t cellBytes = o.bpp8 ? 64 : 32;
    static uint8_t bytes[64 * 64];  // the largest sprite: 64 cells of up to 64 bytes
    for (int cy = 0; cy < th; cy++) {
        for (int cx = 0; cx < tw; cx++) {
            int ti;
            if (obj1d)
                ti = o.bpp8 ? o.baseTile + (cy * tw + cx) * 2 : o.baseTile + cy * tw + cx;
            else
                ti = o.bpp8 ? o.baseTile + cy * 32 + cx * 2 : o.baseTile + cy * 32 + cx;
            VramBytes(snap, 0x10000u + (uint32_t)(uint16_t)ti * 32u, bytes + (size_t)(cy * tw + cx) * cellBytes,
                      cellBytes);
        }
    }
    const uint8_t* pal = snap.palette + 0x200 + (o.bpp8 ? 0 : o.bank * 32);
    uint64_t key = Fnv(0xCBF29CE484222325ull ^ (uint64_t)(o.w * 131 + o.h * 7 + (o.bpp8 ? 1 : 0)), bytes,
                       (size_t)(tw * th) * cellBytes);
    key = Fnv(key, pal, o.bpp8 ? 512 : 32) ^ (o.tint ? 0x7A1D5EEDull : 0);
    const auto found = sSprites.find(key);
    SpriteTex* st;
    if (found != sSprites.end() && found->second.tex && found->second.w == o.w && found->second.h == o.h) {
        st = &found->second;
    } else {
        SpriteTex fresh;
        fresh.w = o.w;
        fresh.h = o.h;
        fresh.tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, o.w, o.h);
        if (!fresh.tex)
            return nullptr;
        if (!SetTextureBlend(fresh.tex, SDL_BLENDMODE_BLEND)) {
            SDL_DestroyTexture(fresh.tex);
            return nullptr;
        }
        std::vector<uint32_t> pix((size_t)o.w * o.h, 0u);
        fresh.opaque.assign((size_t)o.w * o.h, 0);
        for (int y = 0; y < o.h; y++) {
            for (int x = 0; x < o.w; x++) {
                const uint8_t* cell = bytes + (size_t)((y / 8) * tw + x / 8) * cellBytes;
                const int px = x & 7, py = y & 7;
                uint8_t ci;
                if (o.bpp8) {
                    ci = cell[py * 8 + px];
                } else {
                    const uint8_t packed = cell[py * 4 + px / 2];
                    ci = (px & 1) ? (uint8_t)(packed >> 4) : (uint8_t)(packed & 0x0F);
                }
                const size_t at = (size_t)y * o.w + x;
                if (ci) {
                    pix[at] = (o.tint ? sObjLutTint : sObjLut)[o.bpp8 ? ci : o.bank * 16 + ci];
                    fresh.opaque[at] = 1;
                }
            }
        }
        if (SDL_UpdateTexture(fresh.tex, nullptr, pix.data(), o.w * 4) != 0) {
            SDL_DestroyTexture(fresh.tex);
            return nullptr;
        }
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

// Drops sprite textures that have not been drawn for a while.
void TrimSprites()
{
    if (sSprites.size() < 1024)
        return;
    for (auto it = sSprites.begin(); it != sSprites.end();) {
        if (it->second.lastUse + 120 < sFrameNo) {
            SDL_DestroyTexture(it->second.tex);
            it = sSprites.erase(it);
        } else {
            ++it;
        }
    }
}

bool ObjOpaque(const Obj& o, const SpriteTex& t, int sx, int sy)
{
    const int x = o.hflip ? o.w - 1 - (sx - o.x) : sx - o.x;
    const int y = o.vflip ? o.h - 1 - (sy - o.y) : sy - o.y;
    return t.opaque[(size_t)y * o.w + x] != 0;
}

// ---- windows -----------------------------------------------------------------
// WIN0/WIN1 split a band into line segments (the window's vertical span starts
// or ends inside the band) and each segment into column spans with one control
// byte (WININ/WINOUT layer enables). A layer is drawn once per run of spans
// that show it, inside that run's clip rectangle.

struct Span {
    int x0, x1;
    uint8_t ctrl;
};
struct Seg {
    int y0, y1, n;
    Span span[6];
};
struct BandWin {
    int n;
    Seg seg[6];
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
        s.span[0] = Span{ 0, kScreenWidth, 0x3F };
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
            for (int w = 1; w >= 0; w--) {  // WIN0 wins over WIN1
                if (!active[w])
                    continue;
                const bool in = hwrap[w] ? (x >= left[w] || x < right[w]) : (x >= left[w] && x < right[w]);
                if (in)
                    c = ctrl[w];
            }
            s.span[s.n++] = Span{ xs[j], xs[j + 1], c };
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
                return s.span[j].ctrl;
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
            reals++;
        } else if (seconds != 0) {
            return false;
        }
    }
    if (reals > 1 || (reals == 1 && fx->eva + fx->evb < 16))
        return false;
    if (effect == 1 && (first & 0x20) && (second & 0x20)) {
        const uint16_t c = band.regs.backdrop;
        // A blended layer over the (blended) backdrop would blend with a colour a
        // little off the raw backdrop the PPU uses; fine when that is small.
        if (reals) {
            const int top = std::max(std::max(c & 0x1F, (c >> 5) & 0x1F), (c >> 10) & 0x1F) * 8;
            if (fx->evb * std::max(fx->eva + fx->evb - 16, 0) * top > 3 * 256)
                return false;
        }
        uint32_t out = 0xFF000000u;
        for (int ch = 0; ch < 3; ch++) {
            const int v = (c >> (ch * 5)) & 0x1F;
            out |= (uint32_t)(std::min(31, (v * fx->eva + v * fx->evb) >> 4) << 3) << (ch * 8);
        }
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

int sDrawFallback;  // why the last Draw returned false (GPU_FB_*)

// Three native-resolution targets (see gpu_render.h): roles rotate on Publish.
SDL_Texture* sTarget[3];
int sPending, sCurrent = 1, sPrevious = 2;
int sPublished;  // 0, 1 or 2+: how many of current/previous hold a picture
bool sPendingDrawn;
int sTargetW;
SDL_Texture* sStaging;  // software frame upload for UploadSoftware
int sStagingW;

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
    for (int i = 0; i < 256; i++)
        sBgLut[i] = Gpu_Rgb555ToAbgr((uint16_t)(snapshot.palette[i * 2] | (snapshot.palette[i * 2 + 1] << 8)));
    for (int i = 0; i < 256; i++)
        sObjLut[i] = Gpu_Rgb555ToAbgr(
            (uint16_t)(snapshot.palette[0x200 + i * 2] | (snapshot.palette[0x201 + i * 2] << 8)));
    for (int i = 0; i < 256; i++) {
        const uint32_t c = sObjLut[i];
        sObjLutTint[i] = 0xFF000000u | (((4 * ((c >> 16) & 255u) + 40u) / 5) << 16) |
                         (((4 * ((c >> 8) & 255u) + 48u) / 5) << 8) | ((4 * (c & 255u) + 255u) / 5);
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
    for (int i = 0; i < plan.bandCount && ok; i++) {
        const GpuBand& band = plan.band[i];
        const SDL_Rect clip = { origin, band.first, kScreenWidth, band.count };
        ok = SDL_RenderSetClipRect(renderer, &clip) == 0;  // Vita phase: per-band clip rectangle

        // Backdrop colour first; layers and sprites go over it in later tasks.
        uint32_t c = plan.backdrop[i];
        if (corrupt)
            c ^= 0x00FF00FFu;  // test hook: visibly wrong output
        const SDL_Rect fill = { origin, band.first, kScreenWidth, band.count };
        ok = ok && SDL_SetRenderDrawColor(renderer, (Uint8)c, (Uint8)(c >> 8), (Uint8)(c >> 16), 255) == 0;
        ok = ok && SDL_RenderFillRect(renderer, &fill) == 0;

        // Text BGs and sprites by priority 3 to 0: within a priority BG3
        // first (the lower BG number is on top), then the sprites (higher OAM
        // index first, so the lowest index ends on top). The oracle's test hook
        // draws no layers.
        if (corrupt)
            continue;
        const uint16_t dispcnt = Io16(band, 0);
        const bool objOn = (dispcnt & 0x1000) != 0, obj1d = (dispcnt & 0x40) != 0;
        const int variant = obj1d ? 1 : 0;
        BandWin bw;
        BuildWindows(band, &bw);

        // The sprites of this band, lowest OAM index first.
        int vis[128], nvis = 0;
        for (int k = 0; objOn && k < 128 && ok; k++) {
            Obj& o = sObj[k];
            if (!o.present || o.y >= band.first + band.count || o.y + o.h <= band.first || o.x + o.w <= 0 ||
                o.x >= kScreenWidth)
                continue;
            if (!o.supported || !PrepareSprite(renderer, snapshot, o, obj1d)) {
                ok = false;
                break;
            }
            vis[nvis++] = k;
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
        for (int m = 0; m < nctrl && ok; m++) {
            const uint8_t ctrl = ctrls[m];
            const int bgs = (dispcnt >> 8) & ctrl & 0xF;  // BGs this region shows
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
            for (int a = 0; objs && a < nvis && ok; a++) {
                for (int b = a + 1; b < nvis && ok; b++) {
                    const Obj &lo = sObj[vis[a]], &hi = sObj[vis[b]];
                    if (gprio[vis[a]] <= gprio[vis[b]])
                        continue;
                    const int x0 = std::max(std::max(lo.x, hi.x), 0),
                              x1 = std::min(std::min(lo.x + lo.w, hi.x + hi.w), kScreenWidth);
                    const int y0 = std::max(std::max(lo.y, hi.y), band.first),
                              y1 = std::min(std::min(lo.y + lo.h, hi.y + hi.h), band.first + band.count);
                    for (int y = y0; y < y1 && ok; y++)
                        for (int x = x0; x < x1; x++)
                            if (CtrlAt(bw, x, y) == ctrl && ObjOpaque(lo, *lo.tex[variant], x, y) &&
                                ObjOpaque(hi, *hi.tex[variant], x, y)) {
                                ok = false;  // priority quirk: the software frame is used
                                sDrawFallback = GPU_FB_SPRITE_ORDER;
                                break;
                            }
                }
            }

            // The layers of this region from the back: per priority 3 to 0 the
            // BGs (BG3 first), then the sprite group of that priority.
            Item items[8];
            int nitems = 0;
            for (int priority = 3; priority >= 0 && ok; priority--) {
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
            sRegionNo++;
            Layer* layers[8] = {};
            bool covers[8] = {};
            for (int it = 0; it < nitems && ok; it++) {
                if (items[it].bg >= 4)
                    continue;
                layers[it] = PrepareLayer(renderer, CfgOf(band, items[it].bg), snapshot);
                ok = layers[it] != nullptr;
                covers[it] = ok && LayerCovers(*layers[it], items[it].bg, band);
            }
            RegionFx fx;
            if (ok && (!PlanRegion(band, ctrl, items, nitems, covers, &fx) ||
                       TintedEffect(band, bw, ctrl, items, covers, nitems, fx, vis, nvis, gprio, variant))) {
                ok = false;
                sDrawFallback = GPU_FB_COLOR_EFFECT;
            }
            // Blended sprites must not overlap other sprites: the PPU blends
            // the winning sprite with the layer below the sprite layer.
            for (int a = 0; ok && a < nitems; a++) {
                if (items[a].bg != 4 || !fx.real[a])
                    continue;
                for (int x = 0; ok && x < nvis; x++)
                    for (int y = x + 1; ok && y < nvis; y++) {
                        const Obj &p = sObj[vis[x]], &q = sObj[vis[y]];
                        if (p.x < q.x + q.w && q.x < p.x + p.w && p.y < q.y + q.h && q.y < p.y + p.h) {
                            ok = false;
                            sDrawFallback = GPU_FB_SPRITE_ORDER;
                        }
                    }
            }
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
                    ok = Passes(layer.tex, fx.real[it], fx.eva, fx.evb, [&] {
                        return ForRegion(renderer, bw, origin, ctrl,
                                         [&] { return DrawLayer(renderer, layer, item.bg, band, origin); });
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
                            const SDL_Rect dst = { origin + o.x, o.y, o.w, o.h };
                            const int flip = (o.hflip ? SDL_FLIP_HORIZONTAL : 0) | (o.vflip ? SDL_FLIP_VERTICAL : 0);
                            SDL_Texture*& tex = o.tex[variant]->tex;
                            if (!Passes(tex, blended, fx.eva, fx.evb, [&] {
                                    return SDL_RenderCopyEx(renderer, tex, nullptr, &dst, 0.0, nullptr,
                                                            (SDL_RendererFlip)flip) == 0;
                                }) || !ResetTexture(tex))
                                return false;
                        }
                        return true;
                    });
                }
                if (ok && fx.fadeAfter == it)
                    ok = DrawFade(renderer, bw, origin, ctrl, fx);
            }
        }
    }
    if (ok && overlay && !corrupt)
        ok = DrawOverlay(renderer, width, overlay);
    TrimSprites();
    return End(renderer, ok);
}

int DrawFallbackReason()
{
    return sDrawFallback;
}

bool UploadSoftware(SDL_Renderer* renderer, int width, const uint32_t* abgr)
{
    if (!sStaging || sStagingW != width) {
        if (sStaging)
            SDL_DestroyTexture(sStaging);
        sStaging = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, width, GPU_LINES);
        sStagingW = sStaging ? width : 0;
        if (!sStaging)
            return false;
        if (!SetTextureBlend(sStaging, SDL_BLENDMODE_NONE)) {
            DiscardTexture(sStaging);
            sStagingW = 0;
            return false;
        }
    }
    if (SDL_UpdateTexture(sStaging, nullptr, abgr, width * 4) != 0 || !Begin(renderer, width))
        return false;
    bool ok = SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE) == 0;
    ok = ok && SDL_RenderCopy(renderer, sStaging, nullptr, nullptr) == 0;
    return End(renderer, ok);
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

bool ReadBack(SDL_Renderer* renderer, std::vector<uint32_t>* pixels, int* width)
{
    if (!sPendingDrawn || !sTarget[sPending] || SDL_SetRenderTarget(renderer, sTarget[sPending]) != 0)
        return false;
    pixels->assign((size_t)sTargetW * GPU_LINES, 0);
    const int rc = SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_ABGR8888, pixels->data(), sTargetW * 4);
    const bool restored = SDL_SetRenderTarget(renderer, nullptr) == 0;
    *width = sTargetW;
    return rc == 0 && restored;
}

void Shutdown()
{
    DestroyTargets();
    for (auto& kv : sSprites)
        SDL_DestroyTexture(kv.second.tex);
    sSprites.clear();
    for (Layer& l : sLayer) {
        if (l.tex)
            SDL_DestroyTexture(l.tex);
        l = Layer();
    }
    if (sOverlayTex)
        SDL_DestroyTexture(sOverlayTex);
    sOverlayTex = nullptr;
    if (sStaging)
        SDL_DestroyTexture(sStaging);
    sStaging = nullptr;
    sStagingW = 0;
}

}  // namespace gpu
