#ifdef FE8_GAME_CERULEAN

#include "global.h"
#include "cc_skills.h"
#include "bmmap.h"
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
