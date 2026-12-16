// SPDX-License-Identifier: GPL-3.0-or-later
#include "port.h"
#include "../../include/port/threat.h"

#include <math.h>
#include <stdlib.h>

#pragma clang section bss = "" data = ""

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

struct Overlay {
    uint32_t *frame;
    int width;
    int left, top, right, bottom;
};

struct Point {
    int x, y;
};

void Port_ThreatSetEnabled(bool enabled)
{
    sEnabled = enabled;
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
            if (Inside(o, center.x + x, center.y + y)) {
                uint32_t *pixel = &o->frame[(center.y + y) * o->width + center.x + x];
                const bool border = x == -8 || x == 7 || y == -8 || y == 7;
                *pixel = Tint(*pixel, border ? 148 : 52);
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

void Port_ThreatDraw(uint32_t* frame, int width, int origin)
{
    struct PortThreatState state;
    if (!sEnabled)
        return;
    Port_ThreatSnapshot(&state);
    if (!state.count)
        return;

    const int offsetX = origin - state.cameraX, offsetY = -state.cameraY;
    const struct Overlay overlay = {
        .frame = frame, .width = width,
        .left = offsetX > 0 ? offsetX : 0,
        .top = offsetY > 0 ? offsetY : 0,
        .right = offsetX + state.mapWidth < width ? offsetX + state.mapWidth : width,
        .bottom = offsetY + state.mapHeight < GBA_SCREEN_HEIGHT ? offsetY + state.mapHeight : GBA_SCREEN_HEIGHT,
    };
    const struct Point target = { state.destination.x * 16 + 8 + offsetX, state.destination.y * 16 + 8 + offsetY };
    const int tick = (int)(Port_FrameCount() % PULSE_SPACING);
    const int phase = ((PULSE_SPACING - tick) % PULSE_SPACING) * SUBPIXELS;

    memset(sStroke, 0, width * GBA_SCREEN_HEIGHT);
    for (int i = 0; i < state.count; i++) {
        const struct Point enemy = { state.enemies[i].x * 16 + 8 + offsetX, state.enemies[i].y * 16 + 8 + offsetY };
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
