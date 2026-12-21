// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PORT_THREAT_STATE_H
#define PORT_THREAT_STATE_H

enum { PORT_THREAT_MAX_ENEMIES = 63, PORT_THREAT_OAM_COUNT = 128 };

enum {
    PORT_THREAT_OBJ_NONE,
    PORT_THREAT_OBJ_ENEMY,
    PORT_THREAT_OBJ_EFFECTIVE,
};

struct SMSHandle;

struct PortThreatTile {
    int x, y;
};

struct PortThreatState {
    struct PortThreatTile destination;
    struct PortThreatTile enemies[PORT_THREAT_MAX_ENEMIES];
    unsigned char objects[PORT_THREAT_OAM_COUNT];
    int count;
    int effectiveCount;
    int cameraX, cameraY;
    int mapWidth, mapHeight;
};

// Read a fresh snapshot for the frame being drawn, including after a state load.
void Port_ThreatSnapshot(struct PortThreatState *state);
int Port_PlayerPhaseSelectingMove(void);
int Port_ThreatUnitSpriteTag(const struct SMSHandle *sprite);

struct PortDangerZoneState {
    int active;
    int mapW, mapH;
    int cameraX, cameraY;
    unsigned char grid[64][64];
};

void Port_DangerZoneToggle(void);
void Port_DangerZoneSnapshot(struct PortDangerZoneState *out);

#endif
