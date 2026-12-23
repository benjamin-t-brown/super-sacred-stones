#ifdef FE8_GAME_CERULEAN

#include "global.h"
#include "cc_skills.h"
#ifdef FE8_TEST_HARNESS
#include <stdio.h>
#include "port_harness.h"
#endif
#include "bmbattle.h"
#include "variables.h"
#include "classchg.h"
#include "bmcontainer.h"
#include "bmitem.h"
#include "bmmap.h"
#include "bmphase.h"
#include "event.h"
#include "eventinfo.h"
#include "bmmenu.h"
#include "bmsave.h"
#include "agb_sram.h"
#include "sram-layout.h"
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
#include "constants/items.h"
#include "bm.h"
#include "bmidoten.h"
#include "bmtrap.h"
#include "bmarch.h"
#include "trapfx.h"
#include "rng.h"
#include "proc.h"
#include "ap.h"
#include "ap.h"
#include "bmio.h"
#include "bmlib.h"
#include "bmreliance.h"
#include "bmshop.h"
#include "bmtrick.h"
#include "bmusailment.h"
#include "ctc.h"
#include "functions.h"
#include "mapanim.h"
#include "prepscreen.h"
#include "scene.h"
#include "sysutil.h"

extern s8 CanUnitCrossTerrain(struct Unit *unit, int terrain);
extern u8 GenericSelection_BackToUM(ProcPtr proc, struct SelectTarget *target);
extern struct ProcCmd CONST_DATA gProcScr_TargetSelection[];

/* 0x08E52190: the Auto-Repair weapons, 0-terminated. Flag 0xAA extends
 * Auto-Repair to every weapon and staff; flag 0xAB then cuts their durability. */
#define CC_ADDR_AUTO_REPAIR_TABLE  0x08E52190u
#define CC_FLAG_REPAIR_ALL         0xAA
#define CC_FLAG_REPAIR_SHORT       0xAB
/* 0x09CE45A8: {item, flags | type << 4, near | far << 4} for magic weapons. */
#define CC_ADDR_MAGIC_WEAPON_TABLE 0x09CE45A8u
/* 0x09E62850: per-character effect of the signature weapons after combat. */
#define CC_ADDR_PRF_POST_EVENT     0x09E62850u
/* 0x09E5E318: character 10 acts again with -2 Mov (shows icon 3). */
#define CC_ADDR_KILL_REFRESH_EVENT 0x09E5E318u

bool CcIsAutoRepairItem(int itemId)
{
    const u8 *list = GBA_GET(const u8 *, CC_ADDR_AUTO_REPAIR_TABLE);

    for (; *list; ++list)
        if (*list == itemId)
            return true;
    return false;
}

/* 0x08E520A4 */
int CcGetItemMaxUses(int item)
{
    int uses = GetItemData(ITEM_INDEX(item))->maxUses;

    if (GetItemAttributes(item) & IA_UNBREAKABLE)
        return 0xFF;
    if (GetItemType(item) == ITYPE_ITEM || !CheckFlag(CC_FLAG_REPAIR_SHORT) ||
        CcIsAutoRepairItem(ITEM_INDEX(item)))
        return uses;
    return uses > 2 ? uses * 2 / 5 : uses != 0;
}

/* 0x08E51C4C: an Auto-Repair weapon stays in the inventory at 0 uses. */
u16 CcGetItemAfterUse(int item)
{
    bool keep;

    if (GetItemAttributes(item) & IA_UNBREAKABLE)
        return item;

    item -= 1 << 8;
    if (item > 0xFF)
        return item;

    keep = CheckFlag(CC_FLAG_REPAIR_ALL) ? GetItemType(item) != ITYPE_ITEM
                                         : CcIsAutoRepairItem(GetItemIndex(item));
    return keep ? GetItemIndex(item) : 0;
}

/* 0x08B3D35C: replaces the vanilla magic sword switch. Every listed weapon
 * attacks with Mag; a zero nibble for the range makes it hit Def. */
void CcApplyMagicWeaponTable(struct BattleUnit *bu)
{
    const u8 *entry = GBA_GET(const u8 *, CC_ADDR_MAGIC_WEAPON_TABLE);
    bool nearby = gBattleStats.range < 2;

    for (; entry[0]; entry += 3) {
        int value = nearby ? entry[2] >> 4 : entry[2];

        if (entry[0] != GetItemIndex(bu->weapon))
            continue;
        if (entry[1] & 1)
            bu->weaponType = entry[1] >> 4;
        else if (!nearby)
            value &= 0xF;
        if (value == 0)
            bu->weaponAttributes &= ~IA_MAGICDAMAGE;
        return;
    }
}

/* 0x08B5BAEC: weapons that can never strike twice with a follow-up. */
bool CcWeaponCannotDouble(const struct BattleUnit *bu)
{
    if (GetItemWeaponEffect(bu->weaponBefore) == 0xC)
        return true;

    switch (GetItemIndex(bu->weapon)) {
    case 0x3C: case 0x71: case 0xFA: case 0xFB: case 0xFD:
        return true;
    }
    return false;
}

/* Post-combat events of the signature weapons (first inventory slot). */
static void CcStartPrfPostCombat(struct Unit *unit)
{
    const struct Unit *target = GetUnit(gActionData.targetIndex);
    u16 item = unit->items[0];

    if (gActionData.unitActionType != UNIT_ACTION_COMBAT)
        return;

    /* 0x08B4FC58: Yvette's weapon, on a kill, whatever the unit's state. */
    if (GetItemIndex(item) == 0xFC && target && target->curHP == 0)
        CallEvent(GBA_GET(const u16 *, CC_ADDR_KILL_REFRESH_EVENT), EV_EXEC_GAMEPLAY);

    /* 0x08B4FF0C: Rock On, or one of the listed weapons. The ROM compares the
     * whole halfword, and only its bare 0xE7 entry skips the moved-AI flag. */
    if (!CcSkillTester(unit, CC_SKILL_ROCK_ON)) {
        if (item == 0xE7) {
            CallEvent(GBA_GET(const u16 *, CC_ADDR_PRF_POST_EVENT), EV_EXEC_GAMEPLAY);
            return;
        }
        if (item != 0x69 && item != 0xBB && item != 0xFD && item != 0xFE)
            return;
    }
    if (unit->state & US_HAS_MOVED_AI)
        return;

    CallEvent(GBA_GET(const u16 *, CC_ADDR_PRF_POST_EVENT), EV_EXEC_GAMEPLAY);
}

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
EWRAM_DATA u8 gCcCombatArt = CC_ART_NONE;

EWRAM_DATA static u8 sCcLearnedSkills[CC_BWL_MAX_CHAR_ID][4] = {0};

/* 0x08B408F8: the unit's own skill list (personal, class, learned). */
static int CcListOwnSkills(struct Unit *unit, u8 *outSkills, int maxSkills)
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

/* ItemData byte 0x23 of the equipped weapon. Only GetUnitEquippedWeapon
 * counts; other inventory items grant nothing here (0x09E5D0D4). */
static u8 CcGetWeaponSkill(struct Unit *unit)
{
    int item;

    if (!unit->pCharacterData || !unit->pClassData)
        return CC_SKILL_NONE;

    item = GetItemIndex(GetUnitEquippedWeapon(unit));
    return item ? ((const u8 *)GetItemData(item))[0x23] : CC_SKILL_NONE;
}

int CcGetUnitSkills(struct Unit *unit, u8 *outSkills, int maxSkills)
{
    int count;
    int i;
    u8 skill;

    if (!unit || !outSkills || maxSkills <= 0)
        return 0;

    count = CcListOwnSkills(unit, outSkills, maxSkills);
    skill = CcGetWeaponSkill(unit);
    for (i = 0; i < count; i++) {
        if (outSkills[i] == skill)
            skill = CC_SKILL_NONE;
    }
    if (skill != CC_SKILL_NONE && count < maxSkills)
        outSkills[count++] = skill;
    if (count < maxSkills)
        outSkills[count] = CC_SKILL_NONE;

    return count;
}

/* 0x08B409E8: in a battle, a foe with skill 0x3F switches off the skills in the
 * ROM list at 0x08B40A88. */
static bool CcSkillIsNegated(const struct Unit *unit, u8 skillId)
{
    int config = gBattleStats.config & 0xFF;
    struct Unit *foe;
    const u8 *list;
    u8 skills[8];
    int count, i;

    if (config != BATTLE_CONFIG_REAL && config != BATTLE_CONFIG_SIMULATE)
        return false;
    if (unit->index == gBattleActor.unit.index)
        foe = &gBattleTarget.unit;
    else if (unit->index == gBattleTarget.unit.index)
        foe = &gBattleActor.unit;
    else
        return false;

    count = CcListOwnSkills(foe, skills, (int)(sizeof(skills) - 1));
    for (i = 0; i < count && skills[i] != 0x3F; i++)
        ;
    if (i == count)
        return false;

    for (list = GBA_GET(const u8 *, 0x08B40A88); *list && *list != 0xFF; list++) {
        if (*list == skillId)
            return true;
    }
    return false;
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

    if (CcSkillIsNegated(unit, skillId))
        return false;

    count = CcListOwnSkills(unit, skills, (int)(sizeof(skills) - 1));
    for (i = 0; i < count; i++) {
        if (skills[i] == skillId)
            return true;
    }

    return CcGetWeaponSkill(unit) == skillId;
}

void CcSetLearnedSkills(struct Unit *unit, const int *skills, int count)
{
    int charId;
    int i;

    if (!unit || !unit->pCharacterData)
        return;
    charId = unit->pCharacterData->number;
    if (charId <= 0 || charId >= CC_BWL_MAX_CHAR_ID)
        return;
    for (i = 0; i < 4; i++)
        sCcLearnedSkills[charId][i] = i < count ? (u8)skills[i] : CC_SKILL_NONE;
}

static bool CcHasBattleSkill(struct BattleUnit *unit, u8 skill)
{
    return CcSkillTester(&unit->unit, skill);
}

/* Split magic tables: per-character {base, ?} and per-class {base, ?, cap, ?}. */
#define CC_ADDR_CHAR_MAGIC_TABLE  0x08B2C124u
#define CC_ADDR_CLASS_MAGIC_TABLE 0x08B2C324u
#define CC_ADDR_LEADERSHIP_TABLE  0x09C057B8u /* {charId, stars} pairs, 0-terminated */

int CcGetUnitMagicBase(struct Unit *unit)
{
    if (!UNIT_IS_VALID(unit) || !unit->pClassData)
        return 0;

    return (s8)unit->_u3A;
}

int CcGetUnitMagicMax(struct Unit *unit)
{
    const s8 *classes = GBA_GET(const s8 *, CC_ADDR_CLASS_MAGIC_TABLE);
    return classes[4 * UNIT_CLASS_ID(unit) + 2];
}

/* 0x08B3D28C: hook of UnitLoadStatsFromChracter. */
void CcUnitLoadMagic(struct Unit *unit)
{
    const s8 *characters = GBA_GET(const s8 *, CC_ADDR_CHAR_MAGIC_TABLE);
    const s8 *classes = GBA_GET(const s8 *, CC_ADDR_CLASS_MAGIC_TABLE);

    unit->_u3A = characters[2 * UNIT_CHAR_ID(unit)] + classes[4 * UNIT_CLASS_ID(unit)];
}

/* 0x08B3D320: hook of UnitAutolevelCore (class growth, like the other stats). */
void CcUnitAutolevelMagic(struct Unit *unit, int levelCount)
{
    const u8 *classes = GBA_GET(const u8 *, CC_ADDR_CLASS_MAGIC_TABLE);

    unit->_u3A += GetAutoleveledStatIncrease(classes[4 * UNIT_CLASS_ID(unit) + 1], levelCount);
}

/* Character Mag growth, used by level-ups (0x08B3C71C). */
int CcGetUnitMagicGrowth(struct Unit *unit)
{
    const u8 *characters = GBA_GET(const u8 *, CC_ADDR_CHAR_MAGIC_TABLE);

    return characters[2 * UNIT_CHAR_ID(unit) + 1];
}

/* 0x08B3D1A0: hook of UnitCheckStatCaps. */
void CcUnitClampMagic(struct Unit *unit)
{
    if (!unit->pClassData)
        return;

    if ((s8)unit->_u3A > CcGetUnitMagicMax(unit))
        unit->_u3A = CcGetUnitMagicMax(unit);
}

/* 0x08B3C670: add the new class' promotion bonus; unit already has that class. */
void CcUnitPromoteMagic(struct Unit *unit)
{
    const s8 *classes = GBA_GET(const s8 *, CC_ADDR_CLASS_MAGIC_TABLE);

    unit->_u3A += classes[4 * UNIT_CLASS_ID(unit) + 3];
    CcUnitClampMagic(unit);
}

/*
 * Mag persistence. The ROM uses an expanded save layout which the port does not
 * implement, so Mag lives in side records inside the (unused by CC) extra map
 * SRAM area and the vanilla save blocks stay unchanged. A record that is
 * missing or belongs to another unit leaves the class + character base.
 */
#define CC_MAG_SRAM_OFFSET   0x7800
#define CC_MAG_SRAM_MAGIC    0x3147414Du /* "MAG1" */
#define CC_MAG_GAME_UNITS    UNIT_SAVE_AMOUNT_BLUE
#define CC_MAG_SUS_UNITS     (UNIT_SAVE_AMOUNT_BLUE + UNIT_SAVE_AMOUNT_RED + UNIT_SAVE_AMOUNT_GREEN)

struct CcMagRecord {
    u32 magic;
    u8 pid[CC_MAG_SUS_UNITS];
    u8 mag[CC_MAG_SUS_UNITS];
};

_Static_assert(CC_MAG_SRAM_OFFSET >= SRAM_OFFSET_XMAP &&
    CC_MAG_SRAM_OFFSET + 5 * sizeof(struct CcMagRecord) <= CART_SRAM_SIZE,
    "Mag records must fit in the extra map SRAM area");

/* Records 0-2: game saves; 3-4: the two suspend blocks. */
static void *CcMagRecordAddr(int record)
{
    return (u8 *)CART_SRAM + CC_MAG_SRAM_OFFSET + record * sizeof(struct CcMagRecord);
}

static struct Unit *CcMagSavedUnit(int i)
{
    if (i < UNIT_SAVE_AMOUNT_BLUE)
        return &gUnitArrayBlue[i];
    i -= UNIT_SAVE_AMOUNT_BLUE;
    if (i < UNIT_SAVE_AMOUNT_RED)
        return &gUnitArrayRed[i];
    return &gUnitArrayGreen[i - UNIT_SAVE_AMOUNT_RED];
}

static void CcWriteMagRecord(int record, int count)
{
    struct CcMagRecord data;
    int i;

    CpuFill16(0, &data, sizeof(data));
    data.magic = CC_MAG_SRAM_MAGIC;

    for (i = 0; i < count; i++) {
        struct Unit *unit = CcMagSavedUnit(i);

        if (!unit->pCharacterData)
            continue;

        data.pid[i] = unit->pCharacterData->number;
        data.mag[i] = unit->_u3A;
    }

    WriteAndVerifySramFast(&data, CcMagRecordAddr(record), sizeof(data));
}

static void CcReadMagRecord(int record, int count)
{
    struct CcMagRecord data;
    int i;

    ReadSramFast(CcMagRecordAddr(record), &data, sizeof(data));
    if (data.magic != CC_MAG_SRAM_MAGIC)
        return;

    for (i = 0; i < count; i++) {
        struct Unit *unit = CcMagSavedUnit(i);

        if (unit->pCharacterData && data.pid[i] == unit->pCharacterData->number)
            unit->_u3A = data.mag[i];
    }
}

void CcWriteGameSaveMagic(int slot)
{
    CcWriteMagRecord(slot - SAVE_ID_GAME0, CC_MAG_GAME_UNITS);
}

void CcReadGameSaveMagic(int slot)
{
    CcReadMagRecord(slot - SAVE_ID_GAME0, CC_MAG_GAME_UNITS);
}

void CcCopyGameSaveMagic(int slotSrc, int slotDst)
{
    struct CcMagRecord data;

    ReadSramFast(CcMagRecordAddr(slotSrc - SAVE_ID_GAME0), &data, sizeof(data));
    WriteAndVerifySramFast(&data, CcMagRecordAddr(slotDst - SAVE_ID_GAME0), sizeof(data));
}

void CcClearGameSaveMagic(int slot)
{
    struct CcMagRecord data;

    CpuFill16(0, &data, sizeof(data));
    WriteAndVerifySramFast(&data, CcMagRecordAddr(slot - SAVE_ID_GAME0), sizeof(data));
}

void CcWriteSuspendMagic(int slot)
{
    CcWriteMagRecord(3 + slot - SAVE_ID_SUSPEND, CC_MAG_SUS_UNITS);
}

void CcReadSuspendMagic(int slot)
{
    CcReadMagRecord(3 + slot - SAVE_ID_SUSPEND, CC_MAG_SUS_UNITS);
}

