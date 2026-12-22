#include "global.h"
#include "types.h"
#include "bmunit.h"
#include "bmphase.h"
#include "bm.h"
#include "prepscreen.h"
#include "variables.h"
#include "functions.h"

int GetLastStatScreenUid(void);
void ProcFun_ResetCursorPosition(ProcPtr proc);
void ADJUSTFROMXI_MoveCameraOnSomeUnit(ProcPtr proc);

struct ProcCmd CONST_DATA gProcScr_ResetCursorPosition[] = {
    PROC_CALL(ProcFun_ResetCursorPosition),
    PROC_YIELD,
    PROC_END
};

struct ProcCmd CONST_DATA gProcScr_ADJUSTSFROMXI[] = {
    PROC_NAME("ADJUSTSFROMXI"),
    PROC_CALL(ADJUSTFROMXI_MoveCameraOnSomeUnit),
    PROC_SLEEP(1),
    PROC_END
};


#ifdef PLATFORM_PC
// The leader may be absent (chapter jumps, Cerulean Crescent routes). The GBA
// reads BIOS through the NULL pointer; native hosts fall back to the first
// deployed blue unit, or leave the cursor where it is.
static struct Unit *GetStartCursorUnit(void)
{
    struct Unit *unit = GetUnitFromCharId(GetPlayerLeaderPid());
    int i;

    if (unit)
        return unit;

    for (i = FACTION_BLUE + 1; i < FACTION_BLUE + 0x40; i++) {
        unit = GetUnit(i);
        if (UNIT_IS_VALID(unit) && !(unit->state & (US_HIDDEN | US_DEAD | US_NOT_DEPLOYED)))
            return unit;
    }

    return NULL;
}
#endif

void GetPlayerStartCursorPosition(int *px, int *py)
{
    struct Unit *unit;
    if (1 == gPlaySt.chapterTurnNumber) {
#ifdef PLATFORM_PC
        unit = GetStartCursorUnit();
        if (unit)
#else
        unit = GetUnitFromCharId(GetPlayerLeaderPid());
#endif
        {
        gPlaySt.xCursor = unit->xPos;
        gPlaySt.yCursor = unit->yPos;
        }
    }

#ifdef PLATFORM_PC
    if (1 != gPlaySt.config.autoCursor && (unit = GetStartCursorUnit()) != NULL) {
#else
    if (1 != gPlaySt.config.autoCursor) {
        unit = GetUnitFromCharId(GetPlayerLeaderPid());
#endif
        *px = unit->xPos;
        *py = unit->yPos;
    } else {
        *px = gPlaySt.xCursor;
        *py = gPlaySt.yCursor;
    }
}

void GetEnemyStartCursorPosition(int *px, int *py)
{
    int i;

    for (i = gPlaySt.faction + 1; i < gPlaySt.faction + 0x40; i++) {
        struct Unit *unit = GetUnit(i);
        if (!UNIT_IS_VALID(unit))
            continue;
        
        if (unit->state & (US_HIDDEN | US_BIT9))
            continue;
        
        *px = unit->xPos;
        *py = unit->yPos;

        if (CA_BOSS & UNIT_CATTRIBUTES(unit))
            break;
    }
}

void ProcFun_ResetCursorPosition(ProcPtr proc)
{
    int x, y;
    
    x = -1;
    y = -1;

    if (0 == GetPhaseAbleUnitCount(gPlaySt.faction)) {
        Proc_End(proc);
        return;
    }

    switch (gPlaySt.faction) {
    case FACTION_BLUE:
        GetPlayerStartCursorPosition(&x, &y);
        break;
    
    case FACTION_GREEN:
    case FACTION_RED:
        GetEnemyStartCursorPosition(&x, &y);
        break;
    
    default:
        break;
    }

    if ((x >= 0) && (y >= 0)) {
        EnsureCameraOntoPosition(proc, x, y);
        SetCursorMapPosition(x, y);
    }
}

void ADJUSTFROMXI_MoveCameraOnSomeUnit(ProcPtr proc)
{
    int x, y;
    struct Unit *unit = GetUnit(GetLastStatScreenUid());

    if (NULL == unit)
        return;

    x = unit->xPos;
    y = unit->yPos;
    EnsureCameraOntoPosition(proc, x, y);
    SetCursorMapPosition(x, y);
}
