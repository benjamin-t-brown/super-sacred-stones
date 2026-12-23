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

/* Promotion branches ({class A, class B} per class id) come from the ROM: the
 * decomp's gPromoJidLut has no entry for CC classes (literal at 0x080CC7D0). */
#define CC_ADDR_PROMO_TABLE_PTR      0x080CC7D0u
#define gPromoJidLut                                                      \
    ((const u8 (*)[2])GBA_GET(const u8 *,                                 \
        GBA_GET(const u32 *, CC_ADDR_PROMO_TABLE_PTR)[0]))

/* Verified Cerulean Crescent skill IDs (from SkillDescTable at 0x08B418B4). */
#define CC_SKILL_NONE              0x00
#define CC_SKILL_ACROBAT           0x01
#define CC_SKILL_PASS              0x02
#define CC_SKILL_CANTO_PLUS        0x03
#define CC_SKILL_CANTO             0x0B
#define CC_SKILL_STUN              0x08
#define CC_SKILL_MIRACLE           0x25 /* Survive lethal hit with 1 HP if HP > 1 */
#define CC_SKILL_SWARP             0x27 /* Swap spots with an ally in Mag/2 range (text 0x0E47) */
#define CC_SKILL_INNER_POWER       0x28 /* +50 Hit/Crit for 3 turns and full heal (text 0x0E48) */
#define CC_SKILL_DEVOUR            0x2F /* On kill: +5 Def/Res (1 turn) and +1 Mov (cap +10) */
#define CC_SKILL_GALEFORCE         0x30 /* Second action upon defeating any enemy */
#define CC_SKILL_RENEWAL           0x31 /* Restore 30% max HP at start of turn */
#define CC_SKILL_DANCE             0x2E /* Grants the Dance command */
#define CC_SKILL_LUNGE             0x53 /* Swap places with opponent after combat */
#define CC_SKILL_WILL_TO_LIVE      0x54 /* Adjacent enemies have attack speed reduced to 0 */
#define CC_SKILL_QUICK_RAIN        0x6C /* Guarantee doubling but set hit to 70 */
#define CC_SKILL_ALTER_EGO         0x71 /* 2 forms, free switch, revive per chapter */
#define CC_SKILL_SHOVE             0x7A
#define CC_SKILL_SMITE             0x7B
#define CC_SKILL_LANDBOAT          0x80 /* Ride cannon, increased move, Drop Attack */
#define CC_SKILL_LEAD_BY_EXAMPLE   0x87 /* On kill: refresh adjacent allies once/turn */
#define CC_SKILL_PIVOT             0x88
#define CC_SKILL_REPOSITION        0x89
#define CC_SKILL_SWAP              0x8A
#define CC_SKILL_BREATH_OF_LIFE    0x8B /* After attacking, allies in 3 tiles heal 33% max HP */
#define CC_SKILL_SUPPLY            0x8F /* Access convoy anywhere (0x08B4F40D) */
#define CC_SKILL_MALEDICTION       0x9A /* Enemies in 3 tiles have halved Def/Res */
#define CC_SKILL_DIMENSIONS_AHEAD  0x9C /* Cannot be countered, but speed is 0 */
#define CC_SKILL_DECAY             0xBA /* Adjacent foes have weapon triangle disadvantage */
#define CC_SKILL_BLADE_DANCE       0xD0 /* Refresh an allied unit and self once per turn */
#define CC_SKILL_BLADE_BEAM        0xF3 /* Maximum range of swords increased by 3 */
#define CC_SKILL_AFTERIMAGE        0xF4 /* Costs 4 move; action/death returns to origin tile */
/* Chapter skills, batch 1: stat, damage, range and movement passives. */
#define CC_SKILL_PROVOKE            0x06
#define CC_SKILL_SAVIOR             0x07
#define CC_SKILL_DECAPITATE         0x1B
#define CC_SKILL_CERTAIN_BLOW       0x1E
#define CC_SKILL_CRIT_BOOST         0x2B
#define CC_SKILL_NULLIFY            0x40
#define CC_SKILL_BOW_RANGE_PLUS8    0x4D
#define CC_SKILL_BOW_RANGE_PLUS1    0x4E
#define CC_SKILL_BODY_SLAM          0x51
#define CC_SKILL_SCHEME             0x5B
#define CC_SKILL_KILLING_MACHINE    0x74
#define CC_SKILL_ANTICIPATION       0x94
#define CC_SKILL_ENCHANTED_AMMO     0x97
#define CC_SKILL_DRAGON_SKIN        0xAA
#define CC_SKILL_BIRD_OF_PREY       0xBD
#define CC_SKILL_OVERWHELM          0xBF
#define CC_SKILL_VERSATILE          0xC0
#define CC_SKILL_SHATTER            0xC4
#define CC_SKILL_AMPLIFY            0xC5
#define CC_SKILL_SURPRISE_ATTACK    0xC8
#define CC_SKILL_DARK_MIGHT         0xC9
#define CC_SKILL_SPELLSTEAL         0xCA
#define CC_SKILL_PHILOMATH          0xCE
#define CC_SKILL_INSIGHT            0xDB
#define CC_SKILL_INVINCIBLE         0xDC
#define CC_SKILL_TENACIOUS          0xE2
#define CC_SKILL_TOWER_SHIELD_PLUS  0xEF
#define CC_SKILL_INCORPOREAL        0xFE
/* Chapter skills, batch 2: battle order, hit procs, post-battle, turn start
 * and active/form skills. */
