// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — user settings (settings.ini), SDL frontend only.
#ifndef PORT_CONFIG_H
#define PORT_CONFIG_H

#ifdef FE8_HOST_SDL2W
#include <SDL2/SDL.h>
// The sdl2w host builds against SDL2: the SDL3 gamepad names used below map
// onto SDL2's GameController API (settings.ini keeps the SDL3 spelling).
typedef SDL_GameControllerButton SDL_GamepadButton;
typedef SDL_GameControllerAxis SDL_GamepadAxis;
#define SDL_GAMEPAD_BUTTON_INVALID SDL_CONTROLLER_BUTTON_INVALID
#define SDL_GAMEPAD_BUTTON_SOUTH SDL_CONTROLLER_BUTTON_A
#define SDL_GAMEPAD_BUTTON_EAST SDL_CONTROLLER_BUTTON_B
#define SDL_GAMEPAD_BUTTON_WEST SDL_CONTROLLER_BUTTON_X
#define SDL_GAMEPAD_BUTTON_NORTH SDL_CONTROLLER_BUTTON_Y
#define SDL_GAMEPAD_BUTTON_BACK SDL_CONTROLLER_BUTTON_BACK
#define SDL_GAMEPAD_BUTTON_GUIDE SDL_CONTROLLER_BUTTON_GUIDE
#define SDL_GAMEPAD_BUTTON_START SDL_CONTROLLER_BUTTON_START
#define SDL_GAMEPAD_BUTTON_LEFT_STICK SDL_CONTROLLER_BUTTON_LEFTSTICK
#define SDL_GAMEPAD_BUTTON_RIGHT_STICK SDL_CONTROLLER_BUTTON_RIGHTSTICK
#define SDL_GAMEPAD_BUTTON_LEFT_SHOULDER SDL_CONTROLLER_BUTTON_LEFTSHOULDER
#define SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER SDL_CONTROLLER_BUTTON_RIGHTSHOULDER
#define SDL_GAMEPAD_BUTTON_DPAD_UP SDL_CONTROLLER_BUTTON_DPAD_UP
#define SDL_GAMEPAD_BUTTON_DPAD_DOWN SDL_CONTROLLER_BUTTON_DPAD_DOWN
#define SDL_GAMEPAD_BUTTON_DPAD_LEFT SDL_CONTROLLER_BUTTON_DPAD_LEFT
#define SDL_GAMEPAD_BUTTON_DPAD_RIGHT SDL_CONTROLLER_BUTTON_DPAD_RIGHT
#define SDL_GAMEPAD_AXIS_INVALID SDL_CONTROLLER_AXIS_INVALID
#define SDL_GAMEPAD_AXIS_LEFTX SDL_CONTROLLER_AXIS_LEFTX
#define SDL_GAMEPAD_AXIS_LEFTY SDL_CONTROLLER_AXIS_LEFTY
#define SDL_GAMEPAD_AXIS_RIGHTX SDL_CONTROLLER_AXIS_RIGHTX
#define SDL_GAMEPAD_AXIS_RIGHTY SDL_CONTROLLER_AXIS_RIGHTY
#define SDL_GAMEPAD_AXIS_LEFT_TRIGGER SDL_CONTROLLER_AXIS_TRIGGERLEFT
#define SDL_GAMEPAD_AXIS_RIGHT_TRIGGER SDL_CONTROLLER_AXIS_TRIGGERRIGHT
#else
#include <SDL3/SDL.h>
#endif
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Inputs in GBA KEYINPUT bit order, then port-only actions.
enum {
    PORT_INPUT_A,
    PORT_INPUT_B,
    PORT_INPUT_SELECT,
    PORT_INPUT_START,
    PORT_INPUT_RIGHT,
    PORT_INPUT_LEFT,
    PORT_INPUT_UP,
    PORT_INPUT_DOWN,
    PORT_INPUT_R,
    PORT_INPUT_L,
    PORT_INPUT_GBA_COUNT,
    PORT_INPUT_FAST_FORWARD = PORT_INPUT_GBA_COUNT,
    PORT_INPUT_COUNT
};

enum {
    PORT_TOUCH_AUTO, // shown after the screen is touched, hidden by a gamepad
    PORT_TOUCH_ON,
    PORT_TOUCH_OFF,
};

