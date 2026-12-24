#ifndef PORT_UNIT_PANEL_ASSETS_H
#define PORT_UNIT_PANEL_ASSETS_H

#include <stdint.h>

struct PortPanelGlyph {
    uint32_t rows[16];
    int width;
};

struct Unit;
struct PortS2Detail;
void Port_UnitPanelBattleInfo(struct PortS2Detail* detail, struct Unit* unit);
const struct PortPanelGlyph* Port_UnitPanelGlyph(unsigned char ch);
/* 8 x 8 ABGR numeral from Img_MapBattleInfoNum + Pal_MapBattleInfoNum (0..9, 0: transparent). */
const uint32_t* Port_MapBattleNumGlyph(int digit);
const uint32_t* Port_UnitPanelBattleSprite(int id, int uniquePal, int faction, int* w, int* h);
const uint32_t* Port_UnitPanelIcon(int id); /* 16 x 16 */
/* The 80 x 72 face of the status screen as ABGR (0: transparent); NULL for no
 * portrait. */
enum { PORT_PORTRAIT_W = 80, PORT_PORTRAIT_H = 72 };
const uint32_t* Port_UnitPanelPortrait(int fid);
uint32_t Port_UnitPanelMatte(int windowColor);
unsigned char Port_WidePanelDocked(void);
unsigned char Port_WidePanelMapDockable(void);
unsigned char Port_StatScreenActive(void);
void Port_WidePanelReset(void);
unsigned char Port_UnitPanelWindowColor(void);
/* The chapter-start animation (chapter number and name) is playing. */
unsigned char Port_WideChapterIntroActive(void);

static inline uint32_t PortPanel_Bgr555(unsigned c)
{
    const unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    return 0xFF000000u | ((b << 3 | b >> 2) << 16) | ((g << 3 | g >> 2) << 8) | (r << 3 | r >> 2);
}

#endif
