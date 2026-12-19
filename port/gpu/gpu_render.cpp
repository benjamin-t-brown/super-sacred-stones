// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — GPU renderer: drawing on the SDL2 renderer.
// See gpu_render.h and docs/DESIGN-SDL2W-PORT.md section 4.
#include "gpu_render.h"

#include <string.h>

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
    if (!Begin(renderer, width))
        return false;
    sFrameNo++;
    for (int i = 0; i < 256; i++)
        sBgLut[i] = Gpu_Rgb555ToAbgr((uint16_t)(snapshot.palette[i * 2] | (snapshot.palette[i * 2 + 1] << 8)));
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

        // Text BGs, priority 3 to 0, BG3 first within a priority (the lower
        // BG number is on top). The oracle's test hook draws no layers.
        const uint16_t dispcnt = Io16(band, 0);
        for (int priority = 3; priority >= 0 && ok && !corrupt; priority--) {
            for (int bg = 3; bg >= 0 && ok; bg--) {
                if (!(dispcnt & (0x100 << bg)) || (Io16(band, 8 + bg * 2) & 3) != priority)
                    continue;
                const Layer* layer = PrepareLayer(renderer, CfgOf(band, bg), snapshot);
                ok = layer && DrawLayer(renderer, *layer, bg, band, origin);
            }
        }
    }
    return End(renderer, ok);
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
