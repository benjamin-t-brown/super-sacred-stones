// SPDX-License-Identifier: GPL-3.0-or-later
// Click / touch R-info on the stat screen. The targets are the stat screen's
// own HelpBoxInfo nodes: the page's D-pad graph is walked from its root, and a
// tap on a node's element opens (or moves) the HelpBox there, running the
// same redirect/populate hooks as R + D-pad.
#include "global.h"

#include "port/platform.h"

#include "bmitem.h"
#include "bmreliance.h"
#include "bmunit.h"
#include "fontgrp.h"
#include "hardware.h"
#include "constants/classes.h"
#include "constants/songs.h"
#include "helpbox.h"
#include "proc.h"
#include "soundwrapper.h"
#include "statscreen.h"
#ifdef FE8_GAME_CERULEAN
#include "cc_skills.h"
extern void HbPopulate_CcSkill(struct HelpBoxProc* proc);
extern int CcStatHelpTargetValid(const struct HelpBoxInfo* info);
#endif

enum {
    MAX_NODES = 32,

    // The page arrows in the header: one 8x16 sprite each, at y 3.
    ARROW_Y = 3,
    ARROW_WIDTH = 8,
    ARROW_HEIGHT = 16,

    // The support list: affinity icon to rank letter, one row per supporter.
    SUPPORT_LEFT = 128,
    SUPPORT_RIGHT = 208,
    SUPPORT_ROW_HEIGHT = 16,

    ROW_HEIGHT = 16,

    // Page 0 stat columns: labels, where the bar starts, where the value and
    // the "+n" bonus are.
    LEFT_LABEL = 104,
    LEFT_BAR = 124,
    LEFT_VALUE_END = 144,
    RIGHT_LABEL = 168,
    RIGHT_BAR = 188,
    RIGHT_VALUE_END = 208,

    // Where Trv / Cond draw their value.
    RIGHT_VALUE_TEXT = 192,
};

// A part of an element on screen; right and bottom are exclusive.
struct TapRect {
    int left, top, right, bottom;
};

// A node is identified by its page and hand position.
#define NODE(x, y) ((y) << 8 | (x))

static void SetRect(struct TapRect* rect, int left, int top, int right, int bottom)
{
    rect->left = left;
    rect->top = top;
    rect->right = right;
    rect->bottom = bottom;
}

extern void HbRedirect_SSSupports(struct HelpBoxProc* proc);

static int IsUsable(const struct HelpBoxInfo* info)
{
    // DisplayPage1 draws no inventory rows for a Gorgon Egg, carried items or not.
    if (info->redirect == HbRedirect_SSItem)
        return !UNIT_IS_GORGON_EGG(gStatScreen.unit)
            && gStatScreen.unit->items[info->msgId] != 0;

    if (info->redirect == HbRedirect_SSSupports)
        return GetUnitTotalSupportLevel(gStatScreen.unit) != 0;

#ifdef FE8_GAME_CERULEAN
    if (info->populate == HbPopulate_CcSkill)
        return CcStatHelpTargetValid(info);
#endif

    return TRUE;
}

// Every node reachable with the D-pad on the current page.
static int CollectNodes(const struct HelpBoxInfo** nodes)
{
    int count = 1, next, i, j;

    switch (gStatScreen.page)
    {
    case STATSCREEN_PAGE_0:
        nodes[0] = &gHelpInfo_Ss0Pow;
        break;

    case STATSCREEN_PAGE_1:
        nodes[0] = &gHelpInfo_Ss1Item0;
        break;

    case STATSCREEN_PAGE_2:
        nodes[0] = &gHelpInfo_Ss2Rank0;
        break;

    default:
        return 0;
    }

    for (next = 0; next < count; ++next)
    {
        const struct HelpBoxInfo* adjacent[4];

        adjacent[0] = nodes[next]->adjUp;
        adjacent[1] = nodes[next]->adjDown;
        adjacent[2] = nodes[next]->adjLeft;
        adjacent[3] = nodes[next]->adjRight;

        for (i = 0; i < 4; ++i)
        {
            if (!adjacent[i])
                continue;

            for (j = 0; j < count; ++j)
                if (nodes[j] == adjacent[i])
                    break;

            if (j == count && count < MAX_NODES)
                nodes[count++] = adjacent[i];
        }
    }

    return count;
}

// Rows DisplaySupportList draws.
static int CountSupportRows(void)
{
    int i, rows = 0;

    for (i = 0; i < GetUnitSupporterCount(gStatScreen.unit); ++i)
        if (GetUnitSupportLevel(gStatScreen.unit, i) != 0)
            ++rows;

    return rows;
}

