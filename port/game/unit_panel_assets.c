// SPDX-License-Identifier: GPL-3.0-or-later
#include "global.h"
#include "anime.h"
#include "banim_data.h"
#include "bm.h"
#include "bmunit.h"
#include "bmitem.h"
#include "event.h"
#include "ekrbattle.h"
#include "mapanim.h"
#include "prepscreen.h"
#include "statscreen.h"
#include "worldmap.h"
#include "fontgrp.h"
#include "icon.h"
#include "face.h"
#include "bmlib.h"
#include "port/eu.h"
#include "port/screen2.h"
#include "port/unit_panel_assets.h"
#include "port/mapbattle.h"
#include "port/widescreen.h"
#include "../include/port_assets.h"

#pragma clang section bss = "" data = ""

extern long long banim_number;
extern DataBlockHead banim_pal_head;
extern struct ProcCmd CONST_DATA ProcScr_GameOverScreen[];

#define ART_WIDTH 192
#define ART_HEIGHT 192

struct Art {
    int id, uniquePal, factionPal;
    int width, height;
    u32 pixels[ART_WIDTH * ART_HEIGHT];
};

static struct Art sArt[8];
static unsigned sNextArt;
static u8 sScript[0x2A00], sOam[0x5800], sSheet[0x2000], sPalette[0x100];
static u32 sCanvas[ART_WIDTH * ART_HEIGHT];
static struct PortPanelGlyph sGlyphs[256];
static bool8 sGlyphsReady;
static u32 sMapBattleNums[10][8 * 8];
static bool8 sMapBattleNumsReady;
static u32 sIcons[224][16 * 16];
static bool8 sIconReady[ARRAY_COUNT(sIcons)];

struct Portrait {
    int fid; // 0: free slot
    bool8 ok;
    u32 pixels[PORT_PORTRAIT_W * PORT_PORTRAIT_H];
};
static struct Portrait sPortraits[4];
static unsigned sNextPortrait;

extern struct ProcCmd gProc_BMapMain[];
extern struct ProcCmd gProcScr_PlayerPhase[];

static bool8 sChapterControlActive;
static int sChapterControlIndex = -1;

void Port_WidePanelReset(void)
{
    sChapterControlActive = FALSE;
    sChapterControlIndex = -1;
}

unsigned char Port_WidePanelDocked(void)
{
    if (Proc_Find(gProc_BMapMain) == NULL) {
        sChapterControlActive = FALSE;
        sChapterControlIndex = -1;
        return 0;
    }
    if (gPlaySt.chapterIndex != sChapterControlIndex) {
        sChapterControlActive = FALSE;
        sChapterControlIndex = gPlaySt.chapterIndex;
    }
    // A resumed suspend is already mid-chapter: dock from the first fade-in
    // frame instead of popping the sidebar in once the player phase starts.
    if (Proc_Find(gProcScr_PlayerPhase) != NULL ||
        (gBmSt.just_resumed && gPlaySt.chapterTurnNumber >= 1))
        sChapterControlActive = TRUE;
    return sChapterControlActive && Port_WidePanelMapDockable();
}

// Whether a battle-map frame may show docked even before player control:
// map cutscenes and the map fading in after a skipped intro dock right away
// (no shift when the player phase starts), while title cards and
// background-image scenes, which never draw the map, stay centered.
unsigned char Port_WidePanelMapDockable(void)
{
    return Proc_Find(gProc_BMapMain) != NULL &&
        !Proc_Find(gProcScr_StatScreen) &&
        !Proc_Find(ProcScr_WorldMapMain) && !Proc_Find(ProcScr_GameOverScreen);
}

unsigned char Port_StatScreenActive(void)
{
    return Proc_Find(gProcScr_StatScreen) != NULL;
}

unsigned char Port_WideChapterIntroActive(void)
{
    return Proc_Find(gProcScr_ChapterIntro) != NULL ||
        Proc_Find(gProcScr_ChapterIntroTitleOnly) != NULL ||
        Proc_Find(ProcScr_GameOverScreen) != NULL;
}