int CcGetBattleMagic(struct Unit *unit)
{
    if (!UNIT_IS_VALID(unit) || !unit->pClassData)
        return 0;

    /* The ROM's split magic bases and the equipped item's Mag bonus. */
    const s8 *bonuses = (const s8 *)GetItemStatBonuses(GetUnitEquippedWeapon(unit));
    int boost = unit->supports[4] < 5 ? unit->supports[4] : 5; /* 0x08B5DF34 */

    return CcGetUnitMagicBase(unit) + (bonuses ? bonuses[9] : 0) + boost;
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

/* Units within distance of (x, y), other than self, on self's side. */
static int CcCountAlliesNear(const struct BattleUnit *self, int x, int y, int distance)
{
    int count = 0;

    for (int id = 1; id < 0xC0; ++id) {
        const struct Unit *other = GetUnit(id);
        if (!UNIT_IS_VALID(other) || other->index == self->unit.index ||
            (other->state & (US_UNAVAILABLE | US_RESCUED)))
            continue;

        if (AreUnitsAllied(self->unit.index, other->index) &&
            RECT_DISTANCE(x, y, other->xPos, other->yPos) <= distance)
            count++;
    }

    return count;
}

/*
 * Batch 1 passives of the battle_stat_chain (0x08B60DCC), in ROM chain order.
 * Like the ROM this runs once per combatant, after that unit's stats are
 * computed: writes to the opponent are overwritten if its own pass is later.
 */
static void CcApplyBattlePassives(struct BattleUnit *unit, struct BattleUnit *opponent, bool duel)
{
    bool initiating = unit == &gBattleActor;
    bool fighting = gBattleStats.config != BATTLE_CONFIG_BIT2;

    /* 0x08B503D0 */
    if (CcHasBattleSkill(unit, CC_SKILL_CRIT_BOOST))
        unit->battleCritRate += 30;

    /* 0x08B502F4: Breakers, picked by the foe's weapon type. */
    if (opponent->unit.pClassData && opponent->weaponType < 8) {
        const u8 *breakers = GBA_GET(const u8 *, 0x08B50338);

        if (CcHasBattleSkill(unit, breakers[opponent->weaponType])) {
            unit->battleHitRate += 66;
            unit->battleAvoidRate += 66;
        }
    }

    /* 0x08B501B8: initiation skills. */
    if (initiating && opponent->unit.pClassData) {
        if (CcHasBattleSkill(unit, CC_SKILL_DECAPITATE))
            unit->battleCritRate += 150;
        if (CcHasBattleSkill(unit, CC_SKILL_CERTAIN_BLOW))
            unit->battleHitRate += 10;
    }

    /* 0x08B50E08: Slow Burn, +2 attack per turn elapsed (at most +20). */
    if (CcHasBattleSkill(unit, CC_SKILL_SLOW_BURN)) {
        u32 turns = (u32)gPlaySt.chapterTurnNumber - 1;

        unit->battleAttack += 2 * (turns > 10 ? 10 : (int)turns);
    }

    /* 0x08B50AB0: three times the Mag of a foe with magic weapon ranks. */
    if (fighting && opponent->unit.pClassData && CcHasBattleSkill(unit, CC_SKILL_SPELLSTEAL)) {
        const u8 *ranks = (const u8 *)opponent->unit.pClassData->baseRanks;

        if (ranks[ITYPE_STAFF] || ranks[ITYPE_ANIMA] || ranks[ITYPE_LIGHT] || ranks[ITYPE_DARK])
            unit->battleAttack += 3 * opponent->unit._u3A;
    }

    /* 0x08B509F8: a defender carrying Sanctuary (item 0xF8, anywhere in the
     * inventory) at full HP, or with skill 0xC3, halves both sides. */
    if (duel && unit == &gBattleTarget) {
        bool sanctuary = false;

        if (unit->unit.curHP == unit->unit.maxHP) {
            for (int i = 0; i < UNIT_ITEM_COUNT; i++) {
                if (GetItemIndex(unit->unit.items[i]) == CC_ITEM_SANCTUARY)
                    sanctuary = true;
            }
        }
        if (sanctuary || CcHasBattleSkill(unit, 0xC3)) {
            unit->battleDefense = (u16)unit->battleDefense >> 1;
            opponent->battleAttack = (u16)opponent->battleAttack >> 1;
        }
    }

    if (duel) {
        /* 0x08B4A30C */
        if (CcIsNearBattleSkill(unit, CC_SKILL_ANTICIPATION, false, 3))
            unit->battleAttack = unit->battleAttack * 3 / 4;

        /* 0x08B4A374: no allies within 4 tiles gives the brave effect. */
        if (CcHasBattleSkill(unit, CC_SKILL_SCHEME) &&
            !CcCountAlliesNear(unit, unit->unit.xPos, unit->unit.yPos, 4))
            unit->weaponAttributes |= IA_BRAVE;

        /* 0x08B4A794: two units of this side (this one included) next to the foe. */
        if (CcHasBattleSkill(unit, CC_SKILL_SURPRISE_ATTACK)) {
            int x = opponent->unit.xPos, y = opponent->unit.yPos;
            int count = CcCountAlliesNear(unit, x, y, 1) +
                (RECT_DISTANCE(unit->unit.xPos, unit->unit.yPos, x, y) <= 1);

            if (count >= 2) {
                unit->battleAttack *= 2;
                unit->battleHitRate *= 2;
            }
        }
    }

    /* 0x08B50998 */
    if (CcHasBattleSkill(unit, CC_SKILL_BODY_SLAM))
        unit->battleAttack += (u8)unit->unit.curHP >> 2;

    /* 0x08B50BF4: Perfectionist at full HP. */
    if (duel && unit->unit.curHP == unit->unit.maxHP &&
        CcHasBattleSkill(unit, CC_SKILL_PERFECTIONIST)) {
        unit->battleDefense = 0;
        opponent->battleAttack = 1;
    }

    /* 0x08B50C6C */
    if (duel && CcHasBattleSkill(unit, CC_SKILL_OVERWHELM) &&
        (u8)unit->unit.curHP > (u8)opponent->unit.curHP)
        unit->battleAttack = 99;

    /* 0x08B5015C: swords add Mag/2 to defense, anything else Mag*2 to crit. */
    if (CcHasBattleSkill(unit, CC_SKILL_VERSATILE)) {
        if (unit->weaponType == ITYPE_SWORD)
            unit->battleDefense += unit->unit._u3A >> 1;
        else
            unit->battleCritRate += unit->unit._u3A << 1;
    }

    /* 0x08B50FE4 */
    if (duel && fighting && CcHasBattleSkill(unit, CC_SKILL_TENACIOUS)) {
        if (initiating) {
            unit->battleAttack += (u8)opponent->unit.maxHP >> 2;
        } else {
            unit->battleDefense -= unit->battleDefense >> 2;
            opponent->battleAttack -= opponent->battleAttack >> 2;
        }
    }

    /* 0x08B50BAC: initiating without having moved. */
    if (initiating && gActionData.moveCount == 0 && CcHasBattleSkill(unit, CC_SKILL_AMPLIFY))
        unit->battleCritRate += 150;

    /* 0x08B50340: Charge, hit per tile moved. */
    if (initiating && CcHasBattleSkill(unit, CC_SKILL_CHARGE))
        unit->battleHitRate += 8 * gActionData.moveCount;

    /* 0x08B507A8: Frenzy, attack per missing HP. */
    if (CcHasBattleSkill(unit, CC_SKILL_FRENZY))
        unit->battleAttack += unit->unit.maxHP - unit->unit.curHP;

    /* 0x08B50560: Blindfire against a foe on the listed terrain. */
    if (opponent->unit.pClassData && CcHasBattleSkill(unit, CC_SKILL_BLINDFIRE)) {
        const u8 *terrains = GBA_GET(const u8 *, 0x08B50620);
        u8 terrain = gBmMapTerrain[opponent->unit.yPos][opponent->unit.xPos];

        for (; *terrains; ++terrains) {
            if (*terrains == terrain) {
                unit->battleAttack = 0;
                unit->battleDefense = 10;
                break;
            }
        }
    }

    if (duel) {
        /* 0x08B51180 */
        if (CcHasBattleSkill(unit, CC_SKILL_DARK_MIGHT) &&
            RECT_DISTANCE(unit->unit.xPos, unit->unit.yPos,
                opponent->unit.xPos, opponent->unit.yPos) == 1)
            unit->battleAttack += unit->unit.pow;

        /* 0x08B508B8 and 0x08B504F0 (the latter's HP compare branches to the
         * next instruction, so it applies at any HP). */
        if (CcHasBattleSkill(unit, CC_SKILL_INVINCIBLE))
            opponent->battleAttack = 0;
        if (CcHasBattleSkill(opponent, CC_SKILL_INVINCIBLE))
            unit->battleAttack = 0;
    }

    /* 0x08B50768 */
    if (CcHasBattleSkill(unit, CC_SKILL_INCORPOREAL))
        unit->battleAttack = 0;
    if (duel && CcHasBattleSkill(opponent, CC_SKILL_INCORPOREAL))
        unit->battleCritRate = 0;

    /* 0x08B5132C: the foe defends with Res. */
    if (CcHasBattleSkill(unit, CC_SKILL_ENCHANTED_AMMO))
        unit->weaponAttributes |= IA_MAGIC;

    /* 0x08B500FC */
    if (duel && fighting && CcHasBattleSkill(unit, CC_SKILL_SHATTER)) {
        int diff = GetItemWeight(unit->weaponBefore) - GetItemWeight(opponent->weaponBefore);

        if (diff > 0)
            unit->battleAttack += 4 * diff;
    }

    /* 0x08B51088 */
    if (duel && gBattleStats.range > 1 && CcHasBattleSkill(unit, CC_SKILL_TOWER_SHIELD_PLUS))
        opponent->battleAttack = 0;

    /* 0x08B3D424: Philomath, keyed on the CC tome item ids. */
    if (CcHasBattleSkill(unit, CC_SKILL_PHILOMATH)) {
        switch (GetItemIndex(unit->weapon)) {
        case 0x38: case 0x3A: case 0x3D: case 0x3E: case 0xCF:
            unit->battleDefense += 8;
            break;
        case 0x39: case 0x3B: case 0x8A: case 0xC4: case 0xC5: case 0xC6:
            unit->battleCritRate += 70;
            unit->battleHitRate = 0xFF;
            break;
        case 0xA7:
            unit->battleSpeed += 20;
            break;
        }
    }

    /* 0x08B5037C: after every other crit bonus. */
    if (CcHasBattleSkill(unit, CC_SKILL_KILLING_MACHINE))
        unit->battleCritRate *= 2;
}

/* Per-unit skill state tables (indexed by (u8)unit->index, stamped by chapter/turn). */
#define CC_TURN_STAMP    ((u16)((gPlaySt.chapterIndex << 8) | (gPlaySt.chapterTurnNumber & 0xFF)))
#define CC_CHAPTER_STAMP ((u16)(gPlaySt.chapterIndex & 0xFFFF))

EWRAM_DATA static u16 sCcInnerPowerEndTurn[0x100] = {0};
EWRAM_DATA static u16 sCcInnerPowerChapter[0x100] = {0};
EWRAM_DATA static u16 sCcDevourDefTurn[0x100] = {0};
EWRAM_DATA static u8  sCcDevourMoveBonus[0x100] = {0};
EWRAM_DATA static u16 sCcDevourChapter[0x100] = {0};
EWRAM_DATA static u16 sCcGaleforceTurn[0x100] = {0};

EWRAM_DATA static u16 sCcRallyMask[0x100] = {0};
EWRAM_DATA static u16 sCcRallyTurn[0x100] = {0};

/*
 * Batch 2 state, indexed by (u8)unit->index and cleared between chapters by
 * CcOnChapterEnd. Turn-limited effects store a turn stamp (never 0 in play).
 */
#define CC_BATCH2_UNITS 0x100

enum {
    CC_B2_UNSHIFT    = 1 << 0, /* leave Dragon Form after this combat */
    CC_B2_AFTERIMAGE = 1 << 3, /* Afterimage active, origin recorded */
    CC_B2_EGO_USED   = 1 << 4, /* Alter Ego's second form already fell back */
    CC_B2_REVIVE     = 1 << 5, /* restore full HP after this combat */
    CC_B2_RETURN     = 1 << 6, /* return to the Afterimage origin */
    CC_B2_EXTRA      = 1 << 7, /* second action pending (Galeforce, Bird of Prey) */
};

struct CcBatch2State {
    u8 flags;
    u8 weaken;      /* own phase starts left */
    u8 armsType;    /* Armsmaster weapon type + 1 */
    u8 drop;        /* Drop Attack tiles */
    u8 xOrigin, yOrigin;
    u16 extraTurn;  /* second action already granted */
    u16 buffTurn;   /* Banger Advice +2 */
    u16 armsTurn;
    u16 dropTurn;
    u16 marchTurn;
};

EWRAM_DATA static struct CcBatch2State sCcB2[CC_BATCH2_UNITS] = {0};
/* Summon Self: the latest living copy of each of the two halves. */
EWRAM_DATA static struct Unit sCcHalves[2] = {0};
EWRAM_DATA static u16 sCcB2LastStamp = 0;

/* Class ids of the two shapes in the transform table at 0x09C33554. */
#define CC_CLASS_WISP_GHOST  0xC3 /* Draco Zombie, carries Incorporeal */
#define CC_CLASS_DRAGON_FORM 0xD1

static void CcResetBatch2State(void);
static bool CcTransformUnit(struct Unit *unit, bool revert);

static bool CcInClass(const struct Unit *unit, int classId)
{
    return unit->pClassData && unit->pClassData->number == classId;
}

/* Projection and Dragon Form are class changes. The table's "revert"
 * direction enters the special shape and "apply" returns from it. */
static bool CcInSpecialShape(struct Unit *unit)
{
    return (CcInClass(unit, CC_CLASS_WISP_GHOST) && CcSkillTester(unit, CC_SKILL_PROJECTION)) ||
           (CcInClass(unit, CC_CLASS_DRAGON_FORM) && CcSkillTester(unit, CC_SKILL_DRAGON_FORM));
}

static void CcToggleShape(struct Unit *unit)
{
    bool special = CcInSpecialShape(unit);

    if (CcTransformUnit(unit, !special)) {
        RefreshEntityBmMaps();
        RenderBmMap();
        RefreshUnitSprites();
    }
}

static struct CcBatch2State *CcState(const struct Unit *unit)
{
    return &sCcB2[(u8)unit->index];
}

/*
 * 0x9B Never Stand Alone: the chapter turn events (e.g. 0x09D4C030) revive the
 * companions, characters 0xED-0xF0, at the start of turn; the holder cannot die
 * while one of them remains.
 */
#define CC_COMPANION_FIRST 0xED
#define CC_COMPANION_LAST  0xF0

static bool CcCompanionAlive(const struct Unit *owner)
{
    int faction = UNIT_FACTION(owner);

    for (int id = faction + 1; id < faction + 0x40; id++) {
        const struct Unit *other = GetUnit(id);

        if (UNIT_IS_VALID(other) && UNIT_CHAR_ID(other) >= CC_COMPANION_FIRST &&
            UNIT_CHAR_ID(other) <= CC_COMPANION_LAST &&
            !(other->state & (US_DEAD | US_NOT_DEPLOYED)) && other->curHP > 0)
            return true;
    }
    return false;
}

/*
 * 0x81 CC_SKILL_THE_BEST: the ROM adds 30 to skill activation rates in its
 * BattleRoll1RN hook (0x08B5BDF8, callers that pass a unit). No ported skill
 * rolls an activation rate, so only the chapter events' HasSkill test applies.
 */

/* Batch 2 stat effects of one combatant. */
static void CcApplyBatch2Stats(struct BattleUnit *unit, struct BattleUnit *opponent, bool duel)
{
    struct CcBatch2State *state = CcState(&unit->unit);

    if (state->buffTurn == CC_TURN_STAMP) {
        unit->battleAttack += 2;
        unit->battleDefense += 2;
    }

    if (CcHasBattleSkill(unit, CC_SKILL_DRAGON_FORM) && CcInSpecialShape(&unit->unit))
        unit->battleDefense += 20;

    /* 0x08B4A1F0: Assist, carried by the Log that Logmancy summons. A summoner
     * within 3 tiles of it is guaranteed to double. */
    if ((UNIT_CATTRIBUTES(&unit->unit) & 0x4000) &&
        CcIsNearBattleSkill(unit, CC_SKILL_ASSIST, true, 3))
        unit->battleSpeed = 99;

    if (!duel)
        return;

    /* 0x08B4A404: War Ballad's passive. */
    if (CcIsNearBattleSkill(unit, CC_SKILL_WAR_BALLAD, true, 1)) {
        unit->battleHitRate += 50;
        unit->battleAttack += 5;
    }

    if (state->armsTurn == CC_TURN_STAMP && state->armsType &&
        opponent->weaponType == state->armsType - 1) {
        unit->battleHitRate += 66;
        unit->battleAvoidRate += 66;
    }

    if (state->dropTurn == CC_TURN_STAMP)
        unit->battleAttack += state->drop;
    if (CcState(&opponent->unit)->dropTurn == CC_TURN_STAMP)
        unit->battleAttack -= CcState(&opponent->unit)->drop;

    /* Bilebite's weaken. */
    if (state->weaken)
        unit->battleAttack -= 10;

    /* 0x08B4A344: a defender near an Immunize ally takes no damage. */
    if (opponent != &gBattleActor &&
        CcIsNearBattleSkill(opponent, CC_SKILL_IMMUNIZE, true, 3))
        unit->battleAttack = 0;

    if (unit->battleAttack < 0)
        unit->battleAttack = 0;
}

/* 0x08B5BE80: Vantage+ makes the attacked unit strike first. The ROM also swaps
 * a defender that cannot counter; that is skipped here as it has no attack. */
void CcApplyBattleOrder(struct BattleUnit **first, struct BattleUnit **second)
{
    if (!gBattleTarget.unit.pClassData || !gBattleTarget.canCounter || !gBattleTarget.weapon ||
        !CcHasBattleSkill(&gBattleTarget, CC_SKILL_VANTAGE_PLUS))
        return;

    *first = &gBattleTarget;
    *second = &gBattleActor;
    /* The ROM also clears the Vantage unit's critical stats. */
    gBattleTarget.battleCritRate = 0;
    gBattleTarget.battleDodgeRate = 0;
    gBattleTarget.battleEffectiveCritRate = 0;
}

/* 0x08B5B9A6: a doubling attacker lands both hits before the counter. */
bool CcAssassinates(struct BattleUnit *unit)
{
    return CcHasBattleSkill(unit, CC_SKILL_ASSASSINATE);
}

/* The ROM keeps this in byte 4 of its widened 8-byte battle hit. */
static u8 sCcHitSkill[BATTLE_HIT_MAX];

void CcClearHitSkills(void)
{
    for (int i = 0; i < BATTLE_HIT_MAX; i++)
        sCcHitSkill[i] = 0;
}

void CcSetHitSkill(int hit, u8 skillId)
{
    if (hit >= 0 && hit < BATTLE_HIT_MAX)
        sCcHitSkill[hit] = skillId;
}

u8 CcGetHitSkill(int hit)
{
    return hit >= 0 && hit < BATTLE_HIT_MAX ? sCcHitSkill[hit] : 0;
}

/* Forecasts and AI evaluation must not change persistent skill state. */
static bool CcIsSimulation(void)
{
    return (gBattleStats.config & BATTLE_CONFIG_SIMULATE) != 0;
}

/* Hit procs, after `damage` was subtracted from the defender. */
void CcOnBattleHit(struct BattleUnit *attacker, struct BattleUnit *defender, int damage)
{
    /* 0x08B52774: Bilebite. */
    if (!CcIsSimulation() && CcHasBattleSkill(attacker, CC_SKILL_BILEBITE))
        CcState(&defender->unit)->weaken = 2;

    /* 0x08B51FD0: Counter reflects the attacker's non-lethal physical damage,
     * leaving at least 1 HP. The hit is flagged so animations show it. */
    if (attacker == &gBattleActor && damage > 0 && gBattleStats.range < 3 &&
        defender->unit.curHP > 0 && attacker->unit.curHP > 1 &&
        !(attacker->weaponAttributes & (IA_MAGIC | IA_MAGICDAMAGE)) &&
        CcHasBattleSkill(defender, CC_SKILL_COUNTER)) {
        attacker->unit.curHP -= CcCounterDamage(damage, attacker->unit.curHP);
        gBattleHitIterator->attributes |= CC_HIT_ATTR_COUNTER;
    }
}

int CcCounterDamage(int damage, int attackerHp)
{
    if (damage >= attackerHp)
        damage = attackerHp - 1;
    return damage > 0 ? damage : 0;
}

/* Lethal-hit survival: Alter Ego, Dragon Form, Never Stand Alone, Afterimage. */
static bool CcSurvivesDeath(struct BattleUnit *unit)
{
    struct CcBatch2State *state = CcState(&unit->unit);
    int set;

    if (CcHasBattleSkill(unit, CC_SKILL_ALTER_EGO) && !(state->flags & CC_B2_EGO_USED)) {
        set = CC_B2_EGO_USED | CC_B2_REVIVE;
    } else if (CcHasBattleSkill(unit, CC_SKILL_DRAGON_FORM) && CcInSpecialShape(&unit->unit) &&
               !(state->flags & CC_B2_UNSHIFT)) {
        /* Slain in dragon form: revert to the original class instead. */
        set = CC_B2_REVIVE | CC_B2_UNSHIFT;
    } else if (CcHasBattleSkill(unit, CC_SKILL_NEVER_STAND_ALONE) && CcCompanionAlive(&unit->unit)) {
        return true;
    } else if (CcHasBattleSkill(unit, CC_SKILL_AFTERIMAGE) && (state->flags & CC_B2_AFTERIMAGE)) {
        set = CC_B2_RETURN;
    } else {
        return false;
    }

    if (!CcIsSimulation())
        state->flags |= set;
    return true;
}

static void CcReturnToOrigin(struct Unit *unit)
{
    struct CcBatch2State *state = CcState(unit);
    struct Unit *other;

    state->flags &= ~(CC_B2_AFTERIMAGE | CC_B2_RETURN);
    for (int id = 1; id < 0xC0; ++id) {
        other = GetUnit(id);
        if (UNIT_IS_VALID(other) && other != unit &&
            !(other->state & (US_HIDDEN | US_DEAD | US_RESCUED)) &&
            other->xPos == state->xOrigin && other->yPos == state->yOrigin)
            return;
    }
    unit->xPos = state->xOrigin;
    unit->yPos = state->yOrigin;
}

static bool CcIsFullAction(int action)
{
    switch (action) {
    case UNIT_ACTION_WAIT:
    case 0x13:
    case UNIT_ACTION_TRADED:
    case UNIT_ACTION_TRADED_SUPPLY:
    case UNIT_ACTION_TRADED_1D:
    case UNIT_ACTION_TRAPPED:
    case UNIT_ACTION_FORCE_WAIT:
        return false;
    }
    return action != 0;
}

/*
 * Song events 0x09D21964 (War Ballad) and 0x09C60BEC (Crescendo). Each attack
 * charges the unit's seventh support byte; from the third on, a song weapon
 * grants a one-turn status (to adjacent allies for War Ballad, to the singer
 * for Crescendo), refreshes the singer and discharges. Flags 0x128 / 0x129
 * mark a full charge.
 */
static void CcPlayMapEffectAtTile(int tx, int ty, u8 effectIndex);

static bool CcTrySong(struct Unit *unit, bool ballad)
{
    u16 flag = ballad ? 0x128 : 0x129;
    int status;

    if (unit->supports[6] < 0xFF)
        unit->supports[6]++;
    if (unit->supports[6] >= 2)
        SetFlag(flag);
    if (unit->supports[6] < 3)
        return false;

    switch (GetItemIndex(unit->items[0])) {
    case 0xEA: status = ballad ? UNIT_STATUS_ATTACK : 0; break;
    case 0xE9: status = ballad ? UNIT_STATUS_AVOID : 0; break;
    case 0xEB: status = ballad ? UNIT_STATUS_DEFENSE : 0; break;
    case 0x98: status = ballad ? 0 : UNIT_STATUS_ATTACK; break;
    case 0x99: status = ballad ? 0 : UNIT_STATUS_AVOID; break;
    case 0x71: status = ballad ? 0 : UNIT_STATUS_DEFENSE; break;
    default: status = 0; break;
    }
    if (!status)
        return false;

    for (int id = 1; id < 0xC0; ++id) {
        struct Unit *ally = GetUnit(id);

        if (!UNIT_IS_VALID(ally) || (ally->state & (US_DEAD | US_UNAVAILABLE)))
            continue;
        if (ballad ? (UNIT_FACTION(ally) != UNIT_FACTION(unit) ||
                      RECT_DISTANCE(unit->xPos, unit->yPos, ally->xPos, ally->yPos) != 1)
                   : ally != unit)
            continue;
        ally->statusIndex = status;
        ally->statusDuration = 1;
    }

    /* The War Ballad event (0x09D21964) shows icon 0x0C; Crescendo's has none. */
    if (ballad)
        CcPlayMapEffectAtTile(unit->xPos, unit->yPos, 0x0C);

    unit->supports[6] = 0;
    ClearFlag(flag);
    return true;
}

bool CcApplyPostAction(struct Unit *unit)
{
    struct CcBatch2State *state;
    int action = gActionData.unitActionType;
    bool granted = false;

    if (!UNIT_IS_VALID(unit) || unit->curHP <= 0)
        return false;

    state = CcState(unit);

    /* Afterimage: acting returns the unit to where it started and refreshes it. */
    if ((state->flags & CC_B2_AFTERIMAGE) &&
        (action == UNIT_ACTION_COMBAT || action == UNIT_ACTION_STAFF ||
         action == UNIT_ACTION_DANCE || action == UNIT_ACTION_STEAL ||
         action == UNIT_ACTION_USE_ITEM)) {
        CcReturnToOrigin(unit);
        RefreshEntityBmMaps();
        RenderBmMap();
        granted = true;
    }

    if (state->flags & CC_B2_EXTRA) {
        state->flags &= ~CC_B2_EXTRA;
        granted = true;
    }

    /* 0x08B4FE00 / 0x08B4FE84: Blade Dance after a dance, Powerstaff after a
     * staff (also built into characters 0x20 and 0x26), Fast Talker after an
     * action. The ROM only excludes action 0x13 for Fast Talker; waiting and
     * trading are excluded here so that "Wait" still ends the turn. Rock On
     * refreshes only through its event, in CcStartPrfPostCombat. */
    if (!granted && state->extraTurn != CC_TURN_STAMP &&
        ((action == UNIT_ACTION_DANCE && CcSkillTester(unit, CC_SKILL_BLADE_DANCE)) ||
         (action == UNIT_ACTION_STAFF && (CcSkillTester(unit, CC_SKILL_POWERSTAFF) ||
              (unit->pCharacterData && (unit->pCharacterData->number == 0x20 ||
                                        unit->pCharacterData->number == 0x26)))) ||
         (CcIsFullAction(action) && CcSkillTester(unit, CC_SKILL_FAST_TALKER)))) {
        state->extraTurn = CC_TURN_STAMP;
        granted = true;
    }

    /* US_HAS_MOVED: this is the end of a Canto move, already counted. */
    if (action == UNIT_ACTION_COMBAT && !(unit->state & US_HAS_MOVED)) {
        if (CcSkillTester(unit, CC_SKILL_WAR_BALLAD))
            granted |= CcTrySong(unit, true);
        else if (CcSkillTester(unit, CC_SKILL_CRESCENDO))
            granted |= CcTrySong(unit, false);
    }

    CcStartPrfPostCombat(unit);

    if (granted)
        unit->state &= ~(US_UNSELECTABLE | US_HAS_MOVED | US_HAS_MOVED_AI);
    return granted;
}

/* 0x08B4F3AC: besides CA_DANCE classes, only skill 0x2E grants Dance. The
 * command then refreshes one adjacent ally, as in vanilla. */
bool CcUnitCanRefreshBySkill(struct Unit *unit)
{
    return CcSkillTester(unit, CC_SKILL_DANCE);
}

/* 0xAF Banger Advice: the refreshed ally gains +2 Str/Mag/Def this turn. */
void CcApplyRefreshSkills(struct Unit *actor, struct Unit *target)
{
    if (UNIT_IS_VALID(actor) && UNIT_IS_VALID(target) &&
        CcSkillTester(actor, CC_SKILL_BANGER_ADVICE))
        CcState(target)->buffTurn = CC_TURN_STAMP;
}

/*
 * Landboat / class-transform Ride & Exit (hooks 0x08CD9060, 0x08CD9128,
 * 0x08CD91A0, 0x08CD920C) reading the 12-byte table at 0x09C33554.
 */
static const u8 *CcFindTransformEntry(const struct Unit *unit, bool toMounted)
{
    const u8 *entry = GBA_GET(const u8 *, 0x09C33554u);

    if (!unit || !unit->pClassData || !entry)
        return NULL;

    for (; entry[0] || entry[1] || entry[2] || entry[3]; entry += 12) {
        u8 pid = entry[0];
        u8 matchClassId = entry[toMounted ? 1 : 2];
        u8 chapterId = entry[3];
        u16 flagId = (u16)(entry[4] | (entry[5] << 8));

        if (pid != 0 && (!unit->pCharacterData || unit->pCharacterData->number != pid))
            continue;
        if (matchClassId != unit->pClassData->number)
            continue;
        if (chapterId != 0xFF && (u8)gPlaySt.chapterIndex != chapterId)
            continue;
        if (flagId != 0 && !CheckFlag(flagId))
            continue;

        return entry;
    }
    return NULL;
}

bool CcCanRideLandboat(const struct Unit *unit)
{
    if (!unit || (unit->state & US_IN_BALLISTA))
        return false;
    return CcFindTransformEntry(unit, true) != NULL;
}

bool CcCanExitLandboat(const struct Unit *unit)
{
    if (!unit)
        return false;
    return CcFindTransformEntry(unit, false) != NULL;
}

bool CcOnRideLandboat(struct Unit *unit)
{
    const u8 *entry = CcFindTransformEntry(unit, true);

    if (!entry)
        return false;
    if (!CcTransformUnit(unit, true))
        return false;
    if (!gPlaySt.config.disableSoundEffects) {
        u16 sfx = (u16)(entry[8] | (entry[9] << 8));
        if (sfx)
            PlaySoundEffect(sfx);
    }
    return true;
}

bool CcOnExitLandboat(struct Unit *unit)
{
    const u8 *entry = CcFindTransformEntry(unit, false);

    if (!entry)
        return false;
    /* The ROM has no damage hook for Drop Attack; the bonus follows the skill
     * text. Test it before leaving the class that carries it. */
    if (CcSkillTester(unit, CC_SKILL_DROP_ATTACK)) {
        CcState(unit)->drop = gActionData.moveCount;
        CcState(unit)->dropTurn = CC_TURN_STAMP;
    }
    if (!CcTransformUnit(unit, false))
        return false;
    if (!gPlaySt.config.disableSoundEffects) {
        u16 sfx = (u16)(entry[8] | (entry[9] << 8));
        if (sfx)
            PlaySoundEffect(sfx);
    }
    return true;
}

static void CcResetBatch2State(void)
{
    CpuFill16(0, sCcB2, sizeof(sCcB2));
    CpuFill16(0, sCcHalves, sizeof(sCcHalves));
    sCcB2LastStamp = 0;
}

static bool CcIsSummonedUnit(const struct Unit *unit)
{
    for (int i = 0; i < 3; i++) {
        if (unit->pCharacterData->number == gSummonConfig[i][1])
            return true;
    }
    return false;
}

/* The Mutate event 0x09C05F2C loads each skill it can teach into slot 1; only
 * those are forgotten, so other learned skills survive. */
static void CcForgetMutations(u8 *slots)
{
    const u8 *cmd = GBA_GET(const u8 *, 0x09C05F2Cu);
    int size;

    for (; (size = (cmd[0] >> 4) * 2) != 0 && cmd[1] != 0x01; cmd += size) {
        if (cmd[1] != 0x05 || cmd[2] != 0x01) /* SVAL slot 1 */
            continue;
        for (int i = 0; i < 4; i++) {
            if (slots[i] == cmd[4])
                slots[i] = CC_SKILL_NONE;
        }
    }
}

void CcOnChapterEnd(void)
{
    int i;

    for (i = 1; i < 0x40; i++) {
        struct Unit *unit = GetUnit(i);

        if (!UNIT_IS_VALID(unit))
            continue;

        /* Shapes do not carry over between chapters. */
        if (CcInSpecialShape(unit))
            CcTransformUnit(unit, false);

        /* Logs and other Summon-command units do not persist. */
        if (CcIsSummonedUnit(unit)) {
            ClearUnit(unit);
            continue;
        }

        /* 0xCD Undying: back for the next chapter. Neither the ROM's code nor
         * its events revive; this follows the skill text. */
        if (CcSkillTester(unit, CC_SKILL_UNDYING))
            unit->state &= ~US_DEAD;

        /* 0x26 Mutate: learned skills reset between chapters. */
        if (CcSkillTester(unit, CC_SKILL_MUTATE) &&
            unit->pCharacterData->number < CC_BWL_MAX_CHAR_ID)
            CcForgetMutations(sCcLearnedSkills[unit->pCharacterData->number]);
    }

    CcResetBatch2State();
}

static bool CcMoveTileFree(struct Unit *mover, int x, int y);

/* Puts a saved copy of a unit back on the map next to (x, y) at full HP. */
static void CcRestoreUnit(const struct Unit *saved, struct Unit *slot, int x, int y)
{
    static const s8 offsets[4][2] = { {1, 0}, {-1, 0}, {0, 1}, {0, -1} };

    for (int i = 0; i < 4; i++) {
        int tx = x + offsets[i][0], ty = y + offsets[i][1];
        u8 index = saved->index;

        if (!CcMoveTileFree((struct Unit *)saved, tx, ty))
            continue;

        *slot = *saved;
        slot->index = index;
        slot->xPos = tx;
        slot->yPos = ty;
        slot->curHP = slot->maxHP;
        slot->rescue = 0;
        slot->state &= ~(US_DEAD | US_HIDDEN | US_UNSELECTABLE | US_RESCUED |
                         US_RESCUING | US_HAS_MOVED | US_HAS_MOVED_AI);
        RefreshEntityBmMaps();
        RenderBmMap();
        RefreshUnitSprites();
        return;
    }
}

/*
 * 0xDD Summon Self: the chapter roster at 0x088BBCAC loads two units with
 * Loquat's character id, the two halves. The ROM has no skill hook for it.
 */
static void CcUpdateSummonSelf(struct Unit *unit, int faction)
{
    for (int id = faction + 1; id < faction + 0x40; id++) {
        const struct Unit *other = GetUnit(id);

        if (UNIT_IS_VALID(other) && other != unit && !(other->state & US_DEAD) &&
            other->pCharacterData == unit->pCharacterData) {
            int k = sCcHalves[0].pCharacterData &&
                    sCcHalves[0].index != other->index;

            sCcHalves[k] = *other;
            return;
        }
    }

    for (int k = 0; k < 2; k++) {
        struct Unit *slot;

        if (sCcHalves[k].pCharacterData != unit->pCharacterData ||
            sCcHalves[k].index == unit->index)
            continue;
        slot = GetUnit((u8)sCcHalves[k].index);
        if (slot && (!slot->pCharacterData || (slot->state & US_DEAD)))
            CcRestoreUnit(&sCcHalves[k], slot, unit->xPos, unit->yPos);
        return;
    }
}

/* 0x08B4A860: Infantry March's 0-terminated infantry class list. */
#define CC_ADDR_INFANTRY_CLASSES 0x09C27CD4u

static bool CcIsInfantry(const struct Unit *unit)
{
    const u8 *list = GBA_GET(const u8 *, CC_ADDR_INFANTRY_CLASSES);

    for (; list && unit->pClassData && *list; list++) {
        if (*list == unit->pClassData->number)
            return true;
    }
    return false;
}

/* Batch 2 start-of-turn effects for one deployed unit of the acting faction. */
static void CcBatch2TurnStart(struct Unit *unit, int faction)
{
    struct CcBatch2State *state = CcState(unit);

    if (state->weaken)
        state->weaken--;
    state->flags &= ~CC_B2_AFTERIMAGE;

    /* 0x08B4AF0C (turn-start heal percentage): Adrenaline adds 100% with a foe
     * within 5 tiles, Imbue always adds 100%. */
    if (CcSkillTester(unit, CC_SKILL_IMBUE))
        unit->curHP = unit->maxHP;

    if (unit->curHP < unit->maxHP && CcSkillTester(unit, CC_SKILL_ADRENALINE)) {
        for (int id = 1; id < 0xC0; ++id) {
            const struct Unit *foe = GetUnit(id);

            if (UNIT_IS_VALID(foe) && !(foe->state & (US_DEAD | US_UNAVAILABLE)) &&
                !AreUnitsAllied(unit->index, foe->index) &&
                RECT_DISTANCE(unit->xPos, unit->yPos, foe->xPos, foe->yPos) <= 5) {
                unit->curHP = unit->maxHP;
                break;
            }
        }
    }

    if (CcSkillTester(unit, CC_SKILL_INFANTRY_MARCH)) {
        for (int id = faction + 1; id < faction + 0x40; id++) {
            const struct Unit *ally = GetUnit(id);

            if (UNIT_IS_VALID(ally) && ally != unit &&
                !(ally->state & (US_DEAD | US_UNAVAILABLE | US_RESCUED)) && CcIsInfantry(ally) &&
                RECT_DISTANCE(unit->xPos, unit->yPos, ally->xPos, ally->yPos) == 1) {
                /* 0x08B4A82C: infantry next to a holder, and a holder next to
                 * infantry. */
                CcState(ally)->marchTurn = CC_TURN_STAMP;
                state->marchTurn = CC_TURN_STAMP;
            }
        }
    }

    /* Never Stand Alone revivals are chapter events, run by the event engine. */
    if (unit->pCharacterData && CcSkillTester(unit, CC_SKILL_SUMMON_SELF))
        CcUpdateSummonSelf(unit, faction);
}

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

    /* 0x08B501B8 (entry 6): Quick Draw sets AS to 99 when initiating. Applied
     * before the skills that zero AS. */
    if (unit == &gBattleActor && opponent->unit.pClassData &&
        CcHasBattleSkill(unit, CC_SKILL_QUICK_DRAW))
        unit->battleSpeed = 99;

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

    }

    /* 0x08B512B0: Fengyan's adjacent, initiating attack. */
    if (duel && unit == &gBattleActor && faction == FACTION_BLUE &&
        gPlaySt.faction == FACTION_BLUE && gBattleStats.range == 1 &&
        CcHasBattleSkill(unit, CC_SKILL_FENGYAN)) {
        unit->battleAttack += unit->unit.lck;
        unit->battleDefense += unit->unit.lck;
    }

    CcApplyBattlePassives(unit, opponent, duel);
    CcApplyBatch2Stats(unit, opponent, duel);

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

    /* 0x08B503F8: Stun inflicts status 9 on the target. */
    if (gCcCombatArt == CC_ART_STUN && unit == &gBattleActor)
        gBattleTarget.statusOut = UNIT_STATUS_SICK;

    /* 0x08B507D8 / 0x08B51394: Quick Rain guarantees doubling at 70 hit vs 0 avoid. */
    if (gCcCombatArt == CC_ART_QUICK_RAIN) {
        if (unit == &gBattleActor) {
            unit->battleSpeed = 100;
            if (gBattleStats.config != BATTLE_CONFIG_BIT2)
                unit->battleHitRate = 70;
        } else if (gBattleStats.config != BATTLE_CONFIG_BIT2) {
            gBattleTarget.battleAvoidRate = 0;
        }
    }
}

