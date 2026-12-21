// SPDX-License-Identifier: GPL-3.0-or-later
#include "port.h"
#include "../../include/port/threat.h"
#include "../ppu/include/cpu/mode1.h"

#include <math.h>
#include <stdlib.h>

#if defined(__clang__)
#pragma clang section bss = "" data = ""
#endif

enum { OUTLINE = 1, CORE, PULSE, DETAIL };
enum { PULSE_SPACING = 24, PULSE_LENGTH = 5, SUBPIXELS = 16 };

static const uint32_t sColors[] = {
    [OUTLINE] = 0xFF100A55u, // (85, 10, 16) in ABGR
    [CORE]    = 0xFF343AFFu, // (255, 58, 52)
    [PULSE]   = 0xFF87C8FFu, // (255, 200, 135)
    [DETAIL]  = 0xFF343AFFu,
};

static bool sEnabled = true;
static uint8_t sStroke[PORT_MAX_SCREEN_WIDTH * GBA_SCREEN_HEIGHT];
static struct PortThreatState sState;
static VirtuaPPUMode1ObjHighlights sObjects;

_Static_assert((int)PORT_THREAT_OAM_COUNT == (int)MODE1_GBA_OAM_COUNT, "OBJ counts must match");
_Static_assert(PORT_MAX_SCREEN_WIDTH <= MODE1_GBA_WIDTH && GBA_SCREEN_HEIGHT == MODE1_GBA_HEIGHT,
               "The OBJ visibility buffer must cover the viewport");

struct Overlay {
    uint32_t *frame;
    int width;
    int left, top, right, bottom;
    int origin;
    bool reference;
};

struct Point {
    int x, y;
};

void Port_ThreatSetEnabled(bool enabled)
{
    sEnabled = enabled;
}

void Port_ThreatPrepare(void)
{
    virtuappu_mode1_obj_highlights = NULL;
    if (!sEnabled)
        return;

    Port_ThreatSnapshot(&sState);
    if (!sState.count && !sState.effectiveCount)
        return;

    for (int i = 0; i < PORT_THREAT_OAM_COUNT; i++) {
        sObjects.tracked[i] = sState.objects[i] != PORT_THREAT_OBJ_NONE;
        sObjects.tinted[i] = sState.objects[i] == PORT_THREAT_OBJ_EFFECTIVE;
    }
    virtuappu_mode1_obj_highlights = &sObjects;
}

static bool Inside(const struct Overlay *o, int x, int y)
{
    return x >= o->left && x < o->right && y >= o->top && y < o->bottom;
}

static void Mark(const struct Overlay *o, int x, int y, uint8_t shade)
{
    if (Inside(o, x, y)) {
        uint8_t *pixel = &sStroke[y * o->width + x];
        if (*pixel < shade)
            *pixel = shade;
    }
}

static void Stroke(const struct Overlay *o, struct Point p, uint8_t shade)
{
    Mark(o, p.x, p.y, shade);
    Mark(o, p.x - 1, p.y, OUTLINE);
    Mark(o, p.x + 1, p.y, OUTLINE);
    Mark(o, p.x, p.y - 1, OUTLINE);
    Mark(o, p.x, p.y + 1, OUTLINE);
}

// Each point contributes once. Measure distance in sixteenths of a pixel so
// diagonal segments advance the pulse at the same speed as horizontal ones.
static void LineTo(const struct Overlay *o, struct Point p, struct Point end, int *distance, int phase)
{
    const int dx = abs(end.x - p.x), dy = abs(end.y - p.y);
    const int sx = p.x < end.x ? 1 : -1, sy = p.y < end.y ? 1 : -1;
    int error = dx - dy;
    while (p.x != end.x || p.y != end.y) {
        const int twice = 2 * error;
        const bool stepX = twice > -dy, stepY = twice < dx;
        if (stepX) {
            error -= dy;
            p.x += sx;
        }
        if (stepY) {
            error += dx;
            p.y += sy;
        }
        *distance += stepX && stepY ? 23 : SUBPIXELS;
        const bool lit = (*distance + phase) % (PULSE_SPACING * SUBPIXELS) < PULSE_LENGTH * SUBPIXELS;
        const uint8_t shade = phase < 0 ? DETAIL : lit ? PULSE : CORE;
        Stroke(o, p, shade);
    }
}

