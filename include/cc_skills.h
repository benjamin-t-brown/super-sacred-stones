#ifndef GUARD_CC_SKILLS_H
#define GUARD_CC_SKILLS_H

#ifdef FE8_GAME_CERULEAN

#include "global.h"

/*
 * Cerulean Crescent v2.12 SkillSystem ROM tables (verified against ROM):
 *   - ClassSkillTable:    0x08B2AE20 (1 byte per classId)
 *   - PersonalSkillTable: 0x08B2AF20 (1 byte per charId)
 *   - SkillDescTable:     0x08B418B4 (u16 textId per skillId)
 */
#define CC_ADDR_CLASS_SKILL_TABLE    0x08B2AE20u
#define CC_ADDR_PERSONAL_SKILL_TABLE 0x08B2AF20u
#define CC_ADDR_SKILL_DESC_TABLE     0x08B418B4u

#define CC_BWL_MAX_CHAR_ID           0x46

/* Verified Cerulean Crescent skill IDs (from SkillDescTable at 0x08B418B4). */
#define CC_SKILL_NONE        0x00
#define CC_SKILL_ACROBAT     0x01
#define CC_SKILL_PASS        0x02
#define CC_SKILL_CANTO_PLUS  0x03
#define CC_SKILL_CANTO       0x0B
#define CC_SKILL_SHOVE       0x7A
#define CC_SKILL_SMITE       0x7B
#define CC_SKILL_LEAD_BY_EXAMPLE 0x87
#define CC_SKILL_PIVOT       0x88
#define CC_SKILL_REPOSITION  0x89
#define CC_SKILL_SWAP        0x8A
#define CC_SKILL_ANY         0xFF

struct BattleUnit;
struct MenuItemDef;
struct MenuProc;
struct MenuItemProc;
struct SelectTarget;

u8 CcGetPersonalSkill(int charId);
u8 CcGetClassSkill(int classId);
u16 CcGetSkillDescTextId(u8 skillId);
int CcGetUnitSkills(struct Unit *unit, u8 *outSkills, int maxSkills);
void CcDrawStatScreenSkills(struct Unit *unit);
void *CcLookupAsmc(u32 addr);
/* Skill icons live on icon sheet 1 (ROM 0x08B41AB4, 0x80 bytes each). */
#define CC_ADDR_SKILL_ICONS 0x08B41AB4u
#define CC_SKILL_ICON(id) (0x100 + (id))
bool CcSkillTester(struct Unit *unit, u8 skillId);

void CcApplyBattleStatModifiers(struct BattleUnit *unit, struct BattleUnit *opponent);
void CcApplyLeadByExample(struct Unit *actor, const struct Unit *target);
int CcGetBattleMagic(struct Unit *unit);

bool CcUnitHasCantoPlus(struct Unit *unit);
bool CcUnitHasCanto(struct Unit *unit);

bool CcCanShoveUnit(struct Unit *shover, struct Unit *target);
void CcMakeTargetListForShove(struct Unit *unit);
u8 CcShoveCommandUsability(const struct MenuItemDef *def, int number);
u8 CcShoveCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcShoveSelection_OnSelect(ProcPtr proc, struct SelectTarget *target);
s8 CcActionShove(ProcPtr proc);

extern struct SelectInfo CONST_DATA gSelectInfo_CcShove;

#endif /* FE8_GAME_CERULEAN */

#endif /* GUARD_CC_SKILLS_H */
