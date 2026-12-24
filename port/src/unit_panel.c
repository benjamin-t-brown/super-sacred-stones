// SPDX-License-Identifier: GPL-3.0-or-later
#include "port.h"

#include <stdio.h>

#include "unit_panel.h"
#include "../../include/port/screen2.h"
#include "../../include/port/unit_panel_assets.h"
#include "../../include/port/mapbattle.h"

#define RGB(r, g, b) (0xFF000000u | (uint32_t)(b) << 16 | (uint32_t)(g) << 8 | (uint32_t)(r))
#define RGB5(r, g, b) ((r) | (g) << 5 | (b) << 10)

static const uint32_t kBrown = RGB(82, 49, 16);
static const uint32_t kCream = RGB(247, 239, 198);
static const uint32_t kDark = RGB(39, 25, 15);
static const uint32_t kShade = RGB(61, 42, 28);
static const uint32_t kHighlight = RGB(152, 119, 72);
static const uint32_t kWhite = RGB(255, 249, 227);
static const uint32_t kGold = RGB(255, 223, 129);
static const uint32_t kShadow = RGB(30, 23, 27);

struct Panel {
    uint32_t* px;
    int pitch, width;
    int margin, right;
    bool full;
    int yMin, yMax; // glyph rows outside this range are clipped
};

static int Min(int a, int b) { return a < b ? a : b; }
static int Max(int a, int b) { return a > b ? a : b; }

static void Fill(const struct Panel* p, int x, int y, int w, int h, uint32_t color)
{
    for (int iy = Max(y, 0); iy < Min(y + h, GBA_SCREEN_HEIGHT); iy++) {
        uint32_t* row = p->px + iy * p->pitch;
        for (int ix = Max(x, 0); ix < Min(x + w, p->width); ix++)
            row[ix] = color;
    }
}

static uint32_t ShiftRgb(uint32_t color, int delta);

// The bevel texture of the side bars: a diamond lattice over the window-colour
// matte (column `dx` from the bar's left edge, screen row `y`).
static uint32_t BevelTexel(int dx, int y, uint32_t matte, uint32_t hiTex, uint32_t loTex)
{
    const int v = (y - 5) & 7;
    const int dv = v < 4 ? (7 - 2 * v) : (2 * v - 7); // 2 * |v - 3.5|
    const int u = dx & 7;
    const int du = u < 4 ? (7 - 2 * u) : (2 * u - 7); // 2 * |u - 3.5|
    const int dist2 = du + dv;                        // 2 * (|u-3.5| + |v-3.5|)
    if (dist2 >= 6 && dist2 <= 7)
        return hiTex;
    if (((dx + y) & 3) == 0)
        return loTex;
    return matte;
}

static void Frame(const struct Panel* p, int windowColor)
{
    const uint32_t matte = Port_UnitPanelMatte(windowColor);
    const uint32_t hiTex = ShiftRgb(matte, 7), loTex = ShiftRgb(matte, -5);
    Fill(p, 0, 0, p->width, GBA_SCREEN_HEIGHT, kBrown);
    Fill(p, 0, 2, p->width, 1, kCream);
    Fill(p, 0, 157, p->width, 1, kCream);
    Fill(p, 0, 5, p->width, 150, kDark);
    Fill(p, 1, 5, 1, 150, kHighlight);
    Fill(p, p->width - 2, 5, 1, 150, kShade);
    for (int y = 5; y < 155; y++) {
        uint32_t* row = p->px + y * p->pitch;
        for (int x = 2; x < p->width - 2; x++)
            row[x] = BevelTexel(x, y, matte, hiTex, loTex);
    }
}

