// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PORT_BRANDING_H
#define PORT_BRANDING_H

#ifdef FE8_GAME_CERULEAN
#define PORT_WINDOW_TITLE "Cerulean Crescent"
#define PORT_CC_DATA_DIR "cerulean-crescent"
#else
#define PORT_WINDOW_TITLE "Fire Emblem: The Sacred Stones"
#endif

#ifdef FE8_VITA
#ifdef FE8_GAME_CERULEAN
#define VITA_DATA_DIR "ux0:data/" PORT_CC_DATA_DIR
#else
#define VITA_DATA_DIR "ux0:data/super-sacred-stones"
#endif
#endif

#endif