// How far right a DrawStatWithBar row is drawn: value, bar (its length follows
// the cap) or bonus, whichever reaches furthest.
static int StatRight(int barLeft, int valueEnd, int base, int total, int max)
{
    int right = barLeft + max * 41 / 30 + 2;

    if (right < valueEnd)
        right = valueEnd;

    // PutNumberBonus: the sign follows the value, then one or two digits.
    if (total != base && right < valueEnd + (total - base >= 10 ? 24 : 16))
        right = valueEnd + (total - base >= 10 ? 24 : 16);

    return right;
}

// The parts of the screen that node's element covers, as currently drawn.
// Anything outside them is blank space. Returns how many rects were set.
static int GetNodeRects(const struct HelpBoxInfo* info, struct TapRect rects[2])
{
    struct Unit* unit = gStatScreen.unit;
    int node = NODE(info->xDisplay, info->yDisplay);
    int half = unit->state & US_RESCUING ? 2 : 1;
    int y = info->yDisplay;
    const char* str;
    int left, right;

    // Left pane, on every page.
    switch (node)
    {
    case NODE(24, 80): // portrait frame, and the name centred below it
        str = GetStringFromIndex(UNIT_NAME_ID(unit));
        left = 24 + GetStringTextCenteredPos(0x30, str);
        SetRect(&rects[0], 3, 3, 94, 82);
        SetRect(&rects[1], left, 82, left + GetStringTextLen(str), 96);
        return 2;

    case NODE(6, 104): // class name
        str = GetStringFromIndex(unit->pClassData->nameTextId);
        SetRect(&rects[0], 8, 104, 8 + GetStringTextLen(str), 120);
        return 1;

    case NODE(6, 120): // level
        SetRect(&rects[0], 8, 120, 40, 136);
        return 1;

    case NODE(38, 120): // experience
        SetRect(&rects[0], 40, 120, 64, 136);
        return 1;

    case NODE(6, 136): // HP
        SetRect(&rects[0], 8, 136, 64, 152);
        return 1;
    }

    switch (gStatScreen.page)
    {
    case STATSCREEN_PAGE_0:
#ifdef FE8_GAME_CERULEAN
        if (info->populate == HbPopulate_CcSkill)
        {
            // 16x16 skill icons laid out on a 24x16 grid (x = 166, 190, 214; y = 120, 136).
            SetRect(&rects[0], info->xDisplay, y, info->xDisplay + 20, y + ROW_HEIGHT);
            return 1;
        }
        switch (node)
        {
        case NODE(102, 24): // Str
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                unit->pow, GetUnitPower(unit), UNIT_POW_MAX(unit));
            break;

        case NODE(102, 40): // Mag
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                CcGetUnitMagicBase(unit), CcGetBattleMagic(unit), CcGetUnitMagicMax(unit));
            break;

        case NODE(102, 56): // Skl
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                unit->skl / half, GetUnitSkill(unit), UNIT_SKL_MAX(unit) / half);
            break;

        case NODE(102, 72): // Spd
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                unit->spd / half, GetUnitSpeed(unit), UNIT_SPD_MAX(unit) / half);
            break;

        case NODE(102, 88): // Lck
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                unit->lck, GetUnitLuck(unit), UNIT_LCK_MAX(unit));
            break;

        case NODE(102, 104): // Def
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                unit->def, GetUnitDefense(unit), UNIT_DEF_MAX(unit));
            break;

        case NODE(102, 120): // Res
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                unit->res, GetUnitResistance(unit), UNIT_RES_MAX(unit));
            break;

        case NODE(102, 136): // Mov
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                UNIT_MOV_BASE(unit), UNIT_MOV(unit), UNIT_MOV_MAX(unit));
            break;

        case NODE(166, 24): // Con
            right = StatRight(RIGHT_BAR, RIGHT_VALUE_END,
                UNIT_CON_BASE(unit), UNIT_CON(unit), UNIT_CON_MAX(unit));
            break;

        case NODE(166, 40): // Aid
            right = RIGHT_VALUE_END
                + (GetUnitAidIconId(UNIT_CATTRIBUTES(unit)) < 0 ? 0 : 16);
            break;

        case NODE(166, 56): // Cond / Status
            if (unit->statusIndex == UNIT_STATUS_NONE)
                right = RIGHT_VALUE_TEXT + GetStringTextLen(GetUnitStatusName(unit));
            else
                right = 232;
            break;

        case NODE(166, 72): // Lead
            right = 232;
            break;

        case NODE(166, 88): // Talk
            right = 232;
            break;

        case NODE(182, 104): // Skills header
            SetRect(&rects[0], 176, y, 224, y + ROW_HEIGHT);
            return 1;

        default:
            return 0;
        }
