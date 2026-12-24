// Game-state snapshot for the widescreen unit panel (include/port/screen2.h):
// the unit under the cursor, the battle forecast, the map battle readout and
// the units' standing sprites. Everything is read, never written.
#include "global.h"
#include "proc.h"
#include "constants/items.h"
#include "bm.h"
#include "bmunit.h"
#include "bmmap.h"
#include "bmitem.h"
#include "bmbattle.h"
#include "bmlib.h"
#include "bksel.h"
#include "chapterdata.h"
#include "hardware.h"
#include "playerphase.h"
#include "unit_icon_data.h"
#include "ctc.h"
#include "ap.h"
#include "mu.h"
#include "port/screen2.h"
#include "port/mapbattle.h"
#include "mapanim.h"
#include "event.h"
#include "port/unit_panel_assets.h"
#include "port/widescreen.h"
#include "ekrbattle.h"
#ifdef FE8_GAME_CERULEAN
#include "cc_skills.h"
#endif

// The snapshot and the picture caches are not machine state: keep them out of
// save states and soft resets (include/port/native.h).
#pragma clang section bss = "" data = ""

extern struct ProcCmd gProc_BMapMain[];
#ifdef FE8_GAME_CERULEAN
extern const u8 cc_table_standing_map_sprites[];
static UnitIconWait sCcSmsCache[0x80];
static u8 sCcSmsCacheReady[0x80];

static const UnitIconWait *GetSmsInfo(int sms)
{
    int idx = sms & 0x7F;
    if (!sCcSmsCacheReady[idx]) {
        const u8 *rom = cc_table_standing_map_sprites + idx * 8;
        u32 sheet = (u32)rom[4] | ((u32)rom[5] << 8) | ((u32)rom[6] << 16) | ((u32)rom[7] << 24);
        sCcSmsCache[idx].pattern = (u16)(rom[0] | (rom[1] << 8));
        sCcSmsCache[idx].size = (u16)(rom[2] | (rom[3] << 8));
        sCcSmsCache[idx].sheet = (sheet >= 0x08000000u && sheet < 0x0A000000u) ? GBA_GET(char *, sheet) : NULL;
        sCcSmsCacheReady[idx] = TRUE;
    }
    return &sCcSmsCache[idx];
}
#else
extern UnitIconWait unit_icon_wait_table[];
static const UnitIconWait *GetSmsInfo(int sms)
{
    return &unit_icon_wait_table[sms];
}
#endif
extern u16 gPal_MapSprite[];

const u16 *Port_BmTilesetConfig(void);
int Port_StatusNameTextId(int status);

// ---- text -------------------------------------------------------------------

// Cache localized game text, keeping the System font's accented letters.
struct SnapshotText {
    char scratch[0x1000];
};

#ifdef FE8_GAME_CERULEAN
// CC's compact text stores narrow letter variants as glyph codes 0x81-0xBC
// (a..z without i/l/m/w, then a few capitals/punctuation). Map them back to
// ASCII so the panel's own font can draw them.
static int CcNarrowToAscii(int c)
{
    static const char lower[] = "abcdefghjknopqrs"; // 0x81..0x90
    if (c >= 0x81 && c <= 0x90)
        return lower[c - 0x81];
    switch (c) {
    case 0x91: case 0x92: return '\'';
    case 0x93: case 0x94: return '"';
    case 0x95: return 't';
    case 0x96: return 'u';
    case 0x97: return 'v';
    case 0x98: return 'x';
    case 0x99: return 'y';
    case 0x9a: return 'z';
    case 0x9b: return 'A';
    case 0x9c: return 'B';
    case 0x9d: return 'C';
    case 0x9e: return 'D';
    case 0x9f: return 'E';
    case 0xa0: return 'F';
    case 0xa2: return 'G';
    case 0xa3: return 'H';
    case 0xa4: return 'J';
    case 0xa5: return 'K';
    case 0xa6: return 'L';
    case 0xa7: return 'O';
    case 0xa8: return 'P';
    case 0xa9: return 'Q';
    case 0xac: return 'R';
    case 0xad: return 'S';
    case 0xae: return 'U';
    case 0xaf: return 'V';
    case 0xbc: return ' ';
    }
    return 0;
}
#endif