#define CC_SKILL_COUNTER            0x23
#define CC_SKILL_MUTATE             0x26
#define CC_SKILL_SUMMON_SPECTRE     0x2D /* Summon command without CA_SUMMON */
#define CC_SKILL_ASSIST             0x34 /* on summoned Logs */
#define CC_SKILL_PROJECTION         0x2A
#define CC_SKILL_IMMUNIZE           0x38
#define CC_SKILL_ADRENALINE         0x57
#define CC_SKILL_DRAGON_FORM        0x58
#define CC_SKILL_WAR_BALLAD         0x5E
#define CC_SKILL_THE_BEST           0x81 /* tested only by chapter events (HasSkill ASMC) */
#define CC_SKILL_DROP_ATTACK        0x83
#define CC_SKILL_CRESCENDO          0x8C
#define CC_SKILL_IMBUE              0x91
#define CC_SKILL_VANTAGE_PLUS       0x98
#define CC_SKILL_NEVER_STAND_ALONE  0x9B
#define CC_SKILL_FAST_TALKER        0x9D
#define CC_SKILL_ARMSMASTER         0xA6
#define CC_SKILL_INFANTRY_MARCH     0xAE
#define CC_SKILL_BANGER_ADVICE      0xAF
#define CC_SKILL_LOGMANCY           0xB1
#define CC_SKILL_UNDYING            0xCD
#define CC_SKILL_POWERSTAFF         0xD1
#define CC_SKILL_SUMMON_SELF        0xDD
#define CC_SKILL_ASSASSINATE        0xF9
#define CC_SKILL_BILEBITE           0xFA
/* Rally skills 0x44..0x4C (bit order in the ROM list at 0x08B5B290). */
#define CC_SKILL_ANY               0xFF
/* Skills granted by weapons (ItemData byte 0x23). */
#define CC_SKILL_WARY_FIGHTER       0x04
#define CC_SKILL_FRENZY             0x09
#define CC_SKILL_ASTRA              0x11
#define CC_SKILL_PARAGON            0x41
#define CC_SKILL_SAVAGE_BLOW        0x59
#define CC_SKILL_QUICK_DRAW         0x6E
#define CC_SKILL_ROCK_ON            0x72
#define CC_SKILL_SLOW_BURN          0x86
#define CC_SKILL_DAZZLE             0x8D
#define CC_SKILL_TRIANGLE_ADEPT     0x8E
#define CC_SKILL_POISON_STRIKE      0xB8
#define CC_SKILL_PERFECTIONIST      0xBE
#define CC_SKILL_CHARGE             0xC7
#define CC_SKILL_BLINDFIRE          0xF1
#define CC_ITEM_SANCTUARY           0xF8

struct BattleUnit;

/* Proc skill id of each battle hit (0 = none), read by the battle popups. */
void CcClearHitSkills(void);
void CcSetHitSkill(int hit, u8 skillId);
u8 CcGetHitSkill(int hit);
struct MenuItemDef;
struct MenuProc;
struct MenuItemProc;
struct SelectTarget;

