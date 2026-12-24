// SPDX-License-Identifier: GPL-3.0-or-later
// Click / touch R-info on the screens with a list or grid of entries: menus,
// shop, trade and battle preparations (the unit list's hook is in
// unitlistscreen.c, the stat screen's in statscreen_tap.c).
//
// Each hook is called by its screen's idle function, which makes that screen
// the one listening for taps (port/src/frame.c). A tap on an entry moves the
// cursor there and opens or switches the HelpBox; a tap on the open entry or on
// anything else closes it. Taps never select or confirm.
#include "global.h"

#include "port/platform.h"
#include "port/screen_tap.h"

#include "bmitem.h"
#include "bmshop.h"
#include "bmtrade.h"
#include "bmunit.h"
#include "hardware.h"
#include "prepscreen.h"
#include "soundwrapper.h"
#include "statscreen.h"
#include "sysutil.h"
#include "uimenu.h"
#include "uiutils.h"
#include "worldmap.h"
#include "constants/songs.h"

extern struct ProcCmd CONST_DATA ProcScr_TradeMenu_HelpBox[];
extern void WmSell_DrawItemGoldValue(int item);

enum {
    ROW_HEIGHT = 16,

    // The convoy list (List and Convoy screens): the right half, 7 rows.
    CONVOY_LEFT = 120,
    CONVOY_RIGHT = 240,
    CONVOY_TOP = 40,
    CONVOY_BOTTOM = CONVOY_TOP + 7 * ROW_HEIGHT,

    // A unit's inventory: icon, name and uses.
    INVENTORY_WIDTH = 112,
    INVENTORY_TOP = 72,
};

// Row of a list of 16px rows starting at (left, top), or -1.
static int RowAt(int x, int y, int left, int width, int top, int rows)
{
    if (x < left || x >= left + width || y < top || y >= top + rows * ROW_HEIGHT)
        return -1;

    return (y - top) / ROW_HEIGHT;
}

int Port_InfoTapAction(int entry, int current, int open)
{
    if (entry >= 0 && !(open && entry == current))
        return PORT_INFO_OPEN;

    return open ? PORT_INFO_CLOSE : PORT_INFO_IGNORE;
}

// ---- menus (map unit actions, items, convoy prompts, world map) -----------------

// The item of an open menu under (x, y), as last drawn, or -1.
static int MenuItemAt(struct MenuProc* menu, int x, int y)
{
    int curX, curY, scrolledY, scroll, i;

    GetMenuCursorPosition(menu, &curX, &curY);
    scrolledY = curY;
    ApplyMenuCursorVScroll(menu, &curX, &scrolledY);
    scroll = curY - scrolledY;

    for (i = 0; i < menu->itemCount; ++i)
        if (RowAt(x, y + scroll, menu->rect.x * 8, menu->rect.w * 8,
                menu->menuItems[i]->yTile * 8, 1) == 0)
            return i;

    return -1;
}

// Move the menu cursor as the D-pad does.
static void MenuMoveTo(struct MenuProc* menu, int item)
{
    menu->itemPrevious = menu->itemCurrent;
    menu->itemCurrent = item;

    if (!HasMenuChangedItem(menu))
        return;

    DrawMenuItemHover(menu, menu->itemPrevious, FALSE);
    DrawMenuItemHover(menu, menu->itemCurrent, TRUE);
    PlaySoundEffect(SONG_SE_SYS_CURSOR_UD1);

    if (menu->menuItems[menu->itemPrevious]->def->onSwitchOut)
        menu->menuItems[menu->itemPrevious]->def->onSwitchOut(menu, menu->menuItems[menu->itemPrevious]);

    if (menu->menuItems[menu->itemCurrent]->def->onSwitchIn)
        menu->menuItems[menu->itemCurrent]->def->onSwitchIn(menu, menu->menuItems[menu->itemCurrent]);
}

int Port_TapMenuIdle(struct MenuProc* menu)
{
    int x, y, item, curX, curY;

    // Only menus where R describes the item listen for taps; on others a finger
    // on the picture keeps its usual touch behaviour.
    if (menu->def->onRPress != MenuAutoHelpBoxSelect || !menu->def->onHelpBox)
        return FALSE;

    if (!Port_PointerTakeTap(menu, &x, &y))
        return FALSE;

    item = MenuItemAt(menu, x, y);

    if (item < 0)
        return FALSE;

    MenuMoveTo(menu, item);
    GetMenuCursorPosition(menu, &curX, &curY);
    ApplyMenuCursorVScroll(menu, &curX, &curY);
    DisplayUiHand(curX, curY);
    menu->def->onRPress(menu);
    return TRUE;
}