unsigned char Port_UnitPanelWindowColor(void)
{
    return gPlaySt.config.windowColor & 3;
}

unsigned char Port_WidePanelEligible(void)
{
    // Map-only battles keep the sidebar (it shows the live matchup card)
    // unless the readout is turned off; full battle animations still blank it.
    const bool8 mapBattle = Proc_Find(ProcScr_MapAnimBattle) || Proc_Find(ProcScr_MapAnimEventBattle);
    if (mapBattle && !Port_MapBattleEnabled())
        return FALSE;
    const bool8 prepMap = Proc_Find(gProcScr_SALLYCURSOR) != NULL &&
        !Proc_Find(ProcScr_PrepMenu) && Port_WidePanelMapDockable();
    return (Port_WidePanelDocked() || prepMap) &&
        (!EventEngineExists() || Proc_Find(ProcScr_MapAnimEventBattle)) && !BattleEventEngineExists() &&
        !Proc_Find(gProcScr_ChapterIntro) && !Proc_Find(gProcScr_ChapterIntroTitleOnly) &&
        !Proc_Find(gProc_ekrBattle) && !Proc_Find(gProc_ekrBattleDeamon) &&
        !Proc_Find(ProcScr_MapAnimEnd);
}

void Port_UnitPanelBattleInfo(struct PortS2Detail *out, struct Unit *unit)
{
    const struct BattleAnimDef *def = GBA_GET(const struct BattleAnimDef *, unit->pClassData->pBattleAnimDef);
    const u16 weapon = GetUnitEquippedWeapon(unit);
    int definitionIndex;
    const u16 id = GetBattleAnimationId_WithUnique(unit, def, weapon, &definitionIndex);

    // The resolver returns a zero-based index and writes the definition slot.
    // FE8 keeps the unique palette in a separate character/class table.
    out->banimId = id != (u16)-1 ? id + 1 : 0;
    out->banimPalId = -1;
    if (!out->banimId && !weapon && def && def->wtype)
        out->banimId = def->index;
#ifdef FE8_GAME_CERULEAN
    out->banimPalId = CcGetBanimUniquePalette(UNIT_CHAR_ID(unit), UNIT_CLASS_ID(unit));
#else
    if (UNIT_CHAR_ID(unit) != 0) {
        const int pid = UNIT_CHAR_ID(unit) - 1;
        for (int i = 0; i < 7; i++) {
            if (gAnimCharaPalConfig[pid][i] == UNIT_CLASS_ID(unit)) {
                out->banimPalId = gAnimCharaPalIt[pid][i] - 1;
                break;
            }
        }
    }
#endif
}

static void RefreshArtCache(void)
{
    static unsigned generation;
    const unsigned current = Port_RomGeneration();
    if (generation == current)
        return;
    generation = current;
    for (unsigned i = 0; i < ARRAY_COUNT(sArt); i++)
        sArt[i].id = 0;
    sNextArt = 0;
    sGlyphsReady = FALSE;
    memset(sIconReady, 0, sizeof(sIconReady));
    for (unsigned i = 0; i < ARRAY_COUNT(sPortraits); i++)
        sPortraits[i].fid = 0;
}

static size_t RomRemaining(const void *ptr)
{
    size_t size;
    const uintptr_t base = (uintptr_t)Port_RomData(&size);
    const uintptr_t addr = (uintptr_t)ptr;
    return addr >= base && addr - base < size ? size - (addr - base) : 0;
}

static u32 ReadWord(const void *ptr)
{
    u32 value;
    memcpy(&value, ptr, sizeof(value));
    return value;
}