/* 0xBA Decay: adjacent foes have weapon triangle disadvantage regardless of weapon used. */
void CcApplyWeaponTriangleSkills(struct BattleUnit *attacker, struct BattleUnit *defender)
{
    bool atkDecay, defDecay;

    if (!attacker || !defender)
        return;

    atkDecay = gBattleStats.range == 1 && CcHasBattleSkill(attacker, CC_SKILL_DECAY);
    defDecay = gBattleStats.range == 1 && CcHasBattleSkill(defender, CC_SKILL_DECAY);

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

    /* 0x08B5C840: Triangle Adept on either side doubles the triangle. */
    if (CcHasBattleSkill(attacker, CC_SKILL_TRIANGLE_ADEPT) ||
        CcHasBattleSkill(defender, CC_SKILL_TRIANGLE_ADEPT)) {
        attacker->wTriangleHitBonus *= 2;
        attacker->wTriangleDmgBonus *= 2;
        defender->wTriangleHitBonus *= 2;
        defender->wTriangleDmgBonus *= 2;
    }
}

/* 0x08B5B948: Dazzle or Dimensions Ahead, opponent cannot counterattack. */
void CcApplyCanCounterSkills(struct BattleUnit *attacker, struct BattleUnit *defender)
{
    if (!attacker || !defender)
        return;

    if (CcHasBattleSkill(attacker, CC_SKILL_DAZZLE) ||
        CcHasBattleSkill(attacker, CC_SKILL_DIMENSIONS_AHEAD)) {
        defender->weapon = 0; /* as for uncounterable weapons */
        defender->canCounter = FALSE;
    }
}

/* 0x25 Miracle: survive a lethal attack with 1 HP if HP was > 1 before the hit. */
void CcApplyMiracle(struct BattleUnit *defender, int prevHp)
{
    if (!defender)
        return;

    if (prevHp > 0 && defender->unit.curHP <= 0 &&
        ((prevHp > 1 && CcHasBattleSkill(defender, CC_SKILL_MIRACLE)) ||
         CcSurvivesDeath(defender))) {
        defender->unit.curHP = 1;
        gBattleStats.damage = prevHp - 1;
    }
}

/* 0x08B5B7A4 (table 0x08B5B89C): skill range modifiers, maximum capped at 15. */
void CcGetUnitRangeBonus(struct Unit *unit, int item, int *minRange, int *maxRange)
{
    int type;

    if (!unit || !item || !minRange || !maxRange)
        return;

    type = GetItemType(item);

    if (type == ITYPE_BOW) {
        /* 0x08B5B7E8: classes 0xAC and 0xDC. */
        if (CcSkillTester(unit, CC_SKILL_BOW_RANGE_PLUS8))
            *maxRange = *maxRange + 8 > 15 ? 15 : *maxRange + 8;
        if (CcSkillTester(unit, CC_SKILL_BOW_RANGE_PLUS1) && *maxRange < 15)
            *maxRange += 1;
        /* Bird of Prey sets the bow's minimum range to 1. */
        if (CcSkillTester(unit, CC_SKILL_BIRD_OF_PREY))
            *minRange = 1;
    }

    if (type == ITYPE_SWORD && CcSkillTester(unit, CC_SKILL_BLADE_BEAM))
        *maxRange = *maxRange + 3 > 15 ? 15 : *maxRange + 3;
}

int CcGetUnitItemMinRange(struct Unit *unit, int item)
{
    int minRange = GetItemMinRange(item);
    int maxRange = GetItemMaxRange(item);

    CcGetUnitRangeBonus(unit, item, &minRange, &maxRange);
    return minRange;
}

int CcGetUnitItemMaxRange(struct Unit *unit, int item)
{
    int minRange = GetItemMinRange(item);
    int maxRange = GetItemMaxRange(item);

    CcGetUnitRangeBonus(unit, item, &minRange, &maxRange);
    return maxRange;
}

void CcMapAddItemRange(struct Unit *unit, int x, int y, int item)
{
    MapAddInBoundedRange(x, y, CcGetUnitItemMinRange(unit, item),
        CcGetUnitItemMaxRange(unit, item));
}

/* 0x01 Acrobat. The result is consumed before the next call. */
const s8 *CcGetAcrobatMovCost(const s8 *cost)
{
    static EWRAM_DATA s8 sCost[TERRAIN_COUNT] = {0};
    int i;

    for (i = 0; i < TERRAIN_COUNT; i++)
        sCost[i] = cost[i] > 0 ? 1 : cost[i];

    return sCost;
}

/* 0xC0 Versatile: applies to the staff action in gBattleActor. */
void CcApplyStaffSelfHeal(int amount)
{
    struct Unit *unit = GetUnit(gActionData.subjectIndex);

    if (!unit || !CcHasBattleSkill(&gBattleActor, CC_SKILL_VERSATILE))
        return;

    AddUnitHp(unit, amount);
    gBattleActor.unit.curHP = GetUnitCurrentHp(unit);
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

    if (sCcB2[idx].marchTurn == CC_TURN_STAMP)
        bonus += 2;

    /* 0xF4 Afterimage costs 4 move while active. */
    if (sCcB2[idx].flags & CC_B2_AFTERIMAGE)
        bonus -= 4;

    /* 0x80 Landboat: +1 move bonus when active. */
    if (CcSkillTester(unit, CC_SKILL_LANDBOAT))
        bonus += 1;

    return bonus;
}

/* Start-of-turn skill processing: Renewal (0x31) restores 30% max HP. */
void CcOnTurnStart(int faction)
{
    int id;

    /* A cancelled player combat art must not reach the next phase. */
    CcResetAttackState();

    /* A restarted chapter or an earlier save must not keep later state. */
    if (CC_TURN_STAMP < sCcB2LastStamp)
        CcResetBatch2State();
    /* A half remembered in an earlier chapter must not respawn in this one. */
    else if ((CC_TURN_STAMP >> 8) != (sCcB2LastStamp >> 8))
        CpuFill16(0, sCcHalves, sizeof(sCcHalves));
    sCcB2LastStamp = CC_TURN_STAMP;

    for (id = faction + 1; id < faction + 0x40; id++) {
        struct Unit *unit = GetUnit(id);

        if (!UNIT_IS_VALID(unit) || (unit->state & (US_DEAD | US_UNAVAILABLE | US_RESCUED)))
            continue;

        CcBatch2TurnStart(unit, faction);

        if (unit->curHP > 0 && unit->curHP < unit->maxHP &&
            CcSkillTester(unit, CC_SKILL_RENEWAL)) {
            int heal = (unit->maxHP * 30) / 100;
            if (heal < 1)
                heal = 1;
            unit->curHP = (s8)((unit->curHP + heal > unit->maxHP)
                               ? unit->maxHP
                               : unit->curHP + heal);
        }
    }
}

