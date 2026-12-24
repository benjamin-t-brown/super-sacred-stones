// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PORT_HARNESS_H
#define PORT_HARNESS_H

#include <stddef.h>
#include <stdint.h>

enum {
    HARNESS_UNSET = -1,
#ifdef FE8_GAME_CERULEAN
    HARNESS_STAT_COUNT = 11,
#else
    HARNESS_STAT_COUNT = 10,
#endif
    HARNESS_RANK_COUNT = 8,
    HARNESS_ITEM_COUNT = 5,
    // Virtual right-stick directions in scenario press key bitfields
    // (x/X = rightx +/-; y/Y = righty +/-), above the GBA PORT_KEY_MASK bits.
    HARNESS_AXIS_RIGHTX_POS = 1 << 10,
    HARNESS_AXIS_RIGHTX_NEG = 1 << 11,
    HARNESS_AXIS_RIGHTY_POS = 1 << 12,
    HARNESS_AXIS_RIGHTY_NEG = 1 << 13,
};

enum HarnessStat {
    HARNESS_HP, HARNESS_MAX_HP, HARNESS_POW, HARNESS_SKL, HARNESS_SPD,
    HARNESS_DEF, HARNESS_RES, HARNESS_LCK, HARNESS_CON, HARNESS_MOV,
#ifdef FE8_GAME_CERULEAN
    HARNESS_MAG,
#endif
};

enum HarnessEditKind { HARNESS_ADD, HARNESS_EDIT, HARNESS_RECRUIT };
enum HarnessEventKind { HARNESS_TALK, HARNESS_VISIT, HARNESS_TURN, HARNESS_AREA };

typedef struct {
    int unit, character, faction, x, y;
} HarnessSelector;

typedef struct {
    int id, uses;
} HarnessItem;

#ifdef FE8_GAME_CERULEAN
enum { HARNESS_SKILL_COUNT = 4 };    // learned skill slots per CC unit
#endif

typedef struct {
    int op;
    HarnessSelector select;
    int character, class_id, faction, level, exp, x, y, reserve;
#ifdef FE8_GAME_CERULEAN
    int acted;
    int status, status_duration;    // -1 = unchanged
    int skill_count, skills[HARNESS_SKILL_COUNT];
#endif
    int stats[HARNESS_STAT_COUNT], ranks[HARNESS_RANK_COUNT];
    int item_count;
    HarnessItem items[HARNESS_ITEM_COUNT];
} HarnessEdit;

typedef struct {
    int unit, character, class_id, faction, level, exp, x, y, reserve;
#ifdef FE8_GAME_CERULEAN
    _Bool acted;
    int status, status_duration;
#endif
    int stats[HARNESS_STAT_COUNT], ranks[HARNESS_RANK_COUNT];
    HarnessItem items[HARNESS_ITEM_COUNT];
} HarnessUnit;

typedef struct {
    int kind, x, y, turn, faction, ordinal;
    HarnessSelector actor, target;
} HarnessEvent;

typedef struct {
    int slot, chapter, difficulty, route, gold, turn, animations, language;
    int seed, sweep_route;
    _Bool from_file, sweep, resume_suspend, title;
#ifdef FE8_GAME_CERULEAN
    _Bool cc_chapter_jump, cc_skip_opening;
    int cc_flags[8], cc_flag_count;  // event flags set at map_ready
#endif
} HarnessStart;

// Host entry points.
int Harness_Open(const char *exe, const char *scenario, const char *out, const char *save);
int Harness_Status(void);
void Harness_Close(void);
_Bool Harness_Active(void);
void Harness_RomAccepted(void);
void Harness_LoadSave(uint8_t *data, size_t size);
void Harness_WriteSave(const uint8_t *data, size_t size);
void Harness_Boundary(void);
_Bool Harness_Present(const uint32_t *pixels, const uint32_t *screen_frame, int width, int height);
// Writes <name>.ppm into the run directory (GPU oracle images).
void Harness_WriteImage(const char *name, const uint32_t *pixels, int width, int height);
_Bool Harness_CapturePending(void);
// Game frames to step per presented frame (the sweep's fast_forward).
int Harness_FastForward(void);
// Changes when a chapter or map-ready boundary is reached.
unsigned Harness_BoundaryCount(void);
_Bool Harness_RawCapturePending(void);
_Bool Harness_ScreenCapturePending(void);
void Harness_CaptureScreen(const uint32_t *pixels, int width, int height);
/* GPU renderer: a captured frame was GPU-drawn, or why it fell back. */
void Harness_GpuCheckpoint(_Bool gpu, const char *reason, _Bool software_reference);
uint16_t Harness_Keys(void);