// FE8's assets use BIOS LZ77. Bound both sides of the stream before copying.
static size_t DecodeLz(const void *asset, u8 *dst, size_t capacity)
{
    const u8 *src = asset;
    size_t left = RomRemaining(src);
    if (left < 4 || src[0] != 0x10)
        return 0;
    const size_t size = ReadWord(src) >> 8;
    if (size > capacity)
        return 0;
    src += 4;
    left -= 4;
    size_t out = 0;

    while (out < size && left) {
        unsigned flags = *src++;
        left--;
        for (unsigned mask = 0x80; mask && out < size; mask >>= 1) {
            if (flags & mask) {
                if (left < 2)
                    return 0;
                const unsigned length = (src[0] >> 4) + 3;
                const unsigned back = ((src[0] & 15) << 8 | src[1]) + 1;
                if (back > out || length > size - out)
                    return 0;
                src += 2;
                left -= 2;
                for (unsigned i = 0; i < length; i++, out++)
                    dst[out] = dst[out - back];
            } else {
                if (!left)
                    return 0;
                dst[out++] = *src++;
                left--;
            }
        }
    }
    return out == size ? size : 0;
}

static int TilePixel(const u8 *sheet, int tile, int x, int y)
{
    const u8 pair = sheet[tile * 32 + (y % 8) * 4 + (x % 8) / 2];
    return (x & 1) ? pair >> 4 : pair & 15;
}

// Compressed (LZ77) or raw game graphics, as the game's Decompress() takes
// them. A raw block is a 4-byte header (type 0, size including the header)
// followed by the data.
static size_t DecodeAsset(const void *asset, u8 *dst, size_t capacity)
{
    const u8 *src = asset;
    const size_t left = RomRemaining(src);
    if (left < 4)
        return 0;
    if ((src[0] & 0xF0) == 0x10)
        return DecodeLz(asset, dst, capacity);
    if ((src[0] & 0xF0) != 0x00)
        return 0;
    const size_t total = ReadWord(src) >> 8;
    if (total < 4 || total > left || total - 4 > capacity)
        return 0;
    memcpy(dst, src + 4, total - 4);
    return total - 4;
}

// The face the status screen draws (80 x 72): the portrait sheet laid out by
// the game's own PutFace80x72_* tilemap, or the card image for faces without
// a sheet. Tile references start at 1 so a cleared map entry stays empty.
static bool8 DecodePortrait(struct Portrait *pt)
{
    const struct FaceData *info = GetPortraitData(pt->fid);
    u16 tm[32 * 10];
    u16 pal[16];
    size_t sheetSize;

    memset(pt->pixels, 0, sizeof(pt->pixels));
    if (RomRemaining(info->pal) < sizeof(pal))
        return FALSE;
    memcpy(pal, info->pal, sizeof(pal));
    memset(tm, 0, sizeof(tm));
    if (info->img) {
        sheetSize = DecodeAsset(info->img, sSheet, sizeof(sSheet));
        if (!sheetSize)
            return FALSE;
        if (ShouldFaceBeRaised(pt->fid))
            PutFace80x72_Raised(tm, 1, info);
        else
            PutFace80x72_Standard(tm, 1, info);
        for (int i = 0; i < 5; i++)
            tm[i * 32] = tm[i * 32 + 9] = 0;
    } else {
        sheetSize = info->imgCard ? DecodeAsset(info->imgCard, sSheet, sizeof(sSheet)) : 0;
        if (!sheetSize)
            return FALSE;
        PutAppliedBitmap(tm, 1, 10, 9);
    }
    for (int ty = 0; ty < 9; ty++) {
        for (int tx = 0; tx < 10; tx++) {
            const u16 entry = tm[ty * 32 + tx];
            if (!(entry & 0x3FF))
                continue;
            const int tile = (entry & 0x3FF) - 1;
            if ((size_t)(tile + 1) * 32 > sheetSize)
                continue;
            for (int y = 0; y < 8; y++) {
                for (int x = 0; x < 8; x++) {
                    const int c = TilePixel(sSheet, tile, (entry & 0x400) ? 7 - x : x, (entry & 0x800) ? 7 - y : y);
                    if (c)
                        pt->pixels[(ty * 8 + y) * PORT_PORTRAIT_W + tx * 8 + x] = PortPanel_Bgr555(pal[c]);
                }
            }
        }
    }
    return TRUE;
}

