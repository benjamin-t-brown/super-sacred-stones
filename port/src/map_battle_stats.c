// SPDX-License-Identifier: GPL-3.0-or-later
// Draws live map battle stats on the host over the finished frame.
#include "port.h"
#include "unit_panel.h"
#include "../../include/port/mapbattle.h"

#if defined(__clang__)
#pragma clang section bss = "" data = ""
#endif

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

static bool ColumnClear(struct Rect box, const struct PortMapBattle* mb)
{
    for (int i = 0; i < mb->count; i++) {
        const int w = mb->unitRight[i] - mb->unitLeft[i];
        const int h = mb->unitBottom[i] - mb->unitTop[i];
        if (w <= 0 || h <= 0)
            continue;
        const struct Rect unit = { mb->unitLeft[i], mb->unitTop[i], w, h };
        if (Overlaps(box, unit))
            return false;
    }
    if (mb->boxTop >= 0) {
        // Include the HP-number tab protruding below the frame.
        const struct Rect hp = {
            mb->boxLeft, mb->boxTop, mb->boxRight - mb->boxLeft, mb->boxLow + 1 - mb->boxTop,
        };
        if (Overlaps(box, hp))
            return false;
    }
    return true;
}

static bool RowInBounds(int y)
{
    return y >= 0 && y + PORT_MAP_BATTLE_COLUMN_H <= GBA_SCREEN_HEIGHT;
}

// Finds the clear spot on row y nearest to centered under the combatant's
// half, sliding sideways along the window edge when a fighter is in the way.
static bool ColumnOnRow(const struct PortMapBattle* mb, int i, int y, const struct Rect* taken,
                        unsigned takenMask, struct Rect* out)
{
    const int center = (mb->halfLeft[i] + mb->halfRight[i] - PORT_MAP_BATTLE_COLUMN_W) / 2;
    for (int d = 0; d <= GBA_SCREEN_WIDTH; d++) {
        for (int sign = -1; sign <= 1; sign += 2) {
            if (d == 0 && sign > 0)
                continue;
            const struct Rect box = { center + sign * d, y, PORT_MAP_BATTLE_COLUMN_W, PORT_MAP_BATTLE_COLUMN_H };
            if (box.x < 0 || box.x + box.w > GBA_SCREEN_WIDTH || !ColumnClear(box, mb))
                continue;
            bool free = true;
            for (int j = 0; j < 2 && free; j++)
                if ((takenMask & (1u << j)) && Overlaps(box, taken[j]))
                    free = false;
            if (free) {
                *out = box;
                return true;
            }
        }
    }
    return false;
}

// Places each combatant's column on the side of the vanilla window facing
// away from the fighters: a fight above the window hangs the columns below
// it, and a fight below it places them above. A column a fighter would cover
// slides sideways along that edge, then tries the other edge; it is skipped
// only when no spot on screen is clear.
static unsigned PlaceColumns(const struct PortMapBattle* mb, struct Rect* out)
{
    int fy = 0;
    for (int i = 0; i < mb->count; i++) {
        if (mb->unitBottom[i] > mb->unitTop[i])
            fy += (mb->unitTop[i] + mb->unitBottom[i]) / 2;
        else
            fy += mb->unitY[i] + 8;
    }
    fy /= mb->count;
    const int wy = (mb->boxTop + mb->boxLow) / 2;
    const bool preferBelow = fy < wy;
    const int belowY = mb->boxLow + 2;
    const int aboveY = mb->boxTop - 2 - PORT_MAP_BATTLE_COLUMN_H;
    const int preferredY = preferBelow ? belowY : aboveY;
    const int alternateY = preferBelow ? aboveY : belowY;
    unsigned placed = 0;
    for (int i = 0; i < mb->count; i++) {
        if ((RowInBounds(preferredY) && ColumnOnRow(mb, i, preferredY, out, placed, &out[i])) ||
            (RowInBounds(alternateY) && ColumnOnRow(mb, i, alternateY, out, placed, &out[i])))
            placed |= 1u << i;
    }
    return placed;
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
    if (!sEnabled || Port_MapBattleSnapshot(&mb) < 1 || mb.hidden || mb.boxTop < 0)
        return false;
    struct Rect boxes[2];
    const unsigned placed = PlaceColumns(&mb, boxes);
    if (!placed)
        return false;
    for (int i = 0; i < mb.count; i++)
        if (placed & (1u << i))
            Port_UnitPanelDrawMapBattleColumn(frame, pitch, origin + boxes[i].x, boxes[i].y, &mb.fighter[i], mb.fill[i]);
    return true;
}
