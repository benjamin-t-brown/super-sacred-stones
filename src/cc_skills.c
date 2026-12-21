#ifdef FE8_GAME_CERULEAN

#include "global.h"
#include "cc_skills.h"
#include "bmbattle.h"
#include "bmcontainer.h"
#include "bmitem.h"
#include "bmmap.h"
#include "bmphase.h"
#include "event.h"
#include "eventinfo.h"
#include "bmmenu.h"
#include "bmsave.h"
#include "bmunit.h"
#include "chapterdata.h"
#include "bmudisp.h"
#include "mu.h"
#include "playerphase.h"
#include "uimenu.h"
#include "uiselecttarget.h"
#include "bmtarget.h"
#include "bb.h"
#include "fontgrp.h"
#include "hardware.h"
#include "soundwrapper.h"
#include "uiutils.h"
#include "m4a.h"
#include "constants/songs.h"

extern s8 CanUnitCrossTerrain(struct Unit *unit, int terrain);
extern u8 GenericSelection_BackToUM(ProcPtr proc, struct SelectTarget *target);

u8 CcGetPersonalSkill(int charId)
{
    const u8 *tbl;

    if (charId < 0 || charId > 0xFF)
        return CC_SKILL_NONE;

    tbl = GBA_GET(const u8 *, CC_ADDR_PERSONAL_SKILL_TABLE);
    return tbl ? tbl[charId] : CC_SKILL_NONE;
}

u8 CcGetClassSkill(int classId)
{
    const u8 *tbl;

    if (classId < 0 || classId > 0xFF)
        return CC_SKILL_NONE;

    tbl = GBA_GET(const u8 *, CC_ADDR_CLASS_SKILL_TABLE);
    return tbl ? tbl[classId] : CC_SKILL_NONE;
}

u16 CcGetSkillDescTextId(u8 skillId)
{
    const u8 *tbl;
    const u8 *p;

    if (skillId == CC_SKILL_NONE)
        return 0;

    tbl = GBA_GET(const u8 *, CC_ADDR_SKILL_DESC_TABLE);
    if (!tbl)
        return 0;

    p = tbl + (unsigned)skillId * 2u;
    return (u16)p[0] | (u16)((u16)p[1] << 8);
}

/* Learned skill slots (4 per player charId < 0x46), kept separate from vanilla BWL counters. */
EWRAM_DATA static u8 sCcLearnedSkills[CC_BWL_MAX_CHAR_ID][4] = {0};

int CcGetUnitSkills(struct Unit *unit, u8 *outSkills, int maxSkills)
{
    int count = 0;
    u8 skill;

    if (!unit || !outSkills || maxSkills <= 0)
        return 0;

    if (unit->pCharacterData) {
        skill = CcGetPersonalSkill(unit->pCharacterData->number);
        if (skill != CC_SKILL_NONE && count < maxSkills)
            outSkills[count++] = skill;
    }

    if (unit->pClassData) {
        skill = CcGetClassSkill(unit->pClassData->number);
        if (skill != CC_SKILL_NONE && count < maxSkills)
            outSkills[count++] = skill;
    }

    if (unit->pCharacterData && unit->pCharacterData->number < CC_BWL_MAX_CHAR_ID) {
        int charId = unit->pCharacterData->number;
        int i;
        for (i = 0; i < 4 && count < maxSkills; i++) {
            skill = sCcLearnedSkills[charId][i];
            if (skill != CC_SKILL_NONE)
                outSkills[count++] = skill;
        }
    }

    if (count < maxSkills)
        outSkills[count] = CC_SKILL_NONE;

    return count;
}

bool CcSkillTester(struct Unit *unit, u8 skillId)
{
    u8 skills[8];
    int count;
    int i;

    if (!unit)
        return false;

    if (skillId == CC_SKILL_NONE)
        return false;

    if (skillId == CC_SKILL_ANY)
        return true;

    count = CcGetUnitSkills(unit, skills, (int)(sizeof(skills) - 1));
    for (i = 0; i < count; i++) {
        if (skills[i] == skillId)
            return true;
    }

    return false;
}

/* ItemData's final ROM byte grants a skill while the item is equipped. */
static bool CcHasBattleSkill(struct BattleUnit *unit, u8 skill)
{
    int item = GetItemIndex(unit->weaponBefore);
    const u8 *itemData = (const u8 *)GetItemData(item);

    return CcSkillTester(&unit->unit, skill) ||
           (item && itemData[0x23] == skill);
}

/* Split magic tables: per-character {base, ?} and per-class {base, ?, cap, ?}. */
#define CC_ADDR_CHAR_MAGIC_TABLE  0x08B2C124u
#define CC_ADDR_CLASS_MAGIC_TABLE 0x08B2C324u
#define CC_ADDR_LEADERSHIP_TABLE  0x09C057B8u /* {charId, stars} pairs, 0-terminated */

int CcGetUnitMagicBase(struct Unit *unit)
{
    if (!UNIT_IS_VALID(unit) || !unit->pClassData)
        return 0;

    const s8 *characters = GBA_GET(const s8 *, CC_ADDR_CHAR_MAGIC_TABLE);
    const s8 *classes = GBA_GET(const s8 *, CC_ADDR_CLASS_MAGIC_TABLE);
    return characters[2 * UNIT_CHAR_ID(unit)] + classes[4 * UNIT_CLASS_ID(unit)];
}

int CcGetUnitMagicMax(struct Unit *unit)
{
    const s8 *classes = GBA_GET(const s8 *, CC_ADDR_CLASS_MAGIC_TABLE);
    return classes[4 * UNIT_CLASS_ID(unit) + 2];
}

int CcGetBattleMagic(struct Unit *unit)
{
    if (!UNIT_IS_VALID(unit) || !unit->pClassData)
        return 0;

    /* The ROM's split magic bases and the equipped item's Mag bonus. */
    const s8 *bonuses = (const s8 *)GetItemStatBonuses(GetUnitEquippedWeapon(unit));
    return CcGetUnitMagicBase(unit) + (bonuses ? bonuses[9] : 0);
}

int CcGetLeadershipStars(struct Unit *unit)
{
    const u8 *entry = GBA_GET(const u8 *, CC_ADDR_LEADERSHIP_TABLE);

    for (; entry[0]; entry += 2) {
        if (entry[0] == UNIT_CHAR_ID(unit))
            return entry[1];
    }
    return 0xFF;
}

static bool CcIsCharacterOnMap(int charId)
{
    for (int id = 1; id < 0xC0; ++id) {
        const struct Unit *unit = GetUnit(id);
        if (UNIT_IS_VALID(unit) && UNIT_CHAR_ID(unit) == charId &&
            !(unit->state & (US_DEAD | US_NOT_DEPLOYED | US_BIT16)))
            return true;
    }
    return false;
}

/* 0x08B3AD90: first pending Talk event of this unit whose partner is on the map.
 * Entries are 16 bytes: flag at +2 (0 ends the list), speakers at +8 and +9. */
int CcGetTalkPartner(struct Unit *unit)
{
    const u8 *entry = GBA_GET(const u8 *,
        GetChapterEventDataPointer(gPlaySt.chapterIndex)->characterBasedEvents);

    if (!entry)
        return 0;

    for (; entry[2]; entry += 0x10) {
        if (entry[8] == UNIT_CHAR_ID(unit) && !CheckFlag(entry[2]) &&
            CcIsCharacterOnMap(entry[9]))
            return entry[9];
    }
    return 0;
}

static int CcCountLeadership(int faction)
{
    const u8 *table = GBA_GET(const u8 *, CC_ADDR_LEADERSHIP_TABLE);
    int stars = 0;

    for (int id = faction + 1; id < faction + 0x40; ++id) {
        const struct Unit *unit = GetUnit(id);
        if (!UNIT_IS_VALID(unit) || (unit->state & US_UNAVAILABLE))
            continue;

        for (const u8 *entry = table; entry[0]; entry += 2) {
            if (entry[0] == UNIT_CHAR_ID(unit)) {
                stars += entry[1];
                break;
            }
        }
    }

    return stars;
}

static bool CcIsNearBattleSkill(struct BattleUnit *unit, u8 skill, bool allies, int distance)
{
    for (int id = 1; id < 0xC0; ++id) {
        struct Unit *other = GetUnit(id);
        if (!UNIT_IS_VALID(other) || other->index == unit->unit.index ||
            (other->state & (US_UNAVAILABLE | US_RESCUED)))
            continue;

        if (AreUnitsAllied(unit->unit.index, other->index) == allies &&
            RECT_DISTANCE(unit->unit.xPos, unit->unit.yPos, other->xPos, other->yPos) <= distance &&
            CcSkillTester(other, skill))
            return true;
    }

    return false;
}

static void CcApplyRallyBonuses(struct BattleUnit *unit, struct BattleUnit *opponent);

/* Per-unit skill state tables (always indexed by (u8)unit->index, stamped by chapter/turn).
 * Inner Power (0x28), Quick Rain (0x6C), and Alter Ego (0x71) state is read/reset here;
 * their dedicated unit-menu / combat-art activation commands are deferred to a follow-up task.
 * Blade Dance (0xD0) and Afterimage (0xF4) state will be added with their menu commands. */
#define CC_TURN_STAMP    ((u16)((gPlaySt.chapterIndex << 8) | (gPlaySt.chapterTurnNumber & 0xFF)))
#define CC_CHAPTER_STAMP ((u16)(gPlaySt.chapterIndex & 0xFFFF))

EWRAM_DATA static u16 sCcInnerPowerEndTurn[0x100] = {0};
EWRAM_DATA static u16 sCcInnerPowerChapter[0x100] = {0};
EWRAM_DATA static u16 sCcDevourDefTurn[0x100] = {0};
EWRAM_DATA static u8  sCcDevourMoveBonus[0x100] = {0};
EWRAM_DATA static u16 sCcDevourChapter[0x100] = {0};
EWRAM_DATA static u16 sCcGaleforceTurn[0x100] = {0};
EWRAM_DATA static u16 sCcQuickRainTurn[0x100] = {0};
EWRAM_DATA static u16 sCcAlterEgoChapter[0x100] = {0};
EWRAM_DATA static u8  sCcAlterEgoUsed[0x100] = {0};