const uint32_t* Port_UnitPanelPortrait(int fid)
{
    RefreshArtCache();
    if (fid <= 0)
        return NULL;
    for (unsigned i = 0; i < ARRAY_COUNT(sPortraits); i++)
        if (sPortraits[i].fid == fid)
            return sPortraits[i].ok ? sPortraits[i].pixels : NULL;
    struct Portrait *pt = &sPortraits[sNextPortrait++ % ARRAY_COUNT(sPortraits)];
    pt->fid = fid;
    pt->ok = DecodePortrait(pt);
    return pt->ok ? pt->pixels : NULL;
}

const uint32_t* Port_UnitPanelIcon(int id)
{
    RefreshArtCache();
    if (id < 0 || id >= (int)ARRAY_COUNT(sIcons))
        return NULL;
    if (!sIconReady[id]) {
        const u8 *tiles = item_icon_tiles + id * 128;
        if (RomRemaining(tiles) < 128 || RomRemaining(item_icon_palette) < sizeof(item_icon_palette))
            return NULL;
        for (int y = 0; y < 16; y++) {
            for (int x = 0; x < 16; x++) {
                const int c = TilePixel(tiles, y / 8 * 2 + x / 8, x, y);
                sIcons[id][y * 16 + x] = c ? PortPanel_Bgr555(item_icon_palette[0][c]) : 0;
            }
        }
        sIconReady[id] = TRUE;
    }
    return sIcons[id];
}

u32 Port_UnitPanelMatte(int windowColor)
{
    static const u16 *const palettes[] = { gUiFramePaletteA, gUiFramePaletteB, gUiFramePaletteC, gUiFramePaletteD };
    const u16 *pal = palettes[windowColor & 3];
    return RomRemaining(pal) >= 32 ? PortPanel_Bgr555(pal[14]) : 0xFF382A20u;
}

const struct PortPanelGlyph* Port_UnitPanelGlyph(unsigned char ch)
{
    RefreshArtCache();
    if (!sGlyphsReady) {
#ifdef REGION_EU
        if (RomRemaining(gEuTextGlyphs_System) < sizeof(gEuTextGlyphs_System))
            return NULL;
        for (unsigned i = 0; i < ARRAY_COUNT(sGlyphs); i++) {
            const void *raw = EU_ROM_PTR(gEuTextGlyphs_System, i);
            if (raw && RomRemaining(raw) < 72) // ROM Glyph: 8-byte header and sixteen 32-bit rows.
                return NULL;
        }
        struct Glyph *const *table = EuGetGlyphTable(gEuTextGlyphs_System, ARRAY_COUNT(sGlyphs));
#else
        if (ch >= 0x80)
            return NULL;
        struct Glyph *const *table = TextGlyphs_System;
#endif
        memset(sGlyphs, 0, sizeof(sGlyphs));
        for (unsigned i = 0x20; i < ARRAY_COUNT(sGlyphs); i++) {
#ifndef REGION_EU
            if (i >= 0x7F)
                break;
#endif
            const struct Glyph *g = table[i];
            if (g && g->width > 0 && g->width <= 16) {
                sGlyphs[i].width = g->width;
                memcpy(sGlyphs[i].rows, g->bitmap, sizeof(g->bitmap));
            }
        }
        sGlyphsReady = TRUE;
    }
    return sGlyphs[ch].width ? &sGlyphs[ch] : NULL;
}