/* Post-combat skill effects: Lead by Example (0x87), Devour (0x2F),
 * Galeforce (0x30), Lunge (0x53), and Breath of Life (0x8B). */
/* A third of current HP, never lethal. */
static void CcChipThird(struct Unit *unit)
{
    int hp = unit->curHP - unit->curHP / 3;

    unit->curHP = (s8)(hp > 0 ? hp : 1);
}

/* 0x08B4FAC8: Savage Blow chips the foe's side within 3 tiles of the foe
 * (the foe itself excluded). */
static void CcSavageBlow(const struct Unit *target)
{
    for (int id = 1; id < 0xC0; id++) {
        struct Unit *other = GetUnit(id);

        if (!UNIT_IS_VALID(other) || id == (u8)target->index || other->curHP <= 0 ||
            (other->state & (US_DEAD | US_NOT_DEPLOYED | US_RESCUED | US_BIT16)) ||
            UNIT_FACTION(other) != UNIT_FACTION(target) ||
            RECT_DISTANCE(target->xPos, target->yPos, other->xPos, other->yPos) > 3)
            continue;

        CcChipThird(other);
    }
}

void CcApplyPostCombatSkills(struct Unit *actor, struct Unit *target)
{
    bool killed;
    u8 idx;

    if (!UNIT_IS_VALID(actor) || !UNIT_IS_VALID(target)) {
        CcResetAttackState();
        return;
    }

    idx = (u8)actor->index;
    killed = (actor->curHP > 0 && target->curHP == 0 &&
              !AreUnitsAllied(actor->index, target->index));

    /* Full heal for a unit that fell back to another form this combat. */
    for (int i = 0; i < 2; i++) {
        struct Unit *unit = i ? target : actor;
        struct CcBatch2State *state = CcState(unit);

        if (state->flags & CC_B2_REVIVE) {
            state->flags &= ~CC_B2_REVIVE;
            unit->curHP = unit->maxHP;
        }
        if (state->flags & CC_B2_UNSHIFT) {
            state->flags &= ~CC_B2_UNSHIFT;
            CcToggleShape(unit);
        }
    }
    /* The actor returns in CcApplyPostAction. */
    if (CcState(target)->flags & CC_B2_RETURN) {
        CcReturnToOrigin(target);
        RefreshEntityBmMaps();
    }

    /* 0x87 Lead by Example */
    CcApplyLeadByExample(actor, target);

    if (gActionData.unitActionType == UNIT_ACTION_COMBAT && actor->curHP > 0) {
        if (CcSkillTester(actor, CC_SKILL_SAVAGE_BLOW))
            CcSavageBlow(target);

        /* 0x08B4F900: Poison Strike takes a third of the foe's current HP. */
        if (target->curHP > 0 && CcSkillTester(actor, CC_SKILL_POISON_STRIKE))
            CcChipThird(target);
    }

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

    /* 0x30 Galeforce: second action upon defeating an enemy (once per turn).
     * The ROM's 0xFC weapon takes its own event instead (0x08B4FC70). */
    if (killed && gPlaySt.faction == FACTION_BLUE &&
        GetItemIndex(actor->items[0]) != 0xFC &&
        UNIT_FACTION(actor) == FACTION_BLUE &&
        sCcGaleforceTurn[idx] != CC_TURN_STAMP &&
        CcSkillTester(actor, CC_SKILL_GALEFORCE)) {
        CcState(actor)->flags |= CC_B2_EXTRA;
        sCcGaleforceTurn[idx] = CC_TURN_STAMP;
        /* 0x08B4FCB0 runs event 0x09E5E318, which only shows icon 3 when the
         * active unit is character 10 (CHECK_ACTIVEID). */
        if (UNIT_CHAR_ID(actor) == 10)
            CcPlayMapEffectAtTile(actor->xPos, actor->yPos, 3);
    }

    /* 0xBD Bird of Prey: dealing effective damage grants a second action (once
     * per turn, shared with Galeforce). */
    if (gActionData.unitActionType == UNIT_ACTION_COMBAT && actor->curHP > 0 &&
        gPlaySt.faction == FACTION_BLUE && UNIT_FACTION(actor) == FACTION_BLUE &&
        sCcGaleforceTurn[idx] != CC_TURN_STAMP && gBattleActor.nonZeroDamage &&
        IsItemEffectiveAgainst(gBattleActor.weaponBefore, &gBattleTarget.unit) &&
        CcSkillTester(actor, CC_SKILL_BIRD_OF_PREY)) {
        CcState(actor)->flags |= CC_B2_EXTRA;
        sCcGaleforceTurn[idx] = CC_TURN_STAMP;
    }

    /* 0x08B5BD8C: the Lunge command moves the attacker onto the target's tile and
     * the target onto the attacker's, unless the target is flagged immovable. */
    if (gCcCombatArt == CC_ART_LUNGE && actor->curHP > 0 &&
        (target->ai_config & 0xFF00) != 0x2000) {
        s8 ax = actor->xPos, ay = actor->yPos;
        actor->xPos = target->xPos;
        actor->yPos = target->yPos;
        target->xPos = ax;
        target->yPos = ay;
        gActionData.xMove = actor->xPos;
        gActionData.yMove = actor->yPos;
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

    CcResetAttackState();
}

/* 0x08B4AEC4: Paragon adds 5 to an experience gain (capped at 100). */
int CcApplyParagon(struct Unit *unit, int exp)
{
    if (exp > 0 && CcSkillTester(unit, CC_SKILL_PARAGON))
        exp = exp > 95 ? 100 : exp + 5;
    return exp;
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

    if (refreshed) {
        actor->state |= US_CC_LEAD_BY_EXAMPLE_USED;
        CcPlayMapEffectAtTile(actor->xPos, actor->yPos, 0x0C);
    }
}

bool CcUnitHasCantoPlus(struct Unit *unit)
{
    if (!unit)
        return false;

    /* Dragon Form trades Canto+ away. */
    if (CcInClass(unit, CC_CLASS_DRAGON_FORM) && CcSkillTester(unit, CC_SKILL_DRAGON_FORM))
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

/* 0x08B4FCE8: Philomath with a Wind tome may move again with full movement
 * after waiting, fighting or using a staff. */
bool CcPhilomathWindCanto(struct Unit *unit)
{
    u16 item;

    if (!unit || unit->curHP <= 0 || gActionData.unitActionType >= 4 ||
        !CcSkillTester(unit, CC_SKILL_PHILOMATH))
        return false;

    /* The ROM reads the battle actor's equipped slot. */
    item = gBattleActor.unit.index == unit->index ? gBattleActor.unit.items[0]
                                                  : unit->items[0];
    switch (GetItemIndex(item)) {
    case 0x3C: case 0x8A: case 0xC0: case 0xC1: case 0xC2: case 0xC3:
        return true;
    }
    return false;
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

    /* 0x08B4EA14: the only unit test is 0x08B4DA80, the immovable AI flag
     * (also read by Lunge). There is no Con limit and any faction qualifies. */
    if (target->ai_config & 0x2000)
        return false;

    dx = target->xPos - shover->xPos;
    dy = target->yPos - shover->yPos;

    /* Must be orthogonally adjacent. */
    if ((dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy) != 1)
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

    /* 0x08B4DFE8 tests only the moved state. */
    if (gActiveUnit->state & US_HAS_MOVED)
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

    ClearBg0Bg1();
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
        ClearBg0Bg1();                                                                          \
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

static void CcAsmc_CastAoe(struct EventEngineProc *proc);
static u16 CcRead16(const u8 *p);
static u32 CcRead32(const u8 *p);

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

/* Conditional class transform table at 0x09C33554 (12-byte entries). */
static bool CcTransformUnit(struct Unit *unit, bool revert)
{
    const u8 *entry = GBA_GET(const u8 *, 0x09C33554u);

    if (!unit || !unit->pClassData || !entry)
        return false;

    for (; entry[0] || entry[1] || entry[2] || entry[3]; entry += 12) {
        u8 pid = entry[0];
        u8 newClassId = entry[revert ? 2 : 1];
        u8 oldClassId = entry[revert ? 1 : 2];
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
        return newClass != NULL;
    }
    return false;
}

static void CcTransformClass(struct EventEngineProc *proc, bool revert)
{
    CcTransformUnit(CcEventGetUnit(proc), revert);
}

/* 0x08CD93B1: apply a table transform; 0x08CD92D5: undo it. */
static void CcAsmc_ConditionalClassChange(struct EventEngineProc *proc)
{
    CcTransformClass(proc, false);
}

static void CcAsmc_RevertClassChange(struct EventEngineProc *proc)
{
    CcTransformClass(proc, true);
}

/* 0x08E51139 (veneer to 0x08E5195C): refill, called by the shared chapter
 * opening event 0x09B33F38. mode 0 refills the Auto-Repair weapons (every
 * non-item once flag 0xAA is set); otherwise mode is the item id to refill. */
static void CcRefillItem(u16 *slot, int mode)
{
    int idx = GetItemIndex(*slot);
    bool refill;

    if (mode != 0)
        refill = idx == mode;
    else if (CheckFlag(CC_FLAG_REPAIR_ALL))
        refill = GetItemType(*slot) != ITYPE_ITEM;
    else
        refill = CcIsAutoRepairItem(idx);

    if (refill)
        *slot = (u16)MakeNewItem(idx);
}

static void CcAsmc_RechargeItems(struct EventEngineProc *proc)
{
    int mode = (u8)gEventSlots[1];
    u16 *convoy = GetConvoyItemArray();
    int id, i;

    (void)proc;

    for (id = 1; id < 0x3E; id++) {
        struct Unit *unit = GetUnit(id);
        if (!UNIT_IS_VALID(unit))
            continue;
        for (i = 0; i < UNIT_ITEM_COUNT && unit->items[i]; i++)
            CcRefillItem(&unit->items[i], mode);
    }

    for (i = 0; convoy && i < CONVOY_ITEM_COUNT && convoy[i]; i++)
        CcRefillItem(&convoy[i], mode);
}

/* 0x080FBEB9: position of the action target in slot C, or -1 if it is gone. */
static void CcAsmc_GetTargetPosition(struct EventEngineProc *proc)
{
    struct Unit *unit = GetUnit(gActionData.targetIndex);

    (void)proc;
    if (unit && unit->pCharacterData && !(unit->state & (US_HIDDEN | US_DEAD | US_BIT16)))
        gEventSlots[0xC] = ((u32)(u8)unit->yPos << 16) | (u8)unit->xPos;
    else
        gEventSlots[0xC] = (u32)-1;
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

_Bool CcIsChoiceMenuDef(const struct MenuDef *def)
{
    return def == &sCcChoiceMenuDef;
}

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

/*
 * 0x08B89481: Play a map AP sprite effect from table 0x08B8AC5C (cmd[3] = index).
 * The proc (0x08B895BC) is the vanilla MuFogBump: an eight frame zoom from 2x
 * (0x08078B09), then the plain sprite until frame 40 (0x08B8956D). It loads no
 * palette; the sprite uses OBJ palette 1.
 */
struct CcMapEffectProc {
    PROC_HEADER;
    struct APHandle *ap;
    s16 x;
    s16 y;
    s16 timer;
};

/* 0x08B89559 */
static void CcMapEffect_Init(struct CcMapEffectProc *proc)
{
    proc->timer = 0;
    SetObjAffineAuto(0, 0, 0x200, 0x200);
}

static void CcMapEffect_ScaleLoop(struct CcMapEffectProc *proc)
{
    int scale;

    if (proc->timer++ >= 8)
        Proc_Break(proc);

    scale = Interpolate(INTERPOLATE_RCUBIC, 0x200, 0x100, proc->timer, 8);
    SetObjAffineAuto(0, 0, scale, scale);
    AP_Update(proc->ap, proc->x - 8, (proc->y - 8) | OAM0_AFFINE_ENABLE | OAM0_DOUBLESIZE);
}

static void CcMapEffect_EndLoop(struct CcMapEffectProc *proc)
{
    bool done = proc->timer++ >= 40;

    AP_Update(proc->ap, proc->x, proc->y | OAM0_AFFINE_ENABLE);
    if (done) {
        AP_Delete(proc->ap);
        Proc_Break(proc);
    }
}

static struct ProcCmd CONST_DATA sProcScr_CcMapEffect[] = {
    PROC_CALL(CcMapEffect_Init),
    PROC_REPEAT(CcMapEffect_ScaleLoop),
    PROC_REPEAT(CcMapEffect_EndLoop),
    PROC_END,
};

static void CcPlayMapEffectAtTile(int tx, int ty, u8 effectIndex)
{
    const u8 *table = GBA_GET(const u8 *, 0x08B8AC5Cu);
    const u8 *entry;
    u32 gfxAddr, apAddr;
    const void *gfx;
    const void *apData;
    struct APHandle *ap;
    struct CcMapEffectProc *effect;
    u16 sfxId;

    if (!table)
        return;

    entry = table + ((u32)effectIndex << 4);
    gfxAddr = *(const u32 *)(entry + 0x00);
    apAddr = *(const u32 *)(entry + 0x04);
    gfx = gfxAddr ? GBA_GET(const void *, gfxAddr) : NULL;
    apData = apAddr ? GBA_GET(const void *, apAddr) : NULL;

    if (gfx && apData) {
        Decompress(gfx, OBJ_CHR_ADDR(0x180));
        ap = AP_Create(apData, 2);
        if (ap) {
            ap->tileBase = 0x1180;
            AP_SwitchAnimation(ap, 0);
            effect = Proc_Start(sProcScr_CcMapEffect, PROC_TREE_3);
            if (effect) {
                effect->x = (tx << 4) - gBmSt.camera.x + 8;
                effect->y = (ty << 4) - gBmSt.camera.y - 4;
                effect->ap = ap;
#ifdef FE8_TEST_HARNESS
                char line[32];

                snprintf(line, sizeof(line), "map effect %d", effectIndex);
                Harness_Popup(line, NULL, 0);
#endif
            } else {
                AP_Delete(ap);
            }
        }
    }

    if (!gPlaySt.config.disableSoundEffects) {
        sfxId = *(const u16 *)(entry + 0x0C);
        if (sfxId)
            PlaySoundEffect(sfxId);
    }
}

static void CcAsmc_PlayMapEffect(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    u8 mode = cmd[0] & 0x0F;
    int tx = 0, ty = 0;

    if (mode == 0x0B) {
        tx = (s16)(gEventSlots[0x0B] & 0xFFFF);
        ty = (s16)((gEventSlots[0x0B] >> 16) & 0xFFFF);
    } else {
        struct Unit *unit = NULL;
        if (mode == 0x0F)
            unit = gActiveUnit;
        else if (mode == 0x01)
            unit = GetUnitStructFromEventParameter(-1);
        else
            unit = GetUnitStructFromEventParameter(cmd[2]);
        if (!unit)
            return;
        tx = unit->xPos;
        ty = unit->yPos;
    }

    CcPlayMapEffectAtTile(tx, ty, cmd[3]);
}

/* 0x080F873D: promote the active unit. The class change consumes the item in
 * slot 0, so that item is parked in gEventSlots[3] until it finishes. */
static void CcAsmc_StartPromotion(struct EventEngineProc *proc)
{
    if (!gActiveUnit)
        return;

    gEventSlots[3] = gActiveUnit->items[0];
    gActionData.unitActionType = UNIT_ACTION_WAIT;
    gActionData.itemSlotIndex = 0;
    StartBmPromotion(proc);
    EndAllMus();
}

/* 0x080F8785: give back the slot 0 item parked by CcAsmc_StartPromotion. */
static void CcAsmc_RestorePromotionItem(struct EventEngineProc *proc)
{
    (void)proc;
    if (gActiveUnit)
        gActiveUnit->items[0] = gEventSlots[3];
}

/* ============================================================================
 * Event ASMCs, batch 1 (CC5-03). Parameters come from the event slots:
 * s1 = gEventSlots[1], sB = gEventSlots[0xB] (packed x/y), sC = result.
 * ============================================================================ */

extern void BeginUnitPoisonDamageAnim(struct Unit *unit, int damage);
extern void BeginUnitHealAnim(struct Unit *unit, int hp);
extern void KillUnitOnArenaDeathMaybe(struct Unit *unit);
extern int sub_80321C8(void);
extern void StartTacticianNameSelect(ProcPtr parent);
extern void StartStatusHealEffect(struct Unit *unit, ProcPtr proc);

static struct Unit *CcSlotUnit(int slot)
{
    return GetUnitStructFromEventParameter((s16)gEventSlots[slot]);
}

/* Unit selector of the two-parameter ASMCs that have no "active unit" case. */
static struct Unit *CcEventGetUnitByParam(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    u8 flags = cmd[0] & 0x0F;

    if (flags == 0x01)
        return GetUnitStructFromEventParameter(-1);
    if (flags == 0x0B)
        return GetUnitStructFromEventParameter(-2);
    return GetUnitStructFromEventParameter(cmd[2]);
}

/* 0x080134D5: vanilla ArchiveCurrentPalettes. */
static void CcAsmc_ArchivePalettes(struct EventEngineProc *proc)
{
    (void)proc;
    ArchiveCurrentPalettes();
}

/* 0x080160D1: vanilla, restart the current map music. */
static void CcAsmc_StartMapBgm(struct EventEngineProc *proc)
{
    (void)proc;
    StartBgm(GetCurrentMapMusicIndex(), NULL);
}

/* 0x08048281: vanilla StartTacticianNameSelect. */
static void CcAsmc_TacticianNameSelect(struct EventEngineProc *proc)
{
    StartTacticianNameSelect(proc);
}

/* 0x080790A5: vanilla EndAllMus. */
static void CcAsmc_EndAllMus(struct EventEngineProc *proc)
{
    (void)proc;
    EndAllMus();
}

/* Proc script 0x080F8AE0: wait for the map animation, then commit its result. */
struct CcMapAnimWaitProc {
    PROC_HEADER;
    const struct ProcCmd *anim;
};

static void CcMapAnimWait_Loop(struct CcMapAnimWaitProc *proc)
{
    struct Unit *unit;

    if (Proc_Find(proc->anim))
        return;

    EndAllMus();
    unit = GetUnit((u8)gBattleActor.unit.index);
    UpdateUnitFromBattle(unit, &gBattleActor);
    KillUnitOnArenaDeathMaybe(unit);
    sub_80321C8();
    Proc_Break(proc);
}

static struct ProcCmd CONST_DATA sProcScr_CcMapAnimWait[] = {
    PROC_REPEAT(CcMapAnimWait_Loop),
    PROC_END,
};

static void CcWaitMapAnim(struct EventEngineProc *parent, const struct ProcCmd *anim)
{
    struct CcMapAnimWaitProc *proc = Proc_StartBlocking(sProcScr_CcMapAnimWait, parent);
    proc->anim = anim;
}

/* 0x080F8901: heal unit s1 by s6 with the map animation. */
static void CcAsmc_HealAnim(struct EventEngineProc *proc)
{
    struct Unit *unit = CcSlotUnit(1);

    if (!unit || (u8)unit->curHP >= (u8)unit->maxHP)
        return;

    HideUnitSprite(unit);
    BeginUnitHealAnim(unit, gEventSlots[6]);
    CcWaitMapAnim(proc, ProcScr_MapAnimEventBattle);
}

/* 0x080F8961 / 0x080F89D1: damage unit s1 by s6 (0xFF = leave 1 HP). */
static void CcDamageAnim(struct EventEngineProc *proc, bool crit)
{
    struct Unit *unit = CcSlotUnit(1);
    int damage;

    if (!unit)
        return;

    HideUnitSprite(unit);
    gActionData.trapType = 10;
    damage = gEventSlots[6];
    if (damage == 0xFF) {
        if (!unit->curHP)
            return;
        damage = (u8)unit->curHP - 1;
    }

    if (crit) {
        BeginUnitCritDamageAnim(unit, damage);
        CcWaitMapAnim(proc, ProcScr_MapAnimCritAtk);
    } else {
        BeginUnitPoisonDamageAnim(unit, damage);
        CcWaitMapAnim(proc, ProcScr_MapAnimPoisonDmg);
    }
}

static void CcAsmc_PoisonDamageAnim(struct EventEngineProc *proc)
{
    CcDamageAnim(proc, false);
}

static void CcAsmc_CritDamageAnim(struct EventEngineProc *proc)
{
    CcDamageAnim(proc, true);
}

/* 0x080F8A41: cure unit s1's status with the restore animation. */
static void CcAsmc_CureStatus(struct EventEngineProc *proc)
{
    struct Unit *unit = CcSlotUnit(1);

    if (!unit)
        return;

    StartStatusHealEffect(unit, proc);
    unit->statusIndex = 0;
    unit->statusDuration = 0;
}

/* 0x080F8D81 (proc 0x080F9464): map effect s1 (frame table 0x080F93BC) at sB,
 * or on every marked movement-map tile when s2 == -1.
 * The ROM's floating damage number only shows during battle and is omitted. */
#define CC_ADDR_MAP_FX_TABLE 0x080F93BCu
#define CC_MAP_FX_DELAY      0x1C

struct CcMapFxProc {
    PROC_HEADER;
    u32 start;
    int fx;
};

static const u8 *CcMapFxFrames(int fx)
{
    u32 addr;

    if (fx < 0 || fx > 0x1F)
        return NULL;
    addr = *GBA_GET(const u32 *, CC_ADDR_MAP_FX_TABLE + 8 * fx);
    if (addr < 0x08000000u || addr >= 0x0A000000u)
        return NULL;
    return GBA_GET(const u8 *, addr);
}

static void CcMapFxPut(int x, int y)
{
    PutSpriteExt(4, (x * 16 - 0x18 - gBmSt.camera.x) & 0x1FF,
        ((y * 16 - 0x18 - gBmSt.camera.y) & 0xFF) | 0x400, gObject_64x64, 0xA198);
}

static void CcMapFx_Init(struct CcMapFxProc *proc)
{
    proc->start = 0;
    EnsureCameraOntoPosition(NULL, (u8)gEventSlots[0xB], (u8)(gEventSlots[0xB] >> 16));
}

static void CcMapFx_Loop(struct CcMapFxProc *proc)
{
    int x = (u16)gEventSlots[0xB];
    int y = (u16)(gEventSlots[0xB] >> 16);
    const u8 *frame = CcMapFxFrames(proc->fx);
    int elapsed, end = 0, count = 0;

    if (!frame) {
        Proc_Break(proc);
        return;
    }
    if (IsCameraNotWatchingPosition(x, y))
        return;

    if (!proc->start)
        proc->start = GetGameClock();
    elapsed = GetGameClock() - proc->start;

    if (elapsed > CC_MAP_FX_DELAY) {
        const u8 *f;
        int total = 0;

        for (f = frame; CcRead16(f); f += 12)
            total += CcRead16(f);
        if (elapsed >= total)
            Proc_Break(proc);
    }

    for (;; frame += 12) {
        if (!CcRead16(frame))
            return;
        end += CcRead16(frame);
        if (elapsed <= end)
            break;
    }

    if (elapsed == end && CcRead16(frame + 2))
        PlaySoundEffect(CcRead16(frame + 2));

    ApplyPalette(GBA_GET(const u16 *, CcRead32(frame + 8)), 0x1A);
    Decompress(GBA_GET(const u8 *, CcRead32(frame + 4)), gGenericBuffer);
    Copy2dChr(gGenericBuffer, (void *)(VRAM + 0x13300), 8, 8);

    if (gEventSlots[2] != 0xFFFFFFFFu) {
        CcMapFxPut(x, y);
        return;
    }
    for (y = 0; y < gBmMapSize.y; y++) {
        for (x = 0; x < gBmMapSize.x; x++) {
            if (gBmMapMovement[y][x] == 0xFF)
                continue;
            if (++count >= 30)
                return;
            CcMapFxPut(x, y);
        }
    }
}

static void CcMapFx_End(struct CcMapFxProc *proc)
{
    (void)proc;
    RegisterFillTile(0, (void *)(VRAM + 0x13300), 0x1000);
    gEventSlots[2] = 0;
}

static struct ProcCmd CONST_DATA sProcScr_CcMapFx[] = {
    PROC_SLEEP(0),
    PROC_CALL(CcMapFx_Init),
    PROC_REPEAT(CcMapFx_Loop),
    PROC_CALL(CcMapFx_End),
    PROC_END,
};

static void CcAsmc_MapEffect(struct EventEngineProc *proc)
{
    struct CcMapFxProc *fx = Proc_StartBlocking(sProcScr_CcMapFx, proc);
    fx->fx = gEventSlots[1];
}

/* 0x080F9B8D: sC = support level of the unit with character cmd[3]. */
static struct Unit *CcFindSupporter(struct Unit *unit, int charId, int *index)
{
    int i;

    for (i = 0; i < 7; i++) {
        struct Unit *other = GetUnitSupporterUnit(unit, i);
        if (other && other->pCharacterData->number == charId) {
            *index = i;
            return other;
        }
    }
    return NULL;
}

static void CcAsmc_GetSupportLevel(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    struct Unit *unit = CcEventGetUnit(proc);
    int index;

    gEventSlots[0xC] = (unit && CcFindSupporter(unit, cmd[3], &index))
        ? GetUnitSupportLevel(unit, index) : 0;
}

/* 0x080F9C31: set the mutual support of unit and character cmd[3] to rank s2. */
static void CcAsmc_SetSupportLevel(struct EventEngineProc *proc)
{
    static const u8 sExp[4] = { 0, 0x51, 0xB1, 0xF1 };
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    struct Unit *unit = CcEventGetUnit(proc);
    u8 rank = (u8)gEventSlots[2];
    u8 value = sExp[rank < 3 ? rank : 3];
    struct Unit *other;
    int index;

    if (!unit)
        return;
    other = CcFindSupporter(unit, cmd[3], &index);
    if (!other)
        return;
    unit->supports[index] = value;
    if (CcFindSupporter(other, unit->pCharacterData->number, &index))
        other->supports[index] = value;
}

/* 0x080FA195: sC = character id of the unit rescued by unit s1. */
static void CcAsmc_GetRescuee(struct EventEngineProc *proc)
{
    struct Unit *unit = CcSlotUnit(1);
    struct Unit *other = NULL;

    (void)proc;
    if (unit && (unit->state & US_RESCUING) && unit->rescue)
        other = GetUnit((u8)unit->rescue);
    gEventSlots[0xC] = (other && other->pCharacterData) ? other->pCharacterData->number : 0;
}

/* 0x080FA245: shop for unit s1, item list s4, shop type s3. */
static void CcAsmc_StartShop(struct EventEngineProc *proc)
{
    struct Unit *unit = CcSlotUnit(1);

    if (unit)
        StartShopScreen(unit, gEventSlots[4] ? GBA_GET(const u16 *, gEventSlots[4]) : NULL,
            (u8)gEventSlots[3], proc);
}

/* 0x080FA2D5: give the blue unit s7 s8 level ups. */
static void CcAsmc_LevelUpUnit(struct EventEngineProc *proc)
{
    struct Unit *unit = CcSlotUnit(7);
    u32 count = gEventSlots[8];
    u8 level;

    (void)proc;
    if (!unit || (u8)unit->index >= 0x40 || (u8)unit->exp >= 100 || !count)
        return;

    level = unit->level;
    count += level;
    do {
        struct BattleUnit bu;

        memset(&bu, 0, sizeof(bu));
        InitBattleUnit(&bu, unit);
        bu.unit.exp += 100;
        CheckBattleUnitLevelUp(&bu);
        if ((u8)bu.unit.exp >= 100) {
            UpdateUnitFromBattle(unit, &bu);
            break;
        }
        UpdateUnitFromBattle(unit, &bu);
        if ((u8)++level >= count)
            unit->exp = 0;
    } while (level < count);

    UnitCheckStatCaps(unit);
}

/* 0x080FA419: remove the first copy of item cmd[3] from the unit. */
static void CcAsmc_RemoveItemOne(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    struct Unit *unit = CcEventGetUnitByParam(proc);
    u8 itemId = cmd[3];
    int read, write = 0;

    if (!unit)
        return;

    for (read = 0; read < UNIT_ITEM_COUNT; read++) {
        u16 item = unit->items[read];
        if (!(item & 0xFF))
            break;
        if ((item & 0xFF) == itemId)
            itemId = 0;
        else
            unit->items[write++] = item;
    }
    while (write < UNIT_ITEM_COUNT)
        unit->items[write++] = 0;
}

/* 0x080FA495: SetTalkNumber(slot cmd[2]). */
static void CcAsmc_SetTalkNumber(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;

    SetTalkNumber(gEventSlots[cmd[2] & 0x0F]);
}

/* 0x080FA4C5: sC = living deployed units matching class-independent filters:
 * s1 char, s2 class, s3 item, s4 faction (0 blue, 1 red, 2 green, 0xFF any). */
static void CcAsmc_CountUnitsDeployed(struct EventEngineProc *proc)
{
    u32 charId = gEventSlots[1];
    u32 classId = gEventSlots[2];
    u32 itemId = gEventSlots[3];
    u32 faction = gEventSlots[4];
    int id, i, count = 0;

    (void)proc;
    for (id = 1; id < 0xC0; id++) {
        struct Unit *unit = GetUnit(id);
        u8 index;

        if (!UNIT_IS_VALID(unit) || (unit->state & (US_DEAD | US_NOT_DEPLOYED)))
            continue;
        if (charId && unit->pCharacterData->number != charId)
            continue;
        if (classId && (!unit->pClassData || unit->pClassData->number != classId))
            continue;
        if (itemId) {
            for (i = 0; i < UNIT_ITEM_COUNT; i++) {
                if ((unit->items[i] & 0xFF) == itemId)
                    break;
            }
            if (i == UNIT_ITEM_COUNT)
                continue;
        }
        index = (u8)unit->index;
        if (faction != 0xFF) {
            if (faction == 1 ? index < 0x80
                : faction == 2 ? (index < 0x40 || index >= 0x80) : index >= 0x40)
                continue;
        }
        count++;
    }
    gEventSlots[0xC] = count;
}

/* 0x080FAA09: sC = whether map change cmd[2] has been applied. */
static void CcAsmc_IsMapChangeApplied(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    struct Trap *trap;

    gEventSlots[0xC] = 0;
    for (trap = GetTrap(0); trap->type != TRAP_NONE; trap++) {
        if (trap->type == TRAP_MAPCHANGE && trap->extra == cmd[2]) {
            gEventSlots[0xC] = 1;
            return;
        }
    }
}

/* 0x080FAA69: sC = unit level. */
static void CcAsmc_GetUnitLevel(struct EventEngineProc *proc)
{
    struct Unit *unit = CcEventGetUnitByParam(proc);

    if (unit)
        gEventSlots[0xC] = (u8)unit->level;
}

/* 0x080FAAB9: set the chapter mode. */
static void CcAsmc_SetChapterMode(struct EventEngineProc *proc)
{
    gPlaySt.chapterModeIndex = ((const u8 *)proc->pEventCurrent)[2];
}

/* 0x080FAC3D: difficulty s1 (0 easy, 1 normal, 2+ hard). */
static void CcAsmc_SetDifficulty(struct EventEngineProc *proc)
{
    int difficulty = gEventSlots[1];
    u8 *raw = (u8 *)&gPlaySt;

    (void)proc;
    if (difficulty > 0)
        raw[0x42] |= 0x20;
    else
        raw[0x42] &= ~0x20;

    if (difficulty > 1)
        gPlaySt.chapterStateBits |= PLAY_FLAG_HARD;
    else
        gPlaySt.chapterStateBits &= ~PLAY_FLAG_HARD;
}

/* 0x080FAF05: raise unit s1 by s3 levels with autolevel gains (s4 != 0 also
 * changes the level number, capped at 10 or the ROM's level cap). */
static void CcAsmc_AutolevelUnit(struct EventEngineProc *proc)
{
    struct Unit *unit = CcSlotUnit(1);
    int cap = *GBA_GET(const u8 *, 0x0802BA78u);
    int gains;

    (void)proc;
    if (!unit)
        return;

    gains = (int)gEventSlots[3] < 0xFF ? (int)gEventSlots[3] : 0xFF;
    if (gEventSlots[4]) {
        int level;

        if ((UNIT_CATTRIBUTES(unit)) & CA_MAXLEVEL10)
            cap = 10;
        level = (u8)unit->level + (int)gEventSlots[3];
        if (level >= cap) {
            gains -= level - cap;
            level = cap;
        }
        unit->level = level;
    }
    UnitAutolevelCore(unit, unit->pClassData->number, gains);
    UnitCheckStatCaps(unit);
    unit->curHP = unit->maxHP;
}

/* 0x080FB0F1: sC = whether the unit holds a usable weapon (flags 1: unit s1). */
static void CcAsmc_HasUsableWeapon(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    u8 flags = cmd[0] & 0x0F;
    struct Unit *unit;
    int i;

    if (flags == 0x01)
        unit = GetUnitStructFromEventParameter((u8)gEventSlots[1]);
    else
        unit = CcEventGetUnit(proc);
    if (!unit)
        return;

    gEventSlots[0xC] = 0;
    for (i = 0; i < UNIT_ITEM_COUNT && unit->items[i]; i++) {
        if (CanUnitUseWeapon(unit, unit->items[i]) == 1) {
            gEventSlots[0xC] = 1;
            break;
        }
    }
}

/* Proc 0x080FBD4C: blend the archived palettes towards the target tint. */
struct CcTintFadeProc {
    PROC_HEADER;
    int speed, t;
    int from[3];
    int to[3];
};

static void CcTintFade_Init(struct CcTintFadeProc *proc)
{
    proc->t = 0;
}

static void CcTintFade_Loop(struct CcTintFadeProc *proc)
{
    int c[3], i, t;

    proc->t += proc->speed;
    t = proc->t;
    if (t > 0xFF) {
        t = 0x100;
        Proc_Break(proc);
    }
    for (i = 0; i < 3; i++)
        c[i] = (proc->from[i] * (0x100 - t) + proc->to[i] * t) / 0x100;
    WriteFadedPaletteFromArchive(c[0], c[1], c[2], -1);
}

static struct ProcCmd CONST_DATA sProcScr_CcTintFade[] = {
    PROC_SLEEP(0),
    PROC_CALL(CcTintFade_Init),
    PROC_REPEAT(CcTintFade_Loop),
    PROC_END,
};

static void CcStartTintFade(struct EventEngineProc *parent, int r, int g, int b)
{
    struct CcTintFadeProc *proc = Proc_StartBlocking(sProcScr_CcTintFade, parent);

    proc->speed = 0x20;
    proc->from[0] = GetPalFadeStClkEnd1();
    proc->from[1] = GetPalFadeStClkEnd2();
    proc->from[2] = GetPalFadeStClkEnd3();
    proc->to[0] = r;
    proc->to[1] = g;
    proc->to[2] = b;
}

/* 0x080FBBD1: flash to red. */
static void CcAsmc_FadeToRed(struct EventEngineProc *proc)
{
    CcStartTintFade(proc, 0x1A0, 8, 8);
}

/* 0x080FBC2D: fade to a dim red-less tint. */
static void CcAsmc_FadeToDim(struct EventEngineProc *proc)
{
    CcStartTintFade(proc, 0x100, 0x10, 0x10);
}

/* 0x080FBC85: restore normal brightness. */
static void CcAsmc_FadeReset(struct EventEngineProc *proc)
{
    (void)proc;
    WriteFadedPaletteFromArchive(0x100, 0x100, 0x100, -1);
}

/* Fog overlay, procs 0x080FBD34 (scroll) and 0x080FBD6C (fade in/out). */
struct CcFogProc {
    PROC_HEADER;
    /* 4C */ s16 timer;
    /* 58 */ u32 wave;
};

static void CcFogScroll_Init(struct CcFogProc *proc)
{
    proc->wave = 0;
}

static void CcFogScroll_Loop(struct CcFogProc *proc)
{
    proc->wave++;
    BG_SetPosition(2, (u16)(proc->wave / 2), (u16)(proc->wave / 4));
}

static struct ProcCmd CONST_DATA sProcScr_CcFogScroll[] = {
    PROC_CALL(CcFogScroll_Init),
    PROC_REPEAT(CcFogScroll_Loop),
    PROC_END,
};

/* 0x080FB668 */
static void CcFog_OnHBlank(void)
{
    u16 vcount = REG_VCOUNT;

    if (vcount >= DISPLAY_HEIGHT) {
        gManimActiveScanlineBuf = gManimScanlineBufs[0];
    } else if ((vcount + 1) & 1) {
        REG_BG2HOFS = gManimActiveScanlineBuf[vcount + 1] + gLCDControlBuffer.bgoffset[2].x;
        REG_BG2VOFS = gManimActiveScanlineBuf[vcount + 1 + DISPLAY_HEIGHT]
            + gLCDControlBuffer.bgoffset[2].y;
    }
}

/* 0x080FBA44: parallel worker building the wave. */
static void CcFog_Wave(struct CcFogProc *proc)
{
    u16 *buf = gManimScanlineBufs[1];
    int t = (s16)++proc->wave;
    int line;

    for (line = 1; line < DISPLAY_HEIGHT; line += 2) {
        int amp = ABS(line - 60);

        buf[line] = (gSinLookup[(t + 2 * line) & 0xFF] * amp * 48) >> 20;
        buf[DISPLAY_HEIGHT + line] = (gSinLookup[(t + 4 * line) & 0xFF] * amp * 32) >> 20;
    }
    SwapScanlineBufs();
}

static void CcFog_End(struct CcFogProc *proc)
{
    (void)proc;
    Proc_End(Proc_Find(sProcScr_CcFogScroll));
    SetPrimaryHBlankHandler(NULL);
    BG_SetPosition(2, 0, 0);
    BG_Fill(gBG2TilemapBuffer, 0);
    BG_EnableSyncByMask(BG2_SYNC_BIT);
    gLCDControlBuffer.bg0cnt.priority = 0;
    gLCDControlBuffer.bg1cnt.priority = 1;
    gLCDControlBuffer.bg2cnt.priority = 3;
}

static void CcFog_LockParent(struct CcFogProc *proc)
{
    TryLockProc(proc->proc_parent);
}

static void CcFog_UnlockParent(struct CcFogProc *proc)
{
    TryUnlockProc(proc->proc_parent);
}

static void CcFog_Init(struct CcFogProc *proc)
{
    SetBlendConfig(1, 0, 0x10, 0);
    SetBlendTargetA(0, 0, 1, 0, 0);
    SetBlendTargetB(0, 0, 0, 1, 0);
    ApplyPalette(GBA_GET(const u16 *, 0x08A0AE64u), 5);
    Decompress(GBA_GET(const u8 *, 0x08A07DD8u), (void *)(VRAM + 0x4000));
    CallARM_FillTileRect(gBG2TilemapBuffer, GBA_GET(const u8 *, 0x085A647Cu), 0x5200);
    BG_EnableSyncByMask(BG2_SYNC_BIT | BG3_SYNC_BIT);
    BG_SetPosition(2, 0, 0);
    proc->timer = 0;
    proc->wave = 0;
    InitScanline();
    SetPrimaryHBlankHandler(CcFog_OnHBlank);
    StartParallelWorker(CcFog_Wave, proc);
    Proc_Start(sProcScr_CcFogScroll, proc);
}

static void CcFog_FadeIn(struct CcFogProc *proc)
{
    int v = proc->timer++ >> 1;

    SetBlendConfig(1, v, 0x10 - v, 0);
    if (v == 0x10)
        Proc_Break(proc);
}

static void CcFog_InitFadeOut(struct CcFogProc *proc)
{
    SetBlendConfig(1, 0x10, 0, 0);
    SetBlendTargetA(0, 0, 1, 0, 0);
    SetBlendTargetB(0, 0, 0, 1, 1);
    proc->timer = 0;
}

static void CcFog_FadeOut(struct CcFogProc *proc, int last)
{
    int v = proc->timer++ >> 2;

    SetBlendConfig(1, 0x10 - v, v, 0);
    if (v == last)
        Proc_Break(proc);
}

static void CcFog_FadePartial(struct CcFogProc *proc)
{
    CcFog_FadeOut(proc, 0xA);
}

static void CcFog_FadeAway(struct CcFogProc *proc)
{
    CcFog_FadeOut(proc, 0x10);
}

static struct ProcCmd CONST_DATA sProcScr_CcFog[] = {
    PROC_SET_END_CB(CcFog_End),
    PROC_CALL(CcFog_LockParent),
    PROC_CALL(CcFog_Init),
    PROC_REPEAT(CcFog_FadeIn),
    PROC_CALL(CcFog_UnlockParent),
    PROC_BLOCK,
PROC_LABEL(0),
    PROC_CALL(CcFog_LockParent),
    PROC_CALL(CcFog_InitFadeOut),
    PROC_REPEAT(CcFog_FadePartial),
    PROC_CALL(CcFog_UnlockParent),
    PROC_BLOCK,
PROC_LABEL(1),
    PROC_CALL(CcFog_LockParent),
    PROC_CALL(CcFog_InitFadeOut),
    PROC_REPEAT(CcFog_FadeAway),
    PROC_CALL(CcFog_UnlockParent),
    PROC_BLOCK,
    PROC_END,
};

/* 0x080FBCA5 / 0x080FBCE5 / 0x080FBD09: start, fade out and end the fog. */
static void CcAsmc_StartFog(struct EventEngineProc *proc)
{
    Proc_Start(sProcScr_CcFog, proc);
}

static void CcAsmc_FadeOutFog(struct EventEngineProc *proc)
{
    struct CcFogProc *fog = Proc_Find(sProcScr_CcFog);

    (void)proc;
    if (fog)
        Proc_Goto(fog, 1);
}

static void CcAsmc_EndFog(struct EventEngineProc *proc)
{
    (void)proc;
    Proc_End(Proc_Find(sProcScr_CcFog));
}

/* 0x081034A1: remove the trap of type cmd[2] at sB. */
static void CcAsmc_RemoveTrapAt(struct EventEngineProc *proc)
{
    int x = (u16)gEventSlots[0xB];
    int y = (u16)(gEventSlots[0xB] >> 16);
    u8 type = ((const u8 *)proc->pEventCurrent)[2];
    struct Trap *trap;

    for (trap = GetTrap(0); trap->type != TRAP_NONE; trap++) {
        if (trap->xPos == x && trap->yPos == y && trap->type == type)
            break;
    }
    if (trap->type == TRAP_NONE)
        return;
    if (trap->type == TRAP_LIGHT_RUNE)
        gBmMapTerrain[trap->yPos][trap->xPos] = GetTrueTerrainAt(trap->xPos, trap->yPos);
    RemoveTrap(trap);
}

/* 0x0815D49D: fully heal and cure a faction (s1: 1 red, 2 green, else blue). */
static void CcAsmc_RestoreFaction(struct EventEngineProc *proc)
{
    int base = gEventSlots[1] == 1 ? 0x80 : gEventSlots[1] == 2 ? 0x40 : 0;
    int id;

    (void)proc;
    for (id = base; id < base + 0x40; id++) {
        struct Unit *unit = id ? GetUnit(id) : NULL;

        if (!UNIT_IS_VALID(unit))
            continue;
        unit->curHP = unit->maxHP;
        unit->statusIndex = 0;
        unit->statusDuration = 0;
    }
    RefreshEntityBmMaps();
    RefreshUnitSprites();
    RenderBmMap();
}

/* 0x0815D811: set the tactician name to text cmd[2..3]. */
static void CcAsmc_SetTacticianName(struct EventEngineProc *proc)
{
    SetTacticianName(GetStringFromIndex(((const u16 *)proc->pEventCurrent)[1]));
}

/* 0x0815D83D: sC = tactician name equals text cmd[2..3]. */
static void CcAsmc_IsTacticianName(struct EventEngineProc *proc)
{
    const char *name = GetStringFromIndex(((const u16 *)proc->pEventCurrent)[1]);

    gEventSlots[0xC] = strcmp(GetTacticianName(), name) == 0;
}

/* 0x0815D88D: unit at s1 rescues unit at s2. */
static void CcAsmc_RescueAt(struct EventEngineProc *proc)
{
    u32 a = gEventSlots[1], b = gEventSlots[2];
    u8 actor = gBmMapUnit[(u16)(a >> 16)][(u16)a];
    u8 target = gBmMapUnit[(u16)(b >> 16)][(u16)b];

    (void)proc;
    if (actor && target)
        UnitRescue(GetUnit(actor), GetUnit(target));
}

/* ============================================================================
 * Event ASMCs, batch 2 (CC5-04, 0x08B8xxxx-0x08CDxxxx).
 * ============================================================================ */

extern void StartMineAnim(ProcPtr parent, int x, int y);

#define CC_TRAP_SLOT_MARKER 0xEF /* marker trap holding two event slot values */

static void CcRefreshMapUnits(void)
{
    RefreshEntityBmMaps();
    RefreshUnitSprites();
    RenderBmMap();
}

/* 0x08B88C09: store s1/s2 in the (off-map) marker trap, creating it if needed. */
static void CcAsmc_SetMarkerTrap(struct EventEngineProc *proc)
{
    struct Trap *trap;
    int i;

    (void)proc;
    for (i = 0; i < TRAP_MAX_COUNT; i++) {
        trap = GetTrap(i);
        if (trap->type == CC_TRAP_SLOT_MARKER)
            break;
    }
    if (i == TRAP_MAX_COUNT)
        trap = AddTrap(0xFF, 0xFF, CC_TRAP_SLOT_MARKER, 0);
    if (!trap)
        return;

    trap->data[0] = (s8)gEventSlots[1];
    trap->data[1] = (s8)(gEventSlots[1] >> 8);
    trap->data[2] = (s8)gEventSlots[2];
    trap->data[3] = (s8)(gEventSlots[2] >> 8);
}

/* Red units (event flags 0) or green units (otherwise) whose character is
 * cmd[2] and whose class is cmd[3]; zero matches anything. */
static struct Unit *CcNextListedUnit(const u8 *cmd, int *i)
{
    bool red = (cmd[0] & 0x0F) == 0;
    struct Unit *units = red ? gUnitArrayRed : gUnitArrayGreen;
    int count = red ? (int)ARRAY_COUNT(gUnitArrayRed) : (int)ARRAY_COUNT(gUnitArrayGreen);

    while (*i < count) {
        struct Unit *unit = &units[(*i)++];

        if (!unit->pCharacterData || !unit->pClassData)
            continue;
        if (cmd[2] && unit->pCharacterData->number != cmd[2])
            continue;
        if (cmd[3] && unit->pClassData->number != cmd[3])
            continue;
        return unit;
    }
    return NULL;
}

/* 0x08B88E51: red units defect to green (flags 0), else green units to red. */
static void CcAsmc_ShiftFaction(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    int faction = (cmd[0] & 0x0F) == 0 ? FACTION_GREEN : FACTION_RED;
    struct Unit *unit;
    int i = 0;

    while ((unit = CcNextListedUnit(cmd, &i)) != NULL)
        UnitChangeFaction(unit, faction);
    CcRefreshMapUnits();
}

/* 0x08B8D489: set the AI scripts (s1 bytes 0/1; 0x15 / 0x13 keep) of listed units. */
static void CcAsmc_SetListedAi(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    u8 ai1 = (u8)gEventSlots[1];
    u8 ai2 = (u8)(gEventSlots[1] >> 8);
    struct Unit *unit;
    int i = 0;

    while ((unit = CcNextListedUnit(cmd, &i)) != NULL) {
        if (unit->state & (US_HIDDEN | US_DEAD))
            continue;
        if (ai1 != 0x15) {
            unit->ai1 = ai1;
            unit->ai_a_pc = 0;
        }
        if (ai2 != 0x13) {
            unit->ai2 = ai2;
            unit->ai_b_pc = 0;
            if (ai2 == 0x0C)
                unit->aiFlags |= 8;
        }
    }
}

/* 0x08B88F69: set the status byte of every unit with character cmd[2] (event
 * flags 1: class cmd[2]). */
static void CcAsmc_SetStatusAll(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    bool byClass = (cmd[0] & 0x0F) == 1;
    u8 val = cmd[3];
    int id;

    if ((val & 0x0F) && !(val & 0xF0))
        val |= 0x30;

    for (id = 1; id < 0xC0; id++) {
        struct Unit *unit = GetUnit(id);

        if (!UNIT_IS_VALID(unit) || (unit->state & (US_DEAD | US_NOT_DEPLOYED)))
            continue;
        if (byClass ? (!unit->pClassData || unit->pClassData->number != cmd[2])
                    : unit->pCharacterData->number != cmd[2])
            continue;
        unit->statusIndex = val & 0x0F;
        unit->statusDuration = val >> 4;
    }
    CcRefreshMapUnits();
}

/* Unit filter of 0x08B89009 / 0x08B8DDD5: s1 character, s2 class, s3 item,
 * s4 faction (0xFF any, 1 red, 2 green, else blue). */
static bool CcUnitMatchesSlots(struct Unit *unit)
{
    u32 faction = gEventSlots[4];
    u8 index;
    int i;

    if (!UNIT_IS_VALID(unit) || (unit->state & (US_DEAD | US_NOT_DEPLOYED)))
        return false;
    if (gEventSlots[1] && unit->pCharacterData->number != gEventSlots[1])
        return false;
    if (gEventSlots[2] && (!unit->pClassData || unit->pClassData->number != gEventSlots[2]))
        return false;
    if (gEventSlots[3]) {
        for (i = 0; i < UNIT_ITEM_COUNT; i++) {
            if ((unit->items[i] & 0xFF) == gEventSlots[3])
                break;
        }
        if (i == UNIT_ITEM_COUNT)
            return false;
    }
    if (faction == 0xFF)
        return true;
    index = (u8)unit->index;
    if (faction == 1)
        return index >= 0x80;
    if (faction == 2)
        return index >= 0x40 && index < 0x80;
    return index < 0x40;
}

/* Write field "offset" (a GBA struct Unit offset) of a unit. */
static void CcPokeUnit(struct Unit *unit, u32 offset, u32 value)
{
    u8 *field;

    if (offset == 0x00) {
        unit->pCharacterData = GBA_GET(const struct CharacterData *, value);
        return;
    }
    if (offset == 0x01) {
        /* The ROM stores GetUnit(value) here; the character lookup was meant. */
        const struct CharacterData *data = GetCharacterData(value);
        if (data)
            unit->pCharacterData = data;
        return;
    }
    if (offset == 0x04) {
        unit->pClassData = GBA_GET(const struct ClassData *, value);
        return;
    }
    if (offset == 0x05) {
        const struct ClassData *data = GetClassData(value);
        if (data)
            unit->pClassData = data;
        return;
    }
    if (offset == 0x0C) {
        unit->state = value;
        return;
    }
    if (offset >= 0x50 && offset <= 0x57) {
        /* Low-nibble selectors: conBonus, movBonus, status, torch/barrier. */
        static const u8 sTargets[4] = { 0x1A, 0x1D, 0x30, 0x31 };
        offset = sTargets[(offset - 0x50) >> 1];
        field = (u8 *)&unit->level + (offset - 0x08);
        *field = (u8)(value | (*field & 0xF0));
        return;
    }

    /* Native pointers may be wider than the GBA's, so rebase each block. */
    if (offset >= 0x08 && offset < 0x3C)
        field = (u8 *)&unit->level + (offset - 0x08);
    else if (offset >= 0x40 && offset <= 0x47)
        field = (u8 *)&unit->ai_config + (offset - 0x40);
    else
        return;
    *field = (u8)value;
}

/* 0x08B89009: set unit field sA to sB on every unit matching s1-s4. */
static void CcAsmc_SetUnitField(struct EventEngineProc *proc)
{
    int id;

    (void)proc;
    for (id = 1; id < 0xC0; id++) {
        struct Unit *unit = GetUnit(id);

        if (CcUnitMatchesSlots(unit))
            CcPokeUnit(unit, gEventSlots[0xA], gEventSlots[0xB]);
    }
    CcRefreshMapUnits();
}

/* 0x08B8DDD5: sC = units matching s1-s4 inside the area s5..s6 (s6 0: any). */
static void CcAsmc_CountUnitsInArea(struct EventEngineProc *proc)
{
    u32 min = gEventSlots[5], max = gEventSlots[6];
    int id, count = 0;

    (void)proc;
    for (id = 1; id < 0xC0; id++) {
        struct Unit *unit = GetUnit(id);

        if (!CcUnitMatchesSlots(unit))
            continue;
        if (max && ((u8)unit->xPos < (u8)min || (u8)unit->yPos < (u8)(min >> 16)
                || (u8)unit->xPos > (u8)max || (u8)unit->yPos > (u8)(max >> 16)))
            continue;
        count++;
    }
    gEventSlots[0xC] = count;
}

static bool CcUnitHasItemId(struct Unit *unit, u32 itemId)
{
    int i;

    for (i = 0; i < UNIT_ITEM_COUNT; i++) {
        if ((u32)(unit->items[i] & 0xFF) == itemId)
            return true;
        if (!(unit->items[i] & 0xFF))
            break;
    }
    return false;
}

/* 0x08B891CD: sC = the convoy or any blue unit holds item cmd[2..3]. */
static void CcAsmc_ArmyHasItem(struct EventEngineProc *proc)
{
    u16 itemId = ((const u16 *)proc->pEventCurrent)[1];
    const u16 *convoy = GetConvoyItemArray();
    int i;

    gEventSlots[0xC] = 0;
    for (i = 0; i < CONVOY_ITEM_COUNT && convoy[i]; i++) {
        if ((convoy[i] & 0xFF) == itemId) {
            gEventSlots[0xC] = 1;
            return;
        }
    }
    for (i = 0; i < (int)ARRAY_COUNT(gUnitArrayBlue) && gUnitArrayBlue[i].pCharacterData; i++) {
        if (CcUnitHasItemId(&gUnitArrayBlue[i], itemId)) {
            gEventSlots[0xC] = 1;
            return;
        }
    }
}

/* 0x08B89249: sC = the unit holds item cmd[3]. */
static void CcAsmc_UnitHasItem(struct EventEngineProc *proc)
{
    struct Unit *unit = CcEventGetUnit(proc);

    gEventSlots[0xC] = unit && CcUnitHasItemId(unit, ((const u8 *)proc->pEventCurrent)[3]);
}

/* 0x08B892C5: remove every copy of item cmd[3] from the unit. */
static void CcAsmc_RemoveItemCopies(struct EventEngineProc *proc)
{
    struct Unit *unit = CcEventGetUnit(proc);
    u8 itemId = ((const u8 *)proc->pEventCurrent)[3];
    int i, out = 0;

    if (!unit)
        return;
    for (i = 0; i < UNIT_ITEM_COUNT && (unit->items[i] & 0xFF); i++) {
        if ((unit->items[i] & 0xFF) != itemId)
            unit->items[out++] = unit->items[i];
    }
    while (out < UNIT_ITEM_COUNT)
        unit->items[out++] = 0;
}

/* 0x08B893E5: move the unit's items to the convoy while it has room. */
static void CcAsmc_SendItemsToConvoy(struct EventEngineProc *proc)
{
    struct Unit *unit = CcEventGetUnit(proc);
    int count;

    if (!unit)
        return;
    for (count = GetUnitItemCount(unit); count > 0; count--) {
        if (GetConvoyItemCount() >= CONVOY_ITEM_COUNT)
            break;
        AddItemToConvoy(unit->items[0]);
        UnitRemoveItem(unit, 0);
    }
}

/* 0x08B89449: trap sprite animation at (s1, s2), direction s3, time s4. */
static void CcAsmc_TrapSpriteAnim(struct EventEngineProc *proc)
{
    StartUnkTrapAnim(proc, (u8)gEventSlots[1], (u8)gEventSlots[2],
        (u8)gEventSlots[3], (u8)gEventSlots[4]);
}

/* 0x08B8D5F5: copy level, stats, items, ranks and supports of unit cmd[3]. */
static void CcAsmc_CopyUnitStats(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    struct Unit *dst = (cmd[0] & 0x0F) == 0x0F ? gActiveUnit
        : GetUnitStructFromEventParameter(cmd[2]);
    struct Unit *src = GetUnitStructFromEventParameter(cmd[3]);

    if (!dst || !src)
        return;
    dst->level = src->level;
    dst->exp = src->exp;
    dst->maxHP = src->maxHP;
    dst->curHP = src->curHP;
    dst->pow = src->pow;
    dst->skl = src->skl;
    dst->spd = src->spd;
    dst->def = src->def;
    dst->res = src->res;
    dst->lck = src->lck;
    dst->conBonus = src->conBonus;
    dst->movBonus = src->movBonus;
    memcpy(dst->items, src->items, sizeof(dst->items));
    memcpy(dst->ranks, src->ranks, sizeof(dst->ranks));
    memcpy(dst->supports, src->supports, sizeof(dst->supports));
    dst->supportBits = src->supportBits;
}

/* 0x08B8D67D: place a trap of kind cmd[2] at sB, parameters in the bytes of s1. */
static void CcAsmc_AddTrap(struct EventEngineProc *proc)
{
    const u8 *cmd = (const u8 *)proc->pEventCurrent;
    int x = (u16)gEventSlots[0xB];
    int y = (u16)(gEventSlots[0xB] >> 16);
    u8 a = (u8)gEventSlots[1];
    u8 b = (u8)(gEventSlots[1] >> 8);
    u8 c = (u8)(gEventSlots[1] >> 16);

    switch (cmd[2]) {
    case 0x1:
        AddBallista(x, y, a);
        break;
    case 0x2:
        AddTrap(x, y, TRAP_OBSTACLE, a ? a : 0x14);
        break;
    case 0x4:
        AddDamagingTrap(x, y, TRAP_FIRETILE, 0, a, b, 10);
        break;
    case 0x5:
        AddGasTrap(x, y, a, b, c);
        break;
    case 0x7:
        AddArrowTrap(x, a, b);
        break;
    case 0x8:
        AddTrap(x, y, TRAP_8, 0);
        break;
    case 0x9:
        AddTrap(x, y, TRAP_9, a);
        break;
    case 0xA:
        AddTrap(x, y, TRAP_TORCHLIGHT, a ? a : 8);
        break;
    case 0xB:
        AddTrap(x, y, TRAP_MINE, 0);
        if (cmd[3] == 1)
            StartMineAnim(proc, x, y);
        break;
    case 0xC:
        AddDamagingTrap(x, y, TRAP_GORGON_EGG, a, b, 1, c);
        break;
    case 0xD:
        AddLightRune(x, y);
        if (cmd[3] == 1)
            StartLightRuneAnim(proc, x, y);
        break;
    }
}

/* 0x08B8D7C9: give the unit cmd[3] experience with the map EXP bar. */
struct CcExpProc {
    PROC_HEADER;
    struct Unit *unit;
};

static void CcExp_ShowBar(struct CcExpProc *proc)
{
    struct MAExpBarProc *bar;

    if (!gBattleActor.expGain)
        return;
    bar = Proc_StartBlocking(ProcScr_MapAnimExpBar, proc);
    bar->expFrom = gBattleActor.expPrevious;
    bar->expTo = gBattleActor.expPrevious + gBattleActor.expGain;
    bar->actorId = 0;
}

static void CcExp_Finish(struct CcExpProc *proc)
{
    if (gBattleActor.expGain) {
        UpdateUnitFromBattle(proc->unit, &gBattleActor);
        UnitCheckStatCaps(proc->unit);
    }
    EndAllMus();
    CcRefreshMapUnits();
    UnlockGame();
}

static struct ProcCmd CONST_DATA sProcScr_CcExp[] = {
    PROC_CALL(LockGame),
    PROC_SLEEP(5),
    PROC_CALL(CcExp_ShowBar),
    PROC_SLEEP(1),
    PROC_CALL(CcExp_Finish),
    PROC_END,
};

static void CcAsmc_GiveExp(struct EventEngineProc *proc)
{
    struct Unit *unit = CcEventGetUnit(proc);
    u8 gain = ((const u8 *)proc->pEventCurrent)[3];
    struct CcExpProc *exp;

    if (!unit)
        return;

    InitBattleUnit(&gBattleActor, unit);
    gBattleActor.expGain = 0;
    if (!((u8)gBattleActor.unit.index & 0xC0) && CanBattleUnitGainLevels(&gBattleActor)
            && !(gPlaySt.chapterStateBits & 0x80)) {
        gBattleActor.expGain = gain;
        gBattleActor.unit.exp += gain;
        CheckBattleUnitLevelUp(&gBattleActor);
    }

    gBattleActor.weaponBefore = 0x4F;
    gManimSt.hp_changing = 0;
    gManimSt.mapAnimKind = 2;
    gManimSt.actorCount = 1;
    gManimSt.subjectActorId = 0;
    gManimSt.targetActorId = 1;
    SetupMapBattleAnim(&gBattleActor, &gBattleTarget, gBattleHitArray);

    exp = Proc_StartBlocking(sProcScr_CcExp, proc);
    exp->unit = unit;
}

/* 0x08B8CFD5 helpers (escape chapters). */
static void CcEscapeEvent(u16 flag)
{
    if (!flag)
        return;
    CallEvent(GBA_GET(const u16 *, 0x08591F88u), EV_EXEC_GAMEPLAY);
    gEventSlots[2] = flag;
}

/* Units with state bit 31 or the class named at 0x0807ADD0 do not count. */
static bool CcIsEscapeExempt(const struct Unit *unit)
{
    return (unit->state >> 31)
        || unit->pClassData->number == *GBA_GET(const u8 *, 0x0807ADD0u);
}

static int CcCountLeftToEscape(void)
{
    int i, count = 0;

    for (i = 0; i < 50; i++) {
        const struct Unit *unit = &gUnitArrayBlue[i];

        if (!unit->pCharacterData || !unit->pClassData
                || (unit->state & (US_DEAD | US_NOT_DEPLOYED | US_RESCUED | (1 << 16))))
            continue;
        if (!CcIsEscapeExempt(unit))
            count++;
    }
    return count;
}

/* The active unit is, or is carrying, this character. */
static bool CcActiveOrRescueeIs(u8 charId)
{
    const struct Unit *other;

    if (gActiveUnit->pCharacterData->number == charId)
        return true;
    if (!(gActiveUnit->state & US_RESCUING))
        return false;
    other = GetUnit((u8)gActiveUnit->rescue);
    return other && other->pCharacterData && other->pCharacterData->number == charId;
}

static void CcRemoveEscapedUnit(void)
{
    if ((u8)gActiveUnit->index & 0xC0)
        return;
    if (gActiveUnit->state & US_RESCUING) {
        struct Unit *other = GetUnit((u8)gActiveUnit->rescue);
        if (other)
            other->state |= US_NOT_DEPLOYED;
    }
    gActiveUnit->curHP = 0;
    gActiveUnit->state |= US_NOT_DEPLOYED;
}

static void CcWinByEscape(void)
{
    SetFlag(3);
    CallEndEvent();
}

/* 0x08B8CFD5: the active unit escapes. s1 mode: 0 plain (s2: per-character
 * flag table); 1 character s3 sets flag s4 instead of leaving; 2 character s3
 * escaping ends the chapter. */
static void CcAsmc_Escape(struct EventEngineProc *proc)
{
    u8 mode = (u8)gEventSlots[1];

    (void)proc;
    if (mode > 2 || !gActiveUnit || !gActiveUnit->pCharacterData || !gActiveUnit->pClassData)
        return;

    if (mode == 1 && CcCountLeftToEscape() > 1 && CcActiveOrRescueeIs((u8)gEventSlots[3])) {
        CcEscapeEvent((u16)gEventSlots[4]);
        return;
    }
    if (mode == 2 && CcActiveOrRescueeIs((u8)gEventSlots[3])) {
        CcWinByEscape();
        return;
    }

    if (gEventSlots[2] && gActiveUnit->pCharacterData->number <= 0x45) {
        const u16 *flags = GBA_GET(const u16 *, gEventSlots[2]);
        CcEscapeEvent(flags[gActiveUnit->pCharacterData->number]);
    }
    if (!CcIsEscapeExempt(gActiveUnit) && CcCountLeftToEscape() <= 1) {
        CcWinByEscape();
        return;
    }
    CcRemoveEscapedUnit();
    if (CcCountLeftToEscape() <= 0)
        CcWinByEscape();
}

static const struct { u32 addr; void (*func)(struct EventEngineProc *); } sCcAsmcTable[] = {
    { 0x080134D4u, CcAsmc_ArchivePalettes },
    { 0x080160D0u, CcAsmc_StartMapBgm },
    { 0x08048280u, CcAsmc_TacticianNameSelect },
    { 0x080790A4u, CcAsmc_EndAllMus },
    { 0x080F8900u, CcAsmc_HealAnim },
    { 0x080F8960u, CcAsmc_PoisonDamageAnim },
    { 0x080F89D0u, CcAsmc_CritDamageAnim },
    { 0x080F8A40u, CcAsmc_CureStatus },
    { 0x080F8D80u, CcAsmc_MapEffect },
    { 0x080F9B8Cu, CcAsmc_GetSupportLevel },
    { 0x080F9C30u, CcAsmc_SetSupportLevel },
    { 0x080FA194u, CcAsmc_GetRescuee },
    { 0x080FA244u, CcAsmc_StartShop },
    { 0x080FA2D4u, CcAsmc_LevelUpUnit },
    { 0x080FA418u, CcAsmc_RemoveItemOne },
    { 0x080FA494u, CcAsmc_SetTalkNumber },
    { 0x080FA4C4u, CcAsmc_CountUnitsDeployed },
    { 0x080FAA08u, CcAsmc_IsMapChangeApplied },
    { 0x080FAA68u, CcAsmc_GetUnitLevel },
    { 0x080FAAB8u, CcAsmc_SetChapterMode },
    { 0x080FAC3Cu, CcAsmc_SetDifficulty },
    { 0x080FAF04u, CcAsmc_AutolevelUnit },
    { 0x080FB0F0u, CcAsmc_HasUsableWeapon },
    { 0x080FBBD0u, CcAsmc_FadeToRed },
    { 0x080FBC2Cu, CcAsmc_FadeToDim },
    { 0x080FBC84u, CcAsmc_FadeReset },
    { 0x080FBCA4u, CcAsmc_StartFog },
    { 0x080FBCE4u, CcAsmc_FadeOutFog },
    { 0x080FBD08u, CcAsmc_EndFog },
    { 0x081034A0u, CcAsmc_RemoveTrapAt },
    { 0x0812C140u, CcAsmc_CastAoe },
    { 0x0815D49Cu, CcAsmc_RestoreFaction },
    { 0x0815D810u, CcAsmc_SetTacticianName },
    { 0x0815D83Cu, CcAsmc_IsTacticianName },
    { 0x0815D88Cu, CcAsmc_RescueAt },
    { 0x0800D390u, CcAsmc_CallGameOverEvent },
    { 0x08022738u, CcAsmc_SetActionWait },
    { 0x08026688u, CcAsmc_ResetUnitSprites },
    { 0x080F8514u, CcAsmc_ModifyGold },
    { 0x080F873Cu, CcAsmc_StartPromotion },
    { 0x080F8784u, CcAsmc_RestorePromotionItem },
    { 0x080FAE90u, CcAsmc_WriteMemory },
    { 0x080FAEC8u, CcAsmc_ReadMemory },
    { 0x080FB1C4u, CcAsmc_CountUnits },
    { 0x08103300u, CcAsmc_GetUnitStatus },
    { 0x08B5CAACu, CcAsmc_LearnSkill },
    { 0x08B5CAD8u, CcAsmc_HasSkill },
    { 0x08B5CB04u, CcAsmc_ForgetSkill },
    { 0x08B88C08u, CcAsmc_SetMarkerTrap },
    { 0x08B88D60u, CcAsmc_CallChoiceMenu },
    { 0x08B88EE4u, CcAsmc_SetUnitStatusByte },
    { 0x08B88E50u, CcAsmc_ShiftFaction },
    { 0x08B88F68u, CcAsmc_SetStatusAll },
    { 0x08B89008u, CcAsmc_SetUnitField },
    { 0x08B891CCu, CcAsmc_ArmyHasItem },
    { 0x08B89248u, CcAsmc_UnitHasItem },
    { 0x08B892C4u, CcAsmc_RemoveItemCopies },
    { 0x08B89348u, CcAsmc_RemoveItemAll },
    { 0x08B893E4u, CcAsmc_SendItemsToConvoy },
    { 0x08B89448u, CcAsmc_TrapSpriteAnim },
    { 0x08B89480u, CcAsmc_PlayMapEffect },
    { 0x08B8CFD4u, CcAsmc_Escape },
    { 0x08B8D1A4u, CcAsmc_SetUnitStatus },
    { 0x08B8D488u, CcAsmc_SetListedAi },
    { 0x08B8D5F4u, CcAsmc_CopyUnitStats },
    { 0x08B8D67Cu, CcAsmc_AddTrap },
    { 0x08B8D7C8u, CcAsmc_GiveExp },
    { 0x08B8DD24u, CcAsmc_SilentGiveItem },
    { 0x08B8DDD4u, CcAsmc_CountUnitsInArea },
    { 0x08CD92D4u, CcAsmc_RevertClassChange },
    { 0x08CD93B0u, CcAsmc_ConditionalClassChange },
    { 0x08E51138u, CcAsmc_RechargeItems },
    { 0x080FBEB8u, CcAsmc_GetTargetPosition },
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

/* ---- Swarp (0x27): swap places with an allied unit within GetUnitMagBy2Range (min 5). ---- */
static bool CcSwarpResolve(struct Unit *actor, struct Unit *target)
{
    int range;

    if (!actor || !target || actor == target || !target->pCharacterData)
        return false;
    if (target->state & (US_DEAD | US_RESCUED | US_HIDDEN | US_BIT16 | US_UNAVAILABLE))
        return false;
    if (!AreUnitsAllied(actor->index, target->index))
        return false;

    range = GetUnitMagBy2Range(actor);
    if (RECT_DISTANCE(actor->xPos, actor->yPos, target->xPos, target->yPos) > range)
        return false;

    return CanUnitCrossTerrain(actor, gBmMapTerrain[target->yPos][target->xPos]) &&
           CanUnitCrossTerrain(target, gBmMapTerrain[actor->yPos][actor->xPos]);
}

static void CcTryAddUnitToSwarpTargetList(struct Unit *unit)
{
    if (UNIT_IS_VALID(unit) && CcSwarpResolve(gSubjectUnit, unit))
        AddTarget(unit->xPos, unit->yPos, unit->index, 0);
}

static void CcMakeTargetListForSwarp(struct Unit *unit)
{
    gSubjectUnit = unit;
    BmMapFill(gBmMapRange, 0);
    InitTargets(unit->xPos, unit->yPos);
    MapAddInRange(unit->xPos, unit->yPos, GetUnitMagBy2Range(unit), 1);
    MapAddInRange(unit->xPos, unit->yPos, 0, -1);
    ForEachUnitInRange(CcTryAddUnitToSwarpTargetList);
}

int CcSwarpCommandRange(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    (void)menu; (void)menuItem;

    if (!gActiveUnit)
        return 0;

    BmMapFill(gBmMapMovement, -1);
    BmMapFill(gBmMapRange, 0);
    MapAddInRange(gActiveUnit->xPos, gActiveUnit->yPos, GetUnitMagBy2Range(gActiveUnit), 1);
    MapAddInRange(gActiveUnit->xPos, gActiveUnit->yPos, 0, -1);
    DisplayMoveRangeGraphics(5);
    return 0;
}

/* EndMenu switches the item out after CcSwarpCommandEffect has started target
 * selection; keep the range on screen for it. */
int CcSwarpCommandRangeHide(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    (void)menu; (void)menuItem;

    if (!Proc_Exists(gProcScr_TargetSelection))
        HideMoveRangeGraphics();
    return 0;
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
    HideMoveRangeGraphics();
    gActionData.targetIndex = target->uid;
    gActionData.unitActionType = UNIT_ACTION_SWARP;
    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A | MENU_ACT_CLEAR;
}

static void CcSwarpSelection_OnInit(ProcPtr proc)
{
    StartSubtitleHelp(proc, GetStringFromIndex(0x0F77));
}

static void CcSwarpSelection_OnEnd(ProcPtr proc)
{
    (void)proc;
    HideMoveRangeGraphics();
    ClearBg0Bg1();
}

static u8 CcSwarpSelection_OnChange(ProcPtr proc, struct SelectTarget *target)
{
    (void)proc;
    ChangeActiveUnitFacing(target->x, target->y);
    return 0;
}

static struct SelectInfo CONST_DATA sSelectInfo_CcSwarp = {
    .onInit = CcSwarpSelection_OnInit,
    .onEnd = CcSwarpSelection_OnEnd,
    .onSwitchIn = CcSwarpSelection_OnChange,
    .onSelect = CcSwarpSelection_OnSelect,
    .onCancel = GenericSelection_BackToUM,
};

u8 CcSwarpCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    (void)menu; (void)menuItem;

    ClearBg0Bg1();
    BmMapFill(gBmMapMovement, -1);
    CcMakeTargetListForSwarp(gActiveUnit);
    DisplayMoveRangeGraphics(5);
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

#define CC_MENU_DONE (MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A | MENU_ACT_CLEAR)

/* Free-action skills that have no row in the ROM's Special table. */
static bool CcHasToggleSkill(struct Unit *unit)
{
    return CcSkillTester(unit, CC_SKILL_PROJECTION) ||
           CcSkillTester(unit, CC_SKILL_DRAGON_FORM) ||
           CcSkillTester(unit, CC_SKILL_ARMSMASTER);
}

/* 0xA6 Armsmaster: choose a weapon type; a free action. */
static const u8 sCcArmsTypes[] = {
    ITYPE_SWORD, ITYPE_LANCE, ITYPE_AXE, ITYPE_BOW, ITYPE_ANIMA, ITYPE_LIGHT, ITYPE_DARK
};

static u8 CcArmsMenu_OnSelected(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    (void)menu;
    if (gActiveUnit) {
        struct CcBatch2State *state = CcState(gActiveUnit);

        state->armsType = sCcArmsTypes[menuItem->itemNumber] + 1;
        state->armsTurn = CC_TURN_STAMP;
        gActionData.unitActionType = UNIT_ACTION_TRADED;
    }
    return CC_MENU_DONE;
}

/* Weapon type names are the vanilla messages used by the status screens. */
#define CC_ARMS_ITEM(msg)                                      \
    { .nameMsgId = (msg), .isAvailable = MenuAlwaysEnabled,    \
      .onSelected = CcArmsMenu_OnSelected }

static struct MenuItemDef CONST_DATA sCcArmsMenuItems[] = {
    CC_ARMS_ITEM(0x505), CC_ARMS_ITEM(0x506), CC_ARMS_ITEM(0x507), CC_ARMS_ITEM(0x508),
    CC_ARMS_ITEM(0x50A), CC_ARMS_ITEM(0x50B), CC_ARMS_ITEM(0x50C),
    { 0 }
};

static struct MenuDef CONST_DATA sCcArmsMenuDef = {
    .rect = { 1, 1, 8, 0 },
    .menuItems = sCcArmsMenuItems,
    .onBPress = ItemMenu_ButtonBPressed,
};

static void CcToggleSpecialSkill(struct Unit *unit)
{
    if (CcSkillTester(unit, CC_SKILL_PROJECTION) || CcSkillTester(unit, CC_SKILL_DRAGON_FORM)) {
        CcToggleShape(unit);
    } else if (CcSkillTester(unit, CC_SKILL_ARMSMASTER)) {
        StartOrphanMenu(&sCcArmsMenuDef);
    }
}

u8 CcSpecialCommandUsability(const struct MenuItemDef *def, int number)
{
    (void)def; (void)number;

    if (!gActiveUnit)
        return MENU_NOTSHOWN;
    return CcFindSpecialEntry(gActiveUnit, true) || CcHasToggleSkill(gActiveUnit)
        ? MENU_ENABLED : MENU_NOTSHOWN;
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

    if (!row && CcHasToggleSkill(gActiveUnit)) {
        if (CcSkillTester(gActiveUnit, CC_SKILL_ARMSMASTER) && !CcSkillTester(gActiveUnit, CC_SKILL_PROJECTION) &&
            !CcSkillTester(gActiveUnit, CC_SKILL_DRAGON_FORM)) {
            /* The weapon type menu replaces the unit menu. */
            ClearBg0Bg1();
            CcToggleSpecialSkill(gActiveUnit);
            return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A;
        }
        gActionData.unitActionType = UNIT_ACTION_TRADED;
        CcToggleSpecialSkill(gActiveUnit);
        EndAllMenus();
        return CC_MENU_DONE | MENU_ACT_ENDFACE;
    }

    if (row && CcSkillTester(gActiveUnit, CC_SKILL_INNER_POWER)) {
        u8 idx = (u8)gActiveUnit->index;
        sCcInnerPowerChapter[idx] = CC_CHAPTER_STAMP;
        sCcInnerPowerEndTurn[idx] = gPlaySt.chapterTurnNumber + 3;
    }
    if (row && CcSkillTester(gActiveUnit, CC_SKILL_AFTERIMAGE)) {
        CcState(gActiveUnit)->flags |= CC_B2_AFTERIMAGE;
        CcState(gActiveUnit)->xOrigin = gActiveUnit->xPos;
        CcState(gActiveUnit)->yOrigin = gActiveUnit->yPos;
    }

    if (row) {
        event = (u32)row[8] | ((u32)row[9] << 8) | ((u32)row[10] << 16) | ((u32)row[11] << 24);
        CallEvent(GBA_GET(const u16 *, event), 1);
    }

    gActionData.unitActionType = UNIT_ACTION_WAIT;
    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A | MENU_ACT_CLEAR;
}
/* ============================================================================
 * Repointed item/staff dispatch tables. Every entry targets a vanilla .text
 * handler, so map it back to the vanilla item that shares its C switch case.
 * ============================================================================ */
struct CcDispatchCase {
    u32 handler;
    u8 item;
};

int CcDispatchItem(u32 table, int itemId)
{
    static const struct CcDispatchCase cases[] = {
        /* item usability (CanUnitUseItem) */
        {0x08028A8C, 0x4B}, {0x08028A9C, 0x4E}, {0x08028AAC, 0x4F}, {0x08028ABC, 0x50},
        {0x08028ACC, 0x55}, {0x08028AEC, 0x51}, {0x08028AFC, 0x52}, {0x08028B0C, 0x53},
        {0x08028B1C, 0x54}, {0x08028B4C, 0x5B}, {0x08028B56, 0x64}, {0x08028B60, 0x6C},
        {0x08028B70, 0x70}, {0x08028B80, 0x69}, {0x08028B90, 0x6B}, {0x08028BA8, 0x7A},
        {0x08028BB8, 0x7B}, {0x08028BE8, 0x89},
        /* item effect (ActionStaffDoorChestUseItem) */
        {0x0802FE6C, 0x4B}, {0x0802FE74, 0x51}, {0x0802FE84, 0x4F}, {0x0802FE8C, 0x50},
        {0x0802FE94, 0x55}, {0x0802FEA4, 0x54}, {0x0802FEBC, 0x70}, {0x0802FEC4, 0x6C},
        {0x0802FECE, 0x6D}, {0x0802FEE6, 0x69}, {0x0802FEEC, 0x64}, {0x0802FF40, 0x5B},
        {0x0802FF50, 0x7A}, {0x0802FF58, 0x7B}, {0x0802FF68, 0x7D},
        /* staff target (DoItemUse) */
        {0x08028F94, 0x4B}, {0x08028F9C, 0x4E}, {0x08028FAC, 0x55}, {0x08028FBC, 0x50},
        {0x08028FCC, 0x51}, {0x08028FD4, 0x52}, {0x08028FDC, 0x53}, {0x08029004, 0x54},
        {0x08029014, 0x4F}, {0x0802901C, 0x7A}, {0x0802902C, 0x7B}, {0x08029040, 0x56},
        /* staff animation (EfxCheckStaffType) */
        {0x0807269C, 0x4B}, {0x080726A0, 0x51},
        /* stat booster (ApplyStatBoostItem) */
        {0x0802F8DC, 0x5D}, {0x0802F8E0, 0x5F}, {0x0802F8E4, 0x5B}, {0x0802F8E8, 0x60},
        {0x0802F8EC, 0x5E}, {0x0802F8F0, 0x61}, {0x0802F8F4, 0x62}, {0x0802F8F8, 0x63},
        {0x0802F8FC, 0x5C}, {0x0802F900, CC_ITEM_MAGIC_BOOSTER},
    };
    const u32 *handlers = GBA_GET(const u32 *, table);
    u32 handler;
    unsigned i;

    if (itemId < 0 || itemId > 0xFE)
        return 0;

    handler = handlers[itemId] & ~1u;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (cases[i].handler == handler)
            return cases[i].item;
    }
    return 0;
}

static u32 CcRead32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static u16 CcRead16(const u8 *p)
{
    return (u16)(p[0] | (p[1] << 8));
}


/* ---- Combat arts and Capture (0x08B4F629.. / 0x08B4BDB1) ---- */

void CcResetAttackState(void)
{
    gCcCombatArt = CC_ART_NONE;
    if (gActiveUnit)
        gActiveUnit->state &= ~US_CC_CAPTURING;
}

static u8 CcStartAttack(struct MenuProc *menu, struct MenuItemProc *menuItem, u8 art)
{
    gCcCombatArt = art;
    return UnitActionMenu_Attack(menu, menuItem);
}

u8 CcAttackCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    CcResetAttackState();
    return CcStartAttack(menu, menuItem, CC_ART_NONE);
}

static u8 CcArtUsability(const struct MenuItemDef *def, int number, u8 skill)
{
    if ((gActiveUnit->state & US_HAS_MOVED) || !CcSkillTester(gActiveUnit, skill))
        return MENU_NOTSHOWN;
    return AttackCommandUsability(def, number) == MENU_ENABLED ? MENU_ENABLED : MENU_NOTSHOWN;
}

u8 CcLungeCommandUsability(const struct MenuItemDef *def, int number)
{
    return CcArtUsability(def, number, CC_SKILL_LUNGE);
}

u8 CcStunCommandUsability(const struct MenuItemDef *def, int number)
{
    return CcArtUsability(def, number, CC_SKILL_STUN);
}

u8 CcQuickRainCommandUsability(const struct MenuItemDef *def, int number)
{
    return CcArtUsability(def, number, CC_SKILL_QUICK_RAIN);
}

u8 CcLungeCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    CcResetAttackState();
    return CcStartAttack(menu, menuItem, CC_ART_LUNGE);
}

u8 CcStunCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    CcResetAttackState();
    return CcStartAttack(menu, menuItem, CC_ART_STUN);
}

u8 CcQuickRainCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    CcResetAttackState();
    return CcStartAttack(menu, menuItem, CC_ART_QUICK_RAIN);
}