static void CopyMsg(struct SnapshotText *text, char *out, int size, int id)
{
    static struct { int id; char text[32]; } cache[256];
    const u8 *src;
    int n = 0;

    out[0] = 0;
    if (id <= 0)
        return;

    const int key = Port_LocalizeMsg(id);
    const int slot = key & 0xFF;
    if (cache[slot].id != key) {
        char *dst = cache[slot].text;
        GetStringFromIndexInBuffer(id, text->scratch);
        for (src = (const u8 *)text->scratch; *src && n < (int)sizeof(cache[slot].text) - 1; src++) {
            if ((*src >= 0x20 && *src < 0x7F) || *src >= 0xC0)
                dst[n++] = *src;
#ifdef FE8_GAME_CERULEAN
            else if (CcNarrowToAscii(*src))
                dst[n++] = (char)CcNarrowToAscii(*src);
#endif
            else if (*src < 0x20 && n > 0 && dst[n - 1] != ' ')
                dst[n++] = ' ';
        }
        while (n > 0 && dst[n - 1] == ' ')
            n--;
        dst[n] = 0;
        cache[slot].id = key;
    }

    n = 0;
    for (src = (const u8 *)cache[slot].text; *src && n < size - 1; src++)
        out[n++] = *src;
    while (n > 0 && out[n - 1] == ' ')
        n--;
    out[n] = 0;
}

#define MAP_MAX 64

static unsigned int Bgr555(u16 c)
{
    unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    r = r << 3 | r >> 2;
    g = g << 3 | g >> 2;
    b = b << 3 | b >> 2;
    return 0xFF000000u | b << 16 | g << 8 | r;
}

// ---- standing map sprites ---------------------------------------------------

#define SMS_COUNT 0x80
#define SMS_PALETTES 5

static unsigned int *sSprites[SMS_COUNT][SMS_PALETTES];
static u8 sSpriteBuf[0x2000];
static unsigned int sSpritePool[0x80000];
static int sSpritePoolUsed;

const unsigned int *Port_S2Sprite(int sms, int palette, int frame, int *w, int *h)
{
    static const u8 sizes[][2] = { { 16, 16 }, { 16, 32 }, { 32, 32 } };
    const UnitIconWait *info;
    unsigned int *px;
    int size;

    if (sms <= 0 || sms >= SMS_COUNT || palette < 0 || palette >= SMS_PALETTES || frame < 0 || frame > 2)
        return NULL;
    info = GetSmsInfo(sms);
    size = info->size;
    if (size > 2 || !info->sheet)
        return NULL;
    *w = sizes[size][0];
    *h = sizes[size][1];

    px = sSprites[sms][palette];
    if (!px) {
        // The three frames, one under the other.
        const int tw = *w / 8, th = *h / 8;
        const u16 *pal;
        u16 grey[16];
        int f, t, i;

        if (palette == 4) {
            // Units that already moved: the blue palette in greys.
            for (i = 0; i < 16; i++) {
                const u16 c = gPal_MapSprite[i];
                const int l = ((c & 31) * 5 + ((c >> 5) & 31) * 9 + ((c >> 10) & 31) * 2) / 16;
                grey[i] = l | l << 5 | l << 10;
            }
            pal = grey;
        } else {
            static const u8 lut[] = { 0, 2, 1, 1 }; // blue, green, red (purple: red)
            pal = gPal_MapSprite + lut[palette] * 16;
        }
        if (sSpritePoolUsed + *w * *h * 3 > (int)(sizeof(sSpritePool) / sizeof(sSpritePool[0]))) {
            memset(sSprites, 0, sizeof(sSprites));
            sSpritePoolUsed = 0;
        }
        px = sSpritePool + sSpritePoolUsed;
        sSpritePoolUsed += *w * *h * 3;
        Decompress(info->sheet, sSpriteBuf);
        for (f = 0; f < 3; f++) {
            for (t = 0; t < tw * th; t++) {
                const u8 *gfx = sSpriteBuf + (f * tw * th + t) * 32;
                const int tx = (t % tw) * 8, ty = (t / tw) * 8 + f * *h;
                int row, col;
                for (row = 0; row < 8; row++) {
                    for (col = 0; col < 8; col++) {
                        const u8 b = gfx[row * 4 + col / 2];
                        const int c = (col & 1) ? b >> 4 : b & 15;
                        px[(ty + row) * *w + tx + col] = c ? Bgr555(pal[c]) : 0;
                    }
                }
            }
        }
        sSprites[sms][palette] = px;
    }
    return px + frame * *w * *h;
}

// ---- units ------------------------------------------------------------------

static int Faction(const struct Unit *unit)
{
    switch (UNIT_FACTION(unit)) {
    case FACTION_GREEN:
        return PORT_S2_FACTION_GREEN;
    case FACTION_RED:
        return PORT_S2_FACTION_RED;
    case FACTION_PURPLE:
        return PORT_S2_FACTION_PURPLE;
    default:
        return PORT_S2_FACTION_BLUE;
    }
}

