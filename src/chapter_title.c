#include "global.h"
#ifdef REGION_EU
#include "port/eu.h"
#endif

#include "hardware.h"
#include "chap_title.h"
#include "chapterdata.h"
#include "bmlib.h"
#include "helpbox.h"
#include "worldmap.h"
#ifdef FE8_GAME_CERULEAN
#include "fontgrp.h"
#endif

EWRAM_DATA struct ChapterTitleFxSt gChapterTitleFxSt = { 0 };

void sub_80895B4(int config, int palId)
{
    u16 * pal;
    pal = (config & 1)
        ? gPal_08A07AD8
        : gPal_08A07C58;

    if ((config & 0x80) == 0)
    {
        if ((config & 8) != 0)
        {
            pal = pal + 0xA0;
        }
        else
        {
            if ((config & 0x10) == 0)
            {
                if ((config & 0x20) != 0)
                    pal = pal + 0x20;
                if ((config & 0x40) != 0)
                    pal = pal + 0x40;
                if ((config & 4) != 0)
                    pal = pal + 0x40;
            }
        }
    }

    if ((config & 2) != 0) {
        pal = pal + 0x10;
    }

    ApplyPalette(pal, palId);
}

#ifdef FE8_GAME_CERULEAN
// Cerulean Crescent @ 0x08089624 hooks PutChapterTitleGfx to 0x08CD800C -> 0x08CD828A,
// which renders chapter titles as text using an LZ77 4bpp font sheet (0x08CD8460),
// an 8-byte-per-glyph metrics table (0x08CD8E40), and an override table (0x09D4FD48).
struct CcChapTitleOverride {
    u8 chapterId;
    u8 pad;
    u16 textId;
};

static int CcChapTitleCharToGlyph(u8 c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '-')
        return 62;
    if (c == '\'')
        return 63;
    if (c == ':')
        return 64;
    if (c == '.')
        return 65;
    return 0x80;
}

static u32 CcChapTitleGlyphOffset(int idx, const u8 * metrics)
{
    u32 off = 0;
    int i;
    for (i = 0; i < idx; i++)
        off += metrics[i * 8 + 4];
    return off;
}

static int CcChapTitleCenterX(const u8 * str, const u8 * metrics)
{
    u8 x1 = 0;
    u8 x2 = 0;
    const u8 * p = str;
    while (*p != 0 && *p != 0x1F)
    {
        int g = CcChapTitleCharToGlyph(*p);
        if (g == 0x80)
        {
            u8 m = (x1 > x2) ? x1 : x2;
            x1 = x2 = (u8)(m + 3);
        }
        else
        {
            const u8 * m = metrics + g * 8;
            int a = (int)x1 - (int)m[0];
            int b = (int)x2 - (int)m[1];
            if (a > b)
                x2 = x1;
            else
                x1 = x2;
            x1 = (u8)(x1 + m[2] - 1);
            x2 = (u8)(x2 + m[3] - 1);
        }
        p++;
    }
    return (192 - (((int)x1 + (int)x2) >> 1)) >> 1;
}

static void CcChapTitleBlitGlyph(const u8 * font, u8 * dst, int g, int dstX, const u8 * metrics)
{
    u32 off = CcChapTitleGlyphOffset(g, metrics);
    int srcX0 = (int)(off & 0xFF);
    int srcY0 = (int)((off >> 8) << 4);
    const u8 * m = metrics + g * 8;
    int gw = m[5];
    int y0 = m[6];
    int y1 = m[7];
    int y, x;

    for (y = y0; y < y1; y++)
    {
        int sy = srcY0 + y;
        int srcRowOff = (sy >> 3) * 0x400 + (sy & 7) * 4;
        int dstRowOff = (y >> 3) * 0x400 + (y & 7) * 4;
        for (x = 0; x < gw; x++)
        {
            int sx = srcX0 + x;
            int dx = dstX + x;
            if (dx < 0 || dx >= 256)
                continue;
            const u32 * srcWord = (const u32 *)(font + srcRowOff + (sx >> 3) * 0x20);
            int srcShift = (sx & 7) * 4;
            u32 nib = (*srcWord >> srcShift) & 0xFu;
            if (nib != 0)
            {
                u32 * dstWord = (u32 *)(dst + dstRowOff + (dx >> 3) * 0x20);
                int dstShift = (dx & 7) * 4;
                *dstWord |= (nib << dstShift);
            }
        }
    }
}

static void CcStrAppend(char * dst, int dstSize, const char * src)
{
    int i = 0;
    if (!src)
        return;
    while (i < dstSize - 1 && dst[i] != '\0')
        i++;
    while (i < dstSize - 1 && *src != '\0')
        dst[i++] = *src++;
    dst[i] = '\0';
}