// Game-to-host notifications.
void Harness_Fail(int status, const char *format, ...);
void Harness_ChapterStarted(int chapter, int route, int kind);
void Harness_InterludeStarted(int chapter);
void Harness_EndingStarted(void);
void Harness_EndingFinished(void);
void Harness_UnitMoved(int character, int before, int after);
void Harness_Recruitment(int character, const char *result, const char *reason);
void Harness_EventStarted(unsigned address, int execution);
void Harness_EventEnded(unsigned address);
void Harness_BattleStarted(int actor, int target, int hits, int actor_hp, int target_hp);
void Harness_BattleEnded(int actor, int target, int actor_hp, int target_hp);
#ifdef FE8_GAME_CERULEAN
typedef struct {
    int attack, defense, hit, crit, speed;
} HarnessForecast;
void Harness_BattleForecast(int actor, int target, int weapon,
                            const HarnessForecast *attacker, const HarnessForecast *defender);
void Harness_BattleAnimationEnded(int actor, int target, int weapon, int initial_hp, int displayed_hp);
#endif
void Harness_Language(int language);
size_t Harness_PopupAppend(char *line, size_t capacity, size_t length, const char *text);
void Harness_Popup(const char *line, const int *messages, size_t count);
void Harness_MapTrigger(int kind, int ordinal, int flag, int actor, int target);

// Headless-only game adapter.
struct GameCtrlProc;
struct EventInfo;
struct Proc;
extern struct Proc *sHarnessActiveProc;
void Harness_GameBoot(struct GameCtrlProc *proc);
const HarnessStart *Harness_Options(void);
_Bool Harness_GameWarp(void);
void Harness_GameEnter(int chapter);
#ifdef FE8_GAME_CERULEAN
void Harness_GameTitleReturn(void);
#endif
void Harness_GameMapChanged(void);
_Bool Harness_GameValidate(const HarnessStart *start);
_Bool Harness_GameIdle(void);
_Bool Harness_GamePrepReady(void); // preparations main menu waiting for input
// Moves the cursor and camera to the faction's first live visible unit.
// Returns its unit ID, or 0 if there is none.
int Harness_HoverUnit(int faction);
#ifdef FE8_GAME_CERULEAN
_Bool Harness_CcStatScreenOpen(void);
#endif
// The per-chapter UI probe: hover, Stat Screen and R-info HelpBox cycle.
typedef struct {
    int unit, character, enemy, items_checked, skills_checked, frames;
    int items[HARNESS_ITEM_COUNT];    // the inspected unit's item IDs
} HarnessUiProbe;
void Harness_GameUiProbeBegin(void);
// Advances the probe by one frame, setting the keys to hold for the next one.
// Returns true once finished; failures are reported through Harness_Fail.
_Bool Harness_GameUiProbe(uint16_t *keys, HarnessUiProbe *result);
// True while the probe runs; the host draws every frame then.
_Bool Harness_UiProbeActive(void);
void Harness_GameTurn(int turn);
int Harness_GamePhase(void);
int Harness_GameRoute(void);
int Harness_GameTurnNumber(void);
void Harness_GameCursor(int *x, int *y);
_Bool Harness_GameEventActive(void);
#ifdef FE8_GAME_CERULEAN
void Harness_GameSetFlag(int flag);
#endif
uint16_t Harness_GamePromptKeys(void);
_Bool Harness_GameEdit(const HarnessEdit *edits, size_t count);
int Harness_GameUnit(const HarnessSelector *select, HarnessUnit *result);
_Bool Harness_GameWin(_Bool recruit, _Bool turn_one);
_Bool Harness_GameSuspend(void);
_Bool Harness_GameVictoryQueued(void);
void Harness_GameVerifyRecruits(void);
_Bool Harness_GameConsumeVictory(void *proc);
_Bool Harness_GameMapEvent(const HarnessEvent *event);
_Bool Harness_GameMapEventDone(void);
void Harness_GameRecordEvent(const struct EventInfo *info);
void Harness_GameDiagnostic(void);
void Harness_PlayerVictory(void *proc);
_Bool Harness_WorldMapInput(void *proc);
void Harness_MenuInput(void *menu);

#endif
