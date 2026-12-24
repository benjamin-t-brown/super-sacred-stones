// SPDX-License-Identifier: GPL-3.0-or-later
#include "harness_json.h"
#include "port_harness.h"

enum {
    EDIT, MAP_EVENT, PRESS, WIN, DUMP, STOP, SAVE_STATE, LOAD_STATE, SUSPEND, DUMP_SCREEN, TAP,
#ifdef FE8_GAME_CERULEAN
    CC_HOVER, CC_CHECK_STAT_SCREEN,
#endif
};
enum { PENDING, RUNNING, FINISHED };

typedef struct { int frame, chapter, visit; bool prep; } Checkpoint; // prep: "prep_ready", not "map_ready"
typedef struct {
    const char *id, *name;
    Checkpoint at;
    int op, state, frames, count, x, y;
    uint16_t keys;
    bool recruit, touch, pad;
    HarnessEdit *units;
    HarnessEvent event;
    const Json *joins;
} Step;
typedef struct {
    const char *id;
    Checkpoint at;
    HarnessSelector select;
    bool seen;
} Observation;
typedef struct {
    HarnessStart start;
    Step *steps;
    Observation *observations;
    int step_count, observation_count, frames, step_frames;
    int chapters[128], chapter_count;
    int fast_forward; // game frames per presented frame in unpaced runs
    bool manual, recruit;
    bool probe_ui;    // sweep: Stat Screen / HelpBox probe at each map_ready
    char fixture[4096];
} Scenario;

extern const char *const HarnessStats[], *const HarnessRanks[], *const HarnessRoutes[], *const HarnessFactions[];
extern const char *const HarnessOperations[];
void Harness_Parse(Scenario *config, const Json *root, const char *path);