// Five three-pixel rows, stored from low to high bits. Lowercase uses the
// same small capitals, so the compact metrics are uniform for every row.
#define T(a, b, c, d, e) ((a) | (b) << 3 | (c) << 6 | (d) << 9 | (e) << 12)
static const uint16_t kTiny[] = {
    ['0'] = T(7, 5, 5, 5, 7), ['1'] = T(2, 3, 2, 2, 7), ['2'] = T(7, 4, 7, 1, 7),
    ['3'] = T(7, 4, 6, 4, 7), ['4'] = T(5, 5, 7, 4, 4), ['5'] = T(7, 1, 7, 4, 7),
    ['6'] = T(7, 1, 7, 5, 7), ['7'] = T(7, 4, 2, 2, 2), ['8'] = T(7, 5, 7, 5, 7),
    ['9'] = T(7, 5, 7, 4, 7), ['-'] = T(0, 0, 7, 0, 0), ['/'] = T(4, 4, 2, 1, 1),
    ['.'] = T(0, 0, 0, 0, 2),
    ['A'] = T(2, 5, 7, 5, 5), ['B'] = T(3, 5, 3, 5, 3), ['C'] = T(6, 1, 1, 1, 6),
    ['D'] = T(3, 5, 5, 5, 3), ['E'] = T(7, 1, 3, 1, 7), ['F'] = T(7, 1, 3, 1, 1),
    ['G'] = T(6, 1, 5, 5, 6), ['H'] = T(5, 5, 7, 5, 5), ['I'] = T(7, 2, 2, 2, 7),
    ['J'] = T(4, 4, 4, 5, 2), ['K'] = T(5, 5, 3, 5, 5), ['L'] = T(1, 1, 1, 1, 7),
    ['M'] = T(5, 7, 7, 5, 5), ['N'] = T(5, 7, 7, 7, 5), ['O'] = T(2, 5, 5, 5, 2),
    ['P'] = T(3, 5, 3, 1, 1), ['Q'] = T(2, 5, 5, 3, 6), ['R'] = T(3, 5, 3, 5, 5),
    ['S'] = T(6, 1, 2, 4, 3), ['T'] = T(7, 2, 2, 2, 2), ['U'] = T(5, 5, 5, 5, 7),
    ['V'] = T(5, 5, 5, 5, 2), ['W'] = T(5, 5, 7, 7, 5), ['X'] = T(5, 5, 2, 5, 5),
    ['Y'] = T(5, 5, 2, 2, 2), ['Z'] = T(7, 4, 2, 1, 7),
};
#undef T

static void TinyRun(const struct Panel* p, int x, int y, const char* text, uint32_t color, int advance)
{
    for (int shadow = 1; shadow >= 0; shadow--) {
        int gx = x;
        for (const char* s = text; *s; s++, gx += advance) {
            unsigned char c = *s;
            if (c >= 'a' && c <= 'z')
                c -= 'a' - 'A';
            if (c >= sizeof(kTiny) / sizeof(kTiny[0]))
                continue;
            const uint16_t glyph = kTiny[c];
            for (int dy = 0; dy < 5; dy++)
                for (int dx = 0; dx < 3; dx++)
                    if (glyph & (1 << (dy * 3 + dx)))
                        Fill(p, gx + dx + shadow, y + dy + shadow, 1, 1, shadow ? kShadow : color);
        }
    }
}

static void Tiny(const struct Panel* p, int x, int y, const char* text, uint32_t color)
{
    TinyRun(p, x, y, text, color, 4);
}

static int TinyWidth(const char* text)
{
    return 4 * (int)strlen(text);
}

static const struct PortPanelGlyph* Glyph(unsigned char c)
{
    const struct PortPanelGlyph* glyph = Port_UnitPanelGlyph(c);
    return glyph ? glyph : Port_UnitPanelGlyph('?');
}

static int GlyphWidth(unsigned char c)
{
    const struct PortPanelGlyph* glyph = Glyph(c);
    return glyph ? glyph->width : 4;
}

static void DrawGlyphClipped(const struct Panel* p, int x, int y, const struct PortPanelGlyph* glyph, uint32_t color,
                             int height, int clipLeft, int clipRight)
{
    if (!glyph)
        return;
    const uint32_t palette[] = { 0, kShade, color, kShadow };
    for (int dy = 0; dy < height; dy++) {
        // Keep all glyph rows, including the descenders, inside the frame trim.
        if (y + dy < p->yMin || y + dy >= p->yMax)
            continue;
        // The forecast bands merge pairs of rows, giving the body color
        // priority so that thin strokes and descenders survive at eight pixels.
        const int sy = height == 16 ? dy : 2 * dy;
        const uint32_t row = glyph->rows[sy];
        const uint32_t next = height == 16 ? 0 : glyph->rows[sy + 1];
        for (int dx = 0; dx < glyph->width; dx++) {
            const int px = x + dx;
            if (px < clipLeft || px >= clipRight)
                continue;
            const unsigned first = (row >> (dx * 2)) & 3, second = (next >> (dx * 2)) & 3;
            const unsigned shade = second == 2 || first == 0 ? second : first;
            if (shade)
                Fill(p, px, y + dy, 1, 1, palette[shade]);
        }
    }
}

static int MarqueeOffset(int overflow)
{
    if (overflow <= 0)
        return 0;
    const uint64_t pause = 45;
    const uint64_t stepFrames = 4;
    const uint64_t travel = (uint64_t)overflow * stepFrames;
    const uint64_t period = 2 * (pause + travel);
    const uint64_t t = Port_FrameCount() % period;
    if (t < pause)
        return 0;
    if (t < pause + travel)
        return (int)((t - pause) / stepFrames);
    if (t < 2 * pause + travel)
        return overflow;
    return overflow - (int)((t - (2 * pause + travel)) / stepFrames);
}