#else
        switch (node)
        {
        case NODE(102, 24): // Str / Mag
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                unit->pow, GetUnitPower(unit), UNIT_POW_MAX(unit));
            break;

        case NODE(105, 40): // Skl
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                unit->skl / half, GetUnitSkill(unit), UNIT_SKL_MAX(unit) / half);
            break;

        case NODE(102, 56): // Spd
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                unit->spd / half, GetUnitSpeed(unit), UNIT_SPD_MAX(unit) / half);
            break;

        case NODE(102, 72): // Lck
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                unit->lck, GetUnitLuck(unit), UNIT_LCK_MAX(unit));
            break;

        case NODE(102, 88): // Def
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                unit->def, GetUnitDefense(unit), UNIT_DEF_MAX(unit));
            break;

        case NODE(102, 104): // Res
            right = StatRight(LEFT_BAR, LEFT_VALUE_END,
                unit->res, GetUnitResistance(unit), UNIT_RES_MAX(unit));
            break;

        case NODE(166, 24): // Mov
            right = StatRight(RIGHT_BAR, RIGHT_VALUE_END,
                UNIT_MOV_BASE(unit), UNIT_MOV(unit), UNIT_MOV_MAX(unit));
            break;

        case NODE(166, 40): // Con
            right = StatRight(RIGHT_BAR, RIGHT_VALUE_END,
                UNIT_CON_BASE(unit), UNIT_CON(unit), UNIT_CON_MAX(unit));
            break;

        case NODE(166, 56): // Aid, with an icon for mounted units
            right = RIGHT_VALUE_END
                + (GetUnitAidIconId(UNIT_CATTRIBUTES(unit)) < 0 ? 0 : 16);
            break;

        case NODE(166, 72): // Trv
            right = RIGHT_VALUE_TEXT + GetStringTextLen(GetUnitRescueName(unit));
            break;

        case NODE(166, 88): // Affinity
            right = RIGHT_VALUE_END;
            break;

        case NODE(166, 104): // Condition, with its turn count at the far right
            if (unit->statusIndex == UNIT_STATUS_NONE)
                right = RIGHT_VALUE_TEXT + GetStringTextLen(GetUnitStatusName(unit));
            else
                right = 232;
            break;

        default:
            return 0;
        }
#endif

        left = info->xDisplay < RIGHT_LABEL - 2 ? LEFT_LABEL : RIGHT_LABEL;
        SetRect(&rects[0], left, y, right, y + ROW_HEIGHT);
        return 1;

    case STATSCREEN_PAGE_1:
        if (info->redirect == HbRedirect_SSItem)
        {
            // Only the equipped line has the "E" after its uses.
            right = info->msgId == GetUnitEquippedWeaponSlot(unit) ? 232 : 224;
            SetRect(&rects[0], LEFT_LABEL, y, right, y + ROW_HEIGHT);
            return 1;
        }

        switch (node)
        {
        case NODE(118, 120): // Atk
        case NODE(118, 136): // Hit
            SetRect(&rects[0], 112, y, 168, y + ROW_HEIGHT);
            return 1;

        case NODE(174, 104): // Rng
        case NODE(174, 120): // Crit
        case NODE(174, 136): // Avo
            SetRect(&rects[0], 168, y, 228, y + ROW_HEIGHT);
            return 1;
        }

        return 0;

    case STATSCREEN_PAGE_2:
        if (info->redirect == HbRedirect_SSSupports)
        {
            SetRect(&rects[0], SUPPORT_LEFT, y,
                SUPPORT_RIGHT, y + CountSupportRows() * SUPPORT_ROW_HEIGHT);
            return 1;
        }

        // Weapon icon, rank letter and bar.
        switch (node)
        {
        case NODE(104, 24):
        case NODE(104, 40):
        case NODE(168, 24):
        case NODE(168, 40):
            SetRect(&rects[0], info->xDisplay, y, info->xDisplay + 56, y + ROW_HEIGHT);
            return 1;
        }

        return 0;
    }

    return 0;
}

static int HitNode(const struct HelpBoxInfo* info, int x, int y)
{
    struct TapRect rects[2];
    int count = GetNodeRects(info, rects);
    int i;

    for (i = 0; i < count; ++i)
        if (x >= rects[i].left && x < rects[i].right && y >= rects[i].top && y < rects[i].bottom)
            return TRUE;

    return FALSE;
}

