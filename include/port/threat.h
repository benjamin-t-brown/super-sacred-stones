// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PORT_THREAT_STATE_H
#define PORT_THREAT_STATE_H

enum { PORT_THREAT_MAX_ENEMIES = 63 };

struct PortThreatTile {
    int x, y;
};

struct PortThreatState {
    struct PortThreatTile destination;
    struct PortThreatTile enemies[PORT_THREAT_MAX_ENEMIES];
    int count;
    int cameraX, cameraY;
    int mapWidth, mapHeight;
};

// Read a fresh snapshot for the frame being drawn, including after a state load.
void Port_ThreatSnapshot(struct PortThreatState *state);
int Port_PlayerPhaseMoveDestination(struct PortThreatTile *tile);

#endif