static void TextRun(const struct Panel* p, int x, int y, int right, const char* text, uint32_t color, int height)
{
    int total = 0;
    for (const char* s = text; *s; s++)
        total += GlyphWidth(*s);
    const int avail = right - x;
    if (avail <= 0)
        return;
    const int scroll = total > avail ? MarqueeOffset(total - avail) : 0;
    int gx = x - scroll;
    for (; *text; text++) {
        const int w = GlyphWidth(*text);
        if (gx + w > x && gx < right)
            DrawGlyphClipped(p, gx, y, Glyph(*text), color, height, x, right);
        gx += w;
    }
}

static void Text(const struct Panel* p, int x, int y, int right, const char* text, uint32_t color)
{
    TextRun(p, x, y, right, text, color, 16);
}

static uint32_t FactionColor(int faction)
{
    switch (faction) {
    case PORT_S2_FACTION_BLUE: return RGB(56, 88, 151);
    case PORT_S2_FACTION_GREEN: return RGB(42, 110, 61);
    case PORT_S2_FACTION_RED: return RGB(151, 50, 53);
    case PORT_S2_FACTION_PURPLE: return RGB(110, 63, 133);
    default: return RGB(106, 92, 78);
    }
}

static void Blit(const struct Panel* p, int x, int y, int w, int h, const uint32_t* src, int sw, int sh, bool grey)
{
    for (int iy = 0; iy < h; iy++) {
        for (int ix = 0; ix < w; ix++) {
            uint32_t c = src[(iy * sh / h) * sw + ix * sw / w];
            if (!c)
                continue;
            if (grey) {
                const unsigned l = ((c & 255) * 5 + (c >> 8 & 255) * 9 + (c >> 16 & 255) * 2) / 16;
                c = RGB(l, l, l);
            }
            Fill(p, x + ix, y + iy, 1, 1, c);
        }
    }
}

static void UnitArt(const struct Panel* p, const struct PortS2Detail* d)
{
    const int bw = p->full ? 34 : 36, bh = p->full ? 34 : 32;
    const int bx = p->margin, by = p->full ? 8 : 28;
    const bool grey = d->unit.acted && d->unit.faction == PORT_S2_FACTION_BLUE;
    int w, h;
    const uint32_t* sprite = Port_UnitPanelBattleSprite(d->banimId, d->banimPalId, d->unit.faction, &w, &h);
    if (!sprite) {
        const int frame = Port_S2StandingFrame(Port_FrameCount());
        sprite = Port_S2Sprite(d->unit.sms, grey ? 4 : d->unit.faction, frame, &w, &h);
    }
    if (!sprite) {
        Fill(p, bx + (bw - 8) / 2, by + (bh - 8) / 2, 8, 8, FactionColor(d->unit.faction));
        return;
    }

    int dw = w, dh = h;
    if (w > bw || h > bh) {
        if (w * bh >= h * bw) {
            dw = bw;
            dh = Max(1, h * bw / w);
        } else {
            dh = bh;
            dw = Max(1, w * bh / h);
        }
    }
    Blit(p, bx + (bw - dw) / 2, by + (bh - dh) / 2, dw, dh, sprite, w, h, grey);
}

static void Metric(const struct Panel* p, int x, int right, int y, const char* label, const char* value)
{
    const int len = (int)strlen(value);
    const int advance = !p->full && len == 4 && right - x <= 18 ? 3 : 4;
    const int vx = right - ((len - 1) * advance + 4);
    char shortLabel[] = { label[0], 0 };
    if (x + TinyWidth(label) > vx)
        label = shortLabel;
    if (x + TinyWidth(label) <= vx)
        Tiny(p, x, y, label, kGold);
    TinyRun(p, vx, y, value, kWhite, advance);
}

static void Number(const struct Panel* p, int x, int right, int y, const char* label, int value)
{
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", value);
    Metric(p, x, right, y, label, buf);
}

static int HpWidth(int w, int hp, int maxHp)
{
    if (hp <= 0 || maxHp <= 0)
        return 0;
    return Max(1, (int)((int64_t)w * Min(hp, maxHp) / maxHp));
}

