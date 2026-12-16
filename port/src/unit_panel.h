#ifndef PORT_UNIT_PANEL_H
#define PORT_UNIT_PANEL_H

struct PortS2State;
enum PortPanelMode Port_UnitPanelDraw(uint32_t* px, int pitch, int width, const struct PortS2State* state);
void Port_UnitPanelDrawPillar(uint32_t* px, int pitch, int width, int windowColor, bool isLeft);

struct PortMapBattle;
void Port_UnitPanelMapBattleSize(const struct PortMapBattle* mb, bool compact, int* w, int* h);
void Port_UnitPanelDrawMapBattle(uint32_t* px, int pitch, int x, int y, const struct PortMapBattle* mb, bool compact);

#endif