EWRAM_DATA static u16 sCcRallyMask[0x100] = {0};
EWRAM_DATA static u16 sCcRallyTurn[0x100] = {0};

void CcApplyBattleStatModifiers(struct BattleUnit *unit, struct BattleUnit *opponent)
{
    enum {
        CC_SKILL_FENGYAN = 0x7E,
    };
    bool duel = gBattleStats.config != BATTLE_CONFIG_BIT2 && opponent->unit.pClassData;
    int faction = UNIT_FACTION(&unit->unit);
    u8 idx = (u8)unit->unit.index;

    /* 0x08B50868: temporary player army bonus. */
    if (faction == FACTION_BLUE && CheckFlag(0x8A)) {
        unit->battleAttack += 4;
        unit->battleDefense += 4;
        unit->battleHitRate += 20;
        unit->battleAvoidRate += 20;
    }

    if (duel) {
        /* 0x08B39E78: positive leadership advantage, three Hit/Avo per star. */
        int stars = CcCountLeadership(faction) - CcCountLeadership(UNIT_FACTION(&opponent->unit));
        if (stars > 0) {
            unit->battleHitRate += 3 * stars;
            unit->battleAvoidRate += 3 * stars;
        }

        CcApplyRallyBonuses(unit, opponent);

        /* 0x54 Will to Live: adjacent enemies have AS reduced to 0. */
        if (CcIsNearBattleSkill(unit, CC_SKILL_WILL_TO_LIVE, false, 1))
            unit->battleSpeed = 0;

        /* 0x9A Malediction: enemies in 3 tiles have halved Def/Res. */
        if (CcIsNearBattleSkill(unit, CC_SKILL_MALEDICTION, false, 3))
            unit->battleDefense >>= 1;

        /* 0x9C Dimensions Ahead: can't be countered, but speed is 0. */
        if (CcHasBattleSkill(unit, CC_SKILL_DIMENSIONS_AHEAD))
            unit->battleSpeed = 0;

        /* 0x28 Inner Power: +50 Hit/Crit while active (3 turns after activation). */
        if (sCcInnerPowerChapter[idx] == CC_CHAPTER_STAMP &&
            gPlaySt.chapterTurnNumber < sCcInnerPowerEndTurn[idx]) {
            unit->battleHitRate += 50;
            unit->battleCritRate += 50;
        }

        /* 0x2F Devour: 1 turn of +5 Def/Res after a kill. */
        if (sCcDevourDefTurn[idx] == CC_TURN_STAMP &&
            sCcDevourChapter[idx] == CC_CHAPTER_STAMP) {
            unit->battleDefense += 5;
        }

        /* 0x6C Quick Rain: when active, guarantee doubling but set hit to 70. */
        if (CcHasQuickRainActive(unit))
            unit->battleHitRate = 70;
    }

    /* 0x08B512B0: Fengyan's adjacent, initiating attack. */
    if (duel && unit == &gBattleActor && faction == FACTION_BLUE &&
        gPlaySt.faction == FACTION_BLUE && gBattleStats.range == 1 &&
        CcHasBattleSkill(unit, CC_SKILL_FENGYAN)) {
        unit->battleAttack += unit->unit.lck;
        unit->battleDefense += unit->unit.lck;
    }

    /* 0x08B3EBA0 and 0x08B3DA8C: weapon-specific stat overrides. */
    if (GetItemCrit(unit->weaponBefore) == 0xFF)
        unit->battleCritRate = 0;

    const u8 *fixedMight = GBA_GET(const u8 *, 0x09B9F154);
    for (; *fixedMight; ++fixedMight) {
        if (*fixedMight == GetItemIndex(unit->weaponBefore)) {
            unit->battleAttack = GetItemMight(unit->weaponBefore);
            break;
        }
    }
}

/* 0xBA Decay: adjacent foes have weapon triangle disadvantage regardless of weapon used. */
void CcApplyWeaponTriangleSkills(struct BattleUnit *attacker, struct BattleUnit *defender)
{
    bool atkDecay, defDecay;

    if (!attacker || !defender || gBattleStats.range != 1)
        return;

    atkDecay = CcHasBattleSkill(attacker, CC_SKILL_DECAY);
    defDecay = CcHasBattleSkill(defender, CC_SKILL_DECAY);

    if (atkDecay && !defDecay) {
        attacker->wTriangleHitBonus = 15;
        attacker->wTriangleDmgBonus = 1;
        defender->wTriangleHitBonus = -15;
        defender->wTriangleDmgBonus = -1;
    } else if (defDecay && !atkDecay) {
        defender->wTriangleHitBonus = 15;
        defender->wTriangleDmgBonus = 1;
        attacker->wTriangleHitBonus = -15;
        attacker->wTriangleDmgBonus = -1;
    }
}

/* 0x9C Dimensions Ahead: opponent cannot counterattack. */
void CcApplyCanCounterSkills(struct BattleUnit *attacker, struct BattleUnit *defender)
{
    if (!attacker || !defender)
        return;

    if (CcHasBattleSkill(attacker, CC_SKILL_DIMENSIONS_AHEAD))
        defender->canCounter = FALSE;
}

/* 0x25 Miracle: survive a lethal attack with 1 HP if HP was > 1 before the hit. */
void CcApplyMiracle(struct BattleUnit *defender, int prevHp)
{
    if (!defender)
        return;

    if (prevHp > 1 && defender->unit.curHP <= 0 &&
        CcHasBattleSkill(defender, CC_SKILL_MIRACLE)) {
        defender->unit.curHP = 1;
        gBattleStats.damage = prevHp - 1;
    }
}

/* 0x6C Quick Rain: returns true when the unit has Quick Rain active this turn. */
bool CcHasQuickRainActive(struct BattleUnit *bu)
{
    if (!bu)
        return false;

    return sCcQuickRainTurn[(u8)bu->unit.index] == CC_TURN_STAMP &&
           CcHasBattleSkill(bu, CC_SKILL_QUICK_RAIN);
}

/* 0xF3 Blade Beam: maximum range of swords is increased by 3. */
void CcGetUnitRangeBonus(struct Unit *unit, int item, int *minRange, int *maxRange)
{
    (void)minRange;

    if (!unit || !item || !maxRange)
        return;

    if (GetItemType(item) == ITYPE_SWORD && CcSkillTester(unit, CC_SKILL_BLADE_BEAM))
        *maxRange += 3;
}

/* Move bonuses from Devour (0x2F), Rally Mov (0x4B), and Landboat (0x80). */
int CcGetUnitMoveBonus(struct Unit *unit)
{
    u8 idx;
    int bonus = 0;

    if (!UNIT_IS_VALID(unit))
        return 0;

    idx = (u8)unit->index;

    /* 0x2F Devour: +1 move per kill for the chapter, up to +10. */
    if (sCcDevourChapter[idx] == CC_CHAPTER_STAMP)
        bonus += sCcDevourMoveBonus[idx];

    /* 0x4B Rally Movement (bit 6): +2 move for 1 turn. */
    if (sCcRallyTurn[idx] == CC_TURN_STAMP && (sCcRallyMask[idx] & (1u << 6)))
        bonus += 2;

    /* 0x80 Landboat: +1 move bonus when active. */
    if (CcSkillTester(unit, CC_SKILL_LANDBOAT))
        bonus += 1;

    return bonus;
}

/* Start-of-turn skill processing: Renewal (0x31) restores 30% max HP. */
void CcOnTurnStart(int faction)
{
    int id;

    for (id = faction + 1; id < faction + 0x40; id++) {
        struct Unit *unit = GetUnit(id);

        if (!UNIT_IS_VALID(unit) || (unit->state & (US_DEAD | US_UNAVAILABLE | US_RESCUED)))
            continue;

        if (unit->curHP > 0 && unit->curHP < unit->maxHP &&
            CcSkillTester(unit, CC_SKILL_RENEWAL)) {
            int heal = (unit->maxHP * 30) / 100;
            if (heal < 1)
                heal = 1;
            unit->curHP = (s8)((unit->curHP + heal > unit->maxHP)
                               ? unit->maxHP
                               : unit->curHP + heal);
        }

        /* Reset per-chapter Alter Ego (0x71) stamp when entering a new chapter. */
        if (sCcAlterEgoChapter[(u8)unit->index] != CC_CHAPTER_STAMP) {
            sCcAlterEgoChapter[(u8)unit->index] = CC_CHAPTER_STAMP;
            sCcAlterEgoUsed[(u8)unit->index] = 0;
        }
    }
}

/* Post-combat skill effects: Lead by Example (0x87), Devour (0x2F),
 * Galeforce (0x30), Lunge (0x53), and Breath of Life (0x8B). */