static void HpBar(const struct Panel* p, int x, int right, int y, int hp, int maxHp, int projected)
{
    const int width = right - x;
    const int current = HpWidth(width - 2, hp, maxHp);
    const int remaining = HpWidth(width - 2, projected, maxHp);
    const unsigned color = (int64_t)hp * 4 <= maxHp ? RGB5(28, 9, 8)
                         : (int64_t)hp * 2 <= maxHp ? RGB5(28, 22, 7) : RGB5(9, 25, 11);
    Fill(p, x, y, width, 4, kDark);
    Fill(p, x + 1, y + 1, current, 2, PortPanel_Bgr555(color));
    if (remaining < current)
        Fill(p, x + 1 + remaining, y + 1, current - remaining, 2, PortPanel_Bgr555(RGB5(14, 6, 7)));
}

static void HpNumbers(const struct Panel* p, int x, int right, int y, int hp, int maxHp)
{
    char buf[24];
    snprintf(buf, sizeof(buf), "%d/%d", hp, maxHp);
    Metric(p, x, right, y, "HP", buf);
}

static void Inventory(const struct Panel* p, const struct PortS2Detail* d)
{
    const int x0 = p->margin;
    const int divider = p->full ? 96 : 119;
    Fill(p, x0, divider, p->right - x0, 1, kShade);
    Fill(p, x0, divider + 1, p->right - x0, 1, kHighlight);
    if (!d->itemCount) {
        Text(p, x0, divider + 1, p->right, "No items", kWhite);
        return;
    }
    for (int i = 0; i < d->itemCount; i++) {
        const struct PortS2Item* item = &d->items[i];
        const uint32_t color = item->equipped ? kGold : kWhite;
        const int x = p->full ? x0 : x0 + i % 2 * 19;
        const int y = p->full ? 100 + i * 11 : 123 + i / 2 * 10;
        const uint32_t* icon = Port_UnitPanelIcon(item->icon);
        char uses[12];

        if (icon)
            Blit(p, x, y, 8, 8, icon, 16, 16, false);
        else
            Tiny(p, x + 2, y + 1, "-", kWhite);
        if (!item->maxUses)
            memcpy(uses, "--", 3);
        else
            snprintf(uses, sizeof(uses), "%u", item->uses);

        if (p->full) {
            const int end = p->width - 4;
            const int valueX = end - TinyWidth(uses);
            Text(p, 16, y - 5, valueX - 1, item->name, color);
            Tiny(p, valueX, y + 1, uses, color);
        } else {
            // Compact item slots fit two durability digits beside the icon.
            TinyRun(p, x + 8, y + 1, uses, color, TinyWidth(uses) > 8 ? 3 : 4);
            if (item->equipped)
                Fill(p, x, y + 8, 8, 1, kGold);
        }
    }
}

static void UnitDetails(const struct Panel* p, const struct PortS2Detail* d)
{
    const struct PortS2Unit* u = &d->unit;
    const int x = p->margin, right = p->right, middle = p->width / 2;
    const int leftEnd = middle - (p->full ? 2 : 1), rightStart = middle + 1;
    const int titleX = p->full ? 40 : x;
    const int titleY = p->full ? 6 : 5;
    const int hpY = p->full ? 46 : 69;
    const int statsY = p->full ? 60 : 83;

    UnitArt(p, d);
    Text(p, titleX, titleY, right, u->name, kGold);
    Text(p, titleX, titleY + 11, right, u->className, kWhite);

    char exp[8];
    if (d->exp == 255)
        memcpy(exp, "-", 2);
    else
        snprintf(exp, sizeof(exp), "%u", d->exp);
    if (p->full) {
        Number(p, 42, right, 31, "Lv", u->level);
        Metric(p, 42, right, 38, "Ex", exp);
    } else {
        Number(p, x, leftEnd, 62, "Lv", u->level);
        Metric(p, rightStart, right, 62, "Ex", exp);
    }
    HpNumbers(p, x, right, hpY, u->hp, u->maxHp);
    HpBar(p, x, right, hpY + 7, u->hp, u->maxHp, u->hp);

    const char* compactLabels[] = { d->magic ? "Mg" : "St", "Sk", "Sp", "Lu", "Df", "Rs", "Cn", "Mv", "Ad" };
    const char* fullLabels[] = { d->magic ? "Mag" : "Str", "Skl", "Spd", "Lck", "Def", "Res", "Con", "Mov", "Aid" };
    const int values[] = { d->pow, d->skl, d->spd, d->lck, d->def, d->res, d->con, d->mov, d->aid };
    for (int i = 0; i < 9; i++)
        Number(p, i % 2 ? rightStart : x, i % 2 ? right : leftEnd, statsY + i / 2 * 7,
               p->full ? fullLabels[i] : compactLabels[i], values[i]);
    const char* status = d->status[0] ? d->status : u->rescuing ? "Rescue" : "";
    if (*status)
        Text(p, rightStart, statsY + 24, right, status, kGold);
    Inventory(p, d);
}

