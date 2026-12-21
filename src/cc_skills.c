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
#include "bmudisp.h"
#include "mu.h"
#include "playerphase.h"
#include "uimenu.h"
#include "uiselecttarget.h"
#include "bmtarget.h"
#include "bb.h"
#include "fontgrp.h"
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

int CcGetBattleMagic(struct Unit *unit)
{
    if (!UNIT_IS_VALID(unit) || !unit->pClassData)
        return 0;

    /* The ROM's split magic bases and the equipped item's Mag bonus. */
    const s8 *characters = GBA_GET(const s8 *, 0x08B2C124);
    const s8 *classes = GBA_GET(const s8 *, 0x08B2C324);
    const s8 *bonuses = (const s8 *)GetItemStatBonuses(GetUnitEquippedWeapon(unit));
    return characters[2 * UNIT_CHAR_ID(unit)] + classes[4 * UNIT_CLASS_ID(unit)] +
           (bonuses ? bonuses[9] : 0);
}

static int CcCountLeadership(int faction)
{
    const u8 *table = GBA_GET(const u8 *, 0x09C057B8);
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

void CcApplyBattleStatModifiers(struct BattleUnit *unit, struct BattleUnit *opponent)
{
    enum {
        CC_SKILL_FENGYAN = 0x7E,
        CC_SKILL_SPEED_AURA = 0x54,
        CC_SKILL_DEFENSE_AURA = 0x9A,
    };
    bool duel = gBattleStats.config != BATTLE_CONFIG_BIT2 && opponent->unit.pClassData;
    int faction = UNIT_FACTION(&unit->unit);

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

        if (CcIsNearBattleSkill(unit, CC_SKILL_SPEED_AURA, true, 1))
            unit->battleSpeed = 0;
        if (CcIsNearBattleSkill(unit, CC_SKILL_DEFENSE_AURA, false, 3))
            unit->battleDefense >>= 1;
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

static const struct { u32 addr; void (*func)(struct EventEngineProc *); } sCcAsmcTable[] = {
    { 0x0800D390u, CcAsmc_CallGameOverEvent },
    { 0x08022738u, CcAsmc_SetActionWait },
    { 0x08026688u, CcAsmc_ResetUnitSprites },
    { 0x080F8514u, CcAsmc_ModifyGold },
    { 0x080FAE90u, CcAsmc_WriteMemory },
    { 0x080FAEC8u, CcAsmc_ReadMemory },
    { 0x08103300u, CcAsmc_GetUnitStatus },
    { 0x08B5CAACu, CcAsmc_LearnSkill },
    { 0x08B5CAD8u, CcAsmc_HasSkill },
    { 0x08B5CB04u, CcAsmc_ForgetSkill },
    { 0x08B89348u, CcAsmc_RemoveItemAll },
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

#endif /* FE8_GAME_CERULEAN */
