// SPDX-License-Identifier: GPL-3.0-or-later
#include "port.h"
#include "../../include/port/support_hearts.h"

#include <string.h>

enum {
    MAX_HEARTS = 32,
    HEART_W = 7,
    HEART_H = 6,
    HEART_DURATION = 56,
    HEART_FADE_IN = 6,
    HEART_FADE_OUT = 16,
    HEART_MAX_ALPHA = 235,
};

struct SupportHeart {
    int tileX;
    int tileY;
    int age;
    bool active;
};

static struct SupportHeart sHearts[MAX_HEARTS];
static int sHeartCount;
static uint64_t sLastTickFrame = (uint64_t)-1;

static const char sHeartSprite[HEART_H][HEART_W + 1] = {
    ".OO.OO.",
    "OWPOPPO",
    "OPPPPPO",
    ".OPPPO.",
    "..OPO..",
    "...O...",
};

// ABGR8888 (alpha filled per frame; never 0xFE so BuildOverlay always picks it up).
static uint32_t HeartColor(char ch)
{
    switch (ch) {
    case 'O': return 0x0026144Au; // dark plum outline RGB(74, 20, 38)
    case 'P': return 0x008C5CF8u; // warm rose pink   RGB(248, 92, 140)
    case 'W': return 0x00E4D6FFu; // soft white glint RGB(255, 214, 228)
    default:  return 0;
    }
}

static uint32_t BlendRgb(uint32_t dst, uint32_t srcRgb, unsigned alpha)
{
    const unsigned inv = 256 - alpha;
    const unsigned r = ((dst & 255u) * inv + (srcRgb & 255u) * alpha) >> 8;
    const unsigned g = (((dst >> 8) & 255u) * inv + ((srcRgb >> 8) & 255u) * alpha) >> 8;
    const unsigned b = (((dst >> 16) & 255u) * inv + ((srcRgb >> 16) & 255u) * alpha) >> 8;
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

void Port_SupportHeartsReset(void)
{
    sHeartCount = 0;
    sLastTickFrame = (uint64_t)-1;
}

void Port_SupportHeartNotify(int tileX, int tileY)
{
    // Deduplicate per tile so a unit with multiple adjacent partners gets one clean heart.
    for (int i = 0; i < sHeartCount; i++) {
        if (sHearts[i].tileX == tileX && sHearts[i].tileY == tileY && !sHearts[i].active)
            return;
    }
    if (sHeartCount >= MAX_HEARTS)
        return;
    sHearts[sHeartCount++] = (struct SupportHeart){
        .tileX = tileX,
        .tileY = tileY,
        .age = 0,
        .active = false,
    };
}

void Port_SupportHeartsDraw(uint32_t* frame, int width, int origin, bool reference)
{
    if (sHeartCount == 0)
        return;

    int camX = 0, camY = 0, mapW = 0, mapH = 0, ready = 0;
    if (!Port_SupportHeartGameCamera(&camX, &camY, &mapW, &mapH, &ready)) {
        // Left the map (e.g. chapter end or title); clear stale hearts.
        sHeartCount = 0;
        return;
    }

    const uint64_t now = Port_FrameCount();
    const bool advance = now != sLastTickFrame;
    sLastTickFrame = now;

    if (advance) {
        int dst = 0;
        for (int i = 0; i < sHeartCount; i++) {
            struct SupportHeart h = sHearts[i];
            if (!h.active) {
                if (!ready) {
                    sHearts[dst++] = h;
                    continue;
                }
                h.active = true;
                h.age = 0;
            } else {
                h.age++;
            }
            if (h.age < HEART_DURATION)
                sHearts[dst++] = h;
        }
        sHeartCount = dst;
    }

    const int offsetX = origin - camX;
    const int offsetY = -camY;
    const int clipL = offsetX > 0 ? offsetX : 0;
    const int clipT = offsetY > 0 ? offsetY : 0;
    const int clipR = offsetX + mapW < width ? offsetX + mapW : width;
    const int clipB = offsetY + mapH < GBA_SCREEN_HEIGHT ? offsetY + mapH : GBA_SCREEN_HEIGHT;

    for (int i = 0; i < sHeartCount; i++) {
        const struct SupportHeart* h = &sHearts[i];
        if (!h->active)
            continue;

        unsigned alpha = HEART_MAX_ALPHA;
        if (h->age < HEART_FADE_IN)
            alpha = (unsigned)(HEART_MAX_ALPHA * (h->age + 1) / HEART_FADE_IN);
        else if (h->age >= HEART_DURATION - HEART_FADE_OUT)
            alpha = (unsigned)(HEART_MAX_ALPHA * (HEART_DURATION - h->age) / HEART_FADE_OUT);
        if (alpha == 0)
            continue;
        if (alpha == 0xFEu)
            alpha = 0xFDu;

        // Gentle ease-out float upward (0 -> 10 px) with a subtle 1 px sway.
        const int lift = (10 * h->age * (2 * HEART_DURATION - h->age)) / (HEART_DURATION * HEART_DURATION);
        const int sway = ((h->age / 14) & 1) ? (((h->age / 28) & 1) ? -1 : 1) : 0;
        const int baseX = h->tileX * 16 + 8 - HEART_W / 2 + sway + offsetX;
        const int baseY = h->tileY * 16 - 2 - lift + offsetY;

        for (int y = 0; y < HEART_H; y++) {
            const int sy = baseY + y;
            if (sy < clipT || sy >= clipB)
                continue;
            for (int x = 0; x < HEART_W; x++) {
                const uint32_t rgb = HeartColor(sHeartSprite[y][x]);
                if (!rgb)
                    continue;
                const int sx = baseX + x;
                if (sx < clipL || sx >= clipR)
                    continue;
                uint32_t* px = &frame[(size_t)sy * width + sx];
                const bool gpuPicture = !reference && sx >= origin && sx < origin + GBA_SCREEN_WIDTH;
                *px = gpuPicture ? (rgb | (alpha << 24)) : BlendRgb(*px, rgb, alpha);
            }
        }
    }
}