static bool8 ComposeObjects(struct Art *art, const u8 *oam, size_t size, size_t sheetSize, const u8 *palette)
{
    static const u8 dimensions[3][4][2] = {
        { {8, 8}, {16, 16}, {32, 32}, {64, 64} },
        { {16, 8}, {32, 8}, {32, 16}, {64, 32} },
        { {8, 16}, {8, 32}, {16, 32}, {32, 64} },
    };
    const size_t record = sizeof(struct AnimSpriteData);
    size_t count = 0;
    // Standing frames use ordinary 4bpp OBJ pieces in 2D tile order.
    while (count < 128 && (count + 1) * record <= size && ReadWord(oam + count * record) != 1)
        count++;
    if (!count || (count + 1) * record > size || ReadWord(oam + count * record) != 1)
        return FALSE;

    memset(sCanvas, 0, sizeof(sCanvas));
    int left = ART_WIDTH, right = 0, top = ART_HEIGHT, bottom = 0;
    // The first GBA OAM entry is drawn on top when pieces overlap.
    while (count > 0) {
        struct AnimSpriteData obj;
        memcpy(&obj, oam + --count * record, sizeof(obj));
        const unsigned shape = (obj.header >> 14) & 3, scale = obj.header >> 30;
        if (shape >= ARRAY_COUNT(dimensions) || (obj.header & 0x2300))
            return FALSE;
        const int w = dimensions[shape][scale][0], h = dimensions[shape][scale][1];
        const int tx = ART_WIDTH / 2 + obj.as.object.x, ty = ART_HEIGHT / 2 + obj.as.object.y;
        const int tileBase = obj.as.object.oam2 & 0x3FF;
        if (tx < 0 || ty < 0 || tx + w > ART_WIDTH || ty + h > ART_HEIGHT ||
            (size_t)(tileBase + (h / 8 - 1) * 32 + w / 8) * 32 > sheetSize)
            return FALSE;
        for (int y = 0; y < h; y++) {
            const int sy = (obj.header & (1u << 29)) ? h - 1 - y : y;
            for (int x = 0; x < w; x++) {
                const int sx = (obj.header & (1u << 28)) ? w - 1 - x : x;
                const int c = TilePixel(sSheet, tileBase + sy / 8 * 32 + sx / 8, sx, sy);
                if (!c)
                    continue;
                const int dx = tx + x, dy = ty + y;
                sCanvas[dy * ART_WIDTH + dx] = PortPanel_Bgr555(palette[c * 2] | palette[c * 2 + 1] << 8);
                if (dx < left) left = dx;
                if (dx + 1 > right) right = dx + 1;
                if (dy < top) top = dy;
                if (dy + 1 > bottom) bottom = dy + 1;
            }
        }
    }
    if (right <= left || bottom <= top)
        return FALSE;
    art->width = right - left;
    art->height = bottom - top;
    for (int y = 0; y < art->height; y++)
        memcpy(art->pixels + y * art->width, sCanvas + (top + y) * ART_WIDTH + left, art->width * sizeof(u32));
    return TRUE;
}