static void ForecastCard(const struct Panel* p, int t, const struct PortS2Fighter* f,
                         const struct PortS2Fighter* foe, bool live)
{
    const int x = 4, right = p->width - 4;
    // A live card shows the fight as it happens: nothing is projected.
    const int64_t loss = live ? 0 : (int64_t)Max(0, foe->mt) * Max(0, foe->hits);
    const int projected = loss >= f->hp ? 0 : f->hp - (int)loss;
    Fill(p, x, t, right - x, 8, FactionColor(f->faction));
    TextRun(p, x + 1, t, right, f->name, kWhite, 8);
    const uint32_t* icon = live && f->icon >= 0 ? Port_UnitPanelIcon(f->icon) : NULL;
    if (icon)
        Blit(p, x + 1, t + 9, 8, 8, icon, 16, 16, false);
    TextRun(p, x + (icon ? 11 : 1), t + 9, right, f->weapon[0] ? f->weapon : "-", kGold, 8);
    HpNumbers(p, x, right, t + 18, f->hp, f->maxHp);
    HpBar(p, x, right, t + 24, f->hp, f->maxHp, projected);
    if (!live)
        Number(p, x, right, t + 30, "To", projected);

    const int values[] = { f->mt, f->hit, f->crit };
    const char* labels[] = { live ? "Mt" : "Dmg", "Hit", "Crt" };
    const int first = live ? 30 : 38;
    for (int i = 0; i < 3; i++) {
        char buf[32];
        if (values[i] < 0)
            memcpy(buf, "--", 3);
        else if (i == 0 && f->hits > 1)
            snprintf(buf, sizeof(buf), "%dx%d", values[i], f->hits);
        else
            snprintf(buf, sizeof(buf), "%d", values[i]);
        Metric(p, x, right, t + first + i * 8, labels[i], buf);
    }
    if (f->effective && !live)
        Tiny(p, x, t + 62, "Eff.", kGold);
}

static uint32_t ShiftRgb(uint32_t color, int delta)
{
    int r = (int)(color & 0xFF) + delta;
    int g = (int)((color >> 8) & 0xFF) + delta;
    int b = (int)((color >> 16) & 0xFF) + delta;
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return RGB(r, g, b);
}

static uint32_t ScaleRgb(uint32_t color, int num, int den)
{
    int r = (int)(color & 0xFF) * num / den;
    int g = (int)((color >> 8) & 0xFF) * num / den;
    int b = (int)((color >> 16) & 0xFF) * num / den;
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    return RGB(r, g, b);
}

void Port_UnitPanelDrawPillar(uint32_t* px, int pitch, int width, int windowColor, bool isLeft)
{
    if (width <= 0)
        return;
    const uint32_t matte = Port_UnitPanelMatte(windowColor);
    const uint32_t hiTex = ShiftRgb(matte, 7);
    const uint32_t loTex = ShiftRgb(matte, -5);
    const uint32_t innerHi = ScaleRgb(matte, 122, 100);
    const uint32_t innerLo = ScaleRgb(matte, 78, 100);
    const uint32_t topHi = ScaleRgb(matte, 118, 100);
    const uint32_t botLo = ScaleRgb(matte, 76, 100);

    for (int y = 0; y < GBA_SCREEN_HEIGHT; y++) {
        uint32_t* row = px + (size_t)y * pitch;
        if (y == 0 || y == 1 || y == 3 || y == 4 || y == 155 || y == 156 || y == 158 || y == 159) {
            for (int dx = 0; dx < width; dx++)
                row[dx] = kBrown;
            continue;
        }
        if (y == 2 || y == 157) {
            for (int dx = 0; dx < width; dx++)
                row[dx] = kCream;
            continue;
        }
        for (int dx = 0; dx < width; dx++) {
            uint32_t col;
            if (dx == 0 || dx == width - 1) {
                col = kDark;
            } else if (dx == 1) {
                col = isLeft ? kHighlight : innerHi;
            } else if (dx == width - 2) {
                col = isLeft ? innerLo : kShade;
            } else if (y == 5) {
                col = topHi;
            } else if (y == 154) {
                col = botLo;
            } else {
                col = BevelTexel(dx, y, matte, hiTex, loTex);
            }
            row[dx] = col;
        }
    }
}

