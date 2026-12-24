// SPDX-License-Identifier: GPL-3.0-or-later
#include "global.h"
#include "port_harness.h"
#include "bm.h"
#include "bmidoten.h"
#include "bmcontainer.h"
#include "bmio.h"
#include "bmitem.h"
#include "bmlib.h"
#include "bmmenu.h"
#include "bmmap.h"
#include "bmmind.h"
#include "bmsave.h"
#include "bmudisp.h"
#include "chapterdata.h"
#include "cgtext.h"
#include "eventinfo.h"
#include "eventscript.h"
#include "ekrbattle.h"
#include "fontgrp.h"
#include "gamecontrol.h"
#include "helpbox.h"
#include "mu.h"
#include "player_interface.h"
#include "playerphase.h"
#include "popup.h"
#include "prepscreen.h"
#include "rng.h"
#include "scene.h"
#include "statscreen.h"
#include "uimenu.h"
#include "uiselecttarget.h"
#include "worldmap.h"
#include "constants/chapters.h"
#include "constants/characters.h"
#include "constants/classes.h"
#include "constants/event-flags.h"
#include "constants/items.h"
#include "constants/worldmap.h"
#ifdef FE8_GAME_CERULEAN
#include "cc_skills.h"
#include "sio.h"
#endif
#ifdef REGION_EU
#include "port/eu.h"
#endif

// Adapter state belongs to the host even though this TU uses the game's ABI.
#pragma clang section bss="" data=""

extern struct ProcCmd gProcScr_TalkWaitForInput[];
extern struct ProcCmd gProcScr_TalkChoice[];
extern struct ProcCmd gProcScr_YesNoChoice[];
extern struct ProcCmd ProcScr_Popup2[];
extern struct ProcCmd gProcScr_SaveMenuPostChapter[];
extern struct ProcCmd gProcScr_FinScreen[];
struct FinScreenProc;
extern void Fin_Loop_KeyListener(struct FinScreenProc *proc);
extern _Bool Harness_MenuActive(void);
extern const struct MenuDef MenuDef_RouteSplit;
extern struct EventListCmdInfo gEventListCmdInfoTable[];
extern void sub_80B961C(ProcPtr proc, int node);
extern s8 CanUnitCrossTerrain(struct Unit *unit, int terrain);
extern const struct UnitDefinition UnitDef_Event_PrologueAlly[], UnitDef_Event_Ch1AllyReinforce[];
extern const struct UnitDefinition UnitDef_Event_Ch2Ally[], UnitDef_Event_Ch3Ally[];
extern const struct UnitDefinition UnitDef_088B75F8[];
extern const struct UnitDefinition UnitDef_088B4434[], UnitDef_088B4718[], UnitDef_088B4BD4[];
extern const struct UnitDefinition UnitDef_088B4BFC[], UnitDef_088B5914[];
extern const struct UnitDefinition UnitDef_088B80BC[], UnitDef_088C269C[];
extern const struct UnitDefinition UnitDef_088B898C[], UnitDef_088B8644[];
extern const struct UnitDefinition UnitDef_088C2FB0[], UnitDef_088C3050[];
extern const struct UnitDefinition UnitDef_088B9CCC[], UnitDef_088C401C[], UnitDef_088C47BC[];
extern const struct UnitDefinition UnitDef_088BA5D0[], UnitDef_088C4AB4[], UnitDef_088C5288[];
extern const struct UnitDefinition UnitDef_088BAF10[], UnitDef_088BAEC0[];
extern const struct UnitDefinition UnitDef_088BBCAC[], UnitDef_088C646C[], UnitDef_088BE164[];

extern void Port_Log(const char *, ...);
extern uint16_t Harness_AutoKeys(uint16_t keys);
extern _Bool Harness_AutoAdvance(void);

static _Bool sWarpPending;
static _Bool sWinQueued;
static _Bool sInterlude;
static int sChapter = -1;
#ifndef FE8_GAME_CERULEAN
static _Bool sVerifyRecruit[256];
#endif
struct Proc *sHarnessActiveProc;
static struct {
    _Bool active, seen;
    int kind, turn, faction;
    const EventListScr *entry;
} sTrigger;

static _Bool RomPointer(const void *ptr)
{
#ifdef FE8_VITA
    // ROM pointers from table entries use the native section-relative storage.
    uintptr_t p = (uintptr_t)ptr;
    uintptr_t base = (uintptr_t)gPortRom;
    return (p >= base && p < base + sizeof(gPortRom)) ||
           (p >= 0x08000000 && p < 0x0a000000);
#else
    return (uintptr_t)ptr >= 0x08000000 && (uintptr_t)ptr < 0x0a000000;
#endif
}

static _Bool Playable(int chapter)
{
#ifdef FE8_GAME_CERULEAN
    if (chapter < 0 || chapter > CHAPTER_4E)
        return false;
#else
    // The rows after the two chapter 11 maps are cutscene maps. Frelia
    // itself is entered through the story and has no controllable battle.
    if (chapter < 0 || chapter > CHAPTER_I_11 || chapter == CHAPTER_CASTLE_FRELIA)
        return false;
#endif

    const struct ROMChapterData *data = GetROMChapterStruct(chapter);
    if (!data->map.mainLayerId || !RomPointer(GetChapterMapPointer(chapter)) || !data->mapEventDataId)
        return false;

    const struct ChapterEventGroup *events = GetChapterEventDataPointer(chapter);
    return RomPointer(events) && RomPointer(GBA_GET(const void *, events->beginningSceneEvents)) &&
           RomPointer(GBA_GET(const void *, events->endingSceneEvents));
}

static int ChapterRoute(int chapter)
{
    if ((chapter >= CHAPTER_E_9 && chapter <= CHAPTER_E_21X) || chapter == CHAPTER_E_11)
        return CHAPTER_MODE_EIRIKA;
    if ((chapter >= CHAPTER_I_9 && chapter <= CHAPTER_I_21X) || chapter == CHAPTER_I_11)
        return CHAPTER_MODE_EPHRAIM;
    return HARNESS_UNSET;
}

_Bool Harness_GameValidate(const HarnessStart *start)
{
#ifndef REGION_EU
    if (start->language > 0) {
        Harness_Fail(2, "$.start.language must be en for the US ROM");
        return false;
    }
#endif
    if (start->chapter != HARNESS_UNSET && !Playable(start->chapter)) {
        Harness_Fail(2, "$.start.chapter_id %d does not identify a ROM-backed playable map", start->chapter);
        return false;
    }
    int route = ChapterRoute(start->chapter);
    if (route != HARNESS_UNSET && start->route != HARNESS_UNSET && start->route != route) {
        Harness_Fail(2, "$.start.route conflicts with chapter %d", start->chapter);
        return false;
    }
    return true;
}

static struct Unit *FindPid(int pid, int faction)
{
    for (int i = 1; i < 0xc0; ++i) {
        struct Unit *unit = GetUnit(i);
        if (UNIT_IS_VALID(unit) && UNIT_CHAR_ID(unit) == pid &&
            (faction == HARNESS_UNSET || (i & 0xc0) == faction))
            return unit;
    }
    return NULL;
}

static struct Unit *InitReserve(const struct UnitDefinition *definition)
{
    struct UnitDefinition copy = *definition;
    copy.allegiance = 0;
    copy.xPosition = copy.yPosition = copy.redaCount = 0;
    copy.genMonster = copy.itemDrop = 0;

    struct Unit *slot = GetFreeBlueUnit(&copy);
    if (!slot || (uint8_t)slot->index > UNIT_SAVE_AMOUNT_BLUE)
        return NULL;

    // Run the unit initialization used by LoadUnit without looking for roofs
    // in a map that might not have been initialized yet.
    ClearUnit(slot);
    UnitInitFromDefinition(slot, &copy);
    UnitLoadStatsFromChracter(slot, slot->pCharacterData);
    if (copy.autolevel) {
        UnitAutolevelRealistic(slot);
        UnitAutolevelWExp(slot, &copy);
    }
    FixROMUnitStructPtr(slot);
    UnitLoadSupports(slot);
    UnitCheckStatCaps(slot);
    slot->curHP = GetUnitMaxHp(slot);
    slot->state |= US_HIDDEN | US_NOT_DEPLOYED;
    slot->xPos = slot->yPos = -1;
    return slot;
}

static _Bool SeedUnits(const struct UnitDefinition *units, int chapter)
{
    for (; units->charIndex; ++units) {
        if (units->allegiance == FACTION_ID_BLUE &&
            !FindPid(units->charIndex, FACTION_BLUE) && !InitReserve(units)) {
            Harness_Fail(3, "chapter %d could not seed prerequisite PID %d", chapter, units->charIndex);
            return false;
        }
    }
    return true;
}

static _Bool SeedWarp(int chapter)
{
    // Chapter 1's LOAD2 only deploys Eirika and Seth if they are in the
    // roster already. Chapter 5x loads its own temporary party.
    if (chapter == CHAPTER_L_PROLOGUE || chapter == CHAPTER_L_5X)
        return true;
    if (!SeedUnits(UnitDef_Event_PrologueAlly, chapter))
        return false;
    if (chapter > CHAPTER_L_1 && !SeedUnits(UnitDef_Event_Ch1AllyReinforce, chapter))
        return false;
    if (chapter > CHAPTER_L_2 && !SeedUnits(UnitDef_Event_Ch2Ally, chapter))
        return false;
    if (chapter > CHAPTER_L_3 && !SeedUnits(UnitDef_Event_Ch3Ally, chapter))
        return false;
    if (chapter > CHAPTER_L_4 && !SeedUnits(UnitDef_088B4BD4, chapter))
        return false;
    if (ChapterRoute(chapter) == CHAPTER_MODE_EPHRAIM && !SeedUnits(UnitDef_088B75F8, chapter))
        return false;
    return true;
}