static void FillUnit(struct SnapshotText *text, struct PortS2Unit *out, struct Unit *unit)
{
    out->id = unit->index;
    out->faction = Faction(unit);
    out->x = unit->xPos;
    out->y = unit->yPos;
    out->maxHp = GetUnitMaxHp(unit);
    // Clamped here: the native current-HP getter can write to the unit.
    out->hp = unit->curHP < 0 ? 0 : unit->curHP > out->maxHp ? out->maxHp : unit->curHP;
    out->level = unit->level;
    out->acted = (unit->state & US_UNSELECTABLE) != 0;
    out->boss = (UNIT_CATTRIBUTES(unit) & CA_BOSS) != 0;
    out->sms = GetUnitSMSId(unit);
    out->rescuing = (unit->state & US_RESCUING) != 0;
    CopyMsg(text, out->name, sizeof(out->name), unit->pCharacterData->nameTextId);
    CopyMsg(text, out->className, sizeof(out->className), unit->pClassData->nameTextId);
}

static void FillItem(struct SnapshotText *text, struct PortS2Item *out, int item)
{
    const struct ItemData *data = GetItemData(ITEM_INDEX(item));

    CopyMsg(text, out->name, sizeof(out->name), data->nameTextId);
    out->uses = ITEM_USES(item);
    out->maxUses = (data->attributes & IA_UNBREAKABLE) ? 0 : data->maxUses;
    out->icon = GetItemIconId(item);
    out->equipped = 0;
}

static void FillDetail(struct SnapshotText *text, struct PortS2Detail *out, struct Unit *unit)
{
    int i, equipped;

    memset(out, 0, sizeof(*out));
    if (!UNIT_IS_VALID(unit) || !unit->pClassData)
        return;
    out->valid = 1;
    FillUnit(text, &out->unit, unit);
    out->exp = unit->exp;
    out->pow = GetUnitPower(unit);
    out->skl = GetUnitSkill(unit);
    out->spd = GetUnitSpeed(unit);
    out->lck = GetUnitLuck(unit);
    out->def = GetUnitDefense(unit);
    out->res = GetUnitResistance(unit);
    out->con = UNIT_CON(unit);
    out->mov = UNIT_MOV(unit);
    out->aid = GetUnitAid(unit);
    out->magic = UnitHasMagicRank(unit);
#ifdef FE8_GAME_CERULEAN
    /* The single Str/Mag row shows the split stat matching its label. */
    if (out->magic)
        out->pow = CcGetBattleMagic(unit);
#endif
    if (unit->statusIndex)
        CopyMsg(text, out->status, sizeof(out->status), Port_StatusNameTextId(unit->statusIndex));
    equipped = GetUnitEquippedWeaponSlot(unit);
    for (i = 0; i < UNIT_ITEM_COUNT && i < PORT_S2_MAX_ITEMS && unit->items[i]; i++) {
        FillItem(text, &out->items[i], unit->items[i]);
        out->items[i].equipped = i == equipped;
    }
    out->itemCount = i;
}

static void FillFighter(struct SnapshotText *text, struct PortS2Fighter *out, struct BattleUnit *bu, struct BattleUnit *foe, int hits, int eff)
{
    // Scripted staff / item-effect battles keep the 255 sentinels in the stats.
    const int canAttack = (bu->weapon != 0 || bu->weaponBroke) &&
        !(bu->battleAttack == 0xFF && bu->battleEffectiveCritRate == 0xFF);

    memset(out, 0, sizeof(*out));
    CopyMsg(text, out->name, sizeof(out->name), bu->unit.pCharacterData ? bu->unit.pCharacterData->nameTextId : 0);
    if (bu->weaponBefore)
        CopyMsg(text, out->weapon, sizeof(out->weapon), GetItemData(ITEM_INDEX(bu->weaponBefore))->nameTextId);
    out->faction = bu->unit.index ? Faction(&bu->unit) : PORT_S2_FACTION_OBJECT;
    out->hp = bu->hpInitial;
    out->maxHp = bu->unit.maxHP;
    out->def = bu->battleDefense;
    out->as = (bu->battleSpeed == 0xFF || bu->battleSpeed < 0) ? -1 : bu->battleSpeed;
    if (canAttack) {
        out->mt = bu->battleAttack - foe->battleDefense;
        if (out->mt < 0)
            out->mt = 0;
        out->hit = bu->battleEffectiveHitRate;
        out->crit = bu->battleEffectiveCritRate < 0 ? 0 : bu->battleEffectiveCritRate;
        out->hits = hits;
        // The vanilla forecast shows dashes for Mt and Crt with a Monster Stone.
        if (GetItemIndex(bu->weaponBefore ? bu->weaponBefore : bu->weapon) == ITEM_MONSTER_STONE)
            out->mt = out->crit = -1;
    } else {
        out->mt = out->hit = out->crit = -1;
        out->hits = 0;
    }
    out->effective = eff;
    out->icon = -1;
}

