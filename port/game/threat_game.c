// SPDX-License-Identifier: GPL-3.0-or-later
#include "global.h"
#include "bm.h"
#include "bmarch.h"
#include "bmitem.h"
#include "bmmap.h"
#include "bmphase.h"
#include "bmunit.h"
#include "bmbattle.h"
#include "ekrbattle.h"
#include "event.h"
#include "mapanim.h"
#include "scene.h"
#include "cp_common.h"
#include "playerphase.h"
#include "cgtext.h"
#include "helpbox.h"
#include "popup.h"
#include "uimenu.h"
#include "bmtrade.h"
#include "bksel.h"
#include "cgtext.h"
#include "helpbox.h"
#include "popup.h"
#include "uiconfig.h"
#include "statscreen.h"
#include "constants/items.h"
#include "constants/songs.h"
#include "constants/terrains.h"
#include "soundwrapper.h"
#include "m4a.h"
#include "port/threat.h"
#include "port/support_hearts.h"
#include "port/unit_panel_assets.h"
#include "port/widescreen.h"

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

int Port_ThreatUnitSpriteTag(const struct SMSHandle *sprite)
{
    const int x = sprite->xDisplay / 16, y = sprite->yDisplay / 16;
    if (!gBmMapUnit || x < 0 || y < 0 || x >= gBmMapSize.x || y >= gBmMapSize.y)
        return PORT_WIDE_OAM_WORLD;

    const u8 id = gBmMapUnit[y][x];
    if (Port_WideOamIsEnemy(id)) {
        const struct Unit *unit = GetUnit(id);
        if (UNIT_IS_VALID(unit) && unit->pMapSpriteHandle == sprite)
            return id;
    }

    return PORT_WIDE_OAM_WORLD;
}

static bool8 HasEffectiveWeapon(struct Unit *enemy)
{
    // The equipped weapon is the first usable inventory item.
    const u16 equipped = GetUnitEquippedWeapon(enemy);
    if (equipped && GetItemUses(equipped) && IsItemEffectiveAgainst(equipped, gActiveUnit))
        return TRUE;

    for (int i = 0; i < UNIT_ITEM_COUNT; i++) {
        const u16 item = enemy->items[i];
        if (item != equipped && CanUnitUseWeapon(enemy, item) &&
            GetItemUses(item) && IsItemEffectiveAgainst(item, gActiveUnit))
            return TRUE;
    }
    return FALSE;
}

static void SnapshotEffectiveSprites(struct PortThreatState *state)
{
    const u8 *tags = Port_WideOamTags();
    for (int i = 0; i < PORT_THREAT_OAM_COUNT; i++) {
        const u8 id = tags[i];
        if (!Port_WideOamIsEnemy(id))
            continue;

        state->objects[i] = PORT_THREAT_OBJ_ENEMY;
        struct Unit *unit = GetUnit(id);
        if (!UNIT_IS_VALID(unit) || !unit->pClassData || unit->curHP <= 0 ||
            (unit->state & (US_UNAVAILABLE | US_HIDDEN | US_RESCUED | US_BIT9)) ||
            unit->xPos < 0 || unit->xPos >= gBmMapSize.x || unit->yPos < 0 || unit->yPos >= gBmMapSize.y ||
            (gPlaySt.chapterVisionRange && !gBmMapFog[unit->yPos][unit->xPos]))
            continue;

        if (HasEffectiveWeapon(unit)) {
            state->objects[i] = PORT_THREAT_OBJ_EFFECTIVE;
            state->effectiveCount++;
        }
    }
}