// HelpBox open. Returns TRUE when the tap closes it; a switched item is left to
// the caller's usual changed-item handling.
int Port_TapMenuHelp(struct MenuProc* menu)
{
    int x, y, item;

    if (!Port_PointerTakeTap(menu, &x, &y))
        return FALSE;

    item = MenuItemAt(menu, x, y);

    if (Port_InfoTapAction(item, menu->itemCurrent, TRUE) == PORT_INFO_CLOSE)
        return TRUE;

    MenuMoveTo(menu, item);
    return FALSE;
}

// A message about why a command cannot be used: any tap dismisses it.
int Port_TapMenuFrozenHelp(struct MenuProc* menu)
{
    int x, y;

    return Port_PointerTakeTap(menu, &x, &y);
}

// ---- shop -----------------------------------------------------------------------

// The buy, sell and browse lists. `items` is the listed array.
void Port_TapShop(struct ProcShop* proc, const u16* items)
{
    int x, y, row, entry = -1;

    if (!Port_PointerTakeTap(proc, &x, &y))
        return;

    row = RowAt(x, y, 56, 176, 72, gShopState->lines);

    if (row >= 0 && proc->hand_loc + row < gShopState->item_cnt)
        entry = proc->hand_loc + row;

    switch (Port_InfoTapAction(entry, proc->head_loc, proc->helpTextActive))
    {
    case PORT_INFO_OPEN:
        proc->helpTextActive = TRUE;

        // Another row is picked up by the next update, scrolling and all.
        if (entry != proc->head_loc)
            gShopState->head_loc = entry;
        else
            StartItemHelpBox(56, (entry - proc->hand_loc) * ROW_HEIGHT + 72, items[entry]);
        break;

    case PORT_INFO_CLOSE:
        proc->helpTextActive = FALSE;
        CloseHelpBox();
        break;
    }
}

// ---- trade (map) ----------------------------------------------------------------

// The cell with an item under (x, y), as column * UNIT_ITEM_COUNT + row, or -1.
static int TradeCellAt(struct TradeMenuProc* menu, int x, int y)
{
    int column, row;

    for (column = 0; column < 2; ++column)
    {
        for (row = 0; row < UNIT_ITEM_COUNT; ++row)
        {
            if (menu->units[column]->items[row] == 0)
                continue;

            if (RowAt(x, y, gTradeItemDisplayTileLocation[column][row].x * 8, INVENTORY_WIDTH,
                    gTradeItemDisplayTileLocation[column][row].y * 8, 1) == 0)
                return column * UNIT_ITEM_COUNT + row;
        }
    }

    return -1;
}

static void TradeHover(struct TradeMenuProc* menu, int cell)
{
    menu->hoverColumn = cell / UNIT_ITEM_COUNT;
    menu->hoverRow = cell % UNIT_ITEM_COUNT;
}

int Port_TapTradeIdle(struct TradeMenuProc* menu)
{
    int x, y, cell;

    if (!Port_PointerTakeTap(menu, &x, &y))
        return FALSE;

    cell = TradeCellAt(menu, x, y);

    if (cell < 0)
        return FALSE;

    TradeHover(menu, cell);
    Proc_StartBlocking(ProcScr_TradeMenu_HelpBox, menu);
    return TRUE;
}

void Port_TapTradeHelp(struct Proc* proc, struct TradeMenuProc* menu)
{
    int x, y, cell;

    if (!Port_PointerTakeTap(proc, &x, &y))
        return;

    cell = TradeCellAt(menu, x, y);

    if (Port_InfoTapAction(cell, menu->hoverColumn * UNIT_ITEM_COUNT + menu->hoverRow, TRUE)
        == PORT_INFO_CLOSE)
    {
        Proc_Break(proc);
        return;
    }

    TradeHover(menu, cell);
    PlaySoundEffect(SONG_SE_SYS_CURSOR_UD1);
    StartItemHelpBox(
        8 * gTradeItemDisplayTileLocation[menu->hoverColumn][menu->hoverRow].x,
        8 * gTradeItemDisplayTileLocation[menu->hoverColumn][menu->hoverRow].y,
        menu->units[menu->hoverColumn]->items[menu->hoverRow]);
}

// ---- battle preparations --------------------------------------------------------