// ---- snapshot ---------------------------------------------------------------

static ProcPtr IdlePlayerPhase(void)
{
    struct Proc *proc = Proc_Find(gProcScr_PlayerPhase);

    if (!proc || proc->proc_lockCnt)
        return NULL;
    if (proc->proc_idleCb != (ProcFunc)PlayerPhase_MainIdle &&
        proc->proc_idleCb != (ProcFunc)PlayerPhase_RangeDisplayIdle)
        return NULL;
    return proc;
}

static bool8 OnMap(void)
{
    return Proc_Find(gProc_BMapMain) != NULL && gBmMapUnit && gBmMapFog && gBmMapBaseTiles &&
        gBmMapSize.x > 0 && gBmMapSize.y > 0 && gBmMapSize.x <= MAP_MAX && gBmMapSize.y <= MAP_MAX;
}

static bool8 SidebarUnitVisible(const struct Unit *unit, bool8 acting)
{
    if (!UNIT_IS_VALID(unit) || !unit->pClassData || (unit->state & (US_UNAVAILABLE | US_RESCUED)) ||
        unit->curHP <= 0)
        return FALSE;
    if (acting)
        return UNIT_FACTION(unit) == FACTION_BLUE && gPlaySt.faction == FACTION_BLUE;
    if (unit->state & US_HIDDEN)
        return FALSE;
    return UNIT_FACTION(unit) == FACTION_BLUE ||
        (unit->xPos >= 0 && unit->xPos < gBmMapSize.x && unit->yPos >= 0 && unit->yPos < gBmMapSize.y &&
         gBmMapFog[unit->yPos][unit->xPos]);
}

static struct Unit *CollectDetails(struct PortS2State *s, struct SnapshotText *text)
{
    struct Unit *unit = NULL;
    const int x = gBmSt.playerCursor.x, y = gBmSt.playerCursor.y;
    struct BattleForecastProc *bksel = Proc_Find(gProcScr_BKSEL);
    s->windowColor = gPlaySt.config.windowColor & 3;
    s->detail.valid = 0;
    s->forecast.valid = 0;

    if (gPlaySt.faction != FACTION_BLUE) {
        if (gActiveUnit && SidebarUnitVisible(gActiveUnit, FALSE)) {
            unit = gActiveUnit;
            FillDetail(text, &s->detail, unit);
        }
    } else if (x >= 0 && x < gBmMapSize.x && y >= 0 && y < gBmMapSize.y) {
        const int id = gBmMapUnit[y][x];
        const bool8 acting = !id && Proc_Find(gProcScr_PlayerPhase) && !IdlePlayerPhase() &&
            gActiveUnit && (gActiveUnit->state & US_HIDDEN);
        unit = id ? GetUnit(id) : acting ? gActiveUnit : NULL;

        if (unit && SidebarUnitVisible(unit, acting))
            FillDetail(text, &s->detail, unit);
    }

    if (bksel && gBattleActor.unit.pCharacterData && gBattleTarget.unit.pCharacterData &&
        gBattleActor.unit.pClassData && gBattleTarget.unit.pClassData) {
        s->forecast.valid = 1;
        FillFighter(text, &s->forecast.attacker, &gBattleActor, &gBattleTarget, bksel->hitCountA, bksel->isEffectiveA);
        FillFighter(text, &s->forecast.defender, &gBattleTarget, &gBattleActor, bksel->hitCountB, bksel->isEffectiveB);
    }
    return unit;
}

const struct PortS2State *Port_S2UnitSnapshot(void)
{
    static struct PortS2State view;
    struct SnapshotText text;

    memset(&view, 0, sizeof(view));
    view.onMap = OnMap();
    if (view.onMap) {
        struct Unit *unit = CollectDetails(&view, &text);
        if (view.detail.valid)
            Port_UnitPanelBattleInfo(&view.detail, unit);
    }
    return &view;
}


const struct PortS2BattleFaces *Port_S2BattleFaces(void)
{
    static struct PortS2BattleFaces faces;
    struct SnapshotText text;
    struct BattleUnit *const units[2] = { &gBattleActor, &gBattleTarget };

    if (!Proc_Find(gProc_ekrBattleDeamon) && !Proc_Find(gProc_ekrBattle))
        return NULL;
    memset(&faces, 0, sizeof(faces));
    for (int i = 0; i < 2; i++) {
        struct Unit *unit = &units[i]->unit;
        if (!unit->pCharacterData || !unit->pClassData)
            continue;
        FillDetail(&text, &faces.fighter[i], unit);
        Port_UnitPanelBattleInfo(&faces.fighter[i], unit);
        faces.fid[i] = GetUnitPortraitId(unit);
    }
    return faces.fighter[0].valid ? &faces : NULL;
}