static void CcStrAppendDec(char * dst, int dstSize, int val)
{
    char tmp[16];
    int n = 0;
    if (val < 0)
    {
        CcStrAppend(dst, dstSize, "-");
        val = -val;
    }
    if (val == 0)
    {
        CcStrAppend(dst, dstSize, "0");
        return;
    }
    while (val > 0 && n < (int)sizeof(tmp))
    {
        tmp[n++] = (char)('0' + (val % 10));
        val /= 10;
    }
    {
        char out[17];
        int j;
        for (j = 0; j < n; j++)
            out[j] = tmp[n - 1 - j];
        out[n] = '\0';
        CcStrAppend(dst, dstSize, out);
    }
}

// Cerulean Crescent @ 0x08CD80A4: map chapTitleId -> chapterId by scanning ROMChapterData.
static int CcTitleIdToChapterId(int titleId)
{
    int i;
    for (i = 0; i < 0x7F; i++)
    {
        const struct ROMChapterData * ch = GetROMChapterStruct(i);
        if (ch && ch->chapTitleId == (u8)titleId)
            return i;
    }
    return titleId;
}

// Cerulean Crescent @ 0x08CD835C: build the full chapter title string into a static buffer
// (must not use gGenericBuffer because PutChapterTitleGfx decompresses the font sheet there).
static const char * CcGetChapterTitleStr(int titleId)
{
    static char sCcTitleBuf[128];
    const struct ROMChapterData * ch;
    int chapterId;
    int foundOverride = 0;

    if (titleId < 0)
        return GetStringFromIndex(0x0CC);
    if (titleId == 0x55)
        return GetStringFromIndex(0x07CF);
    if (titleId == 0x57)
        return GetStringFromIndex(0x07D0);
    if (titleId >= 0x46)
        return GetWorldMapNodeName(gGMData.current_node);

    chapterId = CcTitleIdToChapterId(titleId);
    ch = GetROMChapterStruct(chapterId);
    if (!ch)
        return GetStringFromIndex(0x0CC);

    sCcTitleBuf[0] = '\0';

    {
        const struct CcChapTitleOverride * tbl =
            (const struct CcChapTitleOverride *)PORT_ROM_ADDR(0x09D4FD48u);
        while (tbl->chapterId != 0 || tbl->textId != 0)
        {
            if (tbl->chapterId == (u8)chapterId)
            {
                foundOverride = 1;
                if (tbl->textId != 0)
                {
                    CcStrAppend(sCcTitleBuf, (int)sizeof(sCcTitleBuf), GetStringFromIndex(tbl->textId));
                    CcStrAppend(sCcTitleBuf, (int)sizeof(sCcTitleBuf), ": ");
                }
                break;
            }
            tbl++;
        }
    }

    if (!foundOverride && GetBattleMapKind() == 0)
    {
        u8 chapNum = ch->prepScreenNumber; /* ROM +0x80; the native struct is shifted on 64-bit */
        CcStrAppend(sCcTitleBuf, (int)sizeof(sCcTitleBuf), GetStringFromIndex(0x0157));
        CcStrAppendDec(sCcTitleBuf, (int)sizeof(sCcTitleBuf), (int)(chapNum >> 1));
        if (chapNum & 1)
            CcStrAppend(sCcTitleBuf, (int)sizeof(sCcTitleBuf), GetStringFromIndex(0x0158));
        CcStrAppend(sCcTitleBuf, (int)sizeof(sCcTitleBuf), ": ");
    }

    if (ch->chapTitleTextId != 0)
        CcStrAppend(sCcTitleBuf, (int)sizeof(sCcTitleBuf), GetStringFromIndex(ch->chapTitleTextId));

    if (sCcTitleBuf[0] == '\0')
        return GetStringFromIndex(0x0CC);

    return sCcTitleBuf;
}
#endif