u8 CcCaptureCommandUsability(const struct MenuItemDef *def, int number)
{
    int i;

    (void)def; (void)number;
    gActiveUnit->state &= ~US_CC_CAPTURING;

    if ((gActiveUnit->state & (US_HAS_MOVED | US_RESCUING | US_IN_BALLISTA)) || !CheckFlag(0x85))
        return MENU_NOTSHOWN;

    for (i = 0; i < UNIT_ITEM_COUNT && gActiveUnit->items[i]; i++) {
        int item = gActiveUnit->items[i];

        if (!CanUnitUseWeapon(gActiveUnit, item) || GetItemMinRange(item) != 1)
            continue;
        CcMakeTargetListForCapture(gActiveUnit);
        if (GetSelectTargetCount() != 0)
            return MENU_ENABLED;
    }
    return MENU_NOTSHOWN;
}

u8 CcCaptureCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    CcResetAttackState();
    gActiveUnit->state |= US_CC_CAPTURING;
    return CcStartAttack(menu, menuItem, CC_ART_NONE);
}

/* 0x08B4BFF0: a captor that downs its target carries it instead of killing it. */
bool CcTryCapture(struct Unit *actor, struct Unit *target)
{
    if (!UNIT_IS_VALID(actor) || !(actor->state & US_CC_CAPTURING))
        return false;

    actor->state &= ~US_CC_CAPTURING;
    if (!UNIT_IS_VALID(target) || actor->curHP <= 0 || target->curHP != 0)
        return false;

    UnitRescue(actor, target);
    return true;
}