// The convoy list of the List and Convoy screens. A new row only moves `*idx`:
// the screen's handler then moves the hand and HelpBox, scrolling if needed.
// `help` is 1 with the HelpBox open.
void Port_TapConvoyList(const void* owner, u16* idx, u16 yOffset, u16* help)
{
    int x, y, row, entry = -1;

    if (!Port_PointerTakeTap(owner, &x, &y))
        return;

    if (x >= CONVOY_LEFT && x < CONVOY_RIGHT && y >= CONVOY_TOP && y < CONVOY_BOTTOM)
    {
        row = (y - CONVOY_TOP + yOffset) / ROW_HEIGHT;

        if (row < gUnknown_02012F56)
            entry = row;
    }

    switch (Port_InfoTapAction(entry, *idx, *help == 1))
    {
    case PORT_INFO_OPEN:
        *help = 1;

        if (entry != *idx)
            *idx = entry;
        else
            StartItemHelpBox(0x80, entry * ROW_HEIGHT + CONVOY_TOP - yOffset,
                gPrepScreenItemList[entry].item);
        break;

    case PORT_INFO_CLOSE:
        *help = 0;
        CloseHelpBox();
        break;
    }
}

// The row of a unit's inventory (rows at y 72) holding an item, or -1.
static int InventoryAt(struct Unit* unit, int x, int y, int left)
{
    int row = RowAt(x, y, left, INVENTORY_WIDTH, INVENTORY_TOP, UNIT_ITEM_COUNT);

    return row >= 0 && unit->items[row] != 0 ? row : -1;
}

// A single inventory with its hand at x 16. Returns what to do, with the new
// slot in *slot when it is to be opened.
static int TapInventory(const void* owner, struct Unit* unit, int current, int open, int* slot)
{
    int x, y;

    if (!Port_PointerTakeTap(owner, &x, &y))
        return PORT_INFO_IGNORE;

    *slot = InventoryAt(unit, x, y, 16);

    switch (Port_InfoTapAction(*slot, current, open))
    {
    case PORT_INFO_OPEN:
        ShowSysHandCursor(16, *slot * ROW_HEIGHT + INVENTORY_TOP, 0xb, 0x800);
        StartItemHelpBox(16, *slot * ROW_HEIGHT + INVENTORY_TOP, unit->items[*slot]);
        return PORT_INFO_OPEN;

    case PORT_INFO_CLOSE:
        CloseHelpBox();
        return PORT_INFO_CLOSE;
    }

    return PORT_INFO_IGNORE;
}

void Port_TapListInventory(struct PrepItemListProc* proc)
{
    int slot;

    switch (TapInventory(proc, proc->unit, proc->unitInvIdx, proc->unk_36 == 1, &slot))
    {
    case PORT_INFO_OPEN:
        proc->unitInvIdx = slot;
        proc->unk_36 = 1;
        break;

    case PORT_INFO_CLOSE:
        proc->unk_36 = 0;
        break;
    }
}

void Port_TapSupplyInventory(struct PrepItemSupplyProc* proc)
{
    int slot;

    switch (TapInventory(proc, proc->unit, proc->unitInvIdx, proc->unk_38 == 1, &slot))
    {
    case PORT_INFO_OPEN:
        proc->unitInvIdx = slot;
        proc->unk_38 = 1;
        break;

    case PORT_INFO_CLOSE:
        proc->unk_38 = 0;
        break;
    }
}

void Port_TapItemUse(struct ProcPrepItemUse* proc)
{
    int slot;

    switch (TapInventory(proc, proc->unit, proc->slot, proc->slot_rtext != 0xFF, &slot))
    {
    case PORT_INFO_OPEN:
        proc->slot = slot;
        proc->slot_rtext = slot;
        DrawPrepScreenItemUseDesc(proc->unit, slot);
        break;

    case PORT_INFO_CLOSE:
        proc->slot_rtext = 0xFF;
        break;
    }
}

void Port_TapWmSell(struct WmSellProc* proc)
{
    int slot;

    switch (TapInventory(proc, proc->unit, proc->unk_30, proc->unk_34 == 1, &slot))
    {
    case PORT_INFO_OPEN:
        proc->unk_30 = slot;
        proc->unk_34 = 1;
        WmSell_DrawItemGoldValue(proc->unit->items[slot]);
        break;

    case PORT_INFO_CLOSE:
        proc->unk_34 = 0;
        break;
    }
}