void CcApplyPostCombatSkills(struct Unit *actor, struct Unit *target)
{
    bool killed;
    u8 idx;

    if (!UNIT_IS_VALID(actor) || !UNIT_IS_VALID(target))
        return;

    idx = (u8)actor->index;
    killed = (actor->curHP > 0 && target->curHP == 0 &&
              !AreUnitsAllied(actor->index, target->index));

    /* 0x87 Lead by Example */
    CcApplyLeadByExample(actor, target);

    /* 0x2F Devour: on a kill, +5 Def/Res for 1 turn and +1 Mov (cap +10) for the chapter. */
    if (killed && CcSkillTester(actor, CC_SKILL_DEVOUR)) {
        if (sCcDevourChapter[idx] != CC_CHAPTER_STAMP) {
            sCcDevourChapter[idx] = CC_CHAPTER_STAMP;
            sCcDevourMoveBonus[idx] = 0;
        }
        sCcDevourDefTurn[idx] = CC_TURN_STAMP;
        if (sCcDevourMoveBonus[idx] < 10)
            sCcDevourMoveBonus[idx]++;
    }

    /* 0x30 Galeforce: second action upon defeating an enemy (once per turn). */
    if (killed && gPlaySt.faction == FACTION_BLUE &&
        UNIT_FACTION(actor) == FACTION_BLUE &&
        sCcGaleforceTurn[idx] != CC_TURN_STAMP &&
        CcSkillTester(actor, CC_SKILL_GALEFORCE)) {
        actor->state &= ~(US_UNSELECTABLE | US_HAS_MOVED | US_HAS_MOVED_AI);
        sCcGaleforceTurn[idx] = CC_TURN_STAMP;
    }

    /* 0x53 Lunge: swap places with opponent after combat if both survive and can cross terrain. */
    if (actor->curHP > 0 && target->curHP > 0 &&
        !AreUnitsAllied(actor->index, target->index) &&
        CcSkillTester(actor, CC_SKILL_LUNGE) &&
        CanUnitCrossTerrain(actor, gBmMapTerrain[target->yPos][target->xPos]) &&
        CanUnitCrossTerrain(target, gBmMapTerrain[actor->yPos][actor->xPos])) {
        s8 ax = actor->xPos, ay = actor->yPos;
        actor->xPos = target->xPos;
        actor->yPos = target->yPos;
        target->xPos = ax;
        target->yPos = ay;
        RefreshEntityBmMaps();
        RenderBmMap();
        RefreshUnitSprites();
    }

    /* 0x8B Breath of Life: after attacking, allies in 3 tiles heal 33% max HP. */
    if (actor->curHP > 0 && CcSkillTester(actor, CC_SKILL_BREATH_OF_LIFE)) {
        int base = UNIT_FACTION(actor);
        int id;
        for (id = base + 1; id < base + 0x40; id++) {
            struct Unit *ally = GetUnit(id);
            int heal;
            if (!UNIT_IS_VALID(ally) || ally == actor || ally->curHP <= 0 ||
                ally->curHP >= ally->maxHP ||
                (ally->state & (US_UNAVAILABLE | US_RESCUED | US_HIDDEN)))
                continue;
            if (RECT_DISTANCE(actor->xPos, actor->yPos, ally->xPos, ally->yPos) > 3)
                continue;
            heal = (ally->maxHP * 33) / 100;
            if (heal < 1)
                heal = 1;
            ally->curHP = (s8)((ally->curHP + heal > ally->maxHP)
                               ? ally->maxHP
                               : ally->curHP + heal);
        }
    }
}

void CcApplyLeadByExample(struct Unit *actor, const struct Unit *target)
{
    /* The post-battle entry at 0x08B4FA2C calls the adjacent refresh event. */
    if (!UNIT_IS_VALID(actor) || !UNIT_IS_VALID(target) ||
        actor->curHP <= 0 || target->curHP != 0 ||
        gPlaySt.faction != FACTION_BLUE || UNIT_FACTION(actor) != FACTION_BLUE ||
        AreUnitsAllied(actor->index, target->index) ||
        (actor->state & US_CC_LEAD_BY_EXAMPLE_USED) ||
        !CcSkillTester(actor, CC_SKILL_LEAD_BY_EXAMPLE))
        return;

    bool refreshed = false;
    for (int id = FACTION_BLUE + 1; id < FACTION_BLUE + 0x40; ++id) {
        struct Unit *ally = GetUnit(id);
        if (!UNIT_IS_VALID(ally) || ally == actor || ally->curHP <= 0 ||
            !(ally->state & US_UNSELECTABLE) ||
            (ally->state & (US_UNAVAILABLE | US_HIDDEN | US_RESCUED)) ||
            RECT_DISTANCE(actor->xPos, actor->yPos, ally->xPos, ally->yPos) != 1)
            continue;

        ally->state &= ~(US_UNSELECTABLE | US_HAS_MOVED | US_HAS_MOVED_AI);
        refreshed = true;
    }

    if (refreshed)
        actor->state |= US_CC_LEAD_BY_EXAMPLE_USED;
}

bool CcUnitHasCantoPlus(struct Unit *unit)
{
    if (!unit)
        return false;

    return CcSkillTester(unit, CC_SKILL_CANTO_PLUS);
}

bool CcUnitHasCanto(struct Unit *unit)
{
    if (!unit)
        return false;

    if (UNIT_CATTRIBUTES(unit) & CA_CANTO)
        return true;

    return CcSkillTester(unit, CC_SKILL_CANTO) || CcSkillTester(unit, CC_SKILL_CANTO_PLUS);
}

bool CcCanShoveUnit(struct Unit *shover, struct Unit *target)
{
    int dx, dy, destX, destY;
    int terrain;

    if (!shover || !target || !target->pCharacterData)
        return false;

    if (shover == target)
        return false;

    if (target->state & (US_DEAD | US_RESCUED | US_HIDDEN | US_BIT16))
        return false;

    dx = target->xPos - shover->xPos;
    dy = target->yPos - shover->yPos;

    /* Must be orthogonally adjacent. */
    if ((dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy) != 1)
        return false;

    /* Standard SkillSystem Shove weight/con rule: target Con <= shover Con + 2. */
    if (UNIT_CON(shover) + 2 < UNIT_CON(target))
        return false;

    destX = target->xPos + dx;
    destY = target->yPos + dy;

    if (destX < 0 || destY < 0 || destX >= gBmMapSize.x || destY >= gBmMapSize.y)
        return false;

    if (gBmMapUnit[destY][destX] != 0)
        return false;

    if (gBmMapHidden[destY][destX] & HIDDEN_BIT_UNIT)
        return false;

    terrain = gBmMapTerrain[destY][destX];
    if (!CanUnitCrossTerrain(target, terrain))
        return false;

    return true;
}

void CcMakeTargetListForShove(struct Unit *unit)
{
    static const s8 kDirs[4][2] = {
        {  0, -1 },
        {  0,  1 },
        { -1,  0 },
        {  1,  0 },
    };
    int i;

    if (!unit)
        return;

    InitTargets(unit->xPos, unit->yPos);

    for (i = 0; i < 4; i++) {
        int tx = unit->xPos + kDirs[i][0];
        int ty = unit->yPos + kDirs[i][1];
        struct Unit *target;
        u8 uid;

        if (tx < 0 || ty < 0 || tx >= gBmMapSize.x || ty >= gBmMapSize.y)
            continue;

        uid = gBmMapUnit[ty][tx];
        if (uid == 0)
            continue;

        target = GetUnit(uid);
        if (CcCanShoveUnit(unit, target))
            AddTarget(target->xPos, target->yPos, target->index, 0);
    }
}

u8 CcShoveCommandUsability(const struct MenuItemDef *def, int number)
{
    (void)def;
    (void)number;

    if (!gActiveUnit)
        return MENU_NOTSHOWN;

    if (gActiveUnit->state & (US_HAS_MOVED | US_IN_BALLISTA | US_CANTOING))
        return MENU_NOTSHOWN;

    CcMakeTargetListForShove(gActiveUnit);

    if (GetSelectTargetCount() == 0)
        return MENU_NOTSHOWN;

    return MENU_ENABLED;
}

static void CcShoveSelection_OnConstruction(ProcPtr proc)
{
    (void)proc;
    StartSubtitleHelp(proc, GetStringFromIndex(0x0E14));
}

u8 CcShoveCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    (void)menu;
    (void)menuItem;

    CcMakeTargetListForShove(gActiveUnit);
    NewTargetSelection(&gSelectInfo_CcShove);

    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A;
}

u8 CcShoveSelection_OnSelect(ProcPtr proc, struct SelectTarget *target)
{
    (void)proc;

    gActionData.targetIndex = target->uid;
    gActionData.unitActionType = UNIT_ACTION_SHOVE;

    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A | MENU_ACT_CLEAR;
}

s8 CcActionShove(ProcPtr proc)
{
    struct Unit *subject = GetUnit(gActionData.subjectIndex);
    struct Unit *target = GetUnit(gActionData.targetIndex);

    (void)proc;

    if (!CcCanShoveUnit(subject, target))
        return 1;

    target->xPos += (s8)(target->xPos - subject->xPos);
    target->yPos += (s8)(target->yPos - subject->yPos);

    RefreshEntityBmMaps();
    RenderBmMap();
    RefreshUnitSprites();
    ForceSyncUnitSpriteSheet();

    PlaySoundEffect(SONG_SE_SYS_WINDOW_SELECT1);

    return 1;
}

struct SelectInfo CONST_DATA gSelectInfo_CcShove = {
    .onInit = CcShoveSelection_OnConstruction,
    .onEnd = MISMATCHED_SIGNATURE(ClearBg0Bg1),
    .onSelect = CcShoveSelection_OnSelect,
    .onCancel = GenericSelection_BackToUM,
};

/* ============================================================================
 * Smite / Pivot / Reposition / Swap unit-menu commands (SkillSystem ports)
 * ============================================================================ */

enum { CC_MOVE_SMITE, CC_MOVE_PIVOT, CC_MOVE_REPOSITION, CC_MOVE_SWAP, CC_MOVE_COUNT };

static const u8 sCcMoveSkill[CC_MOVE_COUNT] = {
    CC_SKILL_SMITE, CC_SKILL_PIVOT, CC_SKILL_REPOSITION, CC_SKILL_SWAP
};
static const u16 sCcMoveAction[CC_MOVE_COUNT] = {
    UNIT_ACTION_SMITE, UNIT_ACTION_PIVOT, UNIT_ACTION_REPOSITION, UNIT_ACTION_SWAP
};
static const u16 sCcMoveHelpText[CC_MOVE_COUNT] = { 0x0E16, 0x0E18, 0x0E1A, 0x0E1C };

static bool CcMoveTileFree(struct Unit *mover, int x, int y)
{
    if (x < 0 || y < 0 || x >= gBmMapSize.x || y >= gBmMapSize.y)
        return false;
    if (gBmMapUnit[y][x] != 0)
        return false;
    if (gBmMapHidden[y][x] & HIDDEN_BIT_UNIT)
        return false;
    return CanUnitCrossTerrain(mover, gBmMapTerrain[y][x]) != 0;
}

