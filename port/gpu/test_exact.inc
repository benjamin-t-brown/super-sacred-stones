// ---- colour effects the layered passes cannot draw, sprite priority quirk, tinted sprites --------
// The exact path (per-pixel recipes, see gpu_render.cpp) against a per-pixel reference written
// from the PPU's rules (port/ppu/src/mode1.c): layers ordered by priority, the lowest OAM index
// winning the sprite layer, the effect on the top pixel and the one below, 5-bit arithmetic.

struct ExSprite {
    int x, y, size, prio;  // size 8 or 16
    int mode;              // 0 normal, 1 semi-transparent
    int colour;            // OBJ palette index of its solid pixels
    bool tint;
};

struct ExScene {
    uint16_t layers;  // DISPCNT bits 8..12 (BG0..BG2, OBJ)
    int bgPrio[3];
    uint16_t bldcnt, alpha, bldy;
    std::vector<ExSprite> sprites;
    uint16_t backdrop = 0x2B6A;
    int bg0Colour = -1; // optional RGB555 override for all opaque BG0 pixels
};

constexpr int kExBgScroll[3][2] = { { 5, 3 }, { 0, 0 }, { 11, 6 } };

// The BG pattern: a tile per cell (solid colour 1..3, tile 3 half transparent, 0 transparent).
int ExTile(int bg, int cx, int cy)
{
    switch (bg) {
    case 0: return 1 + ((cx / 3 + cy / 2) % 3);
    case 1: return (cx + cy * 2) % 4;
    default: return ((cx / 2 + cy) % 5) % 4;
    }
}

uint32_t ExBg(int bg, int x, int y)
{
    const int mx = (x + kExBgScroll[bg][0]) & 255, my = (y + kExBgScroll[bg][1]) & 255;
    const int tile = ExTile(bg, mx >> 3, my >> 3);
    if (tile == 0 || (tile == 3 && (mx & 7) >= 4))
        return 0;
    return Abgr(bg * 16 + tile);
}

