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
    int boxLeft, boxTop, boxRight, boxBottom; /* vanilla HP window bounds, px */
    int hidden;                    /* a battle quote is up: draw nothing */
    unsigned char windowColor;
};

/* Game side, once per drawn frame: the stats are taken when the map battle
 * starts and kept until it ends. Returns the fighter count (0: none). */
void Port_MapBattleReset(void);
int Port_MapBattleSnapshot(struct PortMapBattle* out);

/* Port side. */
void Port_MapBattleSetEnabled(int enabled);
int Port_MapBattleEnabled(void);

#ifdef __cplusplus
}
#endif

#endif /* PORT_MAPBATTLE_H */