static void DrawArc(const struct Overlay *o, struct Point enemy, struct Point target, int phase)
{
    const float dx = target.x - enemy.x, dy = target.y - enemy.y;
    const float length = hypotf(dx, dy);
    if (length < 1)
        return;

    const float ux = dx / length, uy = dy / length;
    const float startX = enemy.x + ux * 5, startY = enemy.y + uy * 5;
    const float endX = target.x - ux * 5, endY = target.y - uy * 5;
    const float bend = fminf(46, fmaxf(10, length * 0.28f));
    const float side = dx >= 0 ? 1 : -1;
    const float controlX = (startX + endX) * 0.5f + side * uy * bend;
    const float controlY = (startY + endY) * 0.5f - side * ux * bend;
    const int steps = (int)ceilf(2 * (length + bend));
    struct Point prev = { lroundf(startX), lroundf(startY) };
    int distance = 0;

    Stroke(o, prev, phase < PULSE_LENGTH * SUBPIXELS ? PULSE : CORE);
    for (int i = 1; i <= steps; i++) {
        const float t = (float)i / steps, u = 1 - t;
        const struct Point p = {
            lroundf(u * u * startX + 2 * u * t * controlX + t * t * endX),
            lroundf(u * u * startY + 2 * u * t * controlY + t * t * endY),
        };
        LineTo(o, prev, p, &distance, phase);
        prev = p;
    }

    const float tangentX = endX - controlX, tangentY = endY - controlY;
    const float tangentLength = hypotf(tangentX, tangentY);
    const float tx = tangentX / tangentLength, ty = tangentY / tangentLength;
    Stroke(o, prev, DETAIL);
    for (int sign = -1; sign <= 1; sign += 2) {
        const struct Point wing = {
            lroundf(endX - tx * 5 + sign * ty * 3),
            lroundf(endY - ty * 5 - sign * tx * 3),
        };
        LineTo(o, prev, wing, &distance, -1);
    }
}

