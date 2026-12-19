#ifndef PORT_S2_STATE_H
#define PORT_S2_STATE_H

/*
 * fire-emblem-ss-recomp: game-state snapshot (unit panel details, battle forecast,
 * map battle stats) read from the game state by port/game/screen2_game.c and
 * drawn by the widescreen unit panel.
 *
 * Shared by game code and port code: plain C types only. Text keeps the
 * System font's accented letters.
 */

#ifdef __cplusplus
extern "C" {
#endif

#define PORT_S2_NAME_LEN 16
#define PORT_S2_MAX_ITEMS 5

enum {
    PORT_S2_FACTION_BLUE,
    PORT_S2_FACTION_GREEN,
    PORT_S2_FACTION_RED,
    PORT_S2_FACTION_PURPLE,
    PORT_S2_FACTION_OBJECT, /* walls and snags */
};

struct PortS2Unit {
    unsigned char id;  /* game unit index (faction in the top bits) */
    unsigned char faction;
    unsigned char x, y;
    unsigned char hp, maxHp, level;
    unsigned char acted;  /* greyed out: already moved this turn */
    unsigned char boss;
    unsigned char sms;    /* standing map sprite id */
    unsigned char rescuing;
    char name[PORT_S2_NAME_LEN];
    char className[PORT_S2_NAME_LEN];
};

struct PortS2Item {
    char name[PORT_S2_NAME_LEN];
    unsigned char uses, maxUses; /* maxUses 0: unbreakable */
    unsigned char icon;
    unsigned char equipped;
};

struct PortS2Detail {
    int valid;
    struct PortS2Unit unit;
    unsigned char exp;
    signed char pow, skl, spd, lck, def, res, con, mov, aid;
    unsigned char magic; /* "Mag" instead of "Str" */
    unsigned short banimId; /* one-based, 0: no battle animation */
    short banimPalId; /* character palette index, or -1 for the faction palette */
    char status[PORT_S2_NAME_LEN];
    int itemCount;
    struct PortS2Item items[PORT_S2_MAX_ITEMS];
};

struct PortS2Fighter {
    char name[PORT_S2_NAME_LEN];
    char weapon[PORT_S2_NAME_LEN];
    unsigned char faction;
    int hp, maxHp;
    int mt, hit, crit, as, def;  /* -1: can't counter */
    int hits;                    /* attacks in the round (x2, x4...) */
    int effective;
    int icon;                    /* weapon icon id, -1: none (live card only) */
};

/* PortS2Forecast.valid: 1 for the combat forecast, this for a battle in progress */
#define PORT_S2_FORECAST_LIVE 2

struct PortS2Forecast {
    int valid;
    struct PortS2Fighter attacker, defender;
};

struct PortS2State {
    int onMap;  /* 0: no battle map (title, world map, menus...) */
    unsigned char windowColor;

    struct PortS2Detail detail;  /* the unit under the cursor (or acting) */
    struct PortS2Forecast forecast;
};

/* Lightweight, read-only sidebar snapshot with stricter fog/visibility checks. */
const struct PortS2State* Port_S2UnitSnapshot(void);

/* The two fighters of a battle animation on screen (attacker first): their
 * portrait (0: none) and details (name, faction, battle sprite for units
 * without a portrait). */
struct PortS2BattleFaces {
    int fid[2];
    struct PortS2Detail fighter[2];
};
/* NULL unless a battle animation is running. */
const struct PortS2BattleFaces* Port_S2BattleFaces(void);

/* A standing map sprite: ABGR, w x h, frame 0..2, palette PORT_S2_FACTION_*
 * (or 4 = grey). NULL if it can't be drawn. Game thread only. */
const unsigned int* Port_S2Sprite(int sms, int palette, int frame, int* w, int* h);
static inline int Port_S2StandingFrame(unsigned long long frame)
{
    static const unsigned char anim[] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 2, 2, 2, 2, 2, 2, 2, 1 };
    return anim[(frame / 4) % sizeof(anim)];
}

#ifdef __cplusplus
}
#endif

#endif /* PORT_S2_STATE_H */