/* Computes the destination tiles. Returns false if the command can't be used. */
static bool CcMoveResolve(int kind, struct Unit *actor, struct Unit *target,
                          int *actorX, int *actorY, int *targetX, int *targetY)
{
    int dx, dy;
    bool ally;

    if (!actor || !target || !target->pCharacterData || actor == target)
        return false;
    if (target->state & (US_DEAD | US_RESCUED | US_HIDDEN | US_BIT16))
        return false;

    dx = target->xPos - actor->xPos;
    dy = target->yPos - actor->yPos;
    if ((dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy) != 1)
        return false;

    ally = UNIT_FACTION(actor) == UNIT_FACTION(target);
    *actorX = actor->xPos;
    *actorY = actor->yPos;
    *targetX = target->xPos;
    *targetY = target->yPos;

    switch (kind) {
    case CC_MOVE_SMITE: {
        /* Push the target up to two tiles directly away. */
        int x1 = target->xPos + dx, y1 = target->yPos + dy;

        if (UNIT_CON(actor) + 2 < UNIT_CON(target))
            return false;
        if (!CcMoveTileFree(target, x1, y1))
            return false;
        *targetX = x1;
        *targetY = y1;
        if (CcMoveTileFree(target, x1 + dx, y1 + dy)) {
            *targetX = x1 + dx;
            *targetY = y1 + dy;
        }
        return true;
    }
    case CC_MOVE_PIVOT:
        /* Actor jumps to the far side of the (allied) target. */
        if (!ally)
            return false;
        if (!CcMoveTileFree(actor, target->xPos + dx, target->yPos + dy))
            return false;
        *actorX = target->xPos + dx;
        *actorY = target->yPos + dy;
        return true;
    case CC_MOVE_REPOSITION:
        /* Pull the ally to the tile behind the actor. */
        if (!ally)
            return false;
        if (UNIT_CON(actor) + 2 < UNIT_CON(target))
            return false;
        if (!CcMoveTileFree(target, actor->xPos - dx, actor->yPos - dy))
            return false;
        *targetX = actor->xPos - dx;
        *targetY = actor->yPos - dy;
        return true;
    case CC_MOVE_SWAP:
        if (!ally)
            return false;
        if (!CanUnitCrossTerrain(actor, gBmMapTerrain[target->yPos][target->xPos]) ||
            !CanUnitCrossTerrain(target, gBmMapTerrain[actor->yPos][actor->xPos]))
            return false;
        *actorX = target->xPos;
        *actorY = target->yPos;
        *targetX = actor->xPos;
        *targetY = actor->yPos;
        return true;
    }
    return false;
}

static void CcMakeTargetListForMove(int kind, struct Unit *unit)
{
    static const s8 kDirs[4][2] = { { 0, -1 }, { 0, 1 }, { -1, 0 }, { 1, 0 } };
    int i;

    InitTargets(unit->xPos, unit->yPos);

    for (i = 0; i < 4; i++) {
        int tx = unit->xPos + kDirs[i][0];
        int ty = unit->yPos + kDirs[i][1];
        struct Unit *target;
        int a, b, c, d;

        if (tx < 0 || ty < 0 || tx >= gBmMapSize.x || ty >= gBmMapSize.y)
            continue;
        if (gBmMapUnit[ty][tx] == 0)
            continue;

        target = GetUnit(gBmMapUnit[ty][tx]);
        if (CcMoveResolve(kind, unit, target, &a, &b, &c, &d))
            AddTarget(target->xPos, target->yPos, target->index, 0);
    }
}

static u8 CcMoveCommandUsability(int kind)
{
    if (!gActiveUnit)
        return MENU_NOTSHOWN;
    if (gActiveUnit->state & (US_HAS_MOVED | US_IN_BALLISTA | US_CANTOING))
        return MENU_NOTSHOWN;
    if (!CcSkillTester(gActiveUnit, sCcMoveSkill[kind]))
        return MENU_NOTSHOWN;

    CcMakeTargetListForMove(kind, gActiveUnit);
    return GetSelectTargetCount() == 0 ? MENU_NOTSHOWN : MENU_ENABLED;
}

static u8 CcMoveSelect(int kind, struct SelectTarget *target)
{
    gActionData.targetIndex = target->uid;
    gActionData.unitActionType = sCcMoveAction[kind];
    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A | MENU_ACT_CLEAR;
}

static s8 CcMoveAction(int kind)
{
    struct Unit *subject = GetUnit(gActionData.subjectIndex);
    struct Unit *target = GetUnit(gActionData.targetIndex);
    int ax, ay, tx, ty;

    if (!CcMoveResolve(kind, subject, target, &ax, &ay, &tx, &ty))
        return 1;

    subject->xPos = ax;
    subject->yPos = ay;
    target->xPos = tx;
    target->yPos = ty;
    gActionData.xMove = ax;
    gActionData.yMove = ay;

    RefreshEntityBmMaps();
    RenderBmMap();
    RefreshUnitSprites();
    ForceSyncUnitSpriteSheet();
    PlaySoundEffect(SONG_SE_SYS_WINDOW_SELECT1);
    return 1;
}

#define CC_DEFINE_MOVE_COMMAND(NAME, KIND)                                                      \
    u8 Cc##NAME##CommandUsability(const struct MenuItemDef *def, int number)                    \
    {                                                                                           \
        (void)def; (void)number;                                                                \
        return CcMoveCommandUsability(KIND);                                                    \
    }                                                                                           \
    static u8 Cc##NAME##Selection_OnSelect(ProcPtr proc, struct SelectTarget *target)           \
    {                                                                                           \
        (void)proc;                                                                             \
        return CcMoveSelect(KIND, target);                                                      \
    }                                                                                           \
    static void Cc##NAME##Selection_OnInit(ProcPtr proc)                                        \
    {                                                                                           \
        StartSubtitleHelp(proc, GetStringFromIndex(sCcMoveHelpText[KIND]));                     \
    }                                                                                           \
    static struct SelectInfo CONST_DATA sSelectInfo_Cc##NAME = {                                \
        .onInit = Cc##NAME##Selection_OnInit,                                                   \
        .onEnd = MISMATCHED_SIGNATURE(ClearBg0Bg1),                                             \
        .onSelect = Cc##NAME##Selection_OnSelect,                                               \
        .onCancel = GenericSelection_BackToUM,                                                  \
    };                                                                                          \
    u8 Cc##NAME##CommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)            \
    {                                                                                           \
        (void)menu; (void)menuItem;                                                             \
        CcMakeTargetListForMove(KIND, gActiveUnit);                                             \
        NewTargetSelection(&sSelectInfo_Cc##NAME);                                              \
        return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A;                             \
    }                                                                                           \
    s8 CcAction##NAME(ProcPtr proc)                                                             \
    {                                                                                           \
        (void)proc;                                                                             \
        return CcMoveAction(KIND);                                                              \
    }

CC_DEFINE_MOVE_COMMAND(Smite, CC_MOVE_SMITE)
CC_DEFINE_MOVE_COMMAND(Pivot, CC_MOVE_PIVOT)
CC_DEFINE_MOVE_COMMAND(Reposition, CC_MOVE_REPOSITION)
CC_DEFINE_MOVE_COMMAND(Swap, CC_MOVE_SWAP)

/* ============================================================================
 * Map menu "T. Turns" (select hook 0x08103E59): SetFlag(0x26), then run the
 * per-chapter event list from the table at 0x08104D60 via CallEvent(list, 1).
 * ============================================================================ */

#define CC_ADDR_TTURNS_EVENT_TABLE 0x08104D60u
#define CC_FLAG_TTURNS             0x26

u8 CcMapMenuTTurnsCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    const u32 *tbl;
    u32 events;

    (void)menu;
    (void)menuItem;

    SetFlag(CC_FLAG_TTURNS);

    tbl = GBA_GET(const u32 *, CC_ADDR_TTURNS_EVENT_TABLE);
    events = tbl ? tbl[gPlaySt.chapterIndex] : 0;
    if (events)
        CallEvent(GBA_GET(const u16 *, events), 1);

    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A | MENU_ACT_CLEAR;
}

/* ============================================================================
 * Shared Cerulean Crescent & vanilla event ASMCs (disassembled from ROM)
 * ============================================================================ */

static struct Unit *CcEventGetUnit(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    u8 flags = cmd[0] & 0x0F;

    if (flags == 0x01)
        return GetUnitStructFromEventParameter(-1);
    if (flags == 0x0B)
        return GetUnitStructFromEventParameter(-2);
    if (flags == 0x0F)
        return gActiveUnit;
    return GetUnitStructFromEventParameter(cmd[2]);
}

static bool CcIsWritableGbaAddr(u32 addr)
{
    /* Allow EWRAM (0x02xxxxxx) and IWRAM (0x03xxxxxx) only. */
    return (addr >= 0x02000000u && addr < 0x02040000u) ||
           (addr >= 0x03000000u && addr < 0x03008000u);
}

static bool CcIsReadableGbaAddr(u32 addr)
{
    return CcIsWritableGbaAddr(addr) ||
           (addr >= 0x08000000u && addr < 0x0A000000u);
}

/* 0x080F8515: Add / Sub / Set party gold using gEventSlots[2]. */
static void CcAsmc_ModifyGold(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    u8 op = cmd[2];
    u32 amount = gEventSlots[2];
    u32 gold = gPlaySt.partyGoldAmount;
    const u32 kMaxGold = 999999u; /* 0x000F423F */

    if (op == 1) {
        gold = (gold >= amount) ? (gold - amount) : 0;
    } else if (op == 2) {
        gold = (amount > kMaxGold) ? kMaxGold : amount;
    } else {
        gold = (gold + amount > kMaxGold) ? kMaxGold : (gold + amount);
    }
    gPlaySt.partyGoldAmount = gold;
}

/* 0x080FAE91: Write word/halfword/byte from slot 2 to GBA addr in slot 3. */
static void CcAsmc_WriteMemory(struct EventEngineProc *proc)
{
    u32 val = gEventSlots[2];
    u32 addr = gEventSlots[3];
    u32 type = gEventSlots[4];

    (void)proc;
    if (!CcIsWritableGbaAddr(addr))
        return;

    if (type == 0) {
        u32 *p = GBA_GET(u32 *, addr);
        if (p)
            *p = val;
    } else if (type == 1) {
        u16 *p = GBA_GET(u16 *, addr);
        if (p)
            *p = (u16)val;
    } else if (type == 2) {
        u8 *p = GBA_GET(u8 *, addr);
        if (p)
            *p = (u8)val;
    }
}

