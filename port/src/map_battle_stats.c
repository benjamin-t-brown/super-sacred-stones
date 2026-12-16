// SPDX-License-Identifier: GPL-3.0-or-later
// Draws live map battle stats on the host over the finished frame.
#include "port.h"
#include "unit_panel.h"
#include "../../include/port/mapbattle.h"

#pragma clang section bss = "" data = ""

enum { MARGIN = 3, CLEARANCE = 8 };

static bool sEnabled = true;

void Port_MapBattleSetEnabled(int enabled)
{
    sEnabled = enabled != 0;
}

int Port_MapBattleEnabled(void)
{
    return sEnabled;
}

struct Rect {
    int x, y, w, h;
};

static bool Overlaps(struct Rect a, struct Rect b)
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

static bool Clear(struct Rect box, const struct PortMapBattle* mb)
{
    for (int i = 0; i < mb->count; i++) {
        const struct Rect unit = { mb->unitX[i] - CLEARANCE, mb->unitY[i] - CLEARANCE,
                                   16 + 2 * CLEARANCE, 16 + 2 * CLEARANCE };
        if (Overlaps(box, unit))
            return false;
    }
    if (mb->boxTop >= 0) {
        const struct Rect hp = {
            mb->boxLeft, mb->boxTop, mb->boxRight - mb->boxLeft, mb->boxBottom - mb->boxTop,
        };
        if (Overlaps(box, hp))
            return false;
    }
    return true;
}

// Corners of the screen half away from the combatants come first, as with
// the game's own HP window; then the other corners, then a scan of the whole
// viewport. Returns false when nothing is clear: better no readout than one
// over a combatant.
static bool Place(const struct PortMapBattle* mb, int w, int h, struct Rect* out)
{
    int mid = 0, cx = 0;
    for (int i = 0; i < mb->count; i++) {
        mid += mb->unitY[i] + 8;
        cx += mb->unitX[i] + 8;
    }
    mid /= mb->count;
    cx /= mb->count;
    const int top = MARGIN, bottom = GBA_SCREEN_HEIGHT - h - MARGIN;
    const int left = MARGIN, right = GBA_SCREEN_WIDTH - w - MARGIN;
    const int near = mid < GBA_SCREEN_HEIGHT / 2 ? top : bottom;
    const int far = near == top ? bottom : top;
    const int firstX = cx < GBA_SCREEN_WIDTH / 2 ? right : left;
    const int secondX = firstX == left ? right : left;
    const struct Rect candidates[] = {
        { firstX, far, w, h }, { secondX, far, w, h }, { firstX, near, w, h }, { secondX, near, w, h },
    };
    for (unsigned i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++)
        if (Clear(candidates[i], mb)) {
            *out = candidates[i];
            return true;
        }
    const int dy = far == top ? 1 : -1;
    const int dx = firstX == left ? 1 : -1;
    for (int y = far; y >= top && y <= bottom; y += dy) {
        for (int x = firstX; x >= left && x <= right; x += dx) {
            const struct Rect r = { x, y, w, h };
            if (Clear(r, mb)) {
                *out = r;
                return true;
            }
        }
    }
    return false;
}

bool Port_MapBattleCard(struct PortS2Forecast* card, unsigned char* windowColor)
{
    struct PortMapBattle mb;
    if (!sEnabled || Port_MapBattleSnapshot(&mb) < 1 || mb.hidden)
        return false;
    memset(card, 0, sizeof(*card));
    card->valid = PORT_S2_FORECAST_LIVE;
    card->attacker = mb.fighter[0];
    card->attacker.icon = mb.icon[0];
    if (mb.count > 1) {
        card->defender = mb.fighter[1];
        card->defender.icon = mb.icon[1];
    } else {
        card->defender.icon = -1; /* single-actor effect: no second card */
        card->defender.maxHp = 0;
    }
    *windowColor = mb.windowColor;
    return true;
}

bool Port_MapBattleDraw(uint32_t* frame, int pitch, int origin)
{
    struct PortMapBattle mb;
    if (!sEnabled || Port_MapBattleSnapshot(&mb) < 1 || mb.hidden)
        return false;
    int w, h;
    struct Rect box;
    bool compact = false;
    Port_UnitPanelMapBattleSize(&mb, compact, &w, &h);
    if (!Place(&mb, w, h, &box)) {
        compact = true;
        Port_UnitPanelMapBattleSize(&mb, compact, &w, &h);
        if (!Place(&mb, w, h, &box))
            return false;
    }
    Port_UnitPanelDrawMapBattle(frame, pitch, origin + box.x, box.y, &mb, compact);
    return true;
}
