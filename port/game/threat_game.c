// SPDX-License-Identifier: GPL-3.0-or-later
#include "global.h"
#include "bm.h"
#include "bmarch.h"
#include "bmitem.h"
#include "bmmap.h"
#include "bmphase.h"
#include "bmunit.h"
#include "cp_common.h"
#include "constants/items.h"
#include "constants/terrains.h"
#include "port/threat.h"

#pragma clang section bss = "" data = ""

enum { MAP_MAX = 64, MAX_WEAPON_RANGE = 15 };

static u8 sMoveCost[MAP_MAX][MAP_MAX];

static int Clamp(int value, int lo, int hi)
{
    if (value < lo)
        return lo;
    return value > hi ? hi : value;
}

static int Distance(int x, int y, struct PortThreatTile tile)
{
    return ABS(x - tile.x) + ABS(y - tile.y);
}

static unsigned RangeMask(int item)
{
    const int minRange = GetItemMinRange(item);
    const int maxRange = GetItemMaxRange(item);
    unsigned mask = 0;
    for (int i = minRange; i <= maxRange; i++)
        mask |= 1u << i;
    return mask;
}

static bool8 CanThreaten(struct Unit *unit, struct PortThreatTile target)
{
    int mov = UNIT_MOV(unit);
    unsigned physical = 0, magic = 0;
    const bool8 ballista = (UNIT_CATTRIBUTES(unit) & CA_BALLISTAE) != 0;
    const int ridden = (unit->state & US_IN_BALLISTA) ? GetBallistaItemAt(unit->xPos, unit->yPos) : 0;

    // Account for explicit movement restrictions. The overlay computes
    // potential reach without predicting decisions made by chapter scripts.
    if ((unit->ai_config & AI_UNIT_CONFIG_FLAG_STAY) || (unit->ai1 >= AI_A_03 && unit->ai1 <= AI_A_05))
        mov = 0;
    mov = Clamp(mov, 0, UNIT_MOV_MAX(unit));
    const int fromOrigin = Distance(unit->xPos, unit->yPos, target);
    if (fromOrigin > mov + MAX_WEAPON_RANGE)
        return FALSE;

    // Statuses with one turn left wear off at the start of the enemy phase.
    struct Unit nextPhase = *unit;
    if (nextPhase.statusDuration == 1 && nextPhase.statusIndex != UNIT_STATUS_RECOVER)
        nextPhase.statusIndex = UNIT_STATUS_NONE;
    if (nextPhase.statusIndex == UNIT_STATUS_SLEEP || nextPhase.statusIndex == UNIT_STATUS_PETRIFY ||
        nextPhase.statusIndex == UNIT_STATUS_13)
        return FALSE;
    if (ridden)
        return fromOrigin <= MAX_WEAPON_RANGE && (RangeMask(ridden) & (1u << fromOrigin));
    nextPhase.state &= ~US_IN_BALLISTA;

    for (int i = 0; i < UNIT_ITEM_COUNT && unit->items[i]; i++) {
        const int item = unit->items[i];
        if (ITEM_INDEX(item) == ITEM_NIGHTMARE || !CanUnitUseWeapon(&nextPhase, item) || !GetItemUses(item))
            continue;
        if (GetItemAttributes(item) & IA_MAGIC)
            magic |= RangeMask(item);
        else
            physical |= RangeMask(item);
    }
    if (!(physical | magic) && !ballista)
        return FALSE;

    const int left = Clamp(unit->xPos - mov, 0, gBmMapSize.x - 1);
    const int right = Clamp(unit->xPos + mov, 0, gBmMapSize.x - 1);
    const int top = Clamp(unit->yPos - mov, 0, gBmMapSize.y - 1);
    const int bottom = Clamp(unit->yPos + mov, 0, gBmMapSize.y - 1);
    const s8 *terrainCosts = GetUnitMovementCost(&nextPhase);
    const int dx[] = { -1, 1, 0, 0 }, dy[] = { 0, 0, -1, 1 };

    memset(sMoveCost, 0xFF, sizeof(sMoveCost));
    sMoveCost[unit->yPos][unit->xPos] = 0;

    // Process reachable tiles by increasing cost. Allies can be passed through,
    // but an attack must start on an empty tile or on the enemy's current tile.
    for (int cost = 0; cost <= mov; cost++) {
        for (int y = top; y <= bottom; y++) {
            for (int x = left; x <= right; x++) {
                if (sMoveCost[y][x] != cost)
                    continue;

                const int distance = Distance(x, y, target);
                const int occupant = gBmMapUnit[y][x];
                const bool8 empty = (!occupant || occupant == gActiveUnit->index) &&
                    !(gBmMapHidden[y][x] & HIDDEN_BIT_UNIT);
                if (distance && distance <= MAX_WEAPON_RANGE && (cost == 0 || empty)) {
                    const unsigned range = 1u << distance;
                    if ((physical & range) || ((magic & range) && !IsPositionMagicSealed(x, y)))
                        return TRUE;
                    if (ballista) {
                        const int item = GetBallistaItemAt(x, y);
                        if (item && (RangeMask(item) & range))
                            return TRUE;
                    }
                }

                if (cost == mov)
                    continue;
                for (int i = 0; i < 4; i++) {
                    const int nx = x + dx[i], ny = y + dy[i];
                    if (nx < left || nx > right || ny < top || ny > bottom ||
                        (nx == target.x && ny == target.y))
                        continue;
                    const int uid = gBmMapUnit[ny][nx];
                    if (uid && uid != gActiveUnit->index && !AreUnitsAllied(unit->index, uid))
                        continue;
                    const int terrain = gBmMapTerrain[ny][nx];
                    const int step = terrain < TERRAIN_COUNT ? terrainCosts[terrain] : -1;
                    if (step > 0 && cost + step <= mov && cost + step < sMoveCost[ny][nx])
                        sMoveCost[ny][nx] = cost + step;
                }
            }
        }
    }
    return FALSE;
}