/* 0x080FAEC9: Read word/halfword/byte from GBA addr in slot 3 into slot 2. */
static void CcAsmc_ReadMemory(struct EventEngineProc *proc)
{
    u32 addr = gEventSlots[3];
    u32 type = gEventSlots[4];

    (void)proc;
    if (!CcIsReadableGbaAddr(addr)) {
        gEventSlots[2] = 0;
        return;
    }

    if (type == 0) {
        const u32 *p = GBA_GET(const u32 *, addr);
        gEventSlots[2] = p ? *p : 0;
    } else if (type == 1) {
        const u16 *p = GBA_GET(const u16 *, addr);
        gEventSlots[2] = p ? *p : 0;
    } else if (type == 2) {
        const u8 *p = GBA_GET(const u8 *, addr);
        gEventSlots[2] = p ? *p : 0;
    }
}

/* 0x08103301: Read unit field into gEventSlots[0xC]. */
static void CcAsmc_GetUnitStatus(struct EventEngineProc *proc)
{
    struct Unit *unit = CcEventGetUnit(proc);
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    u8 field = cmd[3];
    u32 val = 0;

    if (!unit)
        return;

    switch (field) {
    case 0x00:
        val = unit->pCharacterData ? (u32)(uintptr_t)unit->pCharacterData : 0;
        break;
    case 0x01:
        val = unit->pCharacterData ? unit->pCharacterData->number : 0;
        break;
    case 0x04:
        val = unit->pClassData ? (u32)(uintptr_t)unit->pClassData : 0;
        break;
    case 0x05:
        val = unit->pClassData ? unit->pClassData->number : 0;
        break;
    case 0x08: val = (u8)unit->level; break;
    case 0x09: val = (u8)unit->exp; break;
    case 0x0A: val = (u8)unit->aiFlags; break;
    case 0x0B: val = (u8)unit->index; break;
    case 0x0C: val = unit->state; break;
    case 0x10: val = (u8)unit->xPos; break;
    case 0x11: val = (u8)unit->yPos; break;
    case 0x12: val = (u8)unit->maxHP; break;
    case 0x13: val = (u8)unit->curHP; break;
    case 0x14: val = (u8)unit->pow; break;
    case 0x15: val = (u8)unit->skl; break;
    case 0x16: val = (u8)unit->spd; break;
    case 0x17: val = (u8)unit->def; break;
    case 0x18: val = (u8)unit->res; break;
    case 0x19: val = (u8)unit->lck; break;
    case 0x1A: val = (u8)unit->conBonus; break;
    case 0x1B: val = (u8)unit->rescue; break;
    case 0x1C: val = (u8)unit->ballistaIndex; break;
    case 0x1D: val = (u8)unit->movBonus; break;
    case 0x1E: case 0x1F: case 0x20: case 0x21:
    case 0x22: case 0x23: case 0x24: case 0x25:
    case 0x26: case 0x27: {
        int slot = (field - 0x1E) / 2;
        u16 item = unit->items[slot];
        val = (field & 1) ? ((item >> 8) & 0xFF) : (item & 0xFF);
        break;
    }
    case 0x28: case 0x29: case 0x2A: case 0x2B:
    case 0x2C: case 0x2D: case 0x2E: case 0x2F:
        val = unit->ranks[field - 0x28];
        break;
    case 0x30:
        val = (u8)(unit->statusIndex | (unit->statusDuration << 4));
        break;
    case 0x31:
        val = (u8)(unit->torchDuration | (unit->barrierDuration << 4));
        break;
    case 0x32: case 0x33: case 0x34: case 0x35:
    case 0x36: case 0x37: case 0x38:
        val = unit->supports[field - 0x32];
        break;
    case 0x39: val = unit->supportBits; break;
    case 0x40: val = unit->ai_config & 0xFF; break;
    case 0x41: val = (unit->ai_config >> 8) & 0xFF; break;
    case 0x42: val = unit->ai1; break;
    case 0x43: val = unit->ai_a_pc; break;
    case 0x44: val = unit->ai2; break;
    case 0x45: val = unit->ai_b_pc; break;
    case 0x50: case 0x51: val = unit->conBonus & 0x0F; break;
    case 0x52: case 0x53: val = unit->movBonus & 0x0F; break;
    case 0x54: case 0x55: val = unit->statusIndex & 0x0F; break;
    case 0x56: case 0x57: val = unit->torchDuration & 0x0F; break;
    default:
        return;
    }

    gEventSlots[0xC] = val;
}

/* 0x08B8D1A5: Write unit field from gEventSlots[2], then refresh maps/sprites. */
static void CcAsmc_SetUnitStatus(struct EventEngineProc *proc)
{
    struct Unit *unit = CcEventGetUnit(proc);
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    u8 field = cmd[3];
    u32 val = gEventSlots[2];

    if (!unit)
        return;

    switch (field) {
    case 0x00:
    case 0x01: {
        const struct CharacterData *ch = GetCharacterData((u8)val);
        if (!ch)
            return;
        unit->pCharacterData = ch;
        break;
    }
    case 0x04:
    case 0x05: {
        const struct ClassData *cl = GetClassData((u8)val);
        if (!cl)
            return;
        unit->pClassData = cl;
        break;
    }
    case 0x08: unit->level = (s8)val; break;
    case 0x09: unit->exp = (u8)val; break;
    case 0x0A: unit->aiFlags = (u8)val; break;
    case 0x0B: unit->index = (s8)val; break;
    case 0x0C: unit->state = val; break;
    case 0x10: unit->xPos = (s8)val; break;
    case 0x11: unit->yPos = (s8)val; break;
    case 0x12: unit->maxHP = (s8)val; break;
    case 0x13: unit->curHP = (s8)val; break;
    case 0x14: unit->pow = (s8)val; break;
    case 0x15: unit->skl = (s8)val; break;
    case 0x16: unit->spd = (s8)val; break;
    case 0x17: unit->def = (s8)val; break;
    case 0x18: unit->res = (s8)val; break;
    case 0x19: unit->lck = (s8)val; break;
    case 0x1A: unit->conBonus = (s8)val; break;
    case 0x1B: unit->rescue = (u8)val; break;
    case 0x1C: unit->ballistaIndex = (u8)val; break;
    case 0x1D: unit->movBonus = (s8)val; break;
    case 0x1E: case 0x1F: case 0x20: case 0x21:
    case 0x22: case 0x23: case 0x24: case 0x25:
    case 0x26: case 0x27: {
        int slot = (field - 0x1E) / 2;
        u16 item = unit->items[slot];
        if (field & 1)
            item = (u16)((item & 0x00FF) | ((val & 0xFF) << 8));
        else
            item = (u16)((item & 0xFF00) | (val & 0xFF));
        unit->items[slot] = item;
        break;
    }
    case 0x28: case 0x29: case 0x2A: case 0x2B:
    case 0x2C: case 0x2D: case 0x2E: case 0x2F:
        unit->ranks[field - 0x28] = (u8)val;
        break;
    case 0x30:
        unit->statusIndex = val & 0x0F;
        unit->statusDuration = (val >> 4) & 0x0F;
        break;
    case 0x31:
        unit->torchDuration = val & 0x0F;
        unit->barrierDuration = (val >> 4) & 0x0F;
        break;
    case 0x32: case 0x33: case 0x34: case 0x35:
    case 0x36: case 0x37: case 0x38:
        unit->supports[field - 0x32] = (u8)val;
        break;
    case 0x39: unit->supportBits = (u8)val; break;
    case 0x40: unit->ai_config = (u16)((unit->ai_config & 0xFF00) | (val & 0xFF)); break;
    case 0x41: unit->ai_config = (u16)((unit->ai_config & 0x00FF) | ((val & 0xFF) << 8)); break;
    case 0x42: unit->ai1 = (u8)val; break;
    case 0x43: unit->ai_a_pc = (u8)val; break;
    case 0x44: unit->ai2 = (u8)val; break;
    case 0x45: unit->ai_b_pc = (u8)val; break;
    case 0x50: case 0x51: unit->conBonus = (s8)((unit->conBonus & ~0x0F) | (val & 0x0F)); break;
    case 0x52: case 0x53: unit->movBonus = (s8)((unit->movBonus & ~0x0F) | (val & 0x0F)); break;
    case 0x54: case 0x55: unit->statusIndex = val & 0x0F; break;
    case 0x56: case 0x57: unit->torchDuration = val & 0x0F; break;
    default:
        return;
    }

    RefreshEntityBmMaps();
    RefreshUnitSprites();
    RenderBmMap();
}

/* 0x08B5CAAD: Learn skill (slot 1 = skillId, slot 2 = unit param). */
static void CcAsmc_LearnSkill(struct EventEngineProc *proc)
{
    struct Unit *unit = GetUnitStructFromEventParameter((s16)gEventSlots[2]);
    u8 skillId = (u8)gEventSlots[1];
    int charId;
    int i;

    (void)proc;
    if (!unit || !unit->pCharacterData || skillId == CC_SKILL_NONE)
        return;

    charId = unit->pCharacterData->number;
    if (charId <= 0 || charId >= CC_BWL_MAX_CHAR_ID)
        return;

    for (i = 0; i < 4; i++) {
        if (sCcLearnedSkills[charId][i] == skillId)
            return;
    }
    for (i = 0; i < 4; i++) {
        if (sCcLearnedSkills[charId][i] == CC_SKILL_NONE) {
            sCcLearnedSkills[charId][i] = skillId;
            return;
        }
    }
}

/* 0x08B5CAD9: Check whether unit has skill (slot 1 = skillId, slot 2 = unit param). */
static void CcAsmc_HasSkill(struct EventEngineProc *proc)
{
    struct Unit *unit = GetUnitStructFromEventParameter((s16)gEventSlots[2]);
    u8 skillId = (u8)gEventSlots[1];

    (void)proc;
    gEventSlots[0xC] = CcSkillTester(unit, skillId) ? 1u : 0u;
}