void Port_UnitPanelDrawHorizontalBar(uint32_t* px, int width, int height, int windowColor, bool isTop)
{
    if (width <= 0 || height <= 0)
        return;
    const uint32_t matte = Port_UnitPanelMatte(windowColor);
    const uint32_t hiTex = ShiftRgb(matte, 7);
    const uint32_t loTex = ShiftRgb(matte, -5);
    const uint32_t topHi = ScaleRgb(matte, 118, 100);
    const uint32_t botLo = ScaleRgb(matte, 76, 100);

    for (int y = 0; y < height; y++) {
        uint32_t* row = px + (size_t)y * width;
        // Distance from the edge touching the game picture (0 = flush with game).
        const int d = isTop ? (height - 1 - y) : y;
        if (d == 0) {
            for (int x = 0; x < width; x++)
                row[x] = kDark;
            continue;
        }
        if (d == 1 || d == 3) {
            for (int x = 0; x < width; x++)
                row[x] = kBrown;
            continue;
        }
        if (d == 2) {
            for (int x = 0; x < width; x++)
                row[x] = kCream;
            continue;
        }
        for (int x = 0; x < width; x++) {
            uint32_t col;
            if (x == 0 || x == width - 1)
                col = kDark;
            else if (x == 1)
                col = kHighlight;
            else if (x == width - 2)
                col = kShade;
            else if (d == 4)
                col = isTop ? botLo : topHi;
            else
                col = BevelTexel(x, y, matte, hiTex, loTex);
            row[x] = col;
        }
    }
}

enum PortPanelMode Port_UnitPanelDraw(uint32_t* px, int pitch, int width, const struct PortS2State* state)
{
    const bool full = width >= 64;
    const int margin = full ? 5 : 4;
    const struct Panel p = { px, pitch, width, margin, width - margin, full, 5, 155 };
    Frame(&p, state->windowColor);
    if (state->forecast.valid) {
        const bool live = state->forecast.valid == PORT_S2_FORECAST_LIVE;
        Tiny(&p, 4, 5, live ? "Battle" : "Forecast", kWhite);
        ForecastCard(&p, 16, &state->forecast.attacker, &state->forecast.defender, live);
        if (!live || state->forecast.defender.maxHp > 0)
            ForecastCard(&p, 86, &state->forecast.defender, &state->forecast.attacker, live);
        return PORT_PANEL_FORECAST;
    }
    if (state->detail.valid) {
        UnitDetails(&p, &state->detail);
        return PORT_PANEL_UNIT;
    }
    return PORT_PANEL_TERRAIN;
}

// One fighter of a battle animation: a name bar in the faction colour over
// the portrait (or the battle sprite for units without one), scaled to fit
// rows [top, bottom).
static void FaceCard(const struct Panel* p, int top, int bottom, int fid, const struct PortS2Detail* d)
{
    const int x = 4, right = p->width - 4;
    Fill(p, x, top, right - x, 8, FactionColor(d->unit.faction));
    TextRun(p, x + 1, top, right, d->unit.name, kWhite, 8);
    const int availW = right - x, availH = bottom - top - 10;
    const uint32_t* face = Port_UnitPanelPortrait(fid);
    int w = PORT_PORTRAIT_W, h = PORT_PORTRAIT_H;
    if (!face) {
        face = Port_UnitPanelBattleSprite(d->banimId, d->banimPalId, d->unit.faction, &w, &h);
        if (!face)
            return;
    }
    int dw = w, dh = h;
    if (dw > availW || dh > availH) {
        if (w * availH >= h * availW) {
            dw = availW;
            dh = Max(1, h * availW / w);
        } else {
            dh = availH;
            dw = Max(1, w * availH / h);
        }
    }
    Blit(p, x + (availW - dw) / 2, top + 10 + (availH - dh) / 2, dw, dh, face, w, h, false);
}

void Port_UnitPanelDrawBattleFaces(uint32_t* px, int pitch, int width, int windowColor,
                                   const struct PortS2BattleFaces* faces)
{
    const bool full = width >= 64;
    const int margin = full ? 5 : 4;
    const struct Panel p = { px, pitch, width, margin, width - margin, full, 5, 155 };
    Frame(&p, windowColor);
    Tiny(&p, 4, 5, "Battle", kWhite);
    FaceCard(&p, 13, 83, faces->fid[0], &faces->fighter[0]);
    if (faces->fighter[1].valid)
        FaceCard(&p, 84, 154, faces->fid[1], &faces->fighter[1]);
}

// ---- map battle readout on the map viewport ---------------------------------

static int TextWidth(const char* text)
{
    int width = 0;
    for (; *text; text++)
        width += GlyphWidth(*text);
    return width;
}

