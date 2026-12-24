#ifndef PORT_UNIT_PANEL_H
#define PORT_UNIT_PANEL_H

struct PortS2State;
enum PortPanelMode Port_UnitPanelDraw(uint32_t* px, int pitch, int width, const struct PortS2State* state);
void Port_UnitPanelDrawPillar(uint32_t* px, int pitch, int width, int windowColor, bool isLeft);
struct PortS2BattleFaces;
/* The right bar during a battle animation: both fighters' portraits. */
void Port_UnitPanelDrawBattleFaces(uint32_t* px, int pitch, int width, int windowColor,
                                   const struct PortS2BattleFaces* faces);

enum {
    PORT_MAP_BATTLE_COLUMN_W = 45,
    PORT_MAP_BATTLE_COLUMN_H = 27,
    PORT_MAP_BATTLE_BAR_H = 19,
};
struct PortS2Fighter;
void Port_UnitPanelDrawMapBattleColumn(uint32_t* px, int pitch, int x, int y, const struct PortS2Fighter* f,
                                       unsigned short fill555);
void Port_UnitPanelDrawMapBattleBar(uint32_t* px, int pitch, int x, int y, int w, const struct PortS2Fighter* f,
                                    unsigned short fill555);

#endif
