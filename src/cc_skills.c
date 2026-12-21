#ifdef FE8_GAME_CERULEAN

#include "global.h"
#include "cc_skills.h"
#include "bmbattle.h"
#include "bmitem.h"
#include "bmmap.h"
#include "bmphase.h"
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

    /*
     * Matches CC's SkillGetter at 0x08B40934: BWL slots for charId < 0x46.
     * In the native port, BWL bytes are initialized to 0 until a skill is
     * explicitly stored by future level-up/scroll hooks; we keep the slot
     * layout check guarded against non-skill vanilla stats.
     */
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

#endif /* FE8_GAME_CERULEAN */