/* ---- Leyline (0x08B39DA9 / 0x08B39E05): trap type 6 runs an event once. ---- */
u8 CcLeylineCommandUsability(const struct MenuItemDef *def, int number)
{
    struct Trap *trap;

    (void)def; (void)number;
    if (gActiveUnit->state & (US_RESCUED | US_HAS_MOVED))
        return MENU_NOTSHOWN;
    trap = GetTrapAt(gActiveUnit->xPos, gActiveUnit->yPos);
    return trap && trap->type == 6 ? MENU_ENABLED : MENU_NOTSHOWN;
}

u8 CcLeylineCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    struct Trap *trap = GetTrapAt(gActiveUnit->xPos, gActiveUnit->yPos);

    (void)menu; (void)menuItem;
    if (trap) {
        u32 event = GBA_GET(const u32 *, 0x0942F224u)[trap->extra];
        CallEvent(GBA_GET(const u16 *, event), 0);
        RemoveTrap(trap);
    }
    gActionData.unitActionType = UNIT_ACTION_WAIT;
    return CC_MENU_DONE;
}

/* ---- Stairs (0x08B3D6F5 / 0x08B3D79D): paired location events, command 0x22. ---- */
EWRAM_DATA static u16 sCcStairsTurn[0x100] = {0};

static bool CcFindStairs(int x, int y, int *outX, int *outY)
{
    const u8 *list = GBA_GET(const u8 *,
        GetChapterEventDataPointer(gPlaySt.chapterIndex)->locationBasedEvents);
    const u8 *here, *entry;

    if (!list)
        return false;

    for (here = list; CcRead16(here); here += 12) {
        if (here[10] == 0x22 && here[8] == x && here[9] == y)
            break;
    }
    if (!CcRead16(here))
        return false;

    for (entry = list; CcRead16(entry); entry += 12) {
        if (entry[10] == 0x22 && entry[2] == here[2] && (entry[8] != x || entry[9] != y)) {
            *outX = entry[8];
            *outY = entry[9];
            return true;
        }
    }
    return false;
}