// Draws as much of the text as fits in [x, right), ending cleanly on a glyph
// boundary instead of clipping a character or touching the frame.
static void TextFit(const struct Panel* p, int x, int y, int right, const char* text, uint32_t color, int height)
{
    int gx = x;
    for (; *text; text++) {
        const int w = GlyphWidth(*text);
        if (gx + w > right)
            break;
        DrawGlyphClipped(p, gx, y, Glyph(*text), color, height, x, right);
        gx += w;
    }
}

static void StatRow(const struct Panel* p, int y, const char* label, int value)
{
    char buf[16];
    if (value < 0)
        memcpy(buf, "--", 3);
    else
        snprintf(buf, sizeof(buf), "%d", value);
    const int left = 2, right = PORT_MAP_BATTLE_COLUMN_W - 2;
    const int vx = right - TextWidth(buf);
    if (left + TextWidth(label) < vx)
        TextFit(p, left, y, vx, label, kGold, 8);
    TextFit(p, vx, y, right, buf, kWhite, 8);
}

void Port_UnitPanelDrawMapBattleColumn(uint32_t* px, int pitch, int x, int y, const struct PortS2Fighter* f,
                                       unsigned short fill555)
{
    const int w = PORT_MAP_BATTLE_COLUMN_W, h = PORT_MAP_BATTLE_COLUMN_H;
    const struct Panel p = { px + (size_t)y * pitch + x, pitch, w, 0, w, false, 0, h };
    static const uint32_t kMapBattleBlue = RGB(66, 74, 140);
    // Same 5-to-8-bit expansion as the PPU, so the fill matches the window.
    const uint32_t fill = fill555
        ? RGB((fill555 & 31) << 3, ((fill555 >> 5) & 31) << 3, ((fill555 >> 10) & 31) << 3)
        : kMapBattleBlue;

    // Compact readout: a 1 px dark outline around the faction fill and three
    // 9 px stat rows (the HP window beside it already names the fighter).
    Fill(&p, 0, 0, w, h, kDark);
    Fill(&p, 1, 1, w - 2, h - 2, fill);
    StatRow(&p, 1, "HIT", f->hit);
    StatRow(&p, 10, "MT", f->mt);
    StatRow(&p, 19, "CRT", f->crit);
}

// ---- unified 8x8 GBA HUD map-battle banner bar ------------------------------
// Crisp 6 px tall HUD letters with a 1 px black outline (8 px total height),
// paired with FE8's native 8x8 Img_MapBattleInfoNum digits.
struct HudLetter {
    unsigned char w;
    unsigned char rows[6]; // bit 0 = leftmost pixel
};

static const struct HudLetter* HudLetterGlyph(char c)
{
    static const struct HudLetter kA = { 4, { 0x6, 0x9, 0x9, 0xF, 0x9, 0x9 } };
    static const struct HudLetter kC = { 4, { 0xE, 0x1, 0x1, 0x1, 0x1, 0xE } };
    static const struct HudLetter kD = { 4, { 0x7, 0x9, 0x9, 0x9, 0x9, 0x7 } };
    static const struct HudLetter kG = { 4, { 0xE, 0x1, 0x1, 0xD, 0x9, 0xE } };
    static const struct HudLetter kH = { 4, { 0x9, 0x9, 0xF, 0x9, 0x9, 0x9 } };
    static const struct HudLetter kI = { 3, { 0x7, 0x2, 0x2, 0x2, 0x2, 0x7 } };
    static const struct HudLetter kM = { 5, { 0x11, 0x1B, 0x15, 0x11, 0x11, 0x11 } };
    static const struct HudLetter kR = { 4, { 0x7, 0x9, 0x9, 0x7, 0x5, 0x9 } };
    static const struct HudLetter kS = { 4, { 0xE, 0x1, 0x6, 0x8, 0x8, 0x7 } };
    static const struct HudLetter kT = { 3, { 0x7, 0x2, 0x2, 0x2, 0x2, 0x2 } };
    switch (c) {
    case 'A': return &kA;
    case 'C': return &kC;
    case 'D': return &kD;
    case 'G': return &kG;
    case 'H': return &kH;
    case 'I': return &kI;
    case 'M': return &kM;
    case 'R': return &kR;
    case 'S': return &kS;
    case 'T': return &kT;
    default: return NULL;
    }
}