/* Auto-Repair and custom weapon rules. */
bool CcIsAutoRepairItem(int itemId);
int CcGetItemMaxUses(int item);
u16 CcGetItemAfterUse(int item);
void CcApplyMagicWeaponTable(struct BattleUnit *bu);
bool CcWeaponCannotDouble(const struct BattleUnit *bu);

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
/* Replace the unit's four learned skill slots (test harness). */
void CcSetLearnedSkills(struct Unit *unit, const int *skills, int count);

void CcApplyBattleStatModifiers(struct BattleUnit *unit, struct BattleUnit *opponent);
void CcApplyWeaponTriangleSkills(struct BattleUnit *attacker, struct BattleUnit *defender);
void CcApplyCanCounterSkills(struct BattleUnit *attacker, struct BattleUnit *defender);
void CcApplyMiracle(struct BattleUnit *defender, int prevHp);
void CcApplyPostCombatSkills(struct Unit *actor, struct Unit *target);
void CcOnTurnStart(int faction);
void CcGetUnitRangeBonus(struct Unit *unit, int item, int *minRange, int *maxRange);
int CcGetUnitMoveBonus(struct Unit *unit);
/* MapAddInBoundedRange with the unit's range skills applied to the item. */
void CcMapAddItemRange(struct Unit *unit, int x, int y, int item);
int CcGetUnitItemMinRange(struct Unit *unit, int item);
int CcGetUnitItemMaxRange(struct Unit *unit, int item);
/* Copy of a movement cost table with every traversable terrain costing 1. */
const s8 *CcGetAcrobatMovCost(const s8 *cost);
/* Healing staff users with Versatile also heal themselves. */
void CcApplyStaffSelfHeal(int amount);
void CcApplyLeadByExample(struct Unit *actor, const struct Unit *target);
int CcApplyParagon(struct Unit *unit, int exp);
int CcGetBattleMagic(struct Unit *unit);
int CcGetUnitMagicBase(struct Unit *unit);
int CcGetUnitMagicMax(struct Unit *unit);
int CcGetUnitMagicGrowth(struct Unit *unit);
void CcUnitLoadMagic(struct Unit *unit);
void CcUnitAutolevelMagic(struct Unit *unit, int levelCount);
void CcUnitClampMagic(struct Unit *unit);
void CcUnitPromoteMagic(struct Unit *unit);
void CcWriteGameSaveMagic(int slot);
void CcReadGameSaveMagic(int slot);
void CcCopyGameSaveMagic(int slotSrc, int slotDst);
void CcClearGameSaveMagic(int slot);
void CcWriteSuspendMagic(int slot);
void CcReadSuspendMagic(int slot);
int CcGetLeadershipStars(struct Unit *unit); /* 0xFF if the unit has none */
int CcGetTalkPartner(struct Unit *unit);     /* character id, 0 if none */

#define CC_ICON_LEADERSHIP_STAR 0xCA

/* Combat art of the pending attack (ROM byte 0x0203F101). */
enum { CC_ART_NONE = 0, CC_ART_LUNGE = 3, CC_ART_STUN = 4, CC_ART_QUICK_RAIN = 5 };
extern u8 gCcCombatArt;

/* Repointed item/staff dispatch tables: handler pointers indexed by item id. */
#define CC_ADDR_ITEM_USABILITY_DISPATCH 0x098231D0u
#define CC_ADDR_ITEM_EFFECT_DISPATCH    0x098235D0u
#define CC_ADDR_STAT_BOOSTER_DISPATCH   0x098239D0u
#define CC_ADDR_STAFF_TARGET_DISPATCH   0x099C7920u
#define CC_ADDR_STAFF_ANIM_DISPATCH     0x099D66BCu
#define CC_ITEM_MAGIC_BOOSTER           0xBF
int CcDispatchItem(u32 table, int itemId);

/* Item-range driven staff target lists (ROM 0x08B3E849..0x08B3E8A9). */
void CcSetStaffItem(int item);
void CcMakeStaffHealList(struct Unit *unit);
void CcMakeStaffRestoreList(struct Unit *unit);
void CcMakeStaffRescueList(struct Unit *unit);
void CcMakeStaffSilenceList(struct Unit *unit);
void CcMakeStaffSleepList(struct Unit *unit);
void CcMakeStaffBerserkList(struct Unit *unit);
void CcMakeStaffWarpList(struct Unit *unit);
void CcMakeTargetListForCapture(struct Unit *unit);