void Port_ThreatSnapshot(struct PortThreatState *state)
{
    const unsigned dispcnt = REG_DISPCNT;
    state->count = 0;
    state->effectiveCount = 0;
    memset(state->objects, PORT_THREAT_OBJ_NONE, sizeof(state->objects));

    if ((dispcnt & (7 | DISPCNT_FORCED_BLANK)) || !(dispcnt & DISPCNT_BG3_ON) ||
        !gBmMapUnit || !gBmMapFog ||
        gBmMapSize.x <= 0 || gBmMapSize.x > MAP_MAX || gBmMapSize.y <= 0 || gBmMapSize.y > MAP_MAX ||
        !Port_PlayerPhaseSelectingMove())
        return;

    state->cameraX = gBmSt.camera.x;
    state->cameraY = gBmSt.camera.y;
    state->mapWidth = gBmMapSize.x * 16;
    state->mapHeight = gBmMapSize.y * 16;

    SnapshotEffectiveSprites(state);

    const int x = gBmSt.playerCursor.x, y = gBmSt.playerCursor.y;
    if (!gBmMapMovement || !gBmMapTerrain || !gBmMapHidden ||
        x < 0 || y < 0 || x >= gBmMapSize.x || y >= gBmMapSize.y || !CanMoveActiveUnitTo(x, y))
        return;

    state->destination = (struct PortThreatTile){ x, y };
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

int Port_SupportHeartGameCamera(int *camX, int *camY, int *mapW, int *mapH, int *ready)
{
    const unsigned dispcnt = REG_DISPCNT;
    if (!Proc_Find(gProc_BMapMain) || !gBmMapUnit ||
        gBmMapSize.x <= 0 || gBmMapSize.x > MAP_MAX ||
        gBmMapSize.y <= 0 || gBmMapSize.y > MAP_MAX)
        return 0;

    *camX = gBmSt.camera.x;
    *camY = gBmSt.camera.y;
    *mapW = gBmMapSize.x * 16;
    *mapH = gBmMapSize.y * 16;

    // Wait until the Player Phase banner has cleared and the player is on the map.
    struct Proc *pp = Proc_Find(gProcScr_PlayerPhase);
    *ready = (pp && !pp->proc_lockCnt && pp->proc_idleCb == (ProcFunc)PlayerPhase_MainIdle &&
              !(dispcnt & (7 | DISPCNT_FORCED_BLANK)) && (dispcnt & DISPCNT_BG3_ON)) ? 1 : 0;
    return 1;
}

extern struct ProcCmd CONST_DATA ProcScr_GameOverScreen[];
extern struct ProcCmd gProcScr_TalkWaitForInput[];
extern struct ProcCmd gProcScr_TalkChoice[];
extern struct ProcCmd gProcScr_YesNoChoice[];
extern struct ProcCmd ProcScr_Popup2[];

int Port_CountDeadBlueUnits(void)
{
    int dead = 0;
    for (int id = 1; id < 0x40; id++) {
        struct Unit *u = GetUnit(id);
        if (!UNIT_IS_VALID(u) || !u->pCharacterData)
            continue;
        if ((u->state & US_DEAD) || u->curHP <= 0)
            dead++;
    }
    return dead;
}

static int InBattle(void)
{
    return Proc_Find(gProc_ekrBattle) || Proc_Find(gProc_ekrBattleDeamon) ||
           Proc_Find(ProcScr_MapAnimBattle) || Proc_Find(ProcScr_MapAnimEventBattle);
}

static int BlueUnitDyingInBattle(void)
{
    if (!InBattle())
        return 0;
    if (gBattleActor.unit.pCharacterData && UNIT_FACTION(&gBattleActor.unit) == FACTION_BLUE &&
        gBattleActor.hpInitial > 0 && gBattleActor.unit.curHP <= 0)
        return 1;
    if (gBattleTarget.unit.pCharacterData && UNIT_FACTION(&gBattleTarget.unit) == FACTION_BLUE &&
        gBattleTarget.hpInitial > 0 && gBattleTarget.unit.curHP <= 0)
        return 1;
    return 0;
}

static int SkipBlockingPromptActive(void)
{
    return EventEngineExists() || BattleEventEngineExists() ||
           Proc_Find(gProcScr_TalkOpen) || IsTalkActive() ||
           Proc_Find(gProcScr_TalkWaitForInput) || CgTextExists() ||
           Proc_Find(gProcScr_BoxDialogue) || Proc_Find(ProcScr_BrownTextBox) ||
           Proc_Find(gProcScr_YesNoChoice) || Proc_Find(gProcScr_TalkChoice) ||
           Proc_Find(ProcScr_Popup) || Proc_Find(ProcScr_Popup2) ||
           Port_UiMenuActive();
}

// Returns 1 for Enemy/NPC phase skip, 2 for battle animation skip, 0 if not skippable.
int Port_SkipCanStart(void)
{
    if (!Proc_Find(gProc_BMapMain) || Proc_Find(ProcScr_GameOverScreen))
        return 0;
    if (SkipBlockingPromptActive())
        return 0;
    if (BlueUnitDyingInBattle())
        return 0;
    if (InBattle())
        return 2;
    if (gPlaySt.faction != FACTION_BLUE && Proc_Find(gProcScr_CpPhase))
        return 1;
    return 0;
}

int Port_SkipStillActive(int mode, int deadBlueBaseline)
{
    if (!Proc_Find(gProc_BMapMain) || Proc_Find(ProcScr_GameOverScreen))
        return 0;
    if (SkipBlockingPromptActive())
        return 0;
    if (Port_CountDeadBlueUnits() > deadBlueBaseline || BlueUnitDyingInBattle())
        return 0;
    if (mode == 1)
        return gPlaySt.faction != FACTION_BLUE && Proc_Find(gProcScr_CpPhase) != NULL;
    if (mode == 2)
        return InBattle();
    return 0;
}

static bool8 sDangerZoneOn;
static u32 sDangerHash;
static bool8 sDangerCacheValid;
static u8 sDangerCache[MAP_MAX][MAP_MAX];

static int DangerZoneAllowedOnMap(void)
{
    if (!Port_WidePanelMapDockable() || !gBmMapUnit || !gBmMapTerrain)
        return 0;
    if (gBmSt.gameGfxSemaphore != 0)
        return 0;
    if (gBmMapSize.x <= 0 || gBmMapSize.x > MAP_MAX || gBmMapSize.y <= 0 || gBmMapSize.y > MAP_MAX)
        return 0;
    if (EventEngineExists() || BattleEventEngineExists() || InBattle() || Port_WideChapterIntroActive())
        return 0;
    if (Port_UiMenuActive() || Proc_Find(ProcScr_TradeMenu) || Proc_Find(gProcScr_BKSEL) ||
        Proc_Find(ProcScr_Config_Field) || Proc_Find(gProcScr_HelpBox))
        return 0;
    return 1;
}

void Port_DangerZoneToggle(void)
{
    if (!DangerZoneAllowedOnMap())
        return;
    sDangerZoneOn = !sDangerZoneOn;
    sDangerCacheValid = FALSE;
    PlaySoundEffect(sDangerZoneOn ? SONG_SE_SYS_WINDOW_SELECT1 : SONG_SE_SYS_WINDOW_CANSEL1);
}

static u32 HashDangerState(void)
{
    u32 h = 2166136261u;
    #define MIX(v) do { h ^= (u32)(v); h *= 16777619u; } while (0)
    MIX(gPlaySt.chapterIndex);
    MIX(gPlaySt.chapterTurnNumber);
    MIX(gPlaySt.chapterVisionRange);
    MIX(gBmMapSize.x);
    MIX(gBmMapSize.y);
    for (int id = 1; id < 0xC0; id++) {
        struct Unit *u = GetUnit(id);
        if (!u || !u->pCharacterData)
            continue;
        MIX(id);
        MIX(u->xPos);
        MIX(u->yPos);
        MIX(u->curHP);
        MIX(u->state);
        MIX(u->statusIndex);
        MIX(u->statusDuration);
        for (int s = 0; s < UNIT_ITEM_COUNT && u->items[s]; s++)
            MIX(u->items[s]);
    }
    if (gPlaySt.chapterVisionRange && gBmMapFog) {
        for (int y = 0; y < gBmMapSize.y; y++)
            for (int x = 0; x < gBmMapSize.x; x++)
                MIX(gBmMapFog[y][x] != 0);
    }
    #undef MIX
    return h;
}

static void MarkAttackRangeFrom(int sx, int sy, unsigned mask)
{
    for (int r = 1; r <= MAX_WEAPON_RANGE; r++) {
        if (!(mask & (1u << r)))
            continue;
        for (int dy = -r; dy <= r; dy++) {
            const int ty = sy + dy;
            if (ty < 0 || ty >= gBmMapSize.y)
                continue;
            const int rem = r - ABS(dy);
            const int tx1 = sx - rem;
            if (tx1 >= 0 && tx1 < gBmMapSize.x)
                sDangerCache[ty][tx1] = 1;
            if (rem > 0) {
                const int tx2 = sx + rem;
                if (tx2 >= 0 && tx2 < gBmMapSize.x)
                    sDangerCache[ty][tx2] = 1;
            }
        }
    }
}

static void RecomputeDangerZone(void)
{
    memset(sDangerCache, 0, sizeof(sDangerCache));
    const int dx[] = { -1, 1, 0, 0 }, dy[] = { 0, 0, -1, 1 };

    for (int id = FACTION_RED + 1; id < FACTION_RED + 0x40; id++) {
        struct Unit *unit = GetUnit(id);
        if (!UNIT_IS_VALID(unit) || !unit->pCharacterData)
            continue;
        if (unit->state & (US_UNAVAILABLE | US_RESCUED | US_UNDER_A_ROOF))
            continue;
        if (unit->xPos < 0 || unit->xPos >= gBmMapSize.x || unit->yPos < 0 || unit->yPos >= gBmMapSize.y)
            continue;
        if (gPlaySt.chapterVisionRange && gBmMapFog && gBmMapFog[unit->yPos][unit->xPos] == 0)
            continue;

        struct Unit nextPhase = *unit;
        if (nextPhase.statusDuration == 1 && nextPhase.statusIndex != UNIT_STATUS_RECOVER)
            nextPhase.statusIndex = UNIT_STATUS_NONE;
        if (nextPhase.statusIndex == UNIT_STATUS_SLEEP || nextPhase.statusIndex == UNIT_STATUS_PETRIFY ||
            nextPhase.statusIndex == UNIT_STATUS_13)
            continue;

        const int ridden = (unit->state & US_IN_BALLISTA) ? GetBallistaItemAt(unit->xPos, unit->yPos) : 0;
        if (ridden) {
            MarkAttackRangeFrom(unit->xPos, unit->yPos, RangeMask(ridden));
            continue;
        }
        nextPhase.state &= ~US_IN_BALLISTA;

        unsigned physical = 0, magic = 0;
        const bool8 ballista = (UNIT_CATTRIBUTES(unit) & CA_BALLISTAE) != 0;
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
            continue;

        int mov = UNIT_MOV(unit);
        if ((unit->ai_config & AI_UNIT_CONFIG_FLAG_STAY) || (unit->ai1 >= AI_A_03 && unit->ai1 <= AI_A_05))
            mov = 0;
        mov = Clamp(mov, 0, UNIT_MOV_MAX(unit));

        const int left = Clamp(unit->xPos - mov, 0, gBmMapSize.x - 1);
        const int right = Clamp(unit->xPos + mov, 0, gBmMapSize.x - 1);
        const int top = Clamp(unit->yPos - mov, 0, gBmMapSize.y - 1);
        const int bottom = Clamp(unit->yPos + mov, 0, gBmMapSize.y - 1);
        const s8 *terrainCosts = GetUnitMovementCost(&nextPhase);

        memset(sMoveCost, 0xFF, sizeof(sMoveCost));
        sMoveCost[unit->yPos][unit->xPos] = 0;

        for (int cost = 0; cost <= mov; cost++) {
            for (int y = top; y <= bottom; y++) {
                for (int x = left; x <= right; x++) {
                    if (sMoveCost[y][x] != cost)
                        continue;

                    const int occupant = gBmMapUnit[y][x];
                    const bool8 empty = (!occupant || (gActiveUnit && occupant == gActiveUnit->index)) &&
                        !(gBmMapHidden[y][x] & HIDDEN_BIT_UNIT);
                    if (cost == 0 || empty) {
                        unsigned mask = physical;
                        if (magic && !IsPositionMagicSealed(x, y))
                            mask |= magic;
                        if (ballista) {
                            const int bitem = GetBallistaItemAt(x, y);
                            if (bitem)
                                mask |= RangeMask(bitem);
                        }
                        if (mask)
                            MarkAttackRangeFrom(x, y, mask);
                    }

                    for (int dir = 0; dir < 4; dir++) {
                        const int nx = x + dx[dir], ny = y + dy[dir];
                        if (nx < left || nx > right || ny < top || ny > bottom)
                            continue;
                        const int step = terrainCosts[gBmMapTerrain[ny][nx]];
                        if (step < 0 || cost + step > mov)
                            continue;
                        const int blocker = gBmMapUnit[ny][nx];
                        if (blocker && !AreUnitsAllied(unit->index, blocker))
                            continue;
                        if (cost + step < sMoveCost[ny][nx])
                            sMoveCost[ny][nx] = (u8)(cost + step);
                    }
                }
            }
        }
    }
}

void Port_DangerZoneSnapshot(struct PortDangerZoneState *out)
{
    out->active = 0;
    if (!sDangerZoneOn || !DangerZoneAllowedOnMap())
        return;
    const u32 h = HashDangerState();
    if (!sDangerCacheValid || h != sDangerHash) {
        RecomputeDangerZone();
        sDangerHash = h;
        sDangerCacheValid = TRUE;
    }
    out->active = 1;
    out->mapW = gBmMapSize.x;
    out->mapH = gBmMapSize.y;
    out->cameraX = gBmSt.camera.x;
    out->cameraY = gBmSt.camera.y;
    memcpy(out->grid, sDangerCache, sizeof(sDangerCache));
}