u8 CcStairsCommandUsability(const struct MenuItemDef *def, int number)
{
    int x, y, id;

    (void)def; (void)number;
    if (sCcStairsTurn[(u8)gActiveUnit->index] == CC_TURN_STAMP ||
        (gActiveUnit->state & (US_RESCUING | US_HAS_MOVED)) ||
        !CcFindStairs(gActionData.xMove, gActionData.yMove, &x, &y))
        return MENU_NOTSHOWN;

    for (id = 1; id < 0xC0; id++) {
        struct Unit *unit = GetUnit(id);
        if (UNIT_IS_VALID(unit) && !(unit->state & US_UNAVAILABLE) &&
            unit->xPos == x && unit->yPos == y)
            return MENU_DISABLED;
    }
    return MENU_ENABLED;
}

u8 CcStairsCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    int x, y;

    if (menuItem->availability == MENU_DISABLED) {
        MenuFrozenHelpBox(menu, 0x0EE1);
        return MENU_ACT_SND6B;
    }
    if (!CcFindStairs(gActionData.xMove, gActionData.yMove, &x, &y))
        return MENU_ACT_SND6B;

    gActionData.xMove = x;
    gActionData.yMove = y;
    gActionData.unitActionType = UNIT_ACTION_WAIT;
    gActiveUnit->xPos = x;
    gActiveUnit->yPos = y;
    sCcStairsTurn[(u8)gActiveUnit->index] = CC_TURN_STAMP;
    CallEvent(GBA_GET(const u16 *, 0x08B3D910u), 0);
    return CC_MENU_DONE;
}