/* 0x08B5CB05: Forget learned skill (slot 1 = skillId, slot 2 = unit param). */
static void CcAsmc_ForgetSkill(struct EventEngineProc *proc)
{
    struct Unit *unit = GetUnitStructFromEventParameter((s16)gEventSlots[2]);
    u8 skillId = (u8)gEventSlots[1];
    int charId;
    int i, j;

    (void)proc;
    gEventSlots[0xC] = 0;
    if (!unit || !unit->pCharacterData || skillId == CC_SKILL_NONE)
        return;

    charId = unit->pCharacterData->number;
    if (charId <= 0 || charId >= CC_BWL_MAX_CHAR_ID)
        return;

    for (i = 0; i < 4; i++) {
        if (sCcLearnedSkills[charId][i] == skillId) {
            for (j = i; j < 3; j++)
                sCcLearnedSkills[charId][j] = sCcLearnedSkills[charId][j + 1];
            sCcLearnedSkills[charId][3] = CC_SKILL_NONE;
            gEventSlots[0xC] = 1;
            return;
        }
    }
}

/* 0x08B89349: Remove all copies of itemId from convoy and all units. */
static void CcAsmc_RemoveItemAll(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    u8 itemId = cmd[2];
    u16 *convoy = GetConvoyItemArray();
    int read, write;
    int id;

    if (convoy) {
        write = 0;
        for (read = 0; read < CONVOY_ITEM_COUNT; read++) {
            u16 item = convoy[read];
            if (item == 0)
                break;
            if ((item & 0xFF) != itemId)
                convoy[write++] = item;
        }
        while (write < CONVOY_ITEM_COUNT)
            convoy[write++] = 0;
    }

    for (id = 1; id < 0xC0; id++) {
        struct Unit *unit = GetUnit(id);
        if (!UNIT_IS_VALID(unit))
            continue;
        write = 0;
        for (read = 0; read < UNIT_ITEM_COUNT; read++) {
            u16 item = unit->items[read];
            if (item == 0)
                break;
            if ((item & 0xFF) != itemId)
                unit->items[write++] = item;
        }
        while (write < UNIT_ITEM_COUNT)
            unit->items[write++] = 0;
    }
}

/* 0x08B8DD25: Silently give item (cmd[3]) to unit, falling back to convoy for blue units. */
static void CcAsmc_SilentGiveItem(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    u8 flags = cmd[0] & 0x0F;
    int newItem = MakeNewItem(cmd[3]);
    int i;

    if (flags == 0x02) {
        AddItemToConvoy(newItem);
        return;
    }

    struct Unit *unit = CcEventGetUnit(proc);
    if (!unit)
        return;

    for (i = 0; i < UNIT_ITEM_COUNT; i++) {
        if (unit->items[i] == 0) {
            unit->items[i] = (u16)newItem;
            return;
        }
    }

    if ((u8)unit->index < 0x40)
        AddItemToConvoy(newItem);
}

/* 0x08CD93B1: Conditional class transform table at 0x09C33554 (12-byte entries). */
static void CcAsmc_ConditionalClassChange(struct EventEngineProc *proc)
{
    struct Unit *unit = CcEventGetUnit(proc);
    const u8 *entry = GBA_GET(const u8 *, 0x09C33554u);

    if (!unit || !unit->pClassData || !entry)
        return;

    for (; entry[0] || entry[1] || entry[2] || entry[3]; entry += 12) {
        u8 pid = entry[0];
        u8 newClassId = entry[1];
        u8 oldClassId = entry[2];
        u8 chapterId = entry[3];
        u16 flagId = (u16)(entry[4] | (entry[5] << 8));

        if (pid != 0 && (!unit->pCharacterData || unit->pCharacterData->number != pid))
            continue;
        if (oldClassId != unit->pClassData->number)
            continue;
        if (chapterId != 0xFF && (u8)gPlaySt.chapterIndex != chapterId)
            continue;
        if (flagId != 0 && !CheckFlag(flagId))
            continue;

        const struct ClassData *newClass = GetClassData(newClassId);
        if (newClass)
            unit->pClassData = newClass;
        return;
    }
}

/* 0x08E51139: Repair/reset durability of listed items (mode==0) or items with uses==mode. */
static void CcAsmc_RechargeItems(struct EventEngineProc *proc)
{
    u8 mode = (u8)gEventSlots[1];
    const u8 *itemList = GBA_GET(const u8 *, 0x08E517BCu);
    u16 *convoy = GetConvoyItemArray();
    int id, i;

    (void)proc;
    if (!itemList)
        return;

    for (id = 1; id < 0x3E; id++) {
        struct Unit *unit = GetUnit(id);
        if (!UNIT_IS_VALID(unit))
            continue;
        for (i = 0; i < UNIT_ITEM_COUNT && unit->items[i]; i++) {
            u16 item = unit->items[i];
            int idx = GetItemIndex(item);
            if (mode == 0) {
                const u8 *p = itemList;
                for (; *p; p++) {
                    if (*p == idx) {
                        unit->items[i] = (u16)MakeNewItem(idx);
                        break;
                    }
                }
            } else if (GetItemUses(item) == mode) {
                unit->items[i] = (u16)MakeNewItem(idx);
            }
        }
    }

    if (convoy) {
        for (i = 0; i < CONVOY_ITEM_COUNT && convoy[i]; i++) {
            u16 item = convoy[i];
            int idx = GetItemIndex(item);
            if (mode == 0) {
                const u8 *p = itemList;
                for (; *p; p++) {
                    if (*p == idx) {
                        convoy[i] = (u16)MakeNewItem(idx);
                        break;
                    }
                }
            } else if (GetItemUses(item) == mode) {
                convoy[i] = (u16)MakeNewItem(idx);
            }
        }
    }
}

/* 0x08022739: Vanilla ASMC — set gActionData.unitActionType = UNIT_ACTION_WAIT. */
static void CcAsmc_SetActionWait(struct EventEngineProc *proc)
{
    (void)proc;
    gActionData.unitActionType = UNIT_ACTION_WAIT;
}

/* 0x08026689: Vanilla ASMC — ResetUnitSprites. */
static void CcAsmc_ResetUnitSprites(struct EventEngineProc *proc)
{
    (void)proc;
    ResetUnitSprites();
}

/* 0x0800D391: Vanilla ASMC — CallGameOverEvent. */
static void CcAsmc_CallGameOverEvent(struct EventEngineProc *proc)
{
    (void)proc;
    CallGameOverEvent();
}

/* 0x080FB1C5: Count units matching event slot filters and store count in sC. */
static void CcAsmc_CountUnits(struct EventEngineProc *proc)
{
    u32 charId = gEventSlots[1];
    u32 classId = gEventSlots[2];
    u32 itemId = gEventSlots[3];
    u32 allegiance = gEventSlots[4];
    u8 x1 = (u8)(gEventSlots[5] & 0xFF);
    u8 y1 = (u8)((gEventSlots[5] >> 16) & 0xFF);
    u32 s6 = gEventSlots[6];
    u8 x2 = (u8)(s6 & 0xFF);
    u8 y2 = (u8)((s6 >> 16) & 0xFF);
    u32 stateMask = gEventSlots[7];
    int count = 0;
    int id;

    (void)proc;
    for (id = 1; id < 0xC0; id++) {
        struct Unit *unit = GetUnit(id);
        if (!UNIT_IS_VALID(unit))
            continue;
        if (stateMask && ((unit->state & stateMask) != stateMask))
            continue;
        if (charId && (!unit->pCharacterData || unit->pCharacterData->number != charId))
            continue;
        if (classId && (!unit->pClassData || unit->pClassData->number != classId))
            continue;
        if (itemId) {
            int slot;
            bool found = false;
            for (slot = 0; slot < UNIT_ITEM_COUNT; slot++) {
                if ((u8)(unit->items[slot] & 0xFF) == itemId) {
                    found = true;
                    break;
                }
            }
            if (!found)
                continue;
        }
        if (allegiance != 0xFF) {
            u8 idx = (u8)unit->index;
            if (allegiance == 1) {
                if (idx < 0x40 || idx >= 0x80)
                    continue;
            } else if (allegiance == 2) {
                if (idx < 0x80)
                    continue;
            } else {
                if (idx >= 0x40)
                    continue;
            }
        }
        if (s6) {
            if (unit->xPos < x1 || unit->yPos < y1 || unit->xPos > x2 || unit->yPos > y2)
                continue;
        }
        count++;
    }

    gEventSlots[0xC] = (u32)count;
}

static struct MenuItemDef sCcChoiceMenuItems[16];
static struct MenuDef sCcChoiceMenuDef;

static u8 CcEventChoiceMenu_OnSelected(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    (void)menu;
    gEventSlots[0xC] = (u32)menuItem->itemNumber;
    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A | MENU_ACT_CLEAR;
}

/* 0x08B88D61: Present a choice menu from ROM MenuDef in event slot 2; selected index -> sC. */
static void CcAsmc_CallChoiceMenu(struct EventEngineProc *proc)
{
    const u8 *rawDef = GBA_GET(const u8 *, gEventSlots[2]);
    const u8 *rawItems;
    int i;

    ClearBg0Bg1();
    SetDispEnable(1, 1, 1, 1, 1);
    SetTextFont(NULL);
    InitSystemTextFont();
    LoadUiFrameGraphics();

    if (!rawDef)
        return;

    rawItems = GBA_GET(const u8 *, *(const u32 *)(rawDef + 0x08));
    if (!rawItems)
        return;

    memset(&sCcChoiceMenuDef, 0, sizeof(sCcChoiceMenuDef));
    memset(sCcChoiceMenuItems, 0, sizeof(sCcChoiceMenuItems));

    sCcChoiceMenuDef.rect.x = (s8)rawDef[0];
    sCcChoiceMenuDef.rect.y = (s8)rawDef[1];
    sCcChoiceMenuDef.rect.w = (s8)rawDef[2];
    sCcChoiceMenuDef.rect.h = (s8)rawDef[3];
    sCcChoiceMenuDef.style = rawDef[4];
    sCcChoiceMenuDef.menuItems = sCcChoiceMenuItems;

    for (i = 0; i < (int)ARRAY_COUNT(sCcChoiceMenuItems) - 1; i++) {
        const u8 *it = rawItems + i * 0x24;
        u32 avail = *(const u32 *)(it + 0x0C);
        if (!avail)
            break;
        sCcChoiceMenuItems[i].name = GBA_GET(const char *, *(const u32 *)(it + 0x00));
        sCcChoiceMenuItems[i].nameMsgId = *(const u16 *)(it + 0x04);
        sCcChoiceMenuItems[i].helpMsgId = *(const u16 *)(it + 0x06);
        sCcChoiceMenuItems[i].color = it[0x08];
        sCcChoiceMenuItems[i].overrideId = it[0x09];
        sCcChoiceMenuItems[i].isAvailable = MenuAlwaysEnabled;
        sCcChoiceMenuItems[i].onSelected = CcEventChoiceMenu_OnSelected;
    }

    StartMenu(&sCcChoiceMenuDef, proc);
}