// ---- map battle readout -----------------------------------------------------

// Taken when a map-only battle starts (the numbers settle by then) and kept
// until it ends, apart from the HP, which follows the map animation's own.
static struct PortMapBattle sMapBattle;
static ProcPtr sMapBattleProc;
static bool8 sMapBattleActive;

u16 *GetBattleInfoPalByFaction(struct Unit *unit);

// Pal_MapBattleInfo* entries 8..13 are the window half's solid band, bright
// to dark; 12 is dark enough for the column's gold and white text.
#define MAP_BATTLE_FILL_SHADE 12

static void CaptureMapBattle(struct PortMapBattle *mb)
{
    struct SnapshotText *text = &(struct SnapshotText){ 0 };
    struct BattleUnit *const units[2] = { &gBattleActor, &gBattleTarget };

    memset(mb, 0, sizeof(*mb));
    mb->count = gManimSt.actorCount >= 2 && gBattleTarget.unit.pCharacterData ? 2 : 1;
    mb->windowColor = gPlaySt.config.windowColor & 3;
    for (int i = 0; i < mb->count; i++) {
        FillFighter(text, &mb->fighter[i], units[i], units[1 - i], 0, 0);
        mb->icon[i] = units[i]->weaponBefore ? GetItemIconId(units[i]->weaponBefore) : -1;
        const u16 *pal = GetBattleInfoPalByFaction(&units[i]->unit);
        mb->fill[i] = pal ? pal[MAP_BATTLE_FILL_SHADE] : 0;
    }
}

// Rendered OAM lists submitted for the frame being built. Port_PutOamHi/Lo
// records every list exactly as AP_Display handed it over (before
// AP_ExecFrame can advance the animation to its next pose), so collision
// checks use the pose the PPU actually renders.
struct PortSubmittedOam {
    u32 stamp;
    const u16 *list;
    int x, y, oam2;
};
#define PORT_SUBMITTED_OAM_MAX 256
static struct PortSubmittedOam sSubmittedOam[PORT_SUBMITTED_OAM_MAX];
static unsigned sSubmittedOamNext;

// State loads and soft resets restore Proc slots at the same addresses: drop the
// derived snapshot so it is rebuilt for whatever battle is restored.
void Port_MapBattleReset(void)
{
    sMapBattleActive = FALSE;
    sMapBattleProc = NULL;
    memset(sSubmittedOam, 0, sizeof(sSubmittedOam));
    sSubmittedOamNext = 0;
}

void Port_MapBattleRecordOam(int x, int y, const unsigned short *list, int oam2)
{
    if (!list || list[0] == 0)
        return;
    struct PortSubmittedOam *rec = &sSubmittedOam[sSubmittedOamNext++ % PORT_SUBMITTED_OAM_MAX];
    rec->stamp = GetGameClock();
    rec->list = (const u16 *)list;
    rec->x = x;
    rec->y = y;
    rec->oam2 = oam2;
}

// GBA object widths/heights by shape (square, wide, tall) and size.
static const u8 sPortObjWidth[3][4] = {
    { 8, 16, 32, 64 },
    { 16, 32, 32, 64 },
    { 8, 8, 16, 32 },
};
static const u8 sPortObjHeight[3][4] = {
    { 8, 16, 32, 64 },
    { 8, 8, 16, 32 },
    { 16, 32, 32, 64 },
};

static void AddFighterBounds(struct PortMapBattle *mb, int i,
                             int x, int y, int w, int h, int *found)
{
    if (!*found) {
        mb->unitLeft[i] = x;
        mb->unitTop[i] = y;
        mb->unitRight[i] = x + w;
        mb->unitBottom[i] = y + h;
        *found = 1;
        return;
    }
    if (x < mb->unitLeft[i]) mb->unitLeft[i] = x;
    if (y < mb->unitTop[i]) mb->unitTop[i] = y;
    if (x + w > mb->unitRight[i]) mb->unitRight[i] = x + w;
    if (y + h > mb->unitBottom[i]) mb->unitBottom[i] = y + h;
}

