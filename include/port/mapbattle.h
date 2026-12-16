// SPDX-License-Identifier: GPL-3.0-or-later
// Live combat readout shown while a battle plays out as a map animation
// (including animation fallbacks): game side in port/game/screen2_game.c,
// drawing in port/src/map_battle_stats.c.
#ifndef PORT_MAPBATTLE_H
#define PORT_MAPBATTLE_H

#include "screen2.h"

#ifdef __cplusplus
extern "C" {
#endif

struct PortMapBattle {
    int count;                     /* 1 or 2 fighters; 0: no map battle */
    struct PortS2Fighter fighter[2]; /* hp is live; mt/hit/crit -1: can't counter */
    int icon[2];                   /* item icon id, or -1 */
    int unitX[2], unitY[2];        /* combatants' top-left on the GBA screen, px */
    /* Rendered fighter extents on the GBA screen, px, right/bottom exclusive:
     * the animated map sprite (all current OAM parts, including weapons and
     * animation offsets), or the unit's tile when no sprite is available. */
    int unitLeft[2], unitTop[2], unitRight[2], unitBottom[2];
    /* Rendered vanilla HP window geometry (GBA screen px, BG1 scroll applied).
     * box* is the visible frame, right/bottom exclusive; boxLow is the
     * inclusive y of its lowest drawn pixel, including the HP-number tab. */
    int boxLeft, boxTop, boxRight, boxBottom;
    int boxLow;
    /* Rendered horizontal span [left, right) of each combatant's half of the
     * vanilla window (the half showing that unit's name and HP bar). */
    int halfLeft[2], halfRight[2];
    int hidden;                    /* a battle quote is up: draw nothing */
    unsigned char windowColor;
    /* Column fill per fighter (GBA BGR555): the dark band shade of the same
     * faction palette that colors that fighter's half of the vanilla window,
     * so enemies read red, players blue and allies green regardless of the
     * player's window color setting. 0: fall back to the default blue. */
    unsigned short fill[2];
};

/* Game side, once per drawn frame: the stats are taken when the map battle
 * starts and kept until it ends. Returns the fighter count (0: none). */
void Port_MapBattleReset(void);
int Port_MapBattleSnapshot(struct PortMapBattle* out);
/* Records an OAM list submitted for the frame being built, so collision
 * checks use the parts the PPU actually draws (see Port_PutOamHi/Lo). */
void Port_MapBattleRecordOam(int x, int y, const unsigned short* list, int oam2);

/* Port side. */
void Port_MapBattleSetEnabled(int enabled);
int Port_MapBattleEnabled(void);

#ifdef __cplusplus
}
#endif

#endif /* PORT_MAPBATTLE_H */
