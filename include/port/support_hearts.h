// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PORT_SUPPORT_HEARTS_H
#define PORT_SUPPORT_HEARTS_H

#include <stdbool.h>
#include <stdint.h>

// Called by UnitGainSupportExp when a unit gains support points at turn start.
void Port_SupportHeartNotify(int tileX, int tileY);

// Game-side query: returns 1 when on the battle map, filling camera/map bounds
// and setting *ready = 1 once PlayerPhase_MainIdle is active (banner finished).
int Port_SupportHeartGameCamera(int* camX, int* camY, int* mapW, int* mapH, int* ready);

// Advances and draws any active floating heart indicators onto the frame overlay.
void Port_SupportHeartsDraw(uint32_t* frame, int width, int origin, bool reference);

// Clears queued/active hearts on reset or state load.
void Port_SupportHeartsReset(void);

#endif