// Finds the OAM list this actor's Mu submitted for the frame being rendered.
// The animation clock has already advanced to the next pose by the time the
// frame is rendered, so match the submitted list by its Mu tile base (unique
// per Mu slot, ignoring the palette bits that flash effects can change) and
// prefer the submission at the Mu's display position.
static const struct PortSubmittedOam *FindSubmittedOam(const struct MuProc *mu, const struct Vec2 *pos)
{
    // OAM is submitted during the update and synced after OnVBlank advances
    // the game clock; accept either side of that increment.
    const u32 clock = GetGameClock();
    const int base = mu->sprite_anim->tileBase & 0x0FFF;
    const struct PortSubmittedOam *fallback = NULL;
    for (int n = 0; n < PORT_SUBMITTED_OAM_MAX; n++) {
        const unsigned idx = (sSubmittedOamNext + PORT_SUBMITTED_OAM_MAX - 1 - n) % PORT_SUBMITTED_OAM_MAX;
        const struct PortSubmittedOam *rec = &sSubmittedOam[idx];
        if ((rec->stamp != clock && (u32)(clock - rec->stamp) != 1) || (rec->oam2 & 0x0FFF) != base)
            continue;
        if (!fallback)
            fallback = rec;
        if ((rec->x & 0x1FF) == (pos->x & 0x1FF) && (rec->y & 0xFF) == (pos->y & 0xFF))
            return rec;
    }
    return fallback;
}

// Rendered pixel extents of every OAM part the animated fighter draws this
// frame, following the PPU's OBJ coordinate, size, flip, affine and bounded
// OBJ VRAM sampling rules. The submitted list is the one AP_Display handed to
// PutOam before AP_ExecFrame advanced to the next pose, and its opaque extents
// are sampled from the OBJ VRAM the PPU draws with.
static bool FighterSpriteBounds(const struct MapAnimActorState *a, struct PortMapBattle *mb, int i)
{
    struct MuProc *mu = a->mu;
    if (!mu || mu->proc_script != ProcScr_Mu || !mu->sprite_anim)
        return false;
    mb->unitLeft[i] = mb->unitTop[i] = mb->unitRight[i] = mb->unitBottom[i] = 0;
    if (mu->hidden_b)
        return true;
    struct Vec2 pos;
    if (!GetMuDisplayPosition(mu, &pos))
        return true; // PutMu/PutMuSMS cull it completely
    if (mu->facing == MU_FACING_STANDING) {
        int found = 0;
        const int size = GetSmsInfo(GetClassSMSId(mu->jid) & 0x7F)->size;
        if (size == UNIT_ICON_SIZE_32x32)
            AddFighterBounds(mb, i, pos.x - 16, pos.y - 32, 32, 32, &found);
        else
            AddFighterBounds(mb, i, pos.x - 8, pos.y - 32, 16, 32, &found);
        return true;
    }
    const struct PortSubmittedOam *rec = FindSubmittedOam(mu, &pos);
    if (!rec)
        return true; // not submitted this frame: nothing drawn
    const u16 *obj = rec->list;
    int count = obj[0];
    if (count > 64)
        count = 64;
    const int oneD = gLCDControlBuffer.dispcnt.obj1dMap;
    const u8 *vram = (const u8 *)OBJ_VRAM0;
    const u16 *oam = (const u16 *)(uintptr_t)OAM;
    const u32 xy = (u32)(rec->x & 0xFFFF) | ((u32)(rec->y & 0xFFFF) << 16);
    const u32 oamYAdd = xy >> 16;

    int left = 0, top = 0, right = 0, bottom = 0, opaque = 0;
    for (int k = 0; k < count; k++) {
        const u16 a0 = obj[1 + k * 3];
        const u16 a1 = obj[2 + k * 3];
        const u16 a2 = obj[3 + k * 3];
        // PutOam's attribute placement (the same math the rendered OAM holds).
        const u16 oam0 = (u16)(((a0 | oamYAdd) & 0xFF00) | ((a0 + oamYAdd) & 0xFF));
        const u16 oam1 = (u16)(((a1 | xy) & 0xFE00) | (((a1 + xy) << 23) >> 23));
        const u16 oam2 = (u16)(a2 + rec->oam2);

        const bool affine = (oam0 & OAM0_AFFINE_ENABLE) != 0;
        const bool doubleSize = (oam0 & OAM0_DOUBLESIZE) != 0;
        if (!affine && doubleSize)
            continue; // hidden OBJ (bit 9 doubles as disable when affine is off)
        const int shape = (oam0 >> 14) & 3;
        const int size = (oam1 >> 14) & 3;
        if (shape >= 3)
            continue;
        const int w = sPortObjWidth[shape][size];
        const int h = sPortObjHeight[shape][size];
        int boundsW = w, boundsH = h;
        if (affine && doubleSize) {
            boundsW *= 2;
            boundsH *= 2;
        }
        int ox = oam1 & 0x1FF;
        int oy = oam0 & 0xFF;
        // The PPU wraps OAM coordinates the same way.
        if (ox >= DISPLAY_WIDTH)
            ox -= 512;
        if (oy >= DISPLAY_HEIGHT)
            oy -= 256;
        const bool bpp8 = (oam0 & OAM0_256COLORS) != 0;
        const int tileBase = oam2 & 0x3FF;
        const int tilesW = w / 8;
        const bool hflip = !affine && (oam1 & OAM1_HFLIP) != 0;
        const bool vflip = !affine && (oam1 & OAM1_VFLIP) != 0;
        int pa = 0x100, pb = 0, pc = 0, pd = 0x100;
        if (affine) {
            const int group = (oam1 >> 9) & 0x1F;
            pa = (int16_t)oam[group * 16 + 3];
            pb = (int16_t)oam[group * 16 + 7];
            pc = (int16_t)oam[group * 16 + 11];
            pd = (int16_t)oam[group * 16 + 15];
        }
        const int halfW = boundsW / 2, halfH = boundsH / 2;
        const int spriteHalfW = w / 2, spriteHalfH = h / 2;
        const int mode = (oam0 >> 10) & 3;
        for (int ly = 0; ly < boundsH; ly++) {
            const int sy = oy + ly;
            if (sy < 0 || sy >= DISPLAY_HEIGHT)
                continue;
            for (int lx = 0; lx < boundsW; lx++) {
                const int sx = ox + lx;
                if (sx < 0 || sx >= DISPLAY_WIDTH)
                    continue;
                int texX, texY;
                if (affine) {
                    const int relX = lx - halfW;
                    const int relY = ly - halfH;
                    texX = ((pa * relX + pb * relY) >> 8) + spriteHalfW;
                    texY = ((pc * relX + pd * relY) >> 8) + spriteHalfH;
                    if (texX < 0 || texX >= w || texY < 0 || texY >= h)
                        continue;
                } else {
                    texX = hflip ? (w - 1 - lx) : lx;
                    texY = vflip ? (h - 1 - ly) : ly;
                }
                const int tr = texY / 8, tc = texX / 8, px = texX % 8, py = texY % 8;
                const int ti = (u16)(oneD
                    ? tileBase + (tr * tilesW + tc) * (bpp8 ? 2 : 1)
                    : tileBase + tr * 32 + tc * (bpp8 ? 2 : 1));
                const u32 off = (u32)ti * 32u + (u32)py * (bpp8 ? 8u : 4u) + (u32)(bpp8 ? px : px / 2);
                if (off >= OBJ_VRAM0_SIZE)
                    continue; // the PPU treats out-of-range OBJ VRAM as transparent
                const u8 packed = vram[off];
                const int c = bpp8 ? packed : (px & 1) ? (packed >> 4) : (packed & 15);
                if (!c || mode == 2)
                    continue; // transparent or OBJ-window-only
                if (!opaque || sx < left) left = sx;
                if (!opaque || sy < top) top = sy;
                if (!opaque || sx > right) right = sx;
                if (!opaque || sy > bottom) bottom = sy;
                opaque = 1;
            }
        }
    }
    if (opaque) {
        mb->unitLeft[i] = left;
        mb->unitTop[i] = top;
        mb->unitRight[i] = right + 1;
        mb->unitBottom[i] = bottom + 1;
    }
    return true;
}