static const struct HelpBoxInfo* HitTest(int x, int y)
{
    const struct HelpBoxInfo* nodes[MAX_NODES];
    int count = CollectNodes(nodes);
    int i;

    for (i = 0; i < count; ++i)
        if (IsUsable(nodes[i]) && HitNode(nodes[i], x, y))
            return nodes[i];

    return NULL;
}

// -1 / +1 for the left / right page arrow, else 0. The hit area is the sprite
// as drawn: an arrow jumps outwards and drifts back after a page change.
static int HitPageArrow(int x, int y)
{
    const struct StatScreenPageNameProc* arrows = Proc_Find(gProcScr_SSPageNumCtrl);

    x -= gStatScreen.xDispOff;
    y -= gStatScreen.yDispOff + ARROW_Y;

    if (!arrows || y < 0 || y >= ARROW_HEIGHT)
        return 0;

    if (x >= arrows->xLeftCursor && x < arrows->xLeftCursor + ARROW_WIDTH)
        return -1;

    if (x >= arrows->xRightCursor && x < arrows->xRightCursor + ARROW_WIDTH)
        return +1;

    return 0;
}

static void TurnPage(int direction, struct Proc* proc)
{
    u16 key = direction < 0 ? DPAD_LEFT : DPAD_RIGHT;

    gStatScreen.page = (gStatScreen.page + gStatScreen.pageAmt + direction) % gStatScreen.pageAmt;
    StartPageSlide(key, gStatScreen.page, proc);
}

// An arrow tapped with a HelpBox open: the page turns once the box has closed,
// by which time the arrow may have drifted away from the tapped pixel.
static s8 sPendingTurn;
static struct Proc* sPendingScreen;

// HelpBox closed. Returns TRUE when the tap changed what the screen is doing.
int Port_StatScreenTapIdle(struct Proc* proc)
{
    const struct HelpBoxInfo* info;
    int x, y, direction;

    direction = sPendingScreen == proc ? sPendingTurn : 0;
    sPendingScreen = NULL;

    if (direction)
    {
        TurnPage(direction, proc);
        return TRUE;
    }

    if (!Port_PointerPeekTap(&x, &y))
        return FALSE;

    Port_PointerClearTap();

    direction = HitPageArrow(x, y);

    if (direction)
    {
        TurnPage(direction, proc);
        return TRUE;
    }

    info = HitTest(x, y);

    if (!info)
        return FALSE;

    Proc_Goto(proc, 0);
    gStatScreen.help = info;
    StartStatScreenHelp(gStatScreen.page, proc);
    return TRUE;
}

// Whether the stat screen is up: a finger on the picture is then its own.
int Port_StatScreenTakesTaps(void)
{
    return Proc_Find(gProcScr_StatScreen) != NULL;
}

// Whether the next update would look at a tap: the stat screen is waiting for
// input, on its own or with its HelpBox open. A tap at any other time (on the
// map, during a slide) is dropped, never kept for a later screen.
int Port_StatScreenTapReady(void)
{
    struct Proc* statScreen = Proc_Find(gProcScr_StatScreen);
    struct Proc* mover;

    if (!statScreen || gStatScreen.inTransition)
        return FALSE;

    if (!statScreen->proc_lockCnt)
        return statScreen->proc_idleCb == (ProcFunc)StatScreen_OnIdle;

    mover = Proc_Find(gProcScr_HelpBoxMoveCtrl);

    return mover && mover->proc_parent == statScreen
        && mover->proc_idleCb == (ProcFunc)HbMoveCtrl_OnIdle;
}

// HelpBox open. Other users of the HelpBox mover are left alone.
int Port_StatScreenTapHelp(struct HelpBoxProc* proc)
{
    const struct HelpBoxInfo* info;
    struct Proc* statScreen = Proc_Find(gProcScr_StatScreen);
    int x, y, direction;

    if (!statScreen || proc->proc_parent != statScreen || !Port_PointerPeekTap(&x, &y))
        return FALSE;

    Port_PointerClearTap();
    direction = HitPageArrow(x, y);

    if (direction)
    {
        sPendingTurn = direction;
        sPendingScreen = statScreen;
        Proc_Break(proc);
        return TRUE;
    }

    info = HitTest(x, y);

    if (!info || info == proc->info)
    {
        Proc_Break(proc);
        return TRUE;
    }

    proc->info = info;
    PlaySoundEffect(SONG_SE_SYS_CURSOR_LR1);
    Proc_Goto(proc, 0);
    return TRUE;
}