bool CcTryCapture(struct Unit *actor, struct Unit *target);
void CcResetAttackState(void);
u8 CcAttackCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcLungeCommandUsability(const struct MenuItemDef *def, int number);
u8 CcLungeCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcStunCommandUsability(const struct MenuItemDef *def, int number);
u8 CcStunCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcQuickRainCommandUsability(const struct MenuItemDef *def, int number);
u8 CcQuickRainCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcCaptureCommandUsability(const struct MenuItemDef *def, int number);
u8 CcCaptureCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcLeylineCommandUsability(const struct MenuItemDef *def, int number);
u8 CcLeylineCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcStairsCommandUsability(const struct MenuItemDef *def, int number);
u8 CcStairsCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcPromoteCommandUsability(const struct MenuItemDef *def, int number);
u8 CcPromoteCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcAoeCommandUsability(const struct MenuItemDef *def, int number);
u8 CcAoeCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcItemEventUsability(const struct MenuItemDef *def, int number);
int CcItemEventDraw(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcItemEventEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);

/* Batch 2 hooks. */
/* Unused BattleHit attribute bit: Counter reflected this hit's damage. */
#define CC_HIT_ATTR_COUNTER (1 << 17)
int CcCounterDamage(int damage, int attackerHp);
void CcApplyBattleOrder(struct BattleUnit **first, struct BattleUnit **second);
bool CcAssassinates(struct BattleUnit *unit);
void CcOnBattleHit(struct BattleUnit *attacker, struct BattleUnit *defender, int damage);
/* Grants any second action once the unit's action is over; true if granted. */
bool CcApplyPostAction(struct Unit *unit);
void CcOnChapterEnd(void);
bool CcUnitCanRefreshBySkill(struct Unit *unit);
void CcApplyRefreshSkills(struct Unit *actor, struct Unit *target);
bool CcCanRideLandboat(const struct Unit *unit);
bool CcCanExitLandboat(const struct Unit *unit);
bool CcOnRideLandboat(struct Unit *unit);
bool CcOnExitLandboat(struct Unit *unit);

bool CcUnitHasCantoPlus(struct Unit *unit);
bool CcUnitHasCanto(struct Unit *unit);
bool CcPhilomathWindCanto(struct Unit *unit);

bool CcCanShoveUnit(struct Unit *shover, struct Unit *target);
void CcMakeTargetListForShove(struct Unit *unit);
u8 CcShoveCommandUsability(const struct MenuItemDef *def, int number);
u8 CcShoveCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcShoveSelection_OnSelect(ProcPtr proc, struct SelectTarget *target);
s8 CcActionShove(ProcPtr proc);

extern struct SelectInfo CONST_DATA gSelectInfo_CcShove;

u8 CcSmiteCommandUsability(const struct MenuItemDef *def, int number);
u8 CcSmiteCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
s8 CcActionSmite(ProcPtr proc);
u8 CcPivotCommandUsability(const struct MenuItemDef *def, int number);
u8 CcPivotCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
s8 CcActionPivot(ProcPtr proc);
u8 CcRepositionCommandUsability(const struct MenuItemDef *def, int number);
u8 CcRepositionCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
s8 CcActionReposition(ProcPtr proc);
u8 CcSwapCommandUsability(const struct MenuItemDef *def, int number);
u8 CcSwapCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
s8 CcActionSwap(ProcPtr proc);
u8 CcEscapeCommandUsability(const struct MenuItemDef *def, int number);
u8 CcEscapeCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcArriveCommandUsability(const struct MenuItemDef *def, int number);
u8 CcArriveCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcRallyCommandUsability(const struct MenuItemDef *def, int number);
u8 CcRallyCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcSwarpCommandUsability(const struct MenuItemDef *def, int number);
u8 CcSwarpCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
int CcSwarpCommandRange(struct MenuProc *menu, struct MenuItemProc *menuItem);
int CcSwarpCommandRangeHide(struct MenuProc *menu, struct MenuItemProc *menuItem);
s8 CcActionSwarp(ProcPtr proc);
u8 CcSpecialCommandUsability(const struct MenuItemDef *def, int number);
int CcSpecialCommandDraw(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcSpecialCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);
u8 CcMapMenuTTurnsCommandEffect(struct MenuProc *menu, struct MenuItemProc *menuItem);

#endif /* FE8_GAME_CERULEAN */

// True for the menu built by a cutscene's choice-menu ASMC.
struct MenuDef;
_Bool CcIsChoiceMenuDef(const struct MenuDef *def);

#endif /* GUARD_CC_SKILLS_H */