void PutChapterTitleGfx(int chr, u32 titleId)
{
#ifdef FE8_GAME_CERULEAN
    {
        const char * str = CcGetChapterTitleStr((int)titleId);
        const u8 * metrics = (const u8 *)PORT_ROM_ADDR(0x08CD8E40u);
        u8 * dst = (u8 *)((chr * TILE_SIZE_4BPP) + VRAM);
        u8 x1 = 0;
        u8 x2 = 0;
        int curX;
        const u8 * p;

        gChapterTitleFxSt.chr_str = chr & 0x3FF;
        CpuFill32(0, dst, 0x800);
        Decompress((const void *)PORT_ROM_ADDR(0x08CD8460u), gGenericBuffer);

        curX = CcChapTitleCenterX((const u8 *)str, metrics);
        x1 = (u8)curX;
        x2 = (u8)curX;

        for (p = (const u8 *)str; *p != 0 && *p != 0x1F; p++)
        {
            int g = CcChapTitleCharToGlyph(*p);
            if (g == 0x80)
            {
                u8 m = (x1 > x2) ? x1 : x2;
                x1 = x2 = (u8)(m + 3);
            }
            else
            {
                const u8 * m = metrics + g * 8;
                int a = (int)x1 - (int)m[0];
                int b = (int)x2 - (int)m[1];
                if (a > b)
                    x2 = x1;
                else
                    x1 = x2;
                CcChapTitleBlitGlyph(gGenericBuffer, dst, g, x1, metrics);
                x1 = (u8)(x1 + m[2] - 1);
                x2 = (u8)(x2 + m[3] - 1);
            }
        }
        return;
    }
#endif
    if (titleId > 0x108)
        titleId = 0x54;

    gChapterTitleFxSt.chr_str = chr & 0x3FF;
#ifdef REGION_EU
    // EU 0x080899d0: from the chapter title table of the player's language.
    {
        const u32 * titles = EU_ROM_PTR(gEuChapTitleTables, GetLang());
        Decompress(EU_ROM_PTR(titles, titleId * 3), (void*)((chr * TILE_SIZE_4BPP) + VRAM));
    }
#else
    Decompress(chap_title_data[titleId].save, (void*)((chr * TILE_SIZE_4BPP) + VRAM));
#endif
}

void _PutChapterTitleGfx(int chr, int titleId)
{
    PutChapterTitleGfx(chr, titleId);
}

void PutChapterTitleBG(int chr)
{
    gChapterTitleFxSt.chr_bg = chr & 0x3FF;
    Decompress(gGfx_08A09E4C, (void*)((chr * TILE_SIZE_4BPP) + VRAM));
}

extern u8 gUnknown_08A0A4E8[];

void sub_80896A8(int chr)
{
    gChapterTitleFxSt.chr_bg = chr & 0x3FF;
    Decompress(gUnknown_08A0A4E8, (void*)((chr * TILE_SIZE_4BPP) + VRAM));
}

void sub_80896D8(u16 * tm, int pal)
{
    int i;
    int tile = TILEREF(gChapterTitleFxSt.chr_str, pal);
    for (i = 0; i < 0x40; i++)
        *tm++ = tile++;
}

void sub_80896FC(u16 * tm, int pal, int c)
{
    int i;
    int tile = TILEREF(gChapterTitleFxSt.chr_str, pal);
    for (i = 0; i < 0x40; i++)
        *tm++ = tile++;
}

void sub_8089720(u16 * tm, int pal)
{
    int i;
    int tile = TILEREF(gChapterTitleFxSt.chr_bg, pal);
    for (i = 0; i < 0x80; i++)
        *tm++ = tile++;
}

void sub_8089744(u16 * tm, int pal)
{
    CallARM_FillTileRect(tm, gTsa_08A0A9F8, (u16)TILEREF(gChapterTitleFxSt.chr_bg, pal));
}

int GetChapterTitleExtra(struct PlaySt * chapterData)
{

    if (chapterData == 0)
        return 0x54; // No Data

    if (chapterData->chapterStateBits & PLAY_FLAG_POSTGAME)
        return 0x57; // Creature Campaign

    if (chapterData->chapterStateBits & PLAY_FLAG_COMPLETE)
        return 0x55; // Epilogue

    return GetROMChapterStruct(chapterData->chapterIndex)->chapTitleId;
}

int GetChapterTitleWM(struct PlaySt * chapterData)
{
    int unk;
    int i;

    if (chapterData == 0) {
        return 0x54; // No Data
    }

#ifdef FE8_GAME_CERULEAN
    // Cerulean Crescent patches 0x080897B2 and 0x080897C4 so both sides of the
    // node comparison are the chapter index: only the postgame shows the
    // skirmish titles (also the Battle Prep "Ex. map" header otherwise).
    unk = chapterData->chapterIndex;

    if (chapterData->chapterStateBits & PLAY_FLAG_POSTGAME)
#else
    unk = GetPlayChapterId(chapterData->chapterIndex);

    if ((chapterData->chapterStateBits & PLAY_FLAG_POSTGAME) || GetNextUnclearedNode(&gGMData) != unk)
#endif
    {
        for (i = 0; i < gWMMonsterSpawnsSize; i++)
        {
            if (unk == gWMMonsterSpawnLocations[i])
                return 0x46 + i;
        }
    }

    return GetROMChapterStruct(chapterData->chapterIndex)->chapTitleId;
}