/* ---- Promote (0x080F8665 / 0x080F8719) ---- */
u8 CcPromoteCommandUsability(const struct MenuItemDef *def, int number)
{
    const u8 *branches;
    const u8 *row;
    u8 result = MENU_NOTSHOWN;
    int classId;

    (void)def; (void)number;
    if (!gActiveUnit || !gActiveUnit->pClassData)
        return MENU_NOTSHOWN;

    classId = gActiveUnit->pClassData->number;
    branches = GBA_GET(const u8 *, GBA_GET(const u32 *, 0x080CC7D0u)[0]);
    if (!CcRead16(branches + 2 * classId))
        return MENU_NOTSHOWN;

    for (row = GBA_GET(const u8 *, 0x09B9E200u);
         CcRead32(row) != 0xFFFFFFFFu || CcRead32(row + 4) != 0xFFFFFFFFu; row += 8) {
        if (row[0] && row[0] != gActiveUnit->pCharacterData->number)
            continue;
        if (row[1] && row[1] != classId)
            continue;
        if (row[2] && row[2] > gActiveUnit->level)
            continue;
        if (row[3] != 0xFF && (gPlaySt.chapterIndex < row[3] || gPlaySt.chapterIndex > row[4]))
            continue;
        if (CcRead16(row + 6) && !CheckFlag(CcRead16(row + 6)))
            continue;
        result = (row[5] & 1) ? MENU_NOTSHOWN : MENU_ENABLED;
    }
    return result;
}

u8 CcPromoteCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    (void)menu; (void)menuItem;
    /* The event's first ASMC sets the unit action. */
    CallEvent(GBA_GET(const u16 *, 0x080F864Cu), 1);
    return CC_MENU_DONE;
}

/* ---- Item menu entry 0x0505 (0x0815D7D5 / 0x0815D721 / 0x0815D609):
 * 12-byte rows {item, char, class, hp%, u16 flag, u16 name, u32 event}. ---- */
static const u8 *CcFindItemEvent(struct Unit *unit)
{
    int item = unit->items[gActionData.itemSlotIndex] & 0xFF;
    const u8 *row = GBA_GET(const u8 *, 0x09F0B010u);

    for (; CcRead32(row) || CcRead32(row + 4) || CcRead32(row + 8); row += 12) {
        u16 flag = CcRead16(row + 4);

        if (row[0] != item || (flag && !CheckFlag(flag)))
            continue;
        if (row[1] && row[1] != unit->pCharacterData->number)
            continue;
        if (row[2] && row[2] != unit->pClassData->number)
            continue;
        if (row[3]) {
            int left = unit->curHP * 100;
            int percent = 0;

            do {
                percent++;
                left -= unit->maxHP;
            } while (left > unit->maxHP);
            if (percent - 1 > row[3])
                continue;
        }
        return row;
    }
    return NULL;
}

u8 CcItemEventUsability(const struct MenuItemDef *def, int number)
{
    (void)def; (void)number;
    return CcFindItemEvent(gActiveUnit) ? MENU_ENABLED : MENU_NOTSHOWN;
}

int CcItemEventDraw(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    const u8 *row = CcFindItemEvent(gActiveUnit);
    int msg = row && CcRead16(row + 6) ? CcRead16(row + 6) : menuItem->def->nameMsgId;

    Text_SetColor(&menuItem->text, menuItem->availability == MENU_DISABLED
        ? TEXT_COLOR_SYSTEM_GRAY : menuItem->def->color);
    Text_DrawString(&menuItem->text, GetStringFromIndex(msg));
    PutText(&menuItem->text,
        BG_GetMapBuffer(menu->frontBg) + TILEMAP_INDEX(menuItem->xTile, menuItem->yTile));
    return 0;
}

u8 CcItemEventEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    const u8 *row = CcFindItemEvent(gActiveUnit);
    int slot = gActionData.itemSlotIndex;

    (void)menu; (void)menuItem;
    if (!row)
        return MENU_ACT_SND6B;

    ClearBg0Bg1();
    SetTextFont(NULL);
    ResetTextFont();
    CallEvent(GBA_GET(const u16 *, CcRead32(row + 8)), 1);
    gActiveUnit->items[slot] = GetItemAfterUse(gActiveUnit->items[slot]);
    UnitRemoveInvalidItems(gActiveUnit);
    gActionData.unitActionType = UNIT_ACTION_TRADED;
    EndAllMenus();
    return CC_MENU_DONE | MENU_ACT_ENDFACE;
}

/* ---- AoE (0x0812BD81 / 0x0812BDA9). Spells are 16-byte rows at 0x0812C6F8:
 * char, class, level, item, u16 flag, two ASM predicates (unused), HP cost,
 * flags, min/max power, min/max range, template, index.
 * Flags: 1 heal, 2 friendly fire, 4 flat power, 8 magic, 0x10 vs Res,
 * 0x20 uses the item, 0x40 before moving only, 0x80 non-lethal.
 * The shipped rows all require character 0xFF, so CC never shows the command. */
#define CC_ADDR_AOE_SPELLS    0x0812C6F8u
#define CC_ADDR_AOE_TEMPLATES 0x0812B800u
#define CC_AOE_SPELL_COUNT    10

EWRAM_DATA static u8 sCcAoeSpell = 0;
EWRAM_DATA static s8 sCcAoeCursorX = 0;
EWRAM_DATA static s8 sCcAoeCursorY = 0;
EWRAM_DATA static u8 sCcAoeRotation = 0;

static const u8 *CcAoeSpell(int index)
{
    return GBA_GET(const u8 *, CC_ADDR_AOE_SPELLS + 16 * index);
}

static bool CcAoeSpellUsable(const u8 *spell)
{
    int i;

    if ((spell[9] & 0x40) && gActionData.moveCount)
        return false;
    if (spell[0] && spell[0] != gActiveUnit->pCharacterData->number)
        return false;
    if (spell[1] && spell[1] != gActiveUnit->pClassData->number)
        return false;
    if (spell[2] && spell[2] > gActiveUnit->level)
        return false;
    if (CcRead16(spell + 4) && !CheckFlag(CcRead16(spell + 4)))
        return false;
    if (spell[3]) {
        for (i = 0; i < UNIT_ITEM_COUNT; i++) {
            if ((gActiveUnit->items[i] & 0xFF) == spell[3])
                break;
        }
        if (i == UNIT_ITEM_COUNT)
            return false;
    }
    return !spell[8] || gActiveUnit->curHP > spell[8];
}

u8 CcAoeCommandUsability(const struct MenuItemDef *def, int number)
{
    int i;

    (void)def; (void)number;
    for (i = 0; i < CC_AOE_SPELL_COUNT; i++) {
        if (CcAoeSpellUsable(CcAoeSpell(i)))
            return MENU_ENABLED;
    }
    return MENU_NOTSHOWN;
}

/* Template: width, height, centre x, centre y, then width*height cells. */
static bool CcAoeCovers(const u8 *spell, int cx, int cy, int x, int y)
{
    const u32 *templates = GBA_GET(const u32 *, CC_ADDR_AOE_TEMPLATES);
    const u8 *shape = GBA_GET(const u8 *, templates[spell[14] * 4 + sCcAoeRotation]);
    int dx = x - cx + shape[2];
    int dy = y - cy + shape[3];

    return dx >= 0 && dy >= 0 && dx < shape[0] && dy < shape[1] && shape[4 + dy * shape[0] + dx];
}

static void CcAoeShowArea(const u8 *spell)
{
    int x, y;

    BmMapFill(gBmMapMovement, -1);
    for (y = 0; y < gBmMapSize.y; y++) {
        for (x = 0; x < gBmMapSize.x; x++) {
            if (CcAoeCovers(spell, sCcAoeCursorX, sCcAoeCursorY, x, y))
                gBmMapMovement[y][x] = 1;
        }
    }
    HideMoveRangeGraphics();
    DisplayMoveRangeGraphics(3);
}

static void CcAoeExecute(const u8 *spell)
{
    int id, i;
    bool heal = spell[9] & 1;

    if (spell[8])
        gActiveUnit->curHP -= spell[8];

    if (spell[3] && (spell[9] & 0x20)) {
        for (i = 0; i < UNIT_ITEM_COUNT; i++) {
            if ((gActiveUnit->items[i] & 0xFF) == spell[3]) {
                gActiveUnit->items[i] = GetItemAfterUse(gActiveUnit->items[i]);
                UnitRemoveInvalidItems(gActiveUnit);
                break;
            }
        }
    }

    for (id = 1; id < 0xC0; id++) {
        struct Unit *target = GetUnit(id);
        bool allied;
        int power;

        if (!UNIT_IS_VALID(target) || (target->state & (US_UNAVAILABLE | US_RESCUED | US_HIDDEN)) ||
            !CcAoeCovers(spell, sCcAoeCursorX, sCcAoeCursorY, target->xPos, target->yPos))
            continue;

        /* Heals reach allies and damage reaches foes, unless flag 2 allows both. */
        allied = AreUnitsAllied(gActiveUnit->index, target->index);
        if (!(spell[9] & 2) && allied != heal)
            continue;

        power = spell[10] + ((spell[11] - spell[10]) * NextRN_100() + 50) / 100;
        if (!(spell[9] & 4))
            power += (spell[9] & 8) ? CcGetUnitMagicBase(gActiveUnit) : gActiveUnit->pow;

        if (heal) {
            int hp = target->curHP + power;
            target->curHP = hp > target->maxHP ? target->maxHP : hp;
            continue;
        }

        if (!(spell[9] & 4)) {
            power -= (spell[9] & 0x10) ? target->res : target->def;
            if (power < 1)
                power = 1;
        }

        if (target->curHP > power) {
            target->curHP -= power;
        } else if (spell[9] & 0x80) {
            target->curHP = 1;
        } else {
            target->curHP = 0;
            UnitKill(target);
        }
    }

    gActionData.unitActionType = UNIT_ACTION_WAIT;
    RefreshEntityBmMaps();
    RenderBmMap();
    RefreshUnitSprites();
}

static void CcAoeSelect_Init(ProcPtr proc)
{
    const u8 *spell = CcAoeSpell(sCcAoeSpell);

    (void)proc;
    BmMapFill(gBmMapRange, 0);
    MapAddInRange(gActiveUnit->xPos, gActiveUnit->yPos, spell[13], 1);
    MapAddInRange(gActiveUnit->xPos, gActiveUnit->yPos, spell[12] - 1, -1);
    sCcAoeCursorX = gActiveUnit->xPos;
    sCcAoeCursorY = gActiveUnit->yPos;
    CcAoeShowArea(spell);
}

static void CcAoeSelect_Loop(ProcPtr proc)
{
    const u8 *spell = CcAoeSpell(sCcAoeSpell);

    HandlePlayerCursorMovement();

    if (sCcAoeCursorX != gBmSt.playerCursor.x || sCcAoeCursorY != gBmSt.playerCursor.y) {
        sCcAoeCursorX = gBmSt.playerCursor.x;
        sCcAoeCursorY = gBmSt.playerCursor.y;
        CcAoeShowArea(spell);
    }

    if (gKeyStatusPtr->newKeys & A_BUTTON) {
        if (gBmMapRange[sCcAoeCursorY][sCcAoeCursorX]) {
            HideMoveRangeGraphics();
            PlaySoundEffect(SONG_SE_SYS_WINDOW_SELECT1);
            CcAoeExecute(spell);
            Proc_Break(proc);
            return;
        }
        PlaySoundEffect(SONG_6C);
    }

    if (gKeyStatusPtr->newKeys & B_BUTTON) {
        HideMoveRangeGraphics();
        PlaySoundEffect(SONG_SE_SYS_WINDOW_CANSEL1);
        SetCursorMapPosition(gActiveUnit->xPos, gActiveUnit->yPos);
        Proc_Start(gProcScr_BackToUnitMenu, PROC_TREE_3);
        Proc_Break(proc);
        return;
    }

    PutMapCursor(gBmSt.playerCursorDisplay.x, gBmSt.playerCursorDisplay.y, 1);
}

static struct ProcCmd CONST_DATA sProcScr_CcAoeSelect[] = {
    PROC_CALL(LockGame),
    PROC_CALL(CcAoeSelect_Init),
    PROC_SLEEP(1),
    PROC_REPEAT(CcAoeSelect_Loop),
    PROC_CALL(UnlockGame),
    PROC_END,
};

static u8 CcAoeSpellUsability(const struct MenuItemDef *def, int number)
{
    (void)def;
    return CcAoeSpellUsable(CcAoeSpell(number)) ? MENU_ENABLED : MENU_NOTSHOWN;
}

static u8 CcAoeSpellSelected(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    (void)menu;
    sCcAoeSpell = menuItem->itemNumber;
    ClearBg0Bg1();
    Proc_Start(sProcScr_CcAoeSelect, PROC_TREE_3);
    return CC_MENU_DONE;
}

#define CC_AOE_ITEM(i) \
    {"", 0x0F8D + (i), 0x0F8A, 0, 0x4E, CcAoeSpellUsability, 0, CcAoeSpellSelected, 0, 0, 0}

static CONST_DATA struct MenuItemDef sCcAoeMenuItems[] = {
    CC_AOE_ITEM(0), CC_AOE_ITEM(1), CC_AOE_ITEM(2), CC_AOE_ITEM(3), CC_AOE_ITEM(4),
    CC_AOE_ITEM(5), CC_AOE_ITEM(6), CC_AOE_ITEM(7), CC_AOE_ITEM(8), CC_AOE_ITEM(9),
    MenuItemsEnd
};

static CONST_DATA struct MenuDef sCcAoeMenuDef = {
    {1, 3, 8, 0}, 0, sCcAoeMenuItems, 0, 0, 0, MenuCancelSelect, MenuAutoHelpBoxSelect, MenuStdHelpBox
};

u8 CcAoeCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem)
{
    (void)menu; (void)menuItem;
    ClearBg0Bg1();
    StartOrphanMenu(&sCcAoeMenuDef);
    return MENU_ACT_SKIPCURSOR | MENU_ACT_END | MENU_ACT_SND6A;
}

/* 0x0812C141: unit s1 casts AoE spell s6 (rotation s7) at sB. */
#define CC_ADDR_AOE_EFFECTS 0x0812C7B8u /* 12-byte rows: ?, event @+4, song @+8 */

static void CcAoeCast_Effect(ProcPtr proc)
{
    const u8 *spell = CcAoeSpell(sCcAoeSpell);
    u32 event = CcRead32(GBA_GET(const u8 *, CC_ADDR_AOE_EFFECTS + 12 * spell[15]) + 4);
    struct CcMapFxProc *fx;

    if (!event)
        return;
    gEventSlots[2] = 0xFFFFFFFFu;
    fx = Proc_StartBlocking(sProcScr_CcMapFx, proc);
    fx->fx = *GBA_GET(const u32 *, event + 4); /* the event's SVAL s1 */
}

static void CcAoeCast_Apply(ProcPtr proc)
{
    (void)proc;
    CcAoeExecute(CcAoeSpell(sCcAoeSpell));
    sCcAoeRotation = 0;
}

static struct ProcCmd CONST_DATA sProcScr_CcAoeCast[] = {
    PROC_CALL(CcAoeCast_Effect),
    PROC_CALL(CcAoeCast_Apply),
    PROC_END,
};

static void CcAsmc_CastAoe(struct EventEngineProc *proc)
{
    struct Unit *unit = CcSlotUnit(1);

    if (!unit)
        return;

    gActiveUnit = unit;
    sCcAoeSpell = (u8)gEventSlots[6];
    if (sCcAoeSpell >= CC_AOE_SPELL_COUNT)
        return;
    sCcAoeRotation = (u8)gEventSlots[7] & 3;
    gEventSlots[3] = (u8)gEventSlots[7];
    sCcAoeCursorX = (u16)gEventSlots[0xB];
    sCcAoeCursorY = (u16)(gEventSlots[0xB] >> 16);
    gActionData.targetIndex = 0;
    gActionData.unitActionType = UNIT_ACTION_WAIT;
    gActionData.xOther = sCcAoeCursorX;
    gActionData.yOther = sCcAoeCursorY;

    CcAoeShowArea(CcAoeSpell(sCcAoeSpell));
    HideMoveRangeGraphics();
    Proc_StartBlocking(sProcScr_CcAoeCast, proc);
}

#endif /* FE8_GAME_CERULEAN */