#ifdef FE8_GAME_CERULEAN
static _Bool SeedCcWarp(int chapter)
{
    // Sightseeing sends a fresh file to First Blood until its opening flag
    // is set. Run the rest of the requested map's opening normally.
    if (chapter == 0)
        SetFlag(0x78);
    gPlaySt.config.textSpeed = 3;
    gPlaySt.config.gameSpeed = 1;

    const struct UnitDefinition *units = GetChapterAllyUnitDataPointer();
    if (units && !SeedUnits(units, chapter))
        return false;

    // First Blood loads its own party. On later jumps the phase camera
    // expects the route leader to exist even on maps that leave them benched.
    if (chapter != 57) {
        int leader = GetPlayerLeaderPid();
        if (!FindPid(leader, FACTION_BLUE)) {
            const struct UnitDefinition reserve = {
                .charIndex = leader,
                .level = GetCharacterData(leader)->baseLevel,
            };
            if (!InitReserve(&reserve)) {
                Harness_Fail(3, "chapter %d could not seed leader PID %d", chapter, leader);
                return false;
            }
        }
    }
    return true;
}
#endif

void Harness_GameBoot(struct GameCtrlProc *proc)
{
    const HarnessStart *start = Harness_Options();
    if (!start || Harness_Status() || start->title)
        return;

    EnableKeyComboResetEN();
    GameControl_EnableSoundEffects(proc);

    bool fresh = !start->from_file && !start->resume_suspend;
    if (fresh)
        WriteNewGameSave(start->slot, start->difficulty == 2, CHAPTER_MODE_COMMON, start->difficulty != 0);

    if (start->resume_suspend) {
        if (!IsValidSuspendSave(SAVE_ID_SUSPEND)) {
            Harness_Fail(2, "$.save.slot %d has no valid suspend save", start->slot);
            return;
        }
        struct PlaySt suspended;
        ReadSuspendSavePlaySt(SAVE_ID_SUSPEND, &suspended);
        if (suspended.gameSaveSlot != (u8)start->slot) {
            Harness_Fail(2, "$.save.slot %d does not own the suspend save (written by slot %d)",
                         start->slot, suspended.gameSaveSlot);
            return;
        }
        ReadSuspendSave(SAVE_ID_SUSPEND);
    } else {
        struct SaveBlockInfo block;
        if (!IsSaveValid(start->slot) || !ReadSaveBlockInfo(&block, start->slot) ||
            block.kind != SAVEBLOCK_KIND_GAME) {
            Harness_Fail(2, "$.save.slot %d has no valid chapter save", start->slot);
            return;
        }
        ReadGameSave(start->slot);
        if (fresh)
            GmDataInit();
    }
    if (!fresh && start->difficulty != HARNESS_UNSET) {
        gPlaySt.config.controller = start->difficulty != 0;
        gPlaySt.chapterStateBits &= ~(PLAY_FLAG_HARD | PLAY_FLAG_TUTORIAL);
        if (start->difficulty == 2)
            gPlaySt.chapterStateBits |= PLAY_FLAG_HARD;
        if (start->difficulty == 0)
            gPlaySt.chapterStateBits |= PLAY_FLAG_TUTORIAL;
    }

    int chapter = start->chapter == HARNESS_UNSET ? gPlaySt.chapterIndex : start->chapter;
    // Frelia is a valid story save on the way to the route split.
    if (!Playable(chapter) && !(start->sweep && start->from_file && chapter == CHAPTER_CASTLE_FRELIA)) {
        Harness_Fail(2, "save slot %d has unsupported chapter %d", start->slot, chapter);
        return;
    }
    if (start->sweep && start->from_file) {
        if (gPlaySt.chapterStateBits & PLAY_FLAG_COMPLETE) {
            Harness_Fail(2, "save slot %d already completed the campaign", start->slot);
            return;
        }
        if (gPlaySt.chapterModeIndex != CHAPTER_MODE_COMMON && gPlaySt.chapterModeIndex != start->sweep_route) {
            Harness_Fail(2, "save slot %d is on a different campaign route", start->slot);
            return;
        }
    }
    int route = ChapterRoute(chapter);
    if (start->route != HARNESS_UNSET)
        gPlaySt.chapterModeIndex = start->route;
    else if (route != HARNESS_UNSET)
        gPlaySt.chapterModeIndex = route;

    gPlaySt.chapterIndex = chapter;
    if (start->gold != HARNESS_UNSET)
        SetPartyGoldAmount(start->gold);
    if (start->animations != HARNESS_UNSET)
        gPlaySt.config.animationType = start->animations ? PLAY_ANIMCONF_ON : PLAY_ANIMCONF_OFF;
    if (start->sweep && Harness_AutoAdvance()) {
        gPlaySt.config.textSpeed = 3;
        gPlaySt.config.gameSpeed = 1;
    }
#ifdef REGION_EU
    if (start->language != HARNESS_UNSET || fresh) {
        int language = start->language == HARNESS_UNSET ? EU_LANG_ENGLISH : start->language;
        SetLang(language);
        EuSaveLanguage(language);
        ResetText();
    }
    Harness_Language(GetLang());
#else
    Harness_Language(0);
#endif
    if (!start->resume_suspend) {
        SetLCGRNValue((u32)start->seed);
        InitRN(AdvanceGetLCGRNValue());
        StoreRNState(gGmMonsterRnState);
    }

    if (start->resume_suspend) {
        Proc_Goto(proc, 8);
        return;
    }
    if (!start->sweep) {
        int node = GetPlayChapterId(chapter);
        if (node >= 0)
            gGMData.nodes[node].state |= GM_NODE_STATE_CLEARED;
        sWarpPending = true;
        if (!start->from_file) {
#ifdef FE8_GAME_CERULEAN
            if (start->cc_chapter_jump ? !SeedCcWarp(chapter) : !SeedWarp(chapter))
#else
            if (!SeedWarp(chapter))
#endif
                return;
        }
    }
    Proc_Goto(proc, LGAMECTRL_EXEC_BM);
}

_Bool Harness_GameWarp(void)
{
    _Bool warp = sWarpPending;
    sWarpPending = false;
    return warp;
}

void Harness_GameEnter(int chapter)
{
    if (!Harness_Active())
        return;
    // The chapter 8 ending revisits Serafew for a flashback before the
    // Frelia audience and route choice. Neither map is a new battle.
#ifdef FE8_GAME_CERULEAN
    // A fresh file enters Sightseeing (0) only to be sent on to First Blood
    // (57) by its opening event, until that event's flag 0x78 is set.
    sInterlude = Harness_Options()->sweep && chapter == 0 && sChapter < 0 && !CheckFlag(0x78);
#else
    sInterlude = Harness_Options()->sweep &&
                 (chapter == CHAPTER_CASTLE_FRELIA ||
                  (chapter == CHAPTER_L_5 && (sChapter == CHAPTER_L_8 || (sChapter < 0 && CheckFlag(136)))));
#endif
    if (sInterlude) {
        Harness_InterludeStarted(chapter);
        return;
    }
    sChapter = chapter;
    sWinQueued = false;
    sTrigger.active = false;
    Harness_ChapterStarted(chapter, gPlaySt.chapterModeIndex, GetBattleMapKind());
}

#ifdef FE8_GAME_CERULEAN
void Harness_GameTitleReturn(void)
{
    // Waterfall (62) is the last map: its event returns to the title screen
    // after the credits and character endings.
    if (Harness_Active() && sChapter == 62)
        Harness_EndingFinished();
}
#endif

int Harness_GamePhase(void) { return gPlaySt.faction; }
int Harness_GameRoute(void) { return gPlaySt.chapterModeIndex; }
int Harness_GameTurnNumber(void) { return gPlaySt.chapterTurnNumber; }
void Harness_GameCursor(int *x, int *y)
{
    *x = gBmSt.playerCursor.x;
    *y = gBmSt.playerCursor.y;
}
void Harness_GameTurn(int turn) { gPlaySt.chapterTurnNumber = turn; }

#ifdef FE8_GAME_CERULEAN
void Harness_GameSetFlag(int flag) { SetFlag(flag); }
#endif

_Bool Harness_GameEventActive(void)
{
    return EventEngineExists() || BattleEventEngineExists() || Proc_Find(ProcScr_Popup) || Proc_Find(ProcScr_Popup2) ||
           Proc_Find(ProcScr_BrownTextBox) || Proc_Find(gProcScr_BoxDialogue) || IsTalkActive() || CgTextExists();
}

#ifdef FE8_GAME_CERULEAN
static _Bool sCcSkillsVerified;