// The convoy screen's Give / Take prompt.
void Port_TapSupplyMenu(struct PrepItemSupplyProc* proc)
{
    int x, y, entry;

    if (!Port_PointerTakeTap(proc, &x, &y))
        return;

    entry = RowAt(x, y, 64, 56, 36, 2);

    switch (Port_InfoTapAction(entry, proc->unk_33, proc->unk_38 != 0))
    {
    case PORT_INFO_OPEN:
        proc->unk_38 = 1;
        proc->unk_33 = entry;
        ShowSysHandCursor(68, entry * ROW_HEIGHT + 36, 4, 0x400);
        StartHelpBox(68, entry * ROW_HEIGHT + 36, gSupplyHelpTextIndexLookup[entry]);
        break;

    case PORT_INFO_CLOSE:
        proc->unk_38 = 0;
        CloseHelpBox();
        break;
    }
}

// The Trade screen's two inventories; slots are column * 8 + row.
void Port_TapPrepTrade(struct PrepMenuTradeProc* proc)
{
    int x, y, column, row, entry = -1;

    if (!Port_PointerTakeTap(proc, &x, &y))
        return;

    for (column = 0; column < 2; ++column)
    {
        row = InventoryAt(proc->units[column], x, y, column * 0x70 + 0x10);

        if (row >= 0)
            entry = column * 8 + row;
    }

    switch (Port_InfoTapAction(entry, proc->cursorItemSlot, proc->helpBoxItemSlot != 0xff))
    {
    case PORT_INFO_OPEN:
        proc->cursorItemSlot = entry;
        proc->helpBoxItemSlot = entry;
        ShowSysHandCursor((entry >> 3) * 0x70 + 0x10, (entry & 7) * ROW_HEIGHT + INVENTORY_TOP, 0xb, 0x800);
        StartItemHelpBox((entry >> 3) * 0x70 + 0x10, (entry & 7) * ROW_HEIGHT + INVENTORY_TOP,
            proc->units[entry >> 3]->items[entry & 7]);
        break;

    case PORT_INFO_CLOSE:
        proc->helpBoxItemSlot = 0xff;
        CloseHelpBox();
        break;
    }
}

// The Trade / List / Use / ... prompt of the item screen: two columns of three.
void Port_TapItemScreenPrompt(struct PrepItemScreenProc* proc)
{
    const int* helpIds = gGMData.state.bits.state_0 ? gHelpTextIds_GMapItemScreen : gHelpTextIds_PrepItemScreen;
    int x, y, row, entry = -1;

    if (!Port_PointerTakeTap(proc, &x, &y))
        return;

    row = RowAt(x, y, 136, 96, 84, 3);

    if (row >= 0)
        entry = row * 2 + (x >= 176);

    switch (Port_InfoTapAction(entry, proc->popupPromptIdx, proc->helpboxActiveIdx != 0xff))
    {
    case PORT_INFO_OPEN:
        proc->popupPromptIdx = entry;
        proc->helpboxActiveIdx = entry;
        ShowSysHandCursor((entry & 1) * 32 + 144, (entry >> 1) * ROW_HEIGHT + 84, 3, 0x20 * CHR_SIZE);
        StartHelpBox((entry & 1) * 32 + 136, (entry >> 1) * ROW_HEIGHT + 84, helpIds[entry]);
        break;

    case PORT_INFO_CLOSE:
        proc->helpboxActiveIdx = 0xff;
        CloseHelpBox();
        break;
    }
}

// The main preparations menu and its Check Map variant.
void Port_TapPrepMenu(struct ProcPrepMenu* proc)
{
    int x, y, entry;

    if (!Port_PointerTakeTap(proc, &x, &y))
        return;

    entry = RowAt(x, y, (proc->xPos + 1) * 8, 88, (proc->yPos + 1) * 8, proc->max_index);

    if (entry >= 0 && !proc->cmds[entry]->msg_rtext)
        entry = -1;

    switch (Port_InfoTapAction(entry, proc->cur_index, proc->do_help))
    {
    case PORT_INFO_OPEN:
        proc->cur_index = entry;
        proc->do_help = TRUE;
        ShowSysHandCursor((proc->xPos + 1) * 8 + 4, (proc->yPos + 1) * 8 + entry * ROW_HEIGHT, 6, 0x400);
        StartHelpBox((proc->xPos + 1) * 8 + 4, (proc->yPos + 1) * 8 + entry * ROW_HEIGHT,
            proc->cmds[entry]->msg_rtext);
        break;

    case PORT_INFO_CLOSE:
        proc->do_help = FALSE;
        CloseHelpBox();
        break;
    }
}
