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
};

struct Layer {
    SDL_Texture* tex = nullptr;
    BgCfg cfg = {};
    bool cfgValid = false;
    uint64_t frame = 0;    // last frame this layer was checked in (with cfg)
    uint64_t lastUse = 0;  // for eviction
    std::vector<uint32_t> pix;
    std::vector<Cell> cells;
};

// Layer textures are cached per configuration (tile and map base, size,
// colour depth), not per BG number: two bands that show different maps on the
// same BG (or one map on two BGs) each keep their texture across frames.
constexpr int kLayerSlots = 8;
Layer sLayer[kLayerSlots];
uint64_t sFrameNo;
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
        if (!l.cfgValid && victim->cfgValid)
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
        SDL_SetTextureBlendMode(l.tex, SDL_BLENDMODE_BLEND);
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
            c = Cell{ entry, true, tileInfo[tile].hash, pal };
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
uint32_t sObjLut[256];  // OBJ palette as ABGR, this frame

struct Obj {
    bool present = false;    // not hidden, not the prohibited shape
    bool supported = false;  // a regular sprite
    int x = 0, y = 0, w = 0, h = 0, prio = 0;
    bool bpp8 = false, hflip = false, vflip = false;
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
        o.supported = !affine && ((a0 >> 10) & 3) == 0;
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
    key = Fnv(key, pal, o.bpp8 ? 512 : 32);
    const auto found = sSprites.find(key);
    SpriteTex* st;
    if (found != sSprites.end() && found->second.w == o.w && found->second.h == o.h) {
        st = &found->second;
    } else {
        SpriteTex fresh;
        fresh.w = o.w;
        fresh.h = o.h;
        fresh.tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, o.w, o.h);
        if (!fresh.tex)
            return nullptr;
        if (SDL_SetTextureBlendMode(fresh.tex, SDL_BLENDMODE_BLEND) != 0) {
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
                    pix[at] = sObjLut[o.bpp8 ? ci : o.bank * 16 + ci];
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

bool Draw(SDL_Renderer* renderer, int width, int origin, const GpuSnapshot& snapshot, const GpuPlan& plan, bool corrupt)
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
    ParseOam(snapshot);
    bool ok = SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE) == 0;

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

            for (int priority = 3; priority >= 0 && ok; priority--) {
                for (int bg = 3; bg >= 0 && ok; bg--) {
                    if (!(bgs & (1 << bg)) || (Io16(band, 8 + bg * 2) & 3) != priority)
                        continue;
                    const Layer* layer = PrepareLayer(renderer, CfgOf(band, bg), snapshot);
                    ok = layer && ForRegion(renderer, bw, origin, ctrl,
                                            [&] { return DrawLayer(renderer, *layer, bg, band, origin); });
                }
                bool any = false;
                for (int k = 0; objs && k < nvis; k++)
                    any = any || gprio[vis[k]] == priority;
                if (!any || !ok)
                    continue;
                ok = ForRegion(renderer, bw, origin, ctrl, [&] {
                    for (int k = nvis - 1; k >= 0; k--) {
                        const Obj& o = sObj[vis[k]];
                        if (gprio[vis[k]] != priority)
                            continue;
                        const SDL_Rect dst = { origin + o.x, o.y, o.w, o.h };
                        const int flip = (o.hflip ? SDL_FLIP_HORIZONTAL : 0) | (o.vflip ? SDL_FLIP_VERTICAL : 0);
                        if (SDL_RenderCopyEx(renderer, o.tex[variant]->tex, nullptr, &dst, 0.0, nullptr,
                                             (SDL_RendererFlip)flip) != 0)
                            return false;
                    }
                    return true;
                });
            }
        }
    }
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
        SDL_SetTextureBlendMode(sStaging, SDL_BLENDMODE_NONE);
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
    if (sStaging)
        SDL_DestroyTexture(sStaging);
    sStaging = nullptr;
    sStagingW = 0;
}

}  // namespace gpu