uint32_t ExTint(uint32_t c)
{
    const uint32_t r = (4 * (c & 255) + 255) / 5, g = (4 * ((c >> 8) & 255) + 48) / 5,
                   b = (4 * ((c >> 16) & 255) + 40) / 5;
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

uint32_t ExBlend(uint32_t t, uint32_t b, int eva, int evb)
{
    uint32_t out = 0xFF000000u;
    for (int ch = 0; ch < 3; ch++) {
        const int a = (int)((t >> (ch * 8)) & 255) >> 3, c = (int)((b >> (ch * 8)) & 255) >> 3;
        out |= (uint32_t)std::min(31, (a * eva + c * evb) >> 4) << 3 << (ch * 8);
    }
    return out;
}

uint32_t ExFade(uint32_t c, int evy, bool brighten)
{
    uint32_t out = 0xFF000000u;
    for (int ch = 0; ch < 3; ch++) {
        const int v = (int)((c >> (ch * 8)) & 255) >> 3;
        out |= (uint32_t)(brighten ? v + (((31 - v) * evy) >> 4) : v - ((v * evy) >> 4)) << 3 << (ch * 8);
    }
    return out;
}

uint32_t ExPixel(const ExScene& sc, int x, int y)
{
    const int eva = std::min(sc.alpha & 31, 16), evb = std::min((sc.alpha >> 8) & 31, 16),
              evy = std::min((int)sc.bldy & 31, 16);
    const int effect = (sc.bldcnt >> 6) & 3;
    // The sprite layer: the lowest OAM index with a pixel here, whatever the priorities.
    const ExSprite* obj = nullptr;
    if (sc.layers & 0x10)
        for (const ExSprite& s : sc.sprites)
            if (x >= s.x && x < s.x + s.size && y >= s.y && y < s.y + s.size) {
                obj = &s;
                break;
            }
    struct Item {
        int id;
        uint32_t colour;
    };
    Item item[5];
    int n = 0;
    for (int prio = 0; prio < 4; prio++) {
        if (obj && obj->prio == prio)
            item[n++] = { 4, ExTint(Abgr(256 + obj->colour)) * (obj->tint ? 1u : 0u) +
                                 (obj->tint ? 0u : Abgr(256 + obj->colour)) };
        for (int bg = 0; bg < 3; bg++)
            if ((sc.layers & (1 << bg)) && sc.bgPrio[bg] == prio)
                if (const uint32_t c = ExBg(bg, x, y))
                    item[n++] = { bg, c };
    }
    // (A sprite of a priority above every BG of its priority class comes first: ties favour the sprite.)
    const uint32_t backdrop = Abgr(0);
    const Item top = n > 0 ? item[0] : Item{ 5, backdrop };
    const Item below = n > 1 ? item[1] : Item{ 5, backdrop };
    const bool semi = top.id == 4 && obj->mode == 1;
    const int first = sc.bldcnt & 0x3F, second = (sc.bldcnt >> 8) & 0x3F;
    if (semi) {
        if (second & (1 << below.id))
            return ExBlend(top.colour, below.colour, eva, evb);
        if (effect >= 2)
            return ExFade(top.colour, evy, effect == 2);
    } else if (first & (1 << top.id)) {
        if (effect == 1 && (second & (1 << below.id)))
            return ExBlend(top.colour, below.colour, eva, evb);
        if (effect >= 2)
            return ExFade(top.colour, evy, effect == 2);
    }
    return top.colour;
}

// Draws the scene on the GPU path and compares every pixel with the reference: `tolerance` where an
// effect applies could differ by the 5-bit truncation, exact elsewhere (checked by the reference's op).
void CheckExactScene(SDL_Renderer* r, const ExScene& sc, const char* what)
{
    static GpuPlan plan;
    memset(sVram, 0, sizeof(sVram));
    memset(sOam, 0, sizeof(sOam));
    // BG tiles 1..3 (char base 0): solid colour 1..3 (tile 3: left half only). OBJ tiles (char base 0x10000).
    for (int t = 1; t <= 3; t++)
        for (int row = 0; row < 8; row++)
            for (int b = 0; b < 4; b++) {
                const int colour = t;
                const int left = colour, right = (t == 3 && b >= 2) ? 0 : colour;
                sVram[t * 32 + row * 4 + b] = (uint8_t)(left | (right << 4));
            }
    // The BG pattern's colour 3 half: pixels 0..3 opaque, 4..7 transparent.
    for (int row = 0; row < 8; row++)
        for (int b = 0; b < 4; b++)
            sVram[3 * 32 + row * 4 + b] = (uint8_t)(b < 2 ? 0x33 : 0x00);
    // Each BG uses its own palette bank-0 entries: colour t of BG bg is entry bg * 16 + t (palette bank bg).
    for (int bg = 0; bg < 3; bg++)
        for (int cy = 0; cy < 32; cy++)
            for (int cx = 0; cx < 32; cx++)
                Put16(sVram, (8 + bg * 2) * 0x800 + (cy * 32 + cx) * 2,
                      (uint16_t)(ExTile(bg, cx, cy) | (bg << 12)));
    for (int i = 0; i < 256; i++)
        Put16(sPalette, i * 2, (uint16_t)((i * 3571 + 977) & 0x7FFF));
    Put16(sPalette, 0, sc.backdrop);
    if (sc.bg0Colour >= 0)
        for (int i = 1; i <= 3; i++)
            Put16(sPalette, i * 2, (uint16_t)sc.bg0Colour);
    bool tinted[128] = {};
    for (size_t k = 0; k < sc.sprites.size(); k++) {
        const ExSprite& s = sc.sprites[k];
        const int tilesPerSide = s.size / 8, base = 8 + (int)k * 4;
        for (int t = 0; t < tilesPerSide * tilesPerSide; t++)
            for (int i = 0; i < 32; i++)
                sVram[0x10000 + (base + t) * 32 + i] = (uint8_t)(s.colour | (s.colour << 4));
        Put16(sOam, (int)k * 8, (uint16_t)((s.y & 255) | (s.mode << 10) | (s.size == 16 ? 0x4000 * 0 : 0)));
        Put16(sOam, (int)k * 8 + 2, (uint16_t)((s.x & 511) | (s.size == 16 ? 0x4000 : 0)));
        Put16(sOam, (int)k * 8 + 4, (uint16_t)(base | (s.prio << 10)));
        tinted[k] = s.tint;
    }
    for (size_t k = sc.sprites.size(); k < 128; k++)
        Put16(sOam, (int)k * 8, 0x0200);
    uint8_t io[0x400] = {};
    for (int line = 0; line < GPU_LINES; line++) {
        Put16(io, 0, (uint16_t)(0x0040 | sc.layers << 8));
        for (int bg = 0; bg < 3; bg++) {
            Put16(io, 8 + bg * 2, (uint16_t)(((8 + bg * 2) << 8) | sc.bgPrio[bg]));
            Put16(io, 0x10 + bg * 4, (uint16_t)kExBgScroll[bg][0]);
            Put16(io, 0x12 + bg * 4, (uint16_t)kExBgScroll[bg][1]);
        }
        Put16(io, 0x50, sc.bldcnt);
        Put16(io, 0x52, sc.alpha);
        Put16(io, 0x54, sc.bldy);
        SnapLine(line, io, sPalette);
    }
    Gpu_SnapshotEnd(sVram, sPalette, sOam);
    Gpu_SnapshotObjTint(tinted);
    CHECK(Gpu_PlanFrame(Gpu_Snapshot(), false, &plan));
    const bool drawn = gpu::Draw(r, 240, 0, *Gpu_Snapshot(), plan, false, nullptr);
    if (!drawn) {
        printf("FAIL %s: not drawn (reason %d): %s\n", what, gpu::DrawFallbackReason(), SDL_GetError());
        sFailures++;
        return;
    }
    std::vector<uint32_t> px;
    int w = 0;
    CHECK(gpu::ReadBack(r, &px, &w) && w == 240);
    gpu::Publish();
    int bad = 0;
    // The production oracle's per-pixel tolerance: the blend mask's pixels get GPU_TOLERANCE_BLEND, the rest are exact.
    static uint8_t blendMask[240 * GPU_LINES];
    Gpu_BlendMask(Gpu_Snapshot(), &plan, blendMask);
    for (int y = 0; y < GPU_LINES; y++)
        for (int x = 0; x < 240; x++) {
            const uint32_t want = ExPixel(sc, x, y);
            if (!Near(px[(size_t)y * 240 + x], want, blendMask[y * 240 + x] ? GPU_TOLERANCE_BLEND : GPU_TOLERANCE) &&
                bad++ == 0)
                printf("  %s: first difference at %d,%d: gpu %08X want %08X\n", what, x, y, px[(size_t)y * 240 + x],
                       want);
        }
    if (bad)
        printf("FAIL %s: %d pixels differ\n", what, bad);
    sFailures += bad != 0;
}

void CheckExactEffects(SDL_Renderer* r)
{
    // Opaque 16x16 sprites around (60..110, 50..90), some overlapping across priorities.
    const std::vector<ExSprite> quirk = { { 60, 50, 16, 2, 0, 5, false }, { 68, 56, 16, 0, 0, 7, false },
                                          { 100, 50, 8, 3, 0, 9, false } };
    const std::vector<ExSprite> mixed = { { 60, 50, 16, 1, 1, 5, false }, { 72, 58, 16, 0, 0, 7, false },
                                          { 100, 50, 16, 2, 1, 9, false }, { 106, 56, 8, 0, 1, 11, false } };
    const std::vector<ExSprite> tintedSprites = { { 60, 50, 16, 1, 1, 5, true }, { 100, 50, 16, 0, 0, 7, true },
                                                  { 140, 70, 16, 2, 0, 9, false } };
    const ExScene scenes[] = {
        // sprite priority quirk: the lowest OAM index wins whatever the priorities
        { 0x1F & 0x17, { 1, 2, 3 }, 0, 0x10, 0, quirk },
        { 0x1F & 0x17, { 3, 0, 2 }, 0, 0x10, 0, quirk },
        // alpha: first target BG0 over BG1 (not a second target) over BG2 (second); two blended layers
        { 0x07, { 0, 1, 2 }, (uint16_t)(0x0041 | 0x0400), 0x0A06, 0, {} },
        { 0x07, { 0, 1, 2 }, (uint16_t)(0x0043 | 0x0700 | 0x2000), 0x0808, 0, {} },
        // EVA + EVB < 16
        { 0x03, { 1, 0, 3 }, (uint16_t)(0x0041 | 0x0200), 0x0405, 0, {} },
        // the backdrop blended with itself (first and second target) where BG1 is transparent
        { 0x02, { 0, 0, 0 }, (uint16_t)(0x0061 | 0x2000), 0x0405, 0, {} },
        // BG0 blends against the raw backdrop, which self-blends only through the tile gaps.
        { 0x01, { 0, 0, 0 }, 0x2061, 0x060B, 0, {}, 16, 13 },
        // the backdrop as a first target (BG1 transparent cells show it) and brighten with partial targets
        { 0x07, { 1, 0, 2 }, (uint16_t)(0x0060 | 0x0600 | 0x2000), 0x0A06, 0, {} },
        { 0x07, { 0, 1, 2 }, (uint16_t)(0x0082), 0x0000, 9, {} },
        { 0x07, { 2, 0, 1 }, (uint16_t)(0x00C5 | 0), 0x0000, 7, {} },
        // sprites: semi-transparent over mixed layers, other sprites overlapping them
        { 0x17, { 1, 2, 3 }, (uint16_t)(0x0041 | 0x0600), 0x0C04, 0, mixed },
        { 0x17, { 1, 0, 2 }, (uint16_t)(0x0080 | 0x0400), 0x0C04, 6, mixed },
        { 0x17, { 2, 0, 1 }, (uint16_t)(0x0090 | 0x0600), 0x0808, 0, mixed },
        // tinted sprites: plain, first target of alpha and of a fade, semi-transparent
        { 0x17, { 1, 2, 3 }, 0, 0x10, 0, tintedSprites },
        { 0x17, { 1, 2, 3 }, (uint16_t)(0x0050 | 0x0600), 0x1000, 0, tintedSprites },
        { 0x17, { 1, 2, 3 }, (uint16_t)(0x0090), 0x0000, 0, tintedSprites },
        { 0x17, { 1, 2, 3 }, (uint16_t)(0x00D0), 0x0000, 5, tintedSprites },
        { 0x17, { 1, 0, 3 }, (uint16_t)(0x2000 | 0x0001), 0x0A06, 0, tintedSprites },
    };
    int n = 0;
    for (const ExScene& sc : scenes) {
        char name[48];
        snprintf(name, sizeof(name), "exact scene %d", n++);
        CheckExactScene(r, sc, name);
    }
}