static void DecodeBattleSprite(struct Art *art)
{
    static const u8 modes[] = {
        BANIM_MODE_STANDING, BANIM_MODE_RANGED_STANDING, BANIM_MODE_STANDING2,
        BANIM_MODE_NORMAL_ATK, BANIM_MODE_RANGED_ATK,
    };
#ifdef FE8_GAME_CERULEAN
    const struct BattleAnim *anim = &CcGetBanimData()[art->id - 1];
#else
    const struct BattleAnim *anim = &banim_data[art->id - 1];
#endif
    const size_t scriptSize = DecodeLz(anim->script, sScript, sizeof(sScript));
    const size_t oamSize = DecodeLz(anim->oam_r, sOam, sizeof(sOam));

    size_t palSize = 0;
    if (art->uniquePal >= 0 && (unsigned)art->uniquePal < banim_pal_head.number)
#ifdef FE8_GAME_CERULEAN
        palSize = DecodeLz(CcGetBanimCharaPalTable()[art->uniquePal].pal, sPalette, sizeof(sPalette));
#else
        palSize = DecodeLz(character_battle_animation_palette_table[art->uniquePal].pal, sPalette, sizeof(sPalette));
#endif
    if (palSize < 32)
        palSize = DecodeLz(anim->pal, sPalette, sizeof(sPalette));
    if (palSize < 32 || !oamSize || !scriptSize || RomRemaining(anim->modes) < 12 * sizeof(u32))
        return;
    const size_t line = 32 * (size_t)art->factionPal;
    const u8 *palette = sPalette + (line + 32 <= palSize ? line : 0);

    for (unsigned i = 0; i < ARRAY_COUNT(modes); i++) {
        const u32 start = ReadWord(anim->modes + modes[i]);
        if (start >= scriptSize || (start & 3))
            continue;
        for (size_t pos = start; pos + 4 <= scriptSize; pos += 4) {
            const u32 command = ReadWord(sScript + pos);
            if (!ANINS_IS_NOT_FORCESPRITE(command) || ANINS_IS_PTRINS(command))
                break;
            const int type = ANINS_GET_TYPE(command);
            if (type <= ANIM_INS_TYPE_LOOP)
                break;
            if (type != ANIM_INS_TYPE_FRAME)
                continue;
            if (pos + 12 > scriptSize)
                break;
            const u32 offset = ReadWord(sScript + pos + 8);
            const void *sheet = GBA_GET(const void *, ReadWord(sScript + pos + 4));
            if (offset < oamSize) {
                const size_t sheetSize = DecodeLz(sheet, sSheet, sizeof(sSheet));
                if (sheetSize && ComposeObjects(art, sOam + offset, oamSize - offset, sheetSize, palette))
                    return;
            }
            pos += 8;
        }
    }
}

const u32* Port_UnitPanelBattleSprite(int id, int uniquePal, int faction, int *w, int *h)
{
    RefreshArtCache();
    static const u8 factions[] = { FACTION_BLUE, FACTION_GREEN, FACTION_RED, FACTION_PURPLE };
    if (id <= 0 || id > banim_number)
        return NULL;
    const int pal = GetBanimFactionPalette((unsigned)faction < ARRAY_COUNT(factions) ? factions[faction] : FACTION_BLUE);
    struct Art *art = NULL;
    for (unsigned i = 0; i < ARRAY_COUNT(sArt); i++) {
        if (sArt[i].id == id && sArt[i].uniquePal == uniquePal && sArt[i].factionPal == pal) {
            art = &sArt[i];
            break;
        }
    }
    if (!art) {
        art = &sArt[sNextArt++ % ARRAY_COUNT(sArt)];
        art->id = id;
        art->uniquePal = uniquePal;
        art->factionPal = pal;
        art->width = art->height = 0;
        DecodeBattleSprite(art);
    }
    *w = art->width;
    *h = art->height;
    return art->width ? art->pixels : NULL;
}

const uint32_t* Port_MapBattleNumGlyph(int digit)
{
    if (digit < 0 || digit > 9)
        return NULL;
    if (!sMapBattleNumsReady) {
        u8 raw[11 * 32];
        const size_t n = DecodeLz(Img_MapBattleInfoNum, raw, sizeof(raw));
        u32 pal[16];
        pal[0] = 0;
        for (int i = 1; i < 16; i++)
            pal[i] = PortPanel_Bgr555(Pal_MapBattleInfoNum[i]);
        memset(sMapBattleNums, 0, sizeof(sMapBattleNums));
        if (n >= 10 * 32) {
            for (int d = 0; d < 10; d++) {
                const u8 *tile = raw + d * 32;
                for (int y = 0; y < 8; y++) {
                    for (int x = 0; x < 8; x++) {
                        const u8 b = tile[y * 4 + (x >> 1)];
                        const u8 ci = (x & 1) ? (b >> 4) : (b & 0xF);
                        sMapBattleNums[d][y * 8 + x] = pal[ci];
                    }
                }
            }
        }
        sMapBattleNumsReady = TRUE;
    }
    return sMapBattleNums[digit];
}