/* 0x08B88EE5: Set unit status byte at offset 0x30 (default duration 3 if nonzero status & 0 duration). */
static void CcAsmc_SetUnitStatusByte(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    u8 flags = cmd[0] & 0x0F;
    struct Unit *unit;
    u8 val;

    if (flags == 0x01)
        unit = GetUnitStructFromEventParameter(-1);
    else if (flags == 0x0B)
        unit = GetUnitStructFromEventParameter(-2);
    else
        unit = GetUnitStructFromEventParameter(cmd[2]);

    if (unit) {
        val = cmd[3];
        if ((val & 0x0F) != 0 && (val & 0xF0) == 0)
            val |= 0x30;
        unit->statusIndex = val & 0x0F;
        unit->statusDuration = (val >> 4) & 0x0F;
        RefreshEntityBmMaps();
        RefreshUnitSprites();
    }
}

/* 0x08B89481: Play a map AP sprite effect from table 0x08B8AC5C (cmd[3] = index). */
static void CcAsmc_PlayMapEffect(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    const u8 *table = GBA_GET(const u8 *, 0x08B8AC5Cu);
    const u8 *entry;
    u16 sfxId;

    (void)proc;
    if (!table)
        return;

    entry = table + ((u32)cmd[3] << 4);
    if (!gPlaySt.config.disableSoundEffects) {
        sfxId = *(const u16 *)(entry + 0x0C);
        if (sfxId)
            PlaySoundEffect(sfxId);
    }
}

static const struct { u32 addr; void (*func)(struct EventEngineProc *); } sCcAsmcTable[] = {
    { 0x0800D390u, CcAsmc_CallGameOverEvent },
    { 0x08022738u, CcAsmc_SetActionWait },
    { 0x08026688u, CcAsmc_ResetUnitSprites },
    { 0x080F8514u, CcAsmc_ModifyGold },
    { 0x080FAE90u, CcAsmc_WriteMemory },
    { 0x080FAEC8u, CcAsmc_ReadMemory },
    { 0x080FB1C4u, CcAsmc_CountUnits },
    { 0x08103300u, CcAsmc_GetUnitStatus },
    { 0x08B5CAACu, CcAsmc_LearnSkill },
    { 0x08B5CAD8u, CcAsmc_HasSkill },
    { 0x08B5CB04u, CcAsmc_ForgetSkill },
    { 0x08B88D60u, CcAsmc_CallChoiceMenu },
    { 0x08B88EE4u, CcAsmc_SetUnitStatusByte },
    { 0x08B89348u, CcAsmc_RemoveItemAll },
    { 0x08B89480u, CcAsmc_PlayMapEffect },
    { 0x08B8D1A4u, CcAsmc_SetUnitStatus },
    { 0x08B8DD24u, CcAsmc_SilentGiveItem },
    { 0x08CD93B0u, CcAsmc_ConditionalClassChange },
    { 0x08E51138u, CcAsmc_RechargeItems },
};

void *CcLookupAsmc(u32 addr)
{
    int i;
    addr &= ~1u;
    for (i = 0; i < (int)ARRAY_COUNT(sCcAsmcTable); i++) {
        if (sCcAsmcTable[i].addr == addr)
            return (void *)sCcAsmcTable[i].func;
    }
    return NULL;
}


/* ============================================================================
 * Escape / Arrive / Rally / Swarp / Special unit-menu commands
 * (ROM callbacks 0x08B3D925/0x08B3D95D, 0x08B3D97D/0x08B3D9C5,
 *  0x08B5AF85/0x08B5AFB1, 0x08B4E1A9/0x08B4E1ED, 0x08B8D95D/0x08B8D9E9).
 * ============================================================================ */

#define CC_TILE_COMMAND_ESCAPE 0x13 /* GetAvailableTileEventCommand result checked by 0x08B3D925 */
#define CC_TILE_COMMAND_ARRIVE 0x19 /* ... and by 0x08B3D97D */
#define CC_ADDR_ARRIVE_TABLE   0x09E3700Cu /* 8-byte rows: char, class, chapter, mode, u16 flag */
#define CC_ADDR_SPECIAL_TABLE  0x0947556Cu /* 12-byte rows: char, class, u16 flag, item, flags, event* @+8 */
#define CC_FLAG_ARRIVED        0x03

/* Escape: usable on an Escape tile (tile command 0x13); the selection waits and fires the tile event. */
u8 CcEscapeCommandUsability(const struct MenuItemDef *def, int number)
{
    (void)def; (void)number;

    if (!gActiveUnit || (gActiveUnit->state & US_HAS_MOVED))
        return MENU_NOTSHOWN;

    return GetAvailableTileEventCommand(gActiveUnit->xPos, gActiveUnit->yPos) == CC_TILE_COMMAND_ESCAPE
        ? MENU_ENABLED : MENU_NOTSHOWN;
}

u8 CcEscapeCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    (void)menu; (void)menuItem;

    gActionData.unitActionType = UNIT_ACTION_WAIT;
    StartAvailableTileEvent(gActiveUnit->xPos, gActiveUnit->yPos);
    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A | MENU_ACT_CLEAR;
}

/* 0x080FAADD: the Arrive table gates which units may arrive (0xFF = wildcard). */
static bool CcUnitMayArrive(struct Unit *unit)
{
    const u8 *row = GBA_GET(const u8 *, CC_ADDR_ARRIVE_TABLE);

    if (!row || !unit->pCharacterData || !unit->pClassData)
        return false;

    for (; row[0] || row[1] || row[2] || row[3]; row += 8) {
        u16 flag = (u16)row[4] | (u16)(row[5] << 8);

        if (row[0] != 0xFF && row[0] != unit->pCharacterData->number)
            continue;
        if (row[1] != 0xFF && row[1] != unit->pClassData->number)
            continue;
        if (row[2] != 0xFF && row[2] != gPlaySt.chapterIndex)
            continue;
        if (row[3] != 0xFF && row[3] != gPlaySt.chapterModeIndex)
            continue;
        if (flag && !CheckFlag(flag))
            continue;
        return true;
    }

    return false;
}

u8 CcArriveCommandUsability(const struct MenuItemDef *def, int number)
{
    (void)def; (void)number;

    if (!gActiveUnit || (gActiveUnit->state & US_HAS_MOVED))
        return MENU_NOTSHOWN;
    if (!CcUnitMayArrive(gActiveUnit))
        return MENU_NOTSHOWN;

    return GetAvailableTileEventCommand(gActiveUnit->xPos, gActiveUnit->yPos) == CC_TILE_COMMAND_ARRIVE
        ? MENU_ENABLED : MENU_NOTSHOWN;
}

u8 CcArriveCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    (void)menu; (void)menuItem;

    gActionData.unitActionType = UNIT_ACTION_WAIT;
    SetFlag(CC_FLAG_ARRIVED);
    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A | MENU_ACT_CLEAR;
}

/* ---- Rally: 0x08B5B290 lists the rally skills, one bit each:
 *   bit 0 = 0x44 Rally Str (+4 Str)
 *   bit 1 = 0x46 Rally Skl (+4 Skl -> +8 Hit, +2 Crit)
 *   bit 2 = 0x47 Rally Spd (+4 Spd -> +4 AS)
 *   bit 3 = 0x49 Rally Def (+4 Def vs physical)
 *   bit 4 = 0x4A Rally Res (+4 Res vs magic)
 *   bit 5 = 0x48 Rally Lck (+4 Lck -> +2 Hit, +4 Avo, +4 Dodge)
 *   bit 6 = 0x4B Rally Mov (+2 Mov, applied via CcGetUnitMoveBonus)
 *   bit 7 = 0x4C Rally Spectrum (+2 all stats)
 *   bit 8 = 0x45 Rally Mag (+4 Mag when using magic)
 * ---- */
static const u8 sCcRallySkills[] = { 0x44, 0x46, 0x47, 0x49, 0x4A, 0x48, 0x4B, 0x4C, 0x45 };
#define CC_RALLY_RANGE 2
#define CC_RALLY_STAMP CC_TURN_STAMP

static u16 CcGetRallyMask(struct Unit *unit)
{
    int i;
    u16 mask = 0;

    for (i = 0; i < (int)(sizeof(sCcRallySkills) / sizeof(sCcRallySkills[0])); i++) {
        if (CcSkillTester(unit, sCcRallySkills[i]))
            mask |= (u16)(1 << i);
    }
    return mask;
}

static int CcRallyAllyCount(struct Unit *unit)
{
    int id, count = 0;
    int base = UNIT_FACTION(unit);

    for (id = base + 1; id < base + 0x40; id++) {
        struct Unit *ally = GetUnit(id);

        if (!UNIT_IS_VALID(ally) || ally == unit || ally->curHP <= 0 ||
            (ally->state & (US_UNAVAILABLE | US_RESCUED | US_HIDDEN)))
            continue;
        if (RECT_DISTANCE(unit->xPos, unit->yPos, ally->xPos, ally->yPos) <= CC_RALLY_RANGE)
            count++;
    }
    return count;
}

u8 CcRallyCommandUsability(const struct MenuItemDef *def, int number)
{
    (void)def; (void)number;

    if (!gActiveUnit || (gActiveUnit->state & US_HAS_MOVED))
        return MENU_NOTSHOWN;
    if (CcGetRallyMask(gActiveUnit) == 0 || CcRallyAllyCount(gActiveUnit) == 0)
        return MENU_NOTSHOWN;
    return MENU_ENABLED;
}