int Port_MapBattleSnapshot(struct PortMapBattle *out)
{
    ProcPtr proc = Proc_Find(ProcScr_MapAnimBattle);
    if (!proc)
        proc = Proc_Find(ProcScr_MapAnimEventBattle);

    // Proc_GotoScript keeps the original proc identity through cleanup.
    if (!proc) {
        sMapBattleActive = FALSE;
    }
    else if (proc && (!sMapBattleActive || proc != sMapBattleProc)) {
        sMapBattleProc = proc;
        sMapBattleActive = gManimSt.actorCount > 0 && gBattleActor.unit.pCharacterData != NULL;
        if (sMapBattleActive)
            CaptureMapBattle(&sMapBattle);
    }
    if (!sMapBattleActive || !sMapBattle.count) {
        out->count = 0;
        out->hidden = 0;
        return 0;
    }

    const struct MAInfoFrameProc* box = Proc_Find(ProcScr_MapBattleInfoBox);
    // The window is still clipped to its opening band while MapInfoBoxShake
    // runs (proc_scrCur at the repeat after INFO_BOX_SHAKE). Only attach the
    // columns once that repeat has broken into the HP-update repeat.
    const bool8 drawn = box && box->maMain == proc &&
        MapAnimInfoWindowIsDrawn((const struct Proc*)box) &&
        box->proc_scrCur > &ProcScr_MapBattleInfoBox[5];
    *out = sMapBattle;
    out->boxTop = out->boxBottom = -1;
    out->boxLow = -1;
    out->halfLeft[0] = out->halfLeft[1] = 0;
    out->halfRight[0] = out->halfRight[1] = 0;
    if (drawn) {
        // BG1 holds the HP window and BG0 its names/HP numbers. An animation
        // effect can shake both via their scroll registers; use the same
        // 32x32-tilemap scroll wrap the PPU renders with.
        const int scrollX = (int)(gLCDControlBuffer.bgoffset[1].x & 0xFF) >= 128
            ? (int)(gLCDControlBuffer.bgoffset[1].x & 0xFF) - 256 : (int)(gLCDControlBuffer.bgoffset[1].x & 0xFF);
        const int scrollY = (int)(gLCDControlBuffer.bgoffset[1].y & 0xFF) >= 128
            ? (int)(gLCDControlBuffer.bgoffset[1].y & 0xFF) - 256 : (int)(gLCDControlBuffer.bgoffset[1].y & 0xFF);
        const int scrollY0 = (int)(gLCDControlBuffer.bgoffset[0].y & 0xFF) >= 128
            ? (int)(gLCDControlBuffer.bgoffset[0].y & 0xFF) - 256 : (int)(gLCDControlBuffer.bgoffset[0].y & 0xFF);
        int left = DISPLAY_WIDTH, right = 0, top = DISPLAY_HEIGHT, bottom = 0, low = 0;

        for (int j = 0; j < gManimSt.actorCount && j < 2; j++) {
            const struct MapAnimActorState *a = &gManimSt.actor[j];
            const int i = a->bu == &gBattleActor ? 0 : a->bu == &gBattleTarget ? 1 : -1;
            if (i < 0 || i >= out->count)
                continue;
            const int bx = a->hp_info_x * 8 - scrollX;
            const int by = a->hp_info_y * 8 - scrollY;
            int relLeft, relRight;
            // DisplayBattleInfoBox draws actor 0 on the right (x - 1, 12x5
            // frame) and actor 1 on the left (x - 11, 11x5 frame); a single
            // actor uses actor 0 with the 12x5 frame at x - 5. These are the
            // visible extents of those three box TSAs.
            if (gManimSt.actorCount == 2) {
                if (j == 1) {
                    relLeft = 7;
                    relRight = 88;
                } else {
                    relLeft = 8;
                    relRight = 90;
                }
            } else {
                relLeft = 15;
                relRight = 90;
            }
            out->halfLeft[i] = bx + relLeft;
            out->halfRight[i] = bx + relRight;
            if (out->halfLeft[i] < left)
                left = out->halfLeft[i];
            if (out->halfRight[i] > right)
                right = out->halfRight[i];
            if (by + 2 < top)
                top = by + 2;
            if (by + 37 > bottom)
                bottom = by + 37;
            // HP numbers are drawn on BG0 at hp_info_y + 3 in one 8 px row,
            // two pixels past the bottom of the frame TSA.
            const int tabLow = a->hp_info_y * 8 + 31 - scrollY0;
            if (tabLow > low)
                low = tabLow;
        }
        if (low < bottom - 1)
            low = bottom - 1;
        out->boxLeft = left;
        out->boxRight = right;
        out->boxTop = top;
        out->boxBottom = bottom;
        out->boxLow = low;
    }
    for (int j = 0; j < gManimSt.actorCount && j < 2; j++) {
        const struct MapAnimActorState *a = &gManimSt.actor[j];
        const int i = a->bu == &gBattleActor ? 0 : a->bu == &gBattleTarget ? 1 : -1;
        if (i < 0 || i >= out->count)
            continue;
        out->fighter[i].hp = drawn ? a->hp_displayed_q4 / 16 : a->hp_cur;
        if (a->unit) {
            out->unitX[i] = a->unit->xPos * 16 - gBmSt.camera.x;
            out->unitY[i] = a->unit->yPos * 16 - gBmSt.camera.y;
        }
        if (!FighterSpriteBounds(a, out, i)) {
            out->unitLeft[i] = out->unitX[i];
            out->unitTop[i] = out->unitY[i];
            out->unitRight[i] = out->unitX[i] + 16;
            out->unitBottom[i] = out->unitY[i] + 16;
        }
    }
    if (out->count == 1) {
        out->unitX[1] = out->unitX[0];
        out->unitY[1] = out->unitY[0];
        out->unitLeft[1] = out->unitLeft[0];
        out->unitTop[1] = out->unitTop[0];
        out->unitRight[1] = out->unitRight[0];
        out->unitBottom[1] = out->unitBottom[0];
    }
    // No overlay under a battle quote.
    out->hidden = BattleEventEngineExists() != 0;
    return out->count;
}