static uint32_t Tint(uint32_t pixel, unsigned amount)
{
    const unsigned r = ((pixel & 255) * (256 - amount) + 255 * amount) >> 8;
    const unsigned g = (((pixel >> 8) & 255) * (256 - amount) + 58 * amount) >> 8;
    const unsigned b = (((pixel >> 16) & 255) * (256 - amount) + 52 * amount) >> 8;
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

static void Highlight(const struct Overlay *o, struct Point center)
{
    for (int y = -8; y < 8; y++) {
        for (int x = -8; x < 8; x++) {
            // The reach indicator colors the tile. Only the effectiveness
            // warning tints the unit's actual sprite.
            if (Inside(o, center.x + x, center.y + y) && !sObjects.visible[center.y + y][center.x + x]) {
                uint32_t *pixel = &o->frame[(center.y + y) * o->width + center.x + x];
                const bool border = x == -8 || x == 7 || y == -8 || y == 7;
                const unsigned amount = border ? 148 : 52;
                const int screenX = center.x + x;
                const bool gpuPicture = !o->reference &&
                    screenX >= o->origin && screenX < o->origin + GBA_SCREEN_WIDTH;
                *pixel = gpuPicture ? (sColors[CORE] & 0x00FFFFFFu) | (amount << 24) : Tint(*pixel, amount);
            }
        }
    }
}

static void Reticle(const struct Overlay *o, struct Point center)
{
    for (int y = -7; y <= 7; y++) {
        for (int x = -7; x <= 7; x++) {
            if ((abs(x) == 7 && abs(y) >= 4) || (abs(y) == 7 && abs(x) >= 4))
                Stroke(o, (struct Point){ center.x + x, center.y + y }, DETAIL);
        }
    }
}

static void DrawDangerBadges(const struct Overlay *o)
{
    static const char badge[9][6] = {
        ".###.",
        "#GGG#",
        "#GYG#",
        "#GYG#",
        ".#R#.",
        ".#R#.",
        ".###.",
        ".#G#.",
        ".###.",
    };
    static const uint32_t colors[128] = {
        ['#'] = 0xFF17203Bu,
        ['G'] = 0xFF2FBAFFu,
        ['Y'] = 0xFF89ECFFu,
        ['R'] = 0xFF324AF0u,
    };
    struct HeadRow { int y, left, right; } heads[PORT_THREAT_OAM_COUNT] = { 0 };
    for (int y = o->top; y < o->bottom; y++) {
        for (int x = o->left; x < o->right; x++) {
            const int index = sObjects.visible[y][x] - 1;
            if (index < 0 || !sObjects.tinted[index])
                continue;
            // Use the highest visible row of actual sprite pixels. Standing
            // sprites can have several transparent rows above their heads.
            struct HeadRow *head = &heads[index];
            if (!head->right) {
                head->y = y;
                head->left = x;
            }
            if (head->y == y)
                head->right = x + 1;
        }
    }

    const int bob = (Port_FrameCount() / 20) % 2;
    for (int i = 0; i < PORT_THREAT_OAM_COUNT; i++) {
        const struct HeadRow *head = &heads[i];
        if (!head->right)
            continue;

        const int left = (head->left + head->right - 1) / 2 - 2;
        const int top = head->y - 10 - bob;
        for (int y = 0; y < 9; y++) {
            for (int x = 0; x < 5; x++) {
                const uint32_t color = colors[(unsigned char)badge[y][x]];
                if (color && Inside(o, left + x, top + y))
                    o->frame[(top + y) * o->width + left + x] = color;
            }
        }
    }
}

static uint32_t AlphaBlendAbgr(uint32_t dst, uint32_t src)
{
    const unsigned a = (src >> 24) & 0xFFu;
    const unsigned ia = 255u - a;
    const unsigned r = (((src & 0xFFu) * a) + ((dst & 0xFFu) * ia)) / 255u;
    const unsigned g = ((((src >> 8) & 0xFFu) * a) + (((dst >> 8) & 0xFFu) * ia)) / 255u;
    const unsigned b = ((((src >> 16) & 0xFFu) * a) + (((dst >> 16) & 0xFFu) * ia)) / 255u;
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

static void DrawDangerZone(uint32_t* frame, int width, int origin, bool reference)
{
    static struct PortDangerZoneState dz;
    Port_DangerZoneSnapshot(&dz);
    if (!dz.active)
        return;

    // Awakening/Conquest purple-magenta translucent fill + crisp outer perimeter border (ABGR).
    const uint32_t kFill = 0x58B030D4u;   // ~35% alpha RGB(212, 48, 176)
    const uint32_t kBorder = 0xB8FF78FFu; // ~72% alpha RGB(255, 120, 255)
    const int offsetX = origin - dz.cameraX;
    const int offsetY = -dz.cameraY;
    const int clipL = offsetX > 0 ? offsetX : 0;
    const int clipT = offsetY > 0 ? offsetY : 0;
    const int clipR = offsetX + dz.mapW * 16 < width ? offsetX + dz.mapW * 16 : width;
    const int clipB = offsetY + dz.mapH * 16 < GBA_SCREEN_HEIGHT ? offsetY + dz.mapH * 16 : GBA_SCREEN_HEIGHT;
    const int gpuEnd = origin + GBA_SCREEN_WIDTH;

    for (int ty = 0; ty < dz.mapH; ty++) {
        const int sy0 = offsetY + ty * 16;
        const int sy1 = sy0 + 16;
        if (sy1 <= clipT || sy0 >= clipB)
            continue;
        for (int tx = 0; tx < dz.mapW; tx++) {
            if (!dz.grid[ty][tx])
                continue;
            const int sx0 = offsetX + tx * 16;
            const int sx1 = sx0 + 16;
            if (sx1 <= clipL || sx0 >= clipR)
                continue;

            const bool edgeTop = (ty == 0) || !dz.grid[ty - 1][tx];
            const bool edgeBot = (ty + 1 >= dz.mapH) || !dz.grid[ty + 1][tx];
            const bool edgeLeft = (tx == 0) || !dz.grid[ty][tx - 1];
            const bool edgeRight = (tx + 1 >= dz.mapW) || !dz.grid[ty][tx + 1];

            const int y0 = sy0 > clipT ? sy0 : clipT;
            const int y1 = sy1 < clipB ? sy1 : clipB;
            const int x0 = sx0 > clipL ? sx0 : clipL;
            const int x1 = sx1 < clipR ? sx1 : clipR;

            for (int y = y0; y < y1; y++) {
                uint32_t* row = frame + (size_t)y * width;
                const bool isHBorder = (edgeTop && y == sy0) || (edgeBot && y == sy1 - 1);
                for (int x = x0; x < x1; x++) {
                    const bool isBorder = isHBorder || (edgeLeft && x == sx0) || (edgeRight && x == sx1 - 1);
                    const uint32_t col = isBorder ? kBorder : kFill;
                    if (!reference && x >= origin && x < gpuEnd)
                        row[x] = col;
                    else
                        row[x] = AlphaBlendAbgr(row[x], col);
                }
            }
        }
    }
}

void Port_ThreatDraw(uint32_t* frame, int width, int origin, bool reference)
{
    DrawDangerZone(frame, width, origin, reference);
    if (!virtuappu_mode1_obj_highlights)
        return;
    virtuappu_mode1_obj_highlights = NULL;

    const int offsetX = origin - sState.cameraX, offsetY = -sState.cameraY;
    const struct Overlay overlay = {
        .frame = frame, .width = width,
        .origin = origin, .reference = reference,
        .left = offsetX > 0 ? offsetX : 0,
        .top = offsetY > 0 ? offsetY : 0,
        .right = offsetX + sState.mapWidth < width ? offsetX + sState.mapWidth : width,
        .bottom = offsetY + sState.mapHeight < GBA_SCREEN_HEIGHT ? offsetY + sState.mapHeight : GBA_SCREEN_HEIGHT,
    };
    if (sState.count) {
        const struct Point target = { sState.destination.x * 16 + 8 + offsetX, sState.destination.y * 16 + 8 + offsetY };
        const int tick = (int)(Port_FrameCount() % PULSE_SPACING);
        const int phase = ((PULSE_SPACING - tick) % PULSE_SPACING) * SUBPIXELS;

        memset(sStroke, 0, width * GBA_SCREEN_HEIGHT);
        for (int i = 0; i < sState.count; i++) {
            const struct Point enemy = { sState.enemies[i].x * 16 + 8 + offsetX, sState.enemies[i].y * 16 + 8 + offsetY };
            Highlight(&overlay, enemy);
            DrawArc(&overlay, enemy, target, phase);
        }
        Reticle(&overlay, target);

        for (int y = overlay.top; y < overlay.bottom; y++) {
            for (int x = overlay.left; x < overlay.right; x++) {
                const int pixel = y * width + x;
                if (sStroke[pixel])
                    frame[pixel] = sColors[sStroke[pixel]];
            }
        }
    }

    if (sState.effectiveCount)
        DrawDangerBadges(&overlay);
}