static void Harness_CcVerifySkillsOnce(void)
{
    struct Unit *u1 = NULL;
    struct Unit *u2 = NULL;
    struct Unit *cantoTest = NULL;
    const struct CharacterData *origChar = NULL;
    u32 origState = 0;
    s8 origX = 0, origY = 0;
    int origAction = 0, origMove = 0;
    struct Unit *origActive = NULL;
    int i, tx, ty;
    int dx = 0, dy = 0;
    _Bool foundDest = false;

    if (sCcSkillsVerified || gPlaySt.chapterIndex != 57)
        return;

    sCcSkillsVerified = true;

    /* 1. Verify ROM SkillSystem table lookups. */
    if (CcGetPersonalSkill(1) != 0x87 || CcGetPersonalSkill(6) != CC_SKILL_CANTO_PLUS ||
        CcGetClassSkill(1) != 0x8F ||
        CcGetSkillDescTextId(CC_SKILL_CANTO_PLUS) != 0x0E24 ||
        CcGetSkillDescTextId(CC_SKILL_CANTO) != 0x0E2A ||
        CcGetSkillDescTextId(CC_SKILL_SHOVE) != 0x0E9A) {
        Harness_Fail(1, "CC SkillSystem ROM table check failed: p1=0x%02X p6=0x%02X c1=0x%02X dCP=0x%04X dC=0x%04X dSh=0x%04X",
                     CcGetPersonalSkill(1), CcGetPersonalSkill(6), CcGetClassSkill(1),
                     CcGetSkillDescTextId(CC_SKILL_CANTO_PLUS),
                     CcGetSkillDescTextId(CC_SKILL_CANTO),
                     CcGetSkillDescTextId(CC_SKILL_SHOVE));
        return;
    }
    Port_Log("CC_SKILLS PASS: ROM tables (p1=0x87, p6=0x03 Canto+, c1=0x8F, desc=0x0E24/0x0E2A/0x0E9A)");

    /* Find a live blue unit (Ellerie / charId 1 preferred) on the Chapter 57 map. */
    for (i = 1; i < FACTION_GREEN; i++) {
        struct Unit *u = GetUnit(i);
        if (!UNIT_IS_VALID(u) || (u->state & (US_DEAD | US_HIDDEN | US_RESCUED)))
            continue;
        if (!u1)
            u1 = u;
        else if (!u2)
            u2 = u;
    }
    if (!u1) {
        Harness_Fail(1, "CC SkillSystem check: no valid blue unit found in chapter 57");
        return;
    }

    /* 2. Verify Canto+ post-combat activation via PlayPhaseForceActiveUnitCanto. */
    cantoTest = u1;
    origActive = gActiveUnit;
    origChar = cantoTest->pCharacterData;
    origState = cantoTest->state;
    origAction = gActionData.unitActionType;
    origMove = gActionData.moveCount;

    gActiveUnit = cantoTest;
    cantoTest->pCharacterData = GetCharacterData(6); /* Reiker: personal skill Canto+ (0x03) */
    cantoTest->state &= ~(US_DEAD | US_HAS_MOVED | US_BIT16 | US_CANTOING);
    gActionData.unitActionType = UNIT_ACTION_COMBAT;
    gActionData.moveCount = 1;

    if (!CcSkillTester(cantoTest, CC_SKILL_CANTO_PLUS) || !CcUnitHasCantoPlus(cantoTest) || !CcUnitHasCanto(cantoTest)) {
        gActiveUnit = origActive;
        cantoTest->pCharacterData = origChar;
        cantoTest->state = origState;
        gActionData.unitActionType = origAction;
        gActionData.moveCount = origMove;
        Harness_Fail(1, "CC Canto+ SkillTester check failed for charId=6");
        return;
    }
    PlayPhaseForceActiveUnitCanto();
    if (!(cantoTest->state & US_CANTOING)) {
        gActiveUnit = origActive;
        cantoTest->pCharacterData = origChar;
        cantoTest->state = origState;
        gActionData.unitActionType = origAction;
        gActionData.moveCount = origMove;
        Harness_Fail(1, "CC Canto+ failed to set US_CANTOING after combat");
        return;
    }

    /* Verify non-Canto+ unit does NOT gain US_CANTOING after combat. */
    cantoTest->pCharacterData = GetCharacterData(1); /* Oriana/Ellerie: no Canto+ */
    cantoTest->state &= ~US_CANTOING;
    PlayPhaseForceActiveUnitCanto();
    if (cantoTest->state & US_CANTOING) {
        gActiveUnit = origActive;
        cantoTest->pCharacterData = origChar;
        cantoTest->state = origState;
        gActionData.unitActionType = origAction;
        gActionData.moveCount = origMove;
        Harness_Fail(1, "CC non-Canto+ unit unexpectedly gained US_CANTOING after combat");
        return;
    }
    cantoTest->pCharacterData = origChar;
    cantoTest->state = origState;
    gActionData.unitActionType = origAction;
    gActionData.moveCount = origMove;
    gActiveUnit = origActive;
    Port_Log("CC_CANTO_PLUS PASS: charId=6 triggers US_CANTOING after combat; charId=1 does not");

    /* 3. Verify Shove usability, Con check, target list, and tile displacement. */
    if (!u2) {
        Port_Log("CC_SHOVE SKIP: only 1 blue unit deployed on chapter 57 map_ready");
        return;
    }

    /* Use the heavier unit as shover so Con rule is satisfied, and check the reverse if gap > 2. */
    if (UNIT_CON(u1) < UNIT_CON(u2)) {
        struct Unit *tmp = u1;
        u1 = u2;
        u2 = tmp;
    }

    origX = u2->xPos;
    origY = u2->yPos;
    origActive = gActiveUnit;
    origState = u1->state;
    origAction = gActionData.unitActionType;

    /* Find an open adjacent tile around u1 whose next tile in the same direction is open and traversable by u2. */
    static const s8 kDirs[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    for (i = 0; i < 4; i++) {
        int ax = u1->xPos + kDirs[i][0];
        int ay = u1->yPos + kDirs[i][1];
        int bx = ax + kDirs[i][0];
        int by = ay + kDirs[i][1];
        if (ax >= 0 && ay >= 0 && ax < gBmMapSize.x && ay < gBmMapSize.y &&
            bx >= 0 && by >= 0 && bx < gBmMapSize.x && by < gBmMapSize.y &&
            gBmMapUnit[ay][ax] == 0 && gBmMapUnit[by][bx] == 0 &&
            !(gBmMapHidden[ay][ax] & HIDDEN_BIT_UNIT) &&
            !(gBmMapHidden[by][bx] & HIDDEN_BIT_UNIT) &&
            CanUnitCrossTerrain(u2, gBmMapTerrain[by][bx])) {
            dx = kDirs[i][0];
            dy = kDirs[i][1];
            foundDest = true;
            break;
        }
    }

    if (!foundDest) {
        Port_Log("CC_SHOVE SKIP: no open 2-tile push lane adjacent to unit %d (%d,%d)", u1->index, u1->xPos, u1->yPos);
        return;
    }

    tx = u1->xPos + dx;
    ty = u1->yPos + dy;
    u2->xPos = (s8)tx;
    u2->yPos = (s8)ty;
    RefreshEntityBmMaps();

    gActiveUnit = u1;
    u1->state &= ~(US_HAS_MOVED | US_IN_BALLISTA | US_CANTOING);
    if (CcShoveCommandUsability(NULL, 0) != MENU_ENABLED) {
        int con1 = UNIT_CON(u1), con2 = UNIT_CON(u2);
        int terr = gBmMapTerrain[ty + dy][tx + dx];
        int cross = CanUnitCrossTerrain(u2, terr);
        int mapUid = gBmMapUnit[ty][tx];
        u2->xPos = origX;
        u2->yPos = origY;
        u1->state = origState;
        gActiveUnit = origActive;
        RefreshEntityBmMaps();
        Harness_Fail(1, "CC Shove usability failed: u1=%d(con=%d,%d,%d) u2=%d(con=%d,%d,%d) mapUid=%d dest=(%d,%d) terr=%d cross=%d",
                     u1->index, con1, u1->xPos, u1->yPos, u2->index, con2, tx, ty, mapUid, tx + dx, ty + dy, terr, cross);
        return;
    }

    gActionData.subjectIndex = u1->index;
    gActionData.targetIndex = u2->index;
    gActionData.unitActionType = UNIT_ACTION_SHOVE;
    CcActionShove(NULL);

    if (u2->xPos != tx + dx || u2->yPos != ty + dy) {
        int gotX = u2->xPos, gotY = u2->yPos;
        u2->xPos = origX;
        u2->yPos = origY;
        u1->state = origState;
        gActionData.unitActionType = origAction;
        gActiveUnit = origActive;
        RefreshEntityBmMaps();
        Harness_Fail(1, "CC Shove did not move target: got (%d,%d), expected (%d,%d)", gotX, gotY, tx + dx, ty + dy);
        return;
    }

    /* Restore unit position cleanly so gameplay proceeds normally. */
    u2->xPos = origX;
    u2->yPos = origY;
    u1->state = origState;
    gActionData.unitActionType = origAction;
    gActiveUnit = origActive;
    RefreshEntityBmMaps();
    RenderBmMap();
    RefreshUnitSprites();
    Port_Log("CC_SHOVE PASS: shoved unit %d from (%d,%d) to (%d,%d)", u2->index, tx, ty, tx + dx, ty + dy);
}
#endif

_Bool Harness_GamePrepReady(void)
{
    struct Proc *menu = Proc_Find(ProcScr_PrepMenu);
    return menu && menu->proc_idleCb == (ProcFunc)PrepMenu_CtrlLoop && !menu->proc_lockCnt &&
           !DoesBMXFADEExist() && !FadeExists();
}

_Bool Harness_GameIdle(void)
{
    struct Proc *phase = Proc_Find(gProcScr_PlayerPhase);
    _Bool idle = !sInterlude && phase && phase->proc_idleCb == (ProcFunc)PlayerPhase_MainIdle && !phase->proc_lockCnt &&
           gPlaySt.faction == FACTION_BLUE && !Harness_GameEventActive() &&
           !MuExistsActive() && !IsBattleDeamonActive() &&
           !DoesBMXFADEExist() && !FadeExists() && !Proc_Find(ProcScr_CamMove) &&
           !Harness_MenuActive() && !PrepScreenMenuExists() && !sWinQueued;
#ifdef FE8_GAME_CERULEAN
    if (idle && !sCcSkillsVerified)
        Harness_CcVerifySkillsOnce();
#endif
    return idle;
}

static _Bool UnitVisible(int id)
{
    struct Unit *unit = GetUnit(id);
    return UNIT_IS_VALID(unit) && !(unit->state & (US_HIDDEN | US_DEAD | US_NOT_DEPLOYED)) &&
           unit->xPos >= 0 && unit->xPos < gBmMapSize.x && unit->yPos >= 0 && unit->yPos < gBmMapSize.y &&
           gBmMapUnit[unit->yPos][unit->xPos] == id &&
           (gPlaySt.chapterVisionRange == 0 || (id & 0xc0) == FACTION_BLUE || gBmMapFog[unit->yPos][unit->xPos]);
}

static void HoverOnto(int id)
{
    struct Unit *unit = GetUnit(id);
    SetCursorMapPosition(unit->xPos, unit->yPos);
    EnsureCameraOntoPosition(NULL, unit->xPos, unit->yPos);
}

int Harness_HoverUnit(int faction)
{
    // FACTION_BLUE/GREEN/RED are unit ID bases; scenario steps pass 0..2.
    int base = faction < FACTION_GREEN ? faction << 6 : faction;
    for (int id = base + 1; id < base + 0x40; ++id) {
        if (UnitVisible(id)) {
            HoverOnto(id);
            return id;
        }
    }
    return 0;
}

// The probe inspects the first visible blue unit the player can command (First
// Blood starts with every unit but Ellerie already greyed out), else the first.
static int HoverProbeUnit(void)
{
    for (int id = FACTION_BLUE + 1; id < FACTION_BLUE + 0x40; ++id) {
        if (UnitVisible(id) && !(GetUnit(id)->state & US_UNSELECTABLE)) {
            HoverOnto(id);
            return id;
        }
    }
    return Harness_HoverUnit(FACTION_BLUE);
}

#ifdef FE8_GAME_CERULEAN
_Bool Harness_CcStatScreenOpen(void)
{
    return Proc_Find(gProcScr_StatScreen) != NULL;
}
#endif

// Frames each wait of the UI probe may take.
enum { PROBE_DEADLINE = 300, PROBE_HOVER_FRAMES = 20 };

enum ProbeStage {
    PROBE_HOVER_BLUE, PROBE_HOVER_ENEMY, PROBE_HOVER_BACK, PROBE_OPEN, PROBE_TURN_PAGE, PROBE_HELP_OPEN,
    PROBE_HELP_BOX, PROBE_HELP_CLOSE, PROBE_CLOSE,
};

// The pages in the order they are probed: items, ranks, then page 0 (CC skills).
static const u8 sProbePages[] = {STATSCREEN_PAGE_1, STATSCREEN_PAGE_2, STATSCREEN_PAGE_0};

static struct {
    int stage, wait, page, move, moves;
    int cursorX, cursorY, savedPage;
    u32 visited; // item slots (bits 0-4) and skill slots (bits 8-13) shown
    u16 pendingKey;
    const struct HelpBoxInfo *expected;
    HarnessUiProbe result;
} sProbe;

static void ProbeStageSet(int stage)
{
    sProbe.stage = stage;
    sProbe.wait = 0;
}

void Harness_GameUiProbeBegin(void)
{
    memset(&sProbe, 0, sizeof(sProbe));
    sProbe.cursorX = gBmSt.playerCursor.x;
    sProbe.cursorY = gBmSt.playerCursor.y;
    sProbe.savedPage = gPlaySt.chapterStateBits & 3;
}

static _Bool ProbeStatScreenIdle(void)
{
    struct Proc *screen = Proc_Find(gProcScr_StatScreen);
    return screen && screen->proc_idleCb == (ProcFunc)StatScreen_OnIdle && !screen->proc_lockCnt;
}

static void ProbeRestore(void)
{
    gPlaySt.chapterStateBits = (gPlaySt.chapterStateBits & ~3) | sProbe.savedPage;
    SetCursorMapPosition(sProbe.cursorX, sProbe.cursorY);
    EnsureCameraOntoPosition(NULL, sProbe.cursorX, sProbe.cursorY);
}

// The D-pad walk over the open box: item slots on page 1, and the skill grid
// (top row rightwards, back left, then the bottom row) on CC's page 0.
static int ProbeMoveCount(int page)
{
    if (page == STATSCREEN_PAGE_1) {
        int count = GetUnitItemCount(gStatScreen.unit);
        return count > 1 ? count - 1 : 0;
    }
#ifdef FE8_GAME_CERULEAN
    if (page == STATSCREEN_PAGE_0 && CcStatHelpTargetValid(&sHelpInfo_CcSkills[0]))
        return 7;
#endif
    return 0;
}

static u16 ProbeMoveKey(int page, int move)
{
#ifdef FE8_GAME_CERULEAN
    static const u16 skills[] = {DPAD_RIGHT, DPAD_RIGHT, DPAD_LEFT, DPAD_LEFT, DPAD_DOWN, DPAD_RIGHT, DPAD_RIGHT};
    if (page == STATSCREEN_PAGE_0)
        return skills[move];
#endif
    return DPAD_DOWN;
}

// Records what the settled box shows. False if it is not the expected entry.
static _Bool ProbeRecordBox(int page)
{
    struct HelpBoxProc *control = Proc_Find(gProcScr_HelpBoxMoveCtrl);
    struct HelpBoxProc *box = Proc_Find(gProcScr_HelpBox);
    if (!control || !box || !control->info) {
        Harness_Fail(3, "ui probe: chapter %d has no HelpBox on page %d", sChapter, page);
        return false;
    }
    const struct HelpBoxInfo *info = control->info;
    if (page == STATSCREEN_PAGE_1 && GetUnitItemCount(gStatScreen.unit)) {
        if (info != sProbe.expected || box->item != gStatScreen.unit->items[info->msgId]) {
            Harness_Fail(3, "ui probe: chapter %d HelpBox did not reach item slot %d", sChapter, sProbe.move);
            return false;
        }
        sProbe.visited |= 1u << info->msgId;
    }
#ifdef FE8_GAME_CERULEAN
    if (page == STATSCREEN_PAGE_0 && info >= sHelpInfo_CcSkills &&
        info < sHelpInfo_CcSkills + CC_STATSCREEN_SKILL_SLOTS)
        sProbe.visited |= 0x100u << (info - sHelpInfo_CcSkills);
#endif
    return true;
}

_Bool Harness_GameUiProbe(uint16_t *keys, HarnessUiProbe *result)
{
    static const char *const stages[] = {"hover the blue unit", "hover the enemy", "return to the blue unit",
        "open the Stat Screen", "turn the page", "open the HelpBox", "finish the HelpBox text",
        "close the HelpBox", "close the Stat Screen"};
    const int page = sProbePages[sProbe.page];
    _Bool done = false;

    ++sProbe.result.frames;
    if (++sProbe.wait > PROBE_DEADLINE) {
        Harness_Fail(3, "ui probe: chapter %d could not %s on page %d within %d frames", sChapter,
                     stages[sProbe.stage], page, PROBE_DEADLINE);
        return false;
    }

    switch (sProbe.stage) {
    case PROBE_HOVER_BLUE:
    case PROBE_HOVER_ENEMY:
    case PROBE_HOVER_BACK:
        if (sProbe.wait == 1) {
            int id = sProbe.stage == PROBE_HOVER_ENEMY ? Harness_HoverUnit(FACTION_RED) : HoverProbeUnit();
            if (sProbe.stage == PROBE_HOVER_ENEMY) {
                sProbe.result.enemy = id;
                if (!id)
                    ProbeStageSet(PROBE_HOVER_BACK);
            } else if (!id) {
                Harness_Fail(3, "ui probe: chapter %d has no visible blue unit", sChapter);
            } else {
                sProbe.result.unit = id;
                sProbe.result.character = UNIT_CHAR_ID(GetUnit(id));
                for (int i = 0; i < HARNESS_ITEM_COUNT; ++i)
                    sProbe.result.items[i] = GetItemIndex(GetUnit(id)->items[i]);
            }
        } else if (sProbe.wait > PROBE_HOVER_FRAMES && Harness_GameIdle()) {
            ProbeStageSet(sProbe.stage + 1);
        }
        break;
    case PROBE_OPEN:
        if (sProbe.wait == 1)
            *keys = R_BUTTON;
        else if (ProbeStatScreenIdle())
            ProbeStageSet(PROBE_TURN_PAGE);
        break;
    case PROBE_TURN_PAGE:
        // One press per few frames until the wanted page has slid in.
        if (sProbe.wait < 4 || !ProbeStatScreenIdle())
            break;
        if (gStatScreen.page != page) {
            if ((sProbe.wait & 7) == 4)
                *keys = DPAD_RIGHT;
            break;
        }
        sProbe.move = 0;
        sProbe.moves = ProbeMoveCount(page);
        sProbe.expected = &gHelpInfo_Ss1Item0;
#ifdef FE8_GAME_CERULEAN
        // Start on the first skill: R then opens the box there.
        if (page == STATSCREEN_PAGE_0 && sProbe.moves)
            gStatScreen.help = &sHelpInfo_CcSkills[0];
#endif
        ProbeStageSet(PROBE_HELP_OPEN);
        break;
    case PROBE_HELP_OPEN:
        if (sProbe.wait == 1)
            *keys = R_BUTTON;
        else if (Proc_Find(gProcScr_HelpBoxMoveCtrl) && Proc_Find(gProcScr_HelpBox))
            ProbeStageSet(PROBE_HELP_BOX);
        break;
    case PROBE_HELP_BOX:
        // Let the box open and every line of its text scroll in.
        if (sProbe.wait < 8 || Proc_Find(ProcScr_HelpBoxIntro) || Proc_Find(gProcScr_HelpBoxTextScroll))
            break;
        if (!ProbeRecordBox(page))
            break;
        if (sProbe.move < sProbe.moves) {
            *keys = ProbeMoveKey(page, sProbe.move++);
            if (page == STATSCREEN_PAGE_1)
                sProbe.expected = sProbe.expected->adjDown;
            sProbe.wait = 0;
        } else {
            *keys = B_BUTTON;
            ProbeStageSet(PROBE_HELP_CLOSE);
        }
        break;
    case PROBE_HELP_CLOSE:
        if (sProbe.wait < 4 || Proc_Find(gProcScr_HelpBoxMoveCtrl) || Proc_Find(gProcScr_HelpBox) ||
            !ProbeStatScreenIdle())
            break;
        if (sProbe.page + 1 < (int)ARRAY_COUNT(sProbePages)) {
            ++sProbe.page;
            ProbeStageSet(PROBE_TURN_PAGE);
        } else {
            ProbeStageSet(PROBE_CLOSE);
        }
        break;
    case PROBE_CLOSE:
        if (sProbe.wait == 1)
            *keys = B_BUTTON;
        else if (!Proc_Find(gProcScr_StatScreen) && Harness_GameIdle()) {
            ProbeRestore();
            for (int bit = 0; bit < 16; ++bit) {
                if (sProbe.visited & (1u << bit))
                    ++*(bit < 8 ? &sProbe.result.items_checked : &sProbe.result.skills_checked);
            }
            done = true;
        }
        break;
    }
    *result = sProbe.result;
    return done;
}

uint16_t Harness_GamePromptKeys(void)
{
#ifdef FE8_GAME_CERULEAN
    // Name entry (a cutscene ASMC): keep the current name, or type one
    // letter if there is none, then Start moves the hand to OK.
    struct ProcTactician *name = Proc_Find(ProcScr_TacticianNameSelection);
    if (name)
        return !name->str[0] || name->conf_idx == 5 ? A_BUTTON : START_BUTTON;
#endif
    struct YesNoChoiceProc *yes_no = Proc_Find(gProcScr_YesNoChoice);
    if (yes_no)
        return yes_no->currentChoice == TALK_CHOICE_YES ? A_BUTTON : DPAD_LEFT;
    struct TalkChoiceProc *choice = Proc_Find(gProcScr_TalkChoice);
    if (choice)
        return choice->selectedChoice == TALK_CHOICE_YES ? A_BUTTON : DPAD_LEFT;
    if (Proc_Find(gProcScr_TalkWaitForInput)) {
        int ignored = GetKeyStatus_IgnoreMask();
        if (!(ignored & A_BUTTON))
            return A_BUTTON;
        return (DPAD_RIGHT | DPAD_LEFT) & ~ignored;
    }
    struct Proc *save = Proc_Find(gProcScr_SaveMenuPostChapter);
    struct Proc *fin = Proc_Find(gProcScr_FinScreen);
    if (fin && fin->proc_idleCb == (ProcFunc)Fin_Loop_KeyListener)
        return A_BUTTON;
    if (IsTalkActive() || CgTextExists() || Proc_Find(gProcScr_BoxDialogue) || Proc_Find(ProcScr_Popup) ||
        Proc_Find(ProcScr_Popup2) || Proc_Find(ProcScr_BrownTextBox) || (save && save->proc_idleCb))
        return A_BUTTON;
    if (PrepScreenMenuExists())
        return START_BUTTON;
    return 0;
}

_Bool Harness_WorldMapInput(void *proc)
{
    if (!Harness_AutoAdvance() || !Harness_Options()->sweep || GmMoveCursorExists())
        return false;

    int node = GetNextUnclearedNode(&gGMData);
    if (node < 0) {
        Harness_Fail(3, "world map has no available story destination");
        return true;
    }
    struct WorldMapMainProc *map = proc;
    int current = GetNodeAtPosition(map->gm_icon, gGMData.ix >> 8, gGMData.iy >> 8, 0, 0);
    if (current != node)
        sub_80B961C(proc, node);
    else if (!sub_80B92D0(map, node))
        Harness_Fail(3, "world map could not enter story node %d from node %d", node, gGMData.units[0].location);
    return true;
}

void Harness_MenuInput(void *menu)
{
    struct MenuProc *route = menu;
    const HarnessStart *start = Harness_Options();
    if (!start || !Harness_AutoAdvance())
        return;

    int requested;
    if (route->def == &MenuDef_RouteSplit && start->sweep)
        requested = start->sweep_route == CHAPTER_MODE_EPHRAIM;
#ifdef FE8_GAME_CERULEAN
    else if (start->sweep && CcIsChoiceMenuDef(route->def))
        requested = 0; // Cutscene choices take the first branch.
#endif
    else if (route->def == &gSendToConvoyMenuDef || route->def == &gConvoyMenuDef)
        requested = route->itemCount - 1; // Send or discard the incoming item.
    else
        return;
    if (route->itemCurrent == requested)
        gKeyStatusPtr->newKeys |= Harness_AutoKeys(A_BUTTON);
    else
        gKeyStatusPtr->repeatedKeys |= Harness_AutoKeys(DPAD_DOWN);
}

static _Bool Match(const struct Unit *unit, const HarnessSelector *select)
{
    return UNIT_IS_VALID(unit) && !(unit->state & US_DEAD) &&
           (select->unit < 0 || select->unit == (uint8_t)unit->index) &&
           (select->character < 0 || select->character == UNIT_CHAR_ID(unit)) &&
           (select->faction < 0 || select->faction == UNIT_FACTION(unit)) &&
           (select->x < 0 || (select->x == unit->xPos && select->y == unit->yPos &&
                             !(unit->state & US_NOT_DEPLOYED)));
}

static void ReadStats(const struct Unit *unit, int *stats)
{
    stats[HARNESS_HP] = unit->curHP;
    stats[HARNESS_MAX_HP] = unit->maxHP;
    stats[HARNESS_POW] = unit->pow;
    stats[HARNESS_SKL] = unit->skl;
    stats[HARNESS_SPD] = unit->spd;
    stats[HARNESS_DEF] = unit->def;
    stats[HARNESS_RES] = unit->res;
    stats[HARNESS_LCK] = unit->lck;
    stats[HARNESS_CON] = UNIT_CON(unit);
    stats[HARNESS_MOV] = UNIT_MOV(unit);
#ifdef FE8_GAME_CERULEAN
    stats[HARNESS_MAG] = (s8)unit->_u3A;
#endif
}

int Harness_GameUnit(const HarnessSelector *select, HarnessUnit *result)
{
    int matches = 0;
    for (int i = 1; i < 0xc0; ++i) {
        struct Unit *unit = GetUnit(i);
        if (!Match(unit, select))
            continue;
        ++matches;
        if (!result)
            continue;
        *result = (HarnessUnit){
            .unit = i, .character = UNIT_CHAR_ID(unit), .class_id = UNIT_CLASS_ID(unit),
            .faction = UNIT_FACTION(unit), .level = unit->level, .exp = (uint8_t)unit->exp,
            .x = unit->xPos, .y = unit->yPos, .reserve = !!(unit->state & US_NOT_DEPLOYED),
#ifdef FE8_GAME_CERULEAN
            .acted = !!(unit->state & US_UNSELECTABLE),
            .status = unit->statusIndex, .status_duration = unit->statusDuration,
#endif
        };
        ReadStats(unit, result->stats);
        for (int j = 0; j < HARNESS_RANK_COUNT; ++j)
            result->ranks[j] = unit->ranks[j];
        for (int j = 0; j < HARNESS_ITEM_COUNT; ++j)
            result->items[j] = (HarnessItem){ GetItemIndex(unit->items[j]), GetItemUses(unit->items[j]) };
    }
    return matches;
}

static _Bool TileInBounds(int x, int y)
{
    return x >= 0 && y >= 0 && x < gBmMapSize.x && y < gBmMapSize.y;
}

void Harness_GameMapChanged(void)
{
    if (!Harness_Active())
        return;
    // LOMA can swap in a smaller cutscene map before the script clears or
    // reloads its units. Keep the roster and exclude off-map sprites.
    for (int i = 1; i <= 0xff; ++i) {
        struct Unit *unit = GetUnit(i);
        if (UNIT_IS_VALID(unit) && !TileInBounds(unit->xPos, unit->yPos))
            unit->state |= US_HIDDEN;
    }
}

static _Bool StatsValid(struct Unit *unit, const int *stats)
{
    const int caps[] = {
        UNIT_MHP_MAX(unit), UNIT_MHP_MAX(unit), UNIT_POW_MAX(unit), UNIT_SKL_MAX(unit),
        UNIT_SPD_MAX(unit), UNIT_DEF_MAX(unit), UNIT_RES_MAX(unit), UNIT_LCK_MAX(unit),
        UNIT_CON_MAX(unit), UNIT_MOV_MAX(unit),
#ifdef FE8_GAME_CERULEAN
        CcGetUnitMagicMax((struct Unit *)unit),
#endif
    };
    for (int i = 0; i < HARNESS_STAT_COUNT; ++i)
#ifdef FE8_GAME_CERULEAN
    {
        /* Split Mag can be negative (character base below zero). */
        const int low = i == HARNESS_MAG ? -128 : i <= HARNESS_MAX_HP;
        if (stats[i] < low || stats[i] > caps[i])
            return false;
    }
#else
        if (stats[i] < (i <= HARNESS_MAX_HP) || stats[i] > caps[i])
            return false;
#endif
    return stats[HARNESS_HP] <= stats[HARNESS_MAX_HP];
}

static void ApplyStats(struct Unit *unit, const int *stats)
{
    unit->curHP = stats[HARNESS_HP];
    unit->maxHP = stats[HARNESS_MAX_HP];
    unit->pow = stats[HARNESS_POW];
    unit->skl = stats[HARNESS_SKL];
#ifdef FE8_GAME_CERULEAN
    unit->_u3A = stats[HARNESS_MAG];
#endif
    unit->spd = stats[HARNESS_SPD];
    unit->def = stats[HARNESS_DEF];
    unit->res = stats[HARNESS_RES];
    unit->lck = stats[HARNESS_LCK];
    unit->conBonus = stats[HARNESS_CON] - UNIT_CON_BASE(unit);
    unit->movBonus = stats[HARNESS_MOV] - UNIT_MOV_BASE(unit);
}

#ifdef FE8_GAME_CERULEAN
#define HARNESS_MAX_ITEM 0xFE    // CC extends the ROM item table
#else
#define HARNESS_MAX_ITEM ITEM_UNK_CD
#endif

static _Bool ItemValid(int id, int uses, int faction)
{
    if (id <= 0 || id > HARNESS_MAX_ITEM || GetItemData(id)->number != id || !GetItemData(id)->nameTextId)
        return false;
    if (uses == HARNESS_UNSET)
        return true;
    return !(GetItemAttributes(id) & IA_UNBREAKABLE) && uses <= GetItemMaxUses(id) &&
           (faction != FACTION_BLUE || uses <= 63);
}

#ifdef FE8_GAME_CERULEAN
#define HARNESS_MAX_CLASS 0xFF    // CC extends the ROM class table
#else
#define HARNESS_MAX_CLASS CLASS_PUPIL_T1
#endif

static const char *ApplyEdit(struct Unit *unit, const HarnessEdit *edit, int slot, _Bool existing)
{
    int stats[HARNESS_STAT_COUNT];
    if (existing) {
        if (unit->state & (US_RESCUING | US_RESCUED | US_IN_BALLISTA))
            return "unit is rescuing, rescued, or in a ballista";
        ReadStats(unit, stats);
        if (UNIT_FACTION(unit) != (slot & 0xc0)) {
            unit->state &= ~US_DROP_ITEM;
            if ((uint8_t)unit->exp == UNIT_EXP_DISABLED && (slot & 0xc0) == FACTION_BLUE && unit->level < UNIT_LEVEL_MAX)
                unit->exp = 0;
        }
        unit->index = slot;
    } else {
        if (edit->character < 1 || edit->character > 208 ||
            GetCharacterData(edit->character)->number != edit->character ||
            !GetCharacterData(edit->character)->defaultClass)
            return "invalid ROM character ID";
        struct UnitDefinition definition = {
            .charIndex = edit->character, .classIndex = edit->class_id < 0 ? 0 : edit->class_id,
            .level = edit->level < 0 ? GetCharacterData(edit->character)->baseLevel : edit->level,
        };
        if (definition.level == 0)
            definition.level = 1;
        unit->index = slot;
        int class_id = definition.classIndex ? definition.classIndex : GetCharacterData(edit->character)->defaultClass;
        if (class_id > HARNESS_MAX_CLASS || GetClassData(class_id)->number != class_id)
            return "invalid ROM class ID";
        UnitInitFromDefinition(unit, &definition);
        UnitLoadStatsFromChracter(unit, unit->pCharacterData);
        UnitLoadSupports(unit);
        UnitCheckStatCaps(unit);
        unit->curHP = unit->maxHP;
        ReadStats(unit, stats);
    }
    if (edit->class_id >= 0) {
        if (edit->class_id > HARNESS_MAX_CLASS || GetClassData(edit->class_id)->number != edit->class_id)
            return "invalid ROM class ID";
        unit->pClassData = GetClassData(edit->class_id);
    }
    if (edit->level >= 0)
        unit->level = edit->level;
    int level_cap = UNIT_CATTRIBUTES(unit) & CA_MAXLEVEL10 ? 10 : UNIT_LEVEL_MAX;
    if (unit->level > level_cap)
        return "level exceeds the final class cap";
    if (edit->exp >= 0)
        unit->exp = edit->exp;
    else if (unit->level == level_cap)
        unit->exp = UNIT_EXP_DISABLED;
    if (unit->level == level_cap && (uint8_t)unit->exp != UNIT_EXP_DISABLED)
        return "maximum-level unit cannot gain EXP";

    for (int i = 0; i < HARNESS_STAT_COUNT; ++i)
        if (edit->stats[i] >= 0)
            stats[i] = edit->stats[i];
    if (!existing && edit->stats[HARNESS_HP] < 0)
        stats[HARNESS_HP] = stats[HARNESS_MAX_HP];
    if (!StatsValid(unit, stats))
        return "stats exceed the final class or faction caps, or HP exceeds maxHp";
    ApplyStats(unit, stats);

    for (int i = 0; i < HARNESS_RANK_COUNT; ++i)
        if (edit->ranks[i] >= 0)
            unit->ranks[i] = edit->ranks[i];
    if (edit->item_count >= 0) {
        memset(unit->items, 0, sizeof(unit->items));
        for (int i = 0; i < edit->item_count; ++i) {
            HarnessItem item = edit->items[i];
            if (!ItemValid(item.id, item.uses, UNIT_FACTION(unit)))
                return "invalid item ID or durability";
            unit->items[i] = item.uses < 0 ? MakeNewItem(item.id) : item.id | (item.uses << 8);
        }
    }

    if (edit->reserve == 1) {
        unit->state |= US_HIDDEN | US_NOT_DEPLOYED | US_BIT21;
        unit->xPos = unit->yPos = -1;
    } else if (edit->reserve == 0 || edit->x >= 0 || !existing) {
        unit->state &= ~(US_HIDDEN | US_NOT_DEPLOYED | US_BIT21);
    }
    if (edit->x >= 0) {
        unit->xPos = edit->x;
        unit->yPos = edit->y;
    }
    if (unit->state & US_NOT_DEPLOYED) {
        if (UNIT_FACTION(unit) != FACTION_BLUE || edit->x >= 0)
            return "reserves must be blue and have no placement coordinates";
    } else if (!TileInBounds(unit->xPos, unit->yPos) ||
               ((!existing || edit->class_id >= 0 || edit->x >= 0 || edit->reserve == 0) &&
                !UNIT_IS_GORGON_EGG(unit) && // eggs have no movement cost table
                !CanUnitCrossTerrain(unit, gBmMapTerrain[unit->yPos][unit->xPos]))) {
        return "unit cannot occupy the requested map tile";
    }
#ifdef FE8_GAME_CERULEAN
    if (edit->acted == 1)
        unit->state |= US_UNSELECTABLE;
    else if (edit->acted == 0)
        unit->state &= ~(US_UNSELECTABLE | US_HAS_MOVED | US_HAS_MOVED_AI);
    if (edit->status >= 0) {
        unit->statusIndex = edit->status;
        unit->statusDuration = !edit->status ? 0 : edit->status_duration < 0 ? 5 : edit->status_duration;
    } else if (edit->status_duration >= 0) {
        unit->statusDuration = edit->status_duration;
    }
    if (edit->skill_count >= 0 && (UNIT_CHAR_ID(unit) <= 0 || UNIT_CHAR_ID(unit) >= CC_BWL_MAX_CHAR_ID))
        return "only characters 1-69 have learned skill slots";
#endif
    unit->pMapSpriteHandle = NULL;
    return NULL;
}

static void RefreshEditedMap(void)
{
    EndAllMus();
    gActiveUnit = NULL;
    gActiveUnitId = 0;
    memset(&gActionData, 0, sizeof(gActionData));
    InitTargets(gBmSt.playerCursor.x, gBmSt.playerCursor.y);
    BmMapFill(gBmMapRange, 0);
    BmMapFill(gBmMapMovement, 0xff);
    RefreshEntityBmMaps();
    RenderBmMap();
    RefreshUnitSprites();
    ResetUnitSpriteHover();
}

_Bool Harness_GameEdit(const HarnessEdit *edits, size_t count)
{
    struct Unit projected[0xc0] = {0};
    _Bool touched[0xc0] = {0};
    int moved_from[0xc0] = {0};
#ifdef FE8_GAME_CERULEAN
    const HarnessEdit *skills[0xc0] = {0};
#endif

    for (int i = 1; i < 0xc0; ++i)
        if (GetUnit(i))
            projected[i] = *GetUnit(i);

    for (size_t index = 0; index < count; ++index) {
        const HarnessEdit *edit = &edits[index];
        int source = 0;
        _Bool selected = edit->select.unit >= 0 || edit->select.character >= 0;
        if (selected) {
            for (int i = 1; i < 0xc0; ++i) {
                if (Match(GetUnit(i), &edit->select)) {
                    if (source || touched[i]) {
                        Harness_Fail(3, "unit record %zu matches multiple units or repeats a unit", index);
                        return false;
                    }
                    source = i;
                }
            }
            if (!source) {
                Harness_Fail(3, "unit record %zu matched no living unit", index);
                return false;
            }
        }
        int faction = edit->op == HARNESS_RECRUIT ? FACTION_BLUE : edit->faction;
        if (faction < 0)
            faction = source & 0xc0;

        int slot = source;
        if (!source || faction != (source & 0xc0)) {
            int last = faction == FACTION_BLUE ? UNIT_SAVE_AMOUNT_BLUE + 1 : faction + 0x40;
            for (slot = faction + 1; slot < last; ++slot)
                if (GetUnit(slot) && !projected[slot].pCharacterData && !touched[slot])
                    break;
            if (slot == last) {
                Harness_Fail(3, "unit record %zu exceeds faction %d slot capacity", index, faction);
                return false;
            }
        }
        if (source && source != slot) {
            projected[slot] = projected[source];
            projected[source] = (struct Unit){.index = source};
            touched[source] = true;
            moved_from[slot] = source;
        }
        const char *problem = ApplyEdit(&projected[slot], edit, slot, source != 0);
        if (problem) {
            Harness_Fail(3, "unit record %zu (slot %d): %s", index, slot, problem);
            return false;
        }
        touched[slot] = true;
#ifdef FE8_GAME_CERULEAN
        if (edit->skill_count >= 0)
            skills[slot] = edit;
#endif
    }

    for (int i = 1; i < 0xc0; ++i) {
        struct Unit *a = &projected[i];
        if (!touched[i] || !UNIT_IS_VALID(a) || (a->state & US_DEAD))
            continue;
        for (int j = 1; j < 0xc0; ++j) {
            struct Unit *b = &projected[j];
            if (i == j || !UNIT_IS_VALID(b) || (b->state & (US_DEAD | US_RESCUED)))
                continue;
#ifdef FE8_GAME_CERULEAN
            /* Summon Self: Cerulean chapters load Loquat (145) as two halves. */
            if (UNIT_CHAR_ID(a) == 145 && UNIT_CHAR_ID(b) == 145)
                continue;
#endif
            if (i < 0x40 && j < 0x40 && UNIT_CHAR_ID(a) == UNIT_CHAR_ID(b)) {
                Harness_Fail(3, "duplicate living blue PID %d", UNIT_CHAR_ID(a));
                return false;
            }
            if (!(a->state & US_NOT_DEPLOYED) && !(b->state & (US_HIDDEN | US_NOT_DEPLOYED)) &&
                a->xPos == b->xPos && a->yPos == b->yPos) {
                Harness_Fail(3, "units %d and %d occupy tile %d,%d", i, j, a->xPos, a->yPos);
                return false;
            }
        }
    }

    for (int i = 1; i < 0xc0; ++i) {
        if (!touched[i])
            continue;
        *GetUnit(i) = projected[i];
#ifdef FE8_GAME_CERULEAN
        if (skills[i])
            CcSetLearnedSkills(GetUnit(i), skills[i]->skills, skills[i]->skill_count);
#endif
        if (moved_from[i])
            Harness_UnitMoved(UNIT_CHAR_ID(&projected[i]), moved_from[i], i);
    }
    RefreshEditedMap();
    return true;
}

#ifndef FE8_GAME_CERULEAN
static const struct {
    int chapter, pid, prerequisite;
    const struct UnitDefinition *definition;
} sRecruits[] = {
    {CHAPTER_L_1, CHARACTER_FRANZ, 0, UnitDef_Event_Ch1AllyReinforce},
    {CHAPTER_L_1, CHARACTER_GILLIAM, 0, UnitDef_Event_Ch1AllyReinforce},
    {CHAPTER_L_2, CHARACTER_ROSS, CHARACTER_EIRIKA, UnitDef_088B4434},
    {CHAPTER_L_2, CHARACTER_GARCIA, CHARACTER_ROSS, UnitDef_088B4434 + 1},
    {CHAPTER_L_3, CHARACTER_NEIMI, 0, NULL},
    {CHAPTER_L_3, CHARACTER_COLM, CHARACTER_NEIMI, UnitDef_088B4718},
    {CHAPTER_L_4, CHARACTER_ARTUR, 0, NULL},
    {CHAPTER_L_4, CHARACTER_LUTE, 0, UnitDef_088B4BFC},
    {CHAPTER_L_5, CHARACTER_JOSHUA, CHARACTER_NATASHA, UnitDef_088B5914},
    {CHAPTER_E_9, CHARACTER_AMELIA, CHARACTER_EIRIKA, UnitDef_088B80BC},
    {CHAPTER_I_9, CHARACTER_AMELIA, CHARACTER_EPHRAIM, UnitDef_088C269C},
    {CHAPTER_E_10, CHARACTER_INNES, CHARACTER_EIRIKA, UnitDef_088B898C},
    {CHAPTER_E_10, CHARACTER_GERIK, CHARACTER_INNES, UnitDef_088B898C},
    {CHAPTER_E_10, CHARACTER_TETHYS, CHARACTER_GERIK, UnitDef_088B898C},
    {CHAPTER_E_10, CHARACTER_MARISA, CHARACTER_GERIK, UnitDef_088B8644},
    {CHAPTER_I_10, CHARACTER_DUESSEL, CHARACTER_EPHRAIM, UnitDef_088C2FB0},
    {CHAPTER_I_10, CHARACTER_CORMAG, CHARACTER_DUESSEL, UnitDef_088C3050},
    {CHAPTER_E_11, CHARACTER_LARACHEL, CHARACTER_EIRIKA, UnitDef_088B9CCC},
    {CHAPTER_E_11, CHARACTER_DOZLA, CHARACTER_LARACHEL, UnitDef_088B9CCC},
    {CHAPTER_I_11, CHARACTER_LARACHEL, CHARACTER_EPHRAIM, UnitDef_088C401C},
    {CHAPTER_I_11, CHARACTER_DOZLA, CHARACTER_LARACHEL, UnitDef_088C401C},
    {CHAPTER_E_12, CHARACTER_EWAN, CHARACTER_EIRIKA, UnitDef_088BA5D0},
    {CHAPTER_I_12, CHARACTER_EWAN, CHARACTER_EPHRAIM, UnitDef_088C4AB4},
    {CHAPTER_I_12, CHARACTER_MARISA, CHARACTER_EWAN, UnitDef_088C47BC},
    {CHAPTER_E_13, CHARACTER_AMELIA, CHARACTER_EIRIKA, UnitDef_088BAF10},
    {CHAPTER_E_13, CHARACTER_CORMAG, CHARACTER_EIRIKA, UnitDef_088BAEC0},
    {CHAPTER_I_13, CHARACTER_GERIK, CHARACTER_EPHRAIM, UnitDef_088C5288},
    {CHAPTER_I_13, CHARACTER_TETHYS, CHARACTER_GERIK, UnitDef_088C5288},
    {CHAPTER_E_14, CHARACTER_RENNAC, CHARACTER_LARACHEL, UnitDef_088BBCAC},
    {CHAPTER_I_14, CHARACTER_RENNAC, CHARACTER_LARACHEL, UnitDef_088C646C},
    {CHAPTER_E_17, CHARACTER_SYRENE, CHARACTER_EIRIKA, UnitDef_088BE164},
    {CHAPTER_I_17, CHARACTER_SYRENE, CHARACTER_EPHRAIM, UnitDef_088BE164},
};

static _Bool Alive(const struct Unit *unit)
{
    return unit && !(unit->state & US_DEAD);
}

#endif

void Harness_GameVerifyRecruits(void)
{
#ifndef FE8_GAME_CERULEAN
    // The temporary Ephraim roster does not contain Eirika's party.
    if (sChapter == CHAPTER_L_5X)
        return;
    for (int pid = 1; pid < (int)sizeof(sVerifyRecruit); ++pid) {
        if (sVerifyRecruit[pid] && !Alive(FindPid(pid, FACTION_BLUE))) {
            Harness_Fail(3, "chapter %d did not retain recruited blue PID %d", sChapter, pid);
            return;
        }
        sVerifyRecruit[pid] = false;
    }
#endif
}

static _Bool AutoRecruit(void)
{
#ifndef FE8_GAME_CERULEAN
    for (size_t i = 0; i < sizeof(sRecruits) / sizeof(*sRecruits); ++i) {
        int pid = sRecruits[i].pid;
        if (sRecruits[i].chapter != sChapter)
            continue;

        struct Unit *blue = FindPid(pid, FACTION_BLUE);
        struct Unit *unit = FindPid(pid, HARNESS_UNSET);
        if (Alive(blue)) {
            Harness_Recruitment(pid, "natural", "already in blue roster");
            sVerifyRecruit[pid] = true;
            continue;
        }
        int prerequisite = sRecruits[i].prerequisite;
        const struct UnitUsageStats *usage = GetPidStats(pid);
        if ((unit && !Alive(unit)) || (usage && usage->deathTurn) ||
            (prerequisite && !Alive(FindPid(prerequisite, FACTION_BLUE)))) {
            Harness_Recruitment(pid, "ineligible", "defeated or required recruiter absent");
            continue;
        }

        if (unit) {
            struct Unit *dest = GetFreeUnit(FACTION_BLUE);
            if (!dest || (uint8_t)dest->index > UNIT_SAVE_AMOUNT_BLUE ||
                unit->state & (US_RESCUING | US_RESCUED | US_IN_BALLISTA)) {
                Harness_Fail(3, "chapter %d cannot transfer recruit PID %d", sChapter, pid);
                return false;
            }
            int before = (uint8_t)unit->index;
            UnitChangeFaction(unit, FACTION_BLUE);
            Harness_UnitMoved(pid, before, (uint8_t)dest->index);
        } else {
            const struct UnitDefinition *definition = sRecruits[i].definition;
            while (definition && definition->charIndex && definition->charIndex != pid)
                ++definition;
            if (!definition || definition->charIndex != pid || !InitReserve(definition)) {
                Harness_Fail(3, "chapter %d missing recruit PID %d or no saveable blue slot", sChapter, pid);
                return false;
            }
        }
        Harness_Recruitment(pid, "simulated", unit ? "faction transfer" : "chapter join definition");
        sVerifyRecruit[pid] = true;
    }
#endif
    return true; // Cerulean recruits come from its own events.
}

_Bool Harness_GameWin(_Bool recruit, _Bool turn_one)
{
    if (!Harness_GameIdle() || (turn_one && gPlaySt.chapterTurnNumber != 1) || CheckFlag(EVFLAG_WIN)) {
        Harness_Fail(3, "could not queue victory in chapter %d on turn %d", sChapter, gPlaySt.chapterTurnNumber);
        return false;
    }
    if (recruit && !AutoRecruit())
        return false;
    sWinQueued = true;
    return true;
}

_Bool Harness_GameSuspend(void)
{
    if (!Harness_GameIdle())
        return false;
    gPlaySt.xCursor = gBmSt.playerCursor.x;
    gPlaySt.yCursor = gBmSt.playerCursor.y;
    gActionData.suspendPointType = SUSPEND_POINT_PLAYERIDLE;
    WriteSuspendSave(SAVE_ID_SUSPEND);
    return IsValidSuspendSave(SAVE_ID_SUSPEND);
}

_Bool Harness_GameVictoryQueued(void)
{
    return sWinQueued;
}

_Bool Harness_GameConsumeVictory(void *proc)
{
    if (!sWinQueued)
        return false;
    sWinQueued = false;
    EndPlayerPhaseSideWindows();
#ifndef FE8_GAME_CERULEAN
    // Before Beran spawns in Turning Traitor, its survival ending cannot
    // focus the camera on him. The native boss-defeat branch has no such wait.
    if (sChapter == CHAPTER_I_10 && !FindPid(CHARACTER_BERAN, FACTION_RED))
        SetFlag(EVFLAG_DEFEAT_BOSS);
#endif
    SetFlag(EVFLAG_WIN);
    Harness_PlayerVictory(proc);
    return true;
}

static const EventListScr *TriggerList(int kind)
{
    const struct ChapterEventGroup *events = GetChapterEventDataPointer(sChapter);
    switch (kind) {
    case HARNESS_TALK: return GBA_GET(const EventListScr *, events->characterBasedEvents);
    case HARNESS_VISIT: return GBA_GET(const EventListScr *, events->locationBasedEvents);
    case HARNESS_TURN: return GBA_GET(const EventListScr *, events->turnBasedEvents);
    case HARNESS_AREA: return GBA_GET(const EventListScr *, events->miscBasedEvents);
    default: return NULL;
    }
}

static const EventListScr *FindEntry(int kind, int ordinal)
{
    const EventListScr *entry = TriggerList(kind);
    for (int i = 0; RomPointer(entry) && i <= ordinal; ++i) {
        unsigned op = entry[0] & 0xffff;
        if (op == EVT_LIST_CMD_END || op > EVT_LIST_CMD_10)
            return NULL;
        if (i == ordinal)
            return entry;
        entry += gEventListCmdInfoTable[op].length;
    }
    return NULL;
}

void Harness_GameRecordEvent(const struct EventInfo *info)
{
    if (!sTrigger.active)
        return;
    if (sTrigger.entry && info->listScript != sTrigger.entry)
        return;
    for (int ordinal = 0; ordinal < 256; ++ordinal) {
        const EventListScr *entry = FindEntry(sTrigger.kind, ordinal);
        if (!entry)
            break;
        if (entry == info->listScript) {
            if (sTrigger.kind == HARNESS_TURN &&
                (gPlaySt.chapterTurnNumber != sTrigger.turn || gPlaySt.faction != sTrigger.faction))
                return;
            sTrigger.seen = true;
            int actor = sTrigger.kind != HARNESS_TURN ? UNIT_CHAR_ID(gActiveUnit) : 0;
            Harness_MapTrigger(sTrigger.kind, ordinal, info->flag, actor, info->pidB);
            break;
        }
    }
}

_Bool Harness_GameMapEvent(const HarnessEvent *event)
{
    struct Proc *phase = Proc_Find(gProcScr_PlayerPhase);
    if (!Harness_GameIdle() || GetBattleMapKind() == BATTLEMAP_KIND_SKIRMISH)
        return false;

    sTrigger.active = true;
    sTrigger.seen = false;
    sTrigger.kind = event->kind;
    sTrigger.entry = NULL;

    if (event->kind == HARNESS_TURN || event->kind == HARNESS_AREA) {
        sTrigger.entry = FindEntry(event->kind, event->ordinal);
        if (!sTrigger.entry || CheckFlag(sTrigger.entry[0] >> 16))
            return false;
    }
    if (event->kind == HARNESS_TURN) {
        if ((sTrigger.entry[0] & 0xffff) != EVT_LIST_CMD_TURN ||
            event->turn < gPlaySt.chapterTurnNumber ||
            (event->turn == gPlaySt.chapterTurnNumber && event->faction == FACTION_BLUE))
            return false;
        unsigned params = sTrigger.entry[2];
        int first = params & 0xff, last = (params >> 8) & 0xff;
        if (event->faction != ((params >> 16) & 0xff) || event->turn < first ||
            (last != 0xff && event->turn > (last ? last : first)))
            return false;
        sTrigger.turn = event->turn;
        sTrigger.faction = event->faction;
        CommandEffectEndPlayerPhase(NULL, NULL);
        return true;
    }

    HarnessUnit selection;
    if (Harness_GameUnit(&event->actor, &selection) != 1)
        return false;
    struct Unit *actor = GetUnit(selection.unit);
    if (UNIT_FACTION(actor) != FACTION_BLUE || actor->state & (US_UNAVAILABLE | US_UNSELECTABLE | US_RESCUED |
        US_RESCUING | US_HIDDEN | US_IN_BALLISTA))
        return false;

    int action, target = 0, x = actor->xPos, y = actor->yPos, cost = 0;
    switch (event->kind) {
    case HARNESS_TALK: {
        if (Harness_GameUnit(&event->target, &selection) != 1)
            return false;
        struct Unit *other = GetUnit(selection.unit);
        if ((other->state & (US_UNAVAILABLE | US_HIDDEN | US_RESCUED)) ||
            abs(x - other->xPos) + abs(y - other->yPos) != 1 ||
            !CheckForCharacterEvents(UNIT_CHAR_ID(actor), UNIT_CHAR_ID(other)))
            return false;
        target = selection.unit;
        action = UNIT_ACTION_TALK;
        break;
    }
    case HARNESS_VISIT:
        if (x != event->x || y != event->y || GetAvailableTileEventCommand(x, y) != TILE_COMMAND_VISIT)
            return false;
        action = UNIT_ACTION_VISIT;
        break;
    case HARNESS_AREA:
        x = event->x;
        y = event->y;
        if ((sTrigger.entry[0] & 0xffff) != EVT_LIST_CMD_AREA || !TileInBounds(x, y) ||
            (gBmMapUnit[y][x] && gBmMapUnit[y][x] != selection.unit))
            return false;
        unsigned bounds = sTrigger.entry[2];
        if (x < (int)(bounds & 0xff) || x > (int)((bounds >> 16) & 0xff) ||
            y < (int)((bounds >> 8) & 0xff) || y > (int)(bounds >> 24))
            return false;
        GenerateUnitMovementMap(actor);
        cost = gBmMapMovement[y][x];
        if (cost > UNIT_MOV(actor))
            return false;
        action = UNIT_ACTION_WAIT;
        break;
    default:
        return false;
    }

    EndPlayerPhaseSideWindows();
    UnitBeginAction(actor);
    gActionData.targetIndex = target;
    gActionData.unitActionType = action;
    gActionData.xMove = x;
    gActionData.yMove = y;
    gActionData.moveCount = cost;
    actor->xPos = x;
    actor->yPos = y;
    Proc_Goto(phase, 7);
    return true;
}

_Bool Harness_GameMapEventDone(void)
{
    if (!Harness_GameIdle())
        return false;
    if (sTrigger.seen) {
        sTrigger.active = false;
        return true;
    }
    if (sTrigger.kind == HARNESS_TURN && gPlaySt.chapterTurnNumber < sTrigger.turn) {
        CommandEffectEndPlayerPhase(NULL, NULL);
        return false;
    }
    Harness_Fail(3, "selected map event did not dispatch in chapter %d at turn %d", sChapter, gPlaySt.chapterTurnNumber);
    return false;
}

static void DumpProcs(const struct Proc *proc, int depth, int *remaining)
{
    for (; proc && *remaining > 0; proc = proc->proc_prev) {
        --*remaining;
        Port_Log("%*s%s proc=%p parent=%p script=%p command=%p callback=%p sleep=%d locks=%d",
                 depth * 2, "",
                 proc->proc_name ? proc->proc_name : "(unnamed)", (const void *)proc,
                 proc->proc_parent, (const void *)proc->proc_script, (const void *)proc->proc_scrCur,
                 (const void *)proc->proc_idleCb, proc->proc_sleepTime, proc->proc_lockCnt);
        if (depth < 12)
            DumpProcs(proc->proc_child, depth + 1, remaining);
    }
}

void Harness_GameDiagnostic(void)
{
    Port_Log("chapter=%d route=%d phase=%d turn=%d keys=%#x masked=%#x", sChapter, gPlaySt.chapterModeIndex,
             gPlaySt.faction, gPlaySt.chapterTurnNumber, gKeyStatusPtr->newKeys, GetKeyStatus_IgnoreMask());
    struct EventEngineProc *event = Proc_Find(ProcScr_StdEventEngine);
    if (event)
        Port_Log("event start=%p current=%p command=%#x state=%#x", event->pEventStart,
                 event->pEventCurrent, *event->pEventCurrent, event->evStateBits);
    int remaining = 64;
    for (int root = 0; root < 8; ++root)
        if (ROOT_PROC(root))
            DumpProcs(ROOT_PROC(root), 1, &remaining);
}