u8 CcRallyCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    int id;
    int base = UNIT_FACTION(gActiveUnit);
    u16 mask = CcGetRallyMask(gActiveUnit);

    (void)menu; (void)menuItem;

    for (id = base + 1; id < base + 0x40; id++) {
        struct Unit *ally = GetUnit(id);

        if (!UNIT_IS_VALID(ally) || ally == gActiveUnit || ally->curHP <= 0 ||
            (ally->state & (US_UNAVAILABLE | US_RESCUED | US_HIDDEN)))
            continue;
        if (RECT_DISTANCE(gActiveUnit->xPos, gActiveUnit->yPos, ally->xPos, ally->yPos) > CC_RALLY_RANGE)
            continue;

        if (sCcRallyTurn[(u8)ally->index] != CC_RALLY_STAMP)
            sCcRallyMask[(u8)ally->index] = 0;
        sCcRallyMask[(u8)ally->index] |= mask;
        sCcRallyTurn[(u8)ally->index] = CC_RALLY_STAMP;
    }

    gActionData.unitActionType = UNIT_ACTION_WAIT;
    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A | MENU_ACT_CLEAR;
}

/* Applies the exact verified Rally buffs received this turn to a battle unit. */
static void CcApplyRallyBonuses(struct BattleUnit *unit, struct BattleUnit *opponent)
{
    u16 mask;
    bool usingMagic;
    bool incomingMagic;

    if (sCcRallyTurn[(u8)unit->unit.index] != CC_RALLY_STAMP)
        return;

    mask = sCcRallyMask[(u8)unit->unit.index];
    usingMagic = (unit->weaponAttributes & (IA_MAGIC | IA_MAGICDAMAGE)) != 0;
    incomingMagic = (opponent && (opponent->weaponAttributes & (IA_MAGIC | IA_MAGICDAMAGE)) != 0);

    if ((mask & (1u << 0)) && !usingMagic) unit->battleAttack += 4;       /* Rally Str */
    if ((mask & (1u << 8)) &&  usingMagic) unit->battleAttack += 4;       /* Rally Mag */
    if (mask & (1u << 1)) { unit->battleHitRate += 8; unit->battleCritRate += 2; } /* Rally Skl */
    if (mask & (1u << 2)) { unit->battleSpeed += 4; unit->battleAvoidRate += 8; }  /* Rally Spd */
    if ((mask & (1u << 3)) && !incomingMagic) unit->battleDefense += 4;   /* Rally Def */
    if ((mask & (1u << 4)) &&  incomingMagic) unit->battleDefense += 4;   /* Rally Res */
    if (mask & (1u << 5)) {                                               /* Rally Lck */
        unit->battleHitRate += 2;
        unit->battleAvoidRate += 4;
        unit->battleDodgeRate += 4;
    }
    if (mask & (1u << 7)) {                                               /* Rally Spectrum (+2 all) */
        unit->battleAttack += 2;
        unit->battleDefense += 2;
        unit->battleSpeed += 2;
        unit->battleHitRate += 5;
        unit->battleAvoidRate += 6;
        unit->battleCritRate += 1;
        unit->battleDodgeRate += 2;
    }
    /* bit 6 (Rally Mov +2) is applied via CcGetUnitMoveBonus(). */
}

/* ---- Swarp (0x27): swap places with an allied unit within Mag/2 range (min 1). ---- */
static bool CcSwarpResolve(struct Unit *actor, struct Unit *target)
{
    int range;

    if (!actor || !target || actor == target || !target->pCharacterData)
        return false;
    if (target->state & (US_DEAD | US_RESCUED | US_HIDDEN | US_BIT16 | US_UNAVAILABLE))
        return false;
    if (!AreUnitsAllied(actor->index, target->index))
        return false;

    range = CcGetBattleMagic(actor) / 2;
    if (range < 1)
        range = 1;
    if (RECT_DISTANCE(actor->xPos, actor->yPos, target->xPos, target->yPos) > range)
        return false;

    return CanUnitCrossTerrain(actor, gBmMapTerrain[target->yPos][target->xPos]) &&
           CanUnitCrossTerrain(target, gBmMapTerrain[actor->yPos][actor->xPos]);
}

static void CcMakeTargetListForSwarp(struct Unit *unit)
{
    int id;
    int base = UNIT_FACTION(unit);

    InitTargets(unit->xPos, unit->yPos);
    for (id = base + 1; id < base + 0x40; id++) {
        struct Unit *ally = GetUnit(id);

        if (UNIT_IS_VALID(ally) && CcSwarpResolve(unit, ally))
            AddTarget(ally->xPos, ally->yPos, ally->index, 0);
    }
}

u8 CcSwarpCommandUsability(const struct MenuItemDef *def, int number)
{
    (void)def; (void)number;

    if (!gActiveUnit || (gActiveUnit->state & (US_HAS_MOVED | US_IN_BALLISTA)))
        return MENU_NOTSHOWN;
    if (!CcSkillTester(gActiveUnit, CC_SKILL_SWARP))
        return MENU_NOTSHOWN;

    CcMakeTargetListForSwarp(gActiveUnit);
    return GetSelectTargetCount() == 0 ? MENU_NOTSHOWN : MENU_ENABLED;
}

static u8 CcSwarpSelection_OnSelect(ProcPtr proc, struct SelectTarget *target)
{
    (void)proc;
    gActionData.targetIndex = target->uid;
    gActionData.unitActionType = UNIT_ACTION_SWARP;
    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A | MENU_ACT_CLEAR;
}

static void CcSwarpSelection_OnInit(ProcPtr proc)
{
    StartSubtitleHelp(proc, GetStringFromIndex(0x0F77));
}

static struct SelectInfo CONST_DATA sSelectInfo_CcSwarp = {
    .onInit = CcSwarpSelection_OnInit,
    .onEnd = MISMATCHED_SIGNATURE(ClearBg0Bg1),
    .onSelect = CcSwarpSelection_OnSelect,
    .onCancel = GenericSelection_BackToUM,
};

u8 CcSwarpCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    (void)menu; (void)menuItem;

    CcMakeTargetListForSwarp(gActiveUnit);
    NewTargetSelection(&sSelectInfo_CcSwarp);
    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A;
}

s8 CcActionSwarp(ProcPtr proc)
{
    struct Unit *subject = GetUnit(gActionData.subjectIndex);
    struct Unit *target = GetUnit(gActionData.targetIndex);
    int sx, sy;

    (void)proc;

    if (!CcSwarpResolve(subject, target))
        return 1;

    sx = subject->xPos;
    sy = subject->yPos;
    subject->xPos = target->xPos;
    subject->yPos = target->yPos;
    target->xPos = sx;
    target->yPos = sy;
    gActionData.xMove = subject->xPos;
    gActionData.yMove = subject->yPos;

    RefreshEntityBmMaps();
    RenderBmMap();
    RefreshUnitSprites();
    ForceSyncUnitSpriteSheet();
    PlaySoundEffect(SONG_SE_SYS_WINDOW_SELECT1);
    return 1;
}

/* ---- Special: 0x0947556C is a table of (char, class, flag, item, flags, event*) rows. ---- */
static const u8 *CcFindSpecialEntry(struct Unit *unit, bool checkMoved)
{
    const u8 *row = GBA_GET(const u8 *, CC_ADDR_SPECIAL_TABLE);

    if (!row || !unit->pCharacterData || !unit->pClassData)
        return NULL;

    for (; *(const u32 *)row || *(const u32 *)(row + 8); row += 12) {
        u16 flag = (u16)row[2] | (u16)(row[3] << 8);
        u32 event = (u32)row[8] | ((u32)row[9] << 8) | ((u32)row[10] << 16) | ((u32)row[11] << 24);
        int slot;

        if (row[0] && row[0] != unit->pCharacterData->number)
            continue;
        if (row[1] && row[1] != unit->pClassData->number)
            continue;
        if (flag && !CheckFlag(flag))
            continue;

        if (row[4]) {
            for (slot = 0; slot < UNIT_ITEM_COUNT; slot++) {
                if ((unit->items[slot] & 0xFF) == row[4])
                    break;
            }
            if (slot == UNIT_ITEM_COUNT)
                continue;
        } else if (checkMoved && (row[5] & 1) && (unit->state & US_HAS_MOVED)) {
            continue;
        }

        if (event <= 1)
            continue;
        return row;
    }

    return NULL;
}

u8 CcSpecialCommandUsability(const struct MenuItemDef *def, int number)
{
    (void)def; (void)number;

    if (!gActiveUnit)
        return MENU_NOTSHOWN;
    return CcFindSpecialEntry(gActiveUnit, true) ? MENU_ENABLED : MENU_NOTSHOWN;
}

/* 0x08B8DA6D: Draw hook for the Special unit menu item. */
int CcSpecialCommandDraw(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    int color = TEXT_COLOR_SYSTEM_WHITE;

    (void)menu;
    if (!menuItem || !menuItem->def)
        return 0;

    if (menuItem->availability == MENU_DISABLED)
        color = TEXT_COLOR_SYSTEM_GRAY;
    else if (menuItem->def->color)
        color = menuItem->def->color;

    Text_SetColor(&menuItem->text, color);
    Text_DrawString(&menuItem->text, GetStringFromIndex(menuItem->def->nameMsgId));
    PutText(&menuItem->text, BG_GetMapBuffer(0) + TILEMAP_INDEX(menuItem->xTile, menuItem->yTile));
    return 0;
}

u8 CcSpecialCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    const u8 *row = CcFindSpecialEntry(gActiveUnit, false);
    u32 event;

    (void)menu; (void)menuItem;

    if (row) {
        event = (u32)row[8] | ((u32)row[9] << 8) | ((u32)row[10] << 16) | ((u32)row[11] << 24);
        CallEvent(GBA_GET(const u16 *, event), 1);
    }

    gActionData.unitActionType = UNIT_ACTION_WAIT;
    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A | MENU_ACT_CLEAR;
}
#endif /* FE8_GAME_CERULEAN */