void Port_ThreatSnapshot(struct PortThreatState *state)
{
    const unsigned dispcnt = REG_DISPCNT;
    state->count = 0;

    if ((dispcnt & (7 | DISPCNT_FORCED_BLANK)) || !(dispcnt & DISPCNT_BG3_ON) ||
        !gBmMapUnit || !gBmMapMovement || !gBmMapTerrain || !gBmMapHidden || !gBmMapFog ||
        gBmMapSize.x <= 0 || gBmMapSize.x > MAP_MAX || gBmMapSize.y <= 0 || gBmMapSize.y > MAP_MAX ||
        !Port_PlayerPhaseMoveDestination(&state->destination))
        return;

    state->cameraX = gBmSt.camera.x;
    state->cameraY = gBmSt.camera.y;
    state->mapWidth = gBmMapSize.x * 16;
    state->mapHeight = gBmMapSize.y * 16;

    for (int id = FACTION_RED + 1; id < FACTION_PURPLE; id++) {
        struct Unit *unit = GetUnit(id);
        if (!UNIT_IS_VALID(unit) || !unit->pClassData || unit->curHP <= 0 ||
            (unit->state & (US_UNAVAILABLE | US_HIDDEN | US_RESCUED | US_UNDER_A_ROOF | US_UNSELECTABLE)) ||
            (UNIT_CATTRIBUTES(unit) & CA_UNSELECTABLE) ||
            unit->xPos < 0 || unit->xPos >= gBmMapSize.x || unit->yPos < 0 || unit->yPos >= gBmMapSize.y ||
            (gPlaySt.chapterVisionRange && !gBmMapFog[unit->yPos][unit->xPos]))
            continue;

        if (CanThreaten(unit, state->destination))
            state->enemies[state->count++] = (struct PortThreatTile){ unit->xPos, unit->yPos };
    }
}