enum {
    PORT_FILTER_NONE,
    PORT_FILTER_LCD, // pixel grid, like the GBA screen
    PORT_FILTER_CRT, // scanlines
    PORT_FILTER_COUNT
};

// Picture width (widescreen: more of the battle map on the sides).
enum {
    PORT_WIDE_OFF,  // 240x160, like the GBA
    PORT_WIDE_AUTO, // as wide as the screen (up to 2:1)
    PORT_WIDE_16_10,
    PORT_WIDE_16_9,
    PORT_WIDE_2_1,
    PORT_WIDE_COUNT
};

// On-screen touch buttons.
enum {
    PORT_TOUCH_UP,
    PORT_TOUCH_DOWN,
    PORT_TOUCH_LEFT,
    PORT_TOUCH_RIGHT,
    PORT_TOUCH_A,
    PORT_TOUCH_B,
    PORT_TOUCH_L,
    PORT_TOUCH_R,
    PORT_TOUCH_SELECT,
    PORT_TOUCH_START,
    PORT_TOUCH_MENU, // opens the options menu
    PORT_TOUCH_BUTTON_COUNT
};

enum {
    PORT_ANCHOR_LEFT,
    PORT_ANCHOR_CENTER,
    PORT_ANCHOR_RIGHT,
};

// Position in units of the window height, measured from the anchor (left
// edge, center or right edge, towards the middle of the screen), so the
// layout keeps its shape on any aspect ratio.
typedef struct PortTouchButton {
    int anchor;
    float x, y, r;
    int input; // PORT_INPUT_* it presses (-1: the menu button)
} PortTouchButton;

typedef struct PortBinding {
    SDL_Scancode key;
    SDL_GamepadButton button;
    SDL_GamepadAxis axis; // optional analog direction
    int axisSign;         // -1 / +1
    // A settings.ini button name this build's SDL doesn't know (SDL3's misc2 to
    // misc6 under SDL2), written back unchanged while `button` is unset.
    // Rebinding the input clears it.
    char keptButton[16];
} PortBinding;

typedef struct PortConfig {
    // [video]
    int windowScale;
    bool fullscreen;
    bool vsync;
    bool integerScaling;
    bool smoothScaling;
    int filter; // PORT_FILTER_*
    bool syncToDisplay; // game speed locked to the refresh rate (port_pacing.h)
    bool frameBlend;    // mix the last two frames on 90/144 Hz... screens
    int widescreen; // PORT_WIDE_*
    bool widescreenUnitPanel;
    bool engageIndicators;
    bool mapBattleStats;
    int secondScreen; // PORT_SCREEN2_* (port_screen2.h): AYN Thor's lower screen, a window on PC
#if defined(_WIN32) || defined(FE8_VITA) || defined(__vita__)
    // [game]
    bool skipIntro;
#endif
    // [audio]
    int volume; // percent, 0 = muted
    // [input]
    int touchControls;
    int touchOpacity; // percent
    int stickDeadzone; // percent
    int fastForwardSpeed;
    bool fastForwardToggle; // the key switches it on/off instead of holding
    PortBinding bindings[PORT_INPUT_COUNT];
    // [touch]
    PortTouchButton touch[PORT_TOUCH_BUTTON_COUNT];
    // [rumble]
    bool rumbleGamepad; // the gamepad's motors
    bool rumbleDevice;  // the phone's / handheld's own vibrator (Android)
    int rumbleStrength; // percent
} PortConfig;

void PortConfig_Defaults(PortConfig* cfg);
bool PortConfig_Load(PortConfig* cfg, const char* path);
bool PortConfig_Save(const PortConfig* cfg, const char* path);
const char* PortConfig_InputName(int input);
void PortConfig_DefaultBindings(PortConfig* cfg);
void PortConfig_DefaultTouchLayout(PortConfig* cfg);
const char* PortConfig_FilterName(int filter);
// Picture width for a widescreen setting on a screen of the given aspect
// ratio (width / height; only used by PORT_WIDE_AUTO).
int PortConfig_WideWidth(int widescreen, float screenAspect);
const char* PortConfig_SecondScreenName(int mode);

#ifdef __cplusplus
}
#endif

#endif // PORT_CONFIG_H