static void DrawHudLabel(const struct Panel* p, int x, int y, const char* text)
{
    static const uint32_t kOutline = RGB(16, 16, 24);
    static const uint32_t kGrad[6] = {
        RGB(255, 247, 148), RGB(255, 239, 115), RGB(247, 214, 74),
        RGB(247, 206, 58),  RGB(231, 181, 41),  RGB(214, 156, 24),
    };
    // Pass 1: 1 px black outline around every lit pixel.
    int gx = x + 1;
    for (const char* s = text; *s; s++) {
        const struct HudLetter* g = HudLetterGlyph(*s);
        if (!g) {
            gx += 3;
            continue;
        }
        for (int dy = 0; dy < 6; dy++) {
            for (int dx = 0; dx < g->w; dx++) {
                if (!(g->rows[dy] & (1u << dx)))
                    continue;
                for (int oy = -1; oy <= 1; oy++)
                    for (int ox = -1; ox <= 1; ox++)
                        if (ox || oy)
                            Fill(p, gx + dx + ox, y + 1 + dy + oy, 1, 1, kOutline);
            }
        }
        gx += g->w + 1;
    }
    // Pass 2: yellow-gold HUD gradient fill.
    gx = x + 1;
    for (const char* s = text; *s; s++) {
        const struct HudLetter* g = HudLetterGlyph(*s);
        if (!g) {
            gx += 3;
            continue;
        }
        for (int dy = 0; dy < 6; dy++)
            for (int dx = 0; dx < g->w; dx++)
                if (g->rows[dy] & (1u << dx))
                    Fill(p, gx + dx, y + 1 + dy, 1, 1, kGrad[dy]);
        gx += g->w + 1;
    }
}

static void DrawHudDash(const struct Panel* p, int x, int y)
{
    static const uint32_t kOutline = RGB(16, 16, 24);
    static const uint32_t kFillTop = RGB(255, 247, 222);
    static const uint32_t kFillBot = RGB(231, 198, 132);
    Fill(p, x + 1, y + 2, 6, 4, kOutline);
    Fill(p, x + 2, y + 3, 4, 1, kFillTop);
    Fill(p, x + 2, y + 4, 4, 1, kFillBot);
}

static void DrawHudNum(const struct Panel* p, int rightX, int y, int value)
{
    if (value < 0) {
        DrawHudDash(p, rightX - 15, y);
        DrawHudDash(p, rightX - 8, y);
        return;
    }
    char buf[8];
    const int len = snprintf(buf, sizeof(buf), "%d", value);
    // Use 7 px advance for 3-digit numbers (e.g. 100) so there is always a
    // clean gap after the label; 8 px advance for 1-2 digits.
    const int step = len >= 3 ? 7 : 8;
    const int startX = rightX - (len - 1) * step - 8;
    for (int i = 0; i < len; i++) {
        const int d = buf[i] - '0';
        const uint32_t* glyph = Port_MapBattleNumGlyph(d);
        if (!glyph)
            continue;
        const int gx = startX + i * step;
        for (int dy = 0; dy < 8; dy++) {
            const int py = y + dy;
            if (py < p->yMin || py >= p->yMax)
                continue;
            uint32_t* row = p->px + py * p->pitch;
            for (int dx = 0; dx < 8; dx++) {
                const int px = gx + dx;
                if (px < 0 || px >= p->width)
                    continue;
                const uint32_t c = glyph[dy * 8 + dx];
                if (c)
                    row[px] = c;
            }
        }
    }
}

void Port_UnitPanelDrawMapBattleBar(uint32_t* px, int pitch, int x, int y, int w, const struct PortS2Fighter* f,
                                    unsigned short fill555)
{
    const int h = PORT_MAP_BATTLE_BAR_H;
    const struct Panel p = { px + (size_t)y * pitch + x, pitch, w, 0, w, false, 0, h };
    static const uint32_t kMapBattleBlue = RGB(66, 74, 140);
    const uint32_t fill = fill555
        ? RGB((fill555 & 31) << 3, ((fill555 >> 5) & 31) << 3, ((fill555 >> 10) & 31) << 3)
        : kMapBattleBlue;

    Fill(&p, 0, 0, w, h, kDark);
    Fill(&p, 1, 1, w - 2, h - 2, fill);

    const int mid = w / 2;
    // Row 0: HIT / DMG
    DrawHudLabel(&p, 2, 1, "HIT");
    DrawHudNum(&p, mid - 1, 1, f->hit);
    DrawHudLabel(&p, mid + 1, 1, "DMG");
    DrawHudNum(&p, w - 2, 1, f->mt);

    // Row 1: CRT / AS
    DrawHudLabel(&p, 2, 10, "CRT");
    DrawHudNum(&p, mid - 1, 10, f->crit);
    DrawHudLabel(&p, mid + 1, 10, "AS");
    DrawHudNum(&p, w - 2, 10, f->as);
}
