/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Click / touch R-info hooks (port/game/screen_tap.c), called by each screen's
 * idle function under PLATFORM_PC. */
#pragma once

#include "global.h"

struct MenuProc;
struct PrepItemListProc;
struct PrepItemScreenProc;
struct PrepItemSupplyProc;
struct PrepMenuTradeProc;
struct Proc;
struct ProcPrepItemUse;
struct ProcPrepMenu;
struct ProcShop;
struct TradeMenuProc;
struct WmSellProc;

enum PortInfoTap {
    PORT_INFO_IGNORE, /* nothing to do */
    PORT_INFO_OPEN,   /* move to the entry and open or switch its HelpBox */
    PORT_INFO_CLOSE,  /* close the open HelpBox */
};
/* entry: the one tapped (-1 for none); current: the cursor's; open: HelpBox up. */
int Port_InfoTapAction(int entry, int current, int open);

int Port_TapMenuIdle(struct MenuProc *menu);
int Port_TapMenuHelp(struct MenuProc *menu);
int Port_TapMenuFrozenHelp(struct MenuProc *menu);
void Port_TapShop(struct ProcShop *proc, const u16 *items);
int Port_TapTradeIdle(struct TradeMenuProc *menu);
void Port_TapTradeHelp(struct Proc *proc, struct TradeMenuProc *menu);
void Port_TapConvoyList(const void *owner, u16 *idx, u16 yOffset, u16 *help);
void Port_TapListInventory(struct PrepItemListProc *proc);
void Port_TapSupplyInventory(struct PrepItemSupplyProc *proc);
void Port_TapSupplyMenu(struct PrepItemSupplyProc *proc);
void Port_TapItemUse(struct ProcPrepItemUse *proc);
void Port_TapWmSell(struct WmSellProc *proc);
void Port_TapPrepTrade(struct PrepMenuTradeProc *proc);
void Port_TapItemScreenPrompt(struct PrepItemScreenProc *proc);
void Port_TapPrepMenu(struct ProcPrepMenu *proc);
