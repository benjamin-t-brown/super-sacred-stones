// SPDX-License-Identifier: GPL-3.0-or-later
// Draws live map battle stats on the host over the finished frame.
#include "port.h"
#include "unit_panel.h"
#include "../../include/port/mapbattle.h"

#if defined(__clang__)
#pragma clang section bss = "" data = ""
#endif

static bool sEnabled = true;
// Vertical attachment side locked once when a battle's HP banner finishes
// opening, so the readout never slides or flips mid-animation.
static bool sSideLocked = false;
static bool sAttachBelow = true;

void Port_MapBattleSetEnabled(int enabled)
{
    sEnabled = enabled != 0;
}

int Port_MapBattleEnabled(void)
{
    return sEnabled;
}

bool Port_MapBattleCard(struct PortS2Forecast* card, unsigned char* windowColor)
{
    struct PortMapBattle mb;
    if (!sEnabled || Port_MapBattleSnapshot(&mb) < 1 || mb.hidden)
        return false;
    memset(card, 0, sizeof(*card));
    card->valid = PORT_S2_FORECAST_LIVE;
    card->attacker = mb.fighter[0];
    card->attacker.icon = mb.icon[0];
    if (mb.count > 1) {
        card->defender = mb.fighter[1];
        card->defender.icon = mb.icon[1];
    } else {
        card->defender.icon = -1; /* single-actor effect: no second card */
        card->defender.maxHp = 0;
    }
    *windowColor = mb.windowColor;
    return true;
}

bool Port_MapBattleDraw(uint32_t* frame, int pitch, int origin)
{
    struct PortMapBattle mb;
    if (!sEnabled || Port_MapBattleSnapshot(&mb) < 1 || mb.hidden || mb.boxTop < 0) {
        sSideLocked = false;
        return false;
    }
    // Attach directly below the HP-number tab or directly above the banner's
    // top border. Lock the choice once when the banner finishes opening using
    // only the fighters' static tile positions (never animated sprite bounds),
    // so the readout never slides or flips mid-battle.
    const int belowY = mb.boxLow + 1;
    const int aboveY = mb.boxTop - PORT_MAP_BATTLE_BAR_H + 1;
    if (!sSideLocked) {
        int fy = 0;
        for (int i = 0; i < mb.count; i++)
            fy += mb.unitY[i] + 8;
        fy /= mb.count;
        const int wy = (mb.boxTop + mb.boxLow) / 2;
        const bool belowFits = belowY + PORT_MAP_BATTLE_BAR_H <= GBA_SCREEN_HEIGHT - 2;
        const bool aboveFits = aboveY >= 2;
        if (fy <= wy)
            sAttachBelow = belowFits || !aboveFits;
        else
            sAttachBelow = !aboveFits && belowFits;
        sSideLocked = true;
    }
    int y = sAttachBelow ? belowY : aboveY;
    if (y < 0)
        y = 0;
    if (y + PORT_MAP_BATTLE_BAR_H > GBA_SCREEN_HEIGHT)
        y = GBA_SCREEN_HEIGHT - PORT_MAP_BATTLE_BAR_H;

    bool drew = false;
    for (int i = 0; i < mb.count; i++) {
        const int x = mb.halfLeft[i];
        const int w = mb.halfRight[i] - mb.halfLeft[i];
        if (w <= 0 || x < 0 || x + w > GBA_SCREEN_WIDTH)
            continue;
        Port_UnitPanelDrawMapBattleBar(frame, pitch, origin + x, y, w, &mb.fighter[i], mb.fill[i]);
        drew = true;
    }
    return drew;
}
