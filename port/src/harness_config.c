// SPDX-License-Identifier: GPL-3.0-or-later
#include "port.h"
#include "harness_config.h"
#include <limits.h>
#include <stdlib.h>

const char *const HarnessStats[] = {"hp","maxHp","pow","skl","spd","def","res","lck","con","mov",
#ifdef FE8_GAME_CERULEAN
    "mag",
#endif
};
const char *const HarnessRanks[] = {"sword","lance","axe","bow","staff","anima","light","dark"};
const char *const HarnessRoutes[] = {"common","eirika","ephraim"};
const char *const HarnessFactions[] = {"blue","green","red"};
const char *const HarnessOperations[] = {
    "edit_units","map_event","press","win","dump_ppm","stop","save_state","load_state","suspend",
    "dump_screen", "tap",
#ifdef FE8_GAME_CERULEAN
    "cc_hover", "cc_check_stat_screen",
#endif
};
static const char *const sRecruit[] = {"natural","auto"};
static const char *sPath;

static void Invalid(const char *key, const Json *v, const char *why)
{
    if (v && v->type == JSON_STRING)
        Harness_Fail(2, "%s.%s: \"%s\" (%s)", sPath, key, v->string, why);
    else if (v && (v->type == JSON_INTEGER || v->type == JSON_BOOLEAN))
        Harness_Fail(2, "%s.%s: %d (%s)", sPath, key, v->integer, why);
    else
        Harness_Fail(2, "%s.%s: %s (%s)", sPath, key, v ? "wrong type or unknown key" : "missing", why);
}

static void Object(const Json *v, const char *keys)
{
    if (!v || v->type != JSON_OBJECT) {
        Invalid("", v, "expected object");
        return;
    }
    for (const Json *field = v->child; field; field = field->next) {
        bool found = false;
        for (const char *next = keys; *next;) {
            size_t width = strcspn(next, " ");
            if (strlen(field->key) == width && !strncmp(field->key, next, width)) {
                found = true;
                break;
            }
            next += width;
            next += *next == ' ';
        }
        if (!found)
            Invalid(field->key, field, "unknown key");
    }
}

static const Json *Field(const Json *v, const char *key, enum JsonType type, bool required)
{
    const Json *field = JsonGet(v, key);
    if ((field && field->type != type) || (!field && required)) {
        static const char *const types[] = {"object","array","string","integer","boolean","null"};
        Invalid(key, field, types[type]);
        return NULL;
    }
    return field;
}

static int Range(const Json *v, const char *key, int min, int max, int fallback)
{
    if (!v)
        return fallback;
    if (v->type != JSON_INTEGER || v->integer < min || v->integer > max) {
        char why[80];
        snprintf(why, sizeof(why), "expected integer in [%d,%d]", min, max);
        Invalid(key, v, why);
        return fallback;
    }
    return v->integer;
}

static int Int(const Json *v, const char *key, int min, int max, int fallback)
{
    return Range(Field(v, key, JSON_INTEGER, fallback < -1), key, min, max, fallback);
}

static int Flag(const Json *v, const char *key, int fallback)
{
    const Json *field = Field(v, key, JSON_BOOLEAN, false);
    return field ? field->integer : fallback;
}

static const char *String(const Json *v, const char *key, bool required)
{
    const Json *field = Field(v, key, JSON_STRING, required);
    if (!field)
        return NULL;
    if (!*field->string) {
        Invalid(key, field, "expected nonempty string");
        return NULL;
    }
    return field->string;
}

#define CHOICE(v, key, choices, fallback) Choice(v, key, choices, sizeof(choices) / sizeof(choices[0]), fallback)
static int Choice(const Json *v, const char *key, const char *const *choices, size_t count, int fallback)
{
    const char *name = String(v, key, fallback < -1);
    if (!name)
        return fallback < -1 ? -1 : fallback;
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(name, choices[i]))
            return i;
    Invalid(key, JsonGet(v, key), "unknown value");
    return -1;
}

static HarnessSelector Selector(const Json *v)
{
    Object(v, "unitId charId faction x y");
    HarnessSelector selector = {
        .unit = Int(v, "unitId", 1, 191, -1),
        .character = Int(v, "charId", 1, 208, -1),
        .faction = CHOICE(v, "faction", HarnessFactions, -1),
        .x = Int(v, "x", 0, 127, -1),
        .y = Int(v, "y", 0, 127, -1),
    };
    if (selector.faction >= 0)
        selector.faction *= 64;
    if ((selector.x < 0) != (selector.y < 0) ||
        (selector.unit < 0 && selector.character < 0) ||
        (selector.unit >= 0 && (selector.character >= 0 || selector.faction >= 0 || selector.x >= 0)))
        Invalid("select", v, "expected only unitId, or charId with optional faction and coordinate pair");
    return selector;
}

#ifdef FE8_GAME_CERULEAN
#define UNIT_FIELDS "charId classId faction level exp stats ranks items x y deployment acted skills status statusDuration"
#else
#define UNIT_FIELDS "charId classId faction level exp stats ranks items x y deployment"
#endif

static void UnitFields(const Json *v, HarnessEdit *unit)
{
    static const char *const deployment[] = {"map","reserve"};
    unit->character = Int(v, "charId", 1, 208, -1);
#ifdef FE8_GAME_CERULEAN
    unit->class_id = Int(v, "classId", 1, 255, -1);    // ROM table has classes past 127
#else
    unit->class_id = Int(v, "classId", 1, 127, -1);
#endif
    unit->faction = CHOICE(v, "faction", HarnessFactions, -1);
    if (unit->faction >= 0)
        unit->faction *= 64;
    unit->level = Int(v, "level", 1, 20, -1);
    const Json *exp = JsonGet(v, "exp");
    unit->exp = exp && exp->type == JSON_STRING && !strcmp(exp->string, "disabled")
                ? 255 : Range(exp, "exp", 0, 99, -1);
    unit->x = Int(v, "x", 0, 127, -1);
    unit->y = Int(v, "y", 0, 127, -1);
    unit->reserve = CHOICE(v, "deployment", deployment, -1);
#ifdef FE8_GAME_CERULEAN
    unit->acted = Flag(v, "acted", HARNESS_UNSET);
    unit->status = Int(v, "status", 0, 15, -1);
    unit->status_duration = Int(v, "statusDuration", 0, 15, -1);
    const Json *skills = Field(v, "skills", JSON_ARRAY, false);
    unit->skill_count = skills ? JsonCount(skills) : -1;
    if (unit->skill_count > HARNESS_SKILL_COUNT) {
        Invalid("skills", skills, "at most four skills");
        return;
    }
    int n = 0;
    for (const Json *skill = skills ? skills->child : NULL; skill; skill = skill->next, ++n)
        unit->skills[n] = Range(skill, "skills", 1, 254, -2);
#endif

    const Json *stats = Field(v, "stats", JSON_OBJECT, false);
    if (stats)
#ifdef FE8_GAME_CERULEAN
        Object(stats, "hp maxHp pow skl spd def res lck con mov mag");
#else
        Object(stats, "hp maxHp pow skl spd def res lck con mov");
#endif
    for (int i = 0; i < HARNESS_STAT_COUNT; ++i)
        unit->stats[i] = Int(stats, HarnessStats[i], i <= HARNESS_MAX_HP, 120, -1);
    const Json *ranks = Field(v, "ranks", JSON_OBJECT, false);
    if (ranks)
        Object(ranks, "sword lance axe bow staff anima light dark");
    for (int i = 0; i < HARNESS_RANK_COUNT; ++i)
        unit->ranks[i] = Int(ranks, HarnessRanks[i], 0, 251, -1);

    const Json *items = Field(v, "items", JSON_ARRAY, false);
    unit->item_count = items ? JsonCount(items) : -1;
    if (unit->item_count > HARNESS_ITEM_COUNT) {
        Invalid("items", items, "at most five items");
        return;
    }
    int i = 0;
    for (const Json *item = items ? items->child : NULL; item; item = item->next, ++i) {
        Object(item, "itemId uses");
        #ifdef FE8_GAME_CERULEAN
        unit->items[i].id = Int(item, "itemId", 1, 254, -2);
#else
        unit->items[i].id = Int(item, "itemId", 1, 205, -2);
#endif
#ifdef FE8_GAME_CERULEAN
        unit->items[i].uses = Int(item, "uses", 0, 255, -1); // Auto-Repair weapons persist at 0
#else
        unit->items[i].uses = Int(item, "uses", 1, 255, -1);
#endif
    }
}

static void Edit(const Json *v, HarnessEdit *unit)
{
    static const char *const operations[] = {"add","edit","recruit"};
    Object(v, "op select " UNIT_FIELDS);
    unit->op = CHOICE(v, "op", operations, -2);
    UnitFields(v, unit);
    const Json *select = JsonGet(v, "select");
    unit->select = select ? Selector(select) : (HarnessSelector){-1,-1,-1,-1,-1};
    if ((unit->x < 0) != (unit->y < 0) ||
        (unit->op == HARNESS_ADD && (select || unit->faction < 0)) ||
        (unit->op == HARNESS_EDIT && (!select || unit->faction == 0)) ||
        (unit->op == HARNESS_RECRUIT && unit->faction > 0) ||
        (select && unit->character >= 0) ||
        (!select && (unit->character < 0 || (unit->reserve != 1 && unit->x < 0))) ||
        (unit->reserve == 1 && (unit->x >= 0 || unit->faction > 0)))
        Invalid("units", v, "incompatible identity, faction, or deployment fields");
}

static Checkpoint At(const Json *v, int frames)
{
    if (JsonGet(v, "frame")) {
        Object(v, "frame");
        return (Checkpoint){Int(v, "frame", 0, frames, -2), -1, 1};
    }
    Object(v, "chapter_id milestone visit");
    const char *name = String(v, "milestone", true);
    const bool prep = name && !strcmp(name, "prep_ready");
    if (name && !prep && strcmp(name, "map_ready"))
        Invalid("milestone", JsonGet(v, "milestone"), "expected map_ready or prep_ready");
    return (Checkpoint){-1, Int(v, "chapter_id", 0, 126, -2), Int(v, "visit", 1, INT_MAX, 1), prep};
}

static bool SafeName(const char *name)
{
    return name && strlen(name) <= 80 &&
           name[strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_")] == 0;
}

static void MapTrigger(const Json *v, Step *step)
{
    const Json *trigger = Field(v, "trigger", JSON_OBJECT, true);
    static const char *const kinds[] = {"talk","visit","turn","area"};
    static const char *const fields[] = {"kind actor target","kind actor x y","kind turn faction ordinal","kind actor x y ordinal"};
    HarnessEvent *event = &step->event;
    event->kind = CHOICE(trigger, "kind", kinds, -2);
    if (event->kind < 0)
        return;
    Object(trigger, fields[event->kind]);
    if (event->kind != HARNESS_TURN)
        event->actor = Selector(JsonGet(trigger, "actor"));
    if (event->kind == HARNESS_TALK)
        event->target = Selector(JsonGet(trigger, "target"));
    if (event->kind == HARNESS_VISIT || event->kind == HARNESS_AREA) {
        event->x = Int(trigger, "x", 0, 127, -2);
        event->y = Int(trigger, "y", 0, 127, -2);
    }
    if (event->kind == HARNESS_AREA || event->kind == HARNESS_TURN)
        event->ordinal = Int(trigger, "ordinal", 0, 255, -2);
    if (event->kind == HARNESS_TURN) {
        event->turn = Int(trigger, "turn", 1, 999, -2);
        event->faction = CHOICE(trigger, "faction", HarnessFactions, -2) * 64;
    }
    step->joins = Field(v, "expect_join", JSON_ARRAY, false);
    for (const Json *pid = step->joins ? step->joins->child : NULL; pid; pid = pid->next)
        Range(pid, "expect_join[]", 1, 208, -1);
}

static void Steps(Scenario *config, const Json *array)
{
    config->step_count = JsonCount(array);
    if (!config->step_count)
        return;
    config->steps = calloc(config->step_count, sizeof(*config->steps));
    if (!config->steps) {
        Harness_Fail(5, "out of memory allocating steps");
        return;
    }
    static const char *const fields[] = {"id at op units","id at op trigger expect_join","id at op keys frames",
                                        "id at op recruitment","id at op name","id at op","id at op","id at op",
                                        "id at op","id at op name","id at op x y frames touch pad",
#ifdef FE8_GAME_CERULEAN
                                        "id at op faction", "id at op",
#endif
    };
    char path[100];
    int i = 0;
    for (const Json *v = array->child; v && !Harness_Status(); v = v->next, ++i) {
        snprintf(path, sizeof(path), "$.steps[%d]", i);
        sPath = path;
        Step *step = &config->steps[i];
        step->op = CHOICE(v, "op", HarnessOperations, -2);
        if (step->op < 0)
            break;
        Object(v, fields[step->op]);
        step->id = String(v, "id", true);
        if (!step->id)
            break;
        for (int j = 0; j < i; ++j)
            if (!strcmp(step->id, config->steps[j].id))
                Invalid("id", JsonGet(v, "id"), "duplicate step id");
        step->at = At(JsonGet(v, "at"), config->frames);
        switch (step->op) {
#ifdef FE8_GAME_CERULEAN
        case CC_HOVER:
            step->event.faction = CHOICE(v, "faction", HarnessFactions, -2);
            break;
#endif
        case EDIT: {
            const Json *units = Field(v, "units", JSON_ARRAY, true);
            step->count = JsonCount(units);
            if (step->count < 1 || step->count > 191) {
                Invalid("units", units, "expected 1 to 191 edit records");
                break;
            }
            step->units = calloc(step->count, sizeof(*step->units));
            if (!step->units) {
                Harness_Fail(5, "out of memory allocating unit edits");
                break;
            }
            int j = 0;
            for (const Json *unit = units->child; unit; unit = unit->next, ++j) {
                snprintf(path, sizeof(path), "$.steps[%d].units[%d]", i, j);
                Edit(unit, &step->units[j]);
            }
            break;
        }
        case MAP_EVENT:
            MapTrigger(v, step);
            break;
        case PRESS: {
            const char *keys = String(v, "keys", false); // omitted keys: wait
            const char *accepted = "ABsSRLUDrlxXyY";
            if (keys && keys[strspn(keys, accepted)])
                Invalid("keys", JsonGet(v, "keys"), "unknown key");
            else if (keys)
                for (; *keys; ++keys)
                    step->keys |= 1u << (strchr(accepted, *keys) - accepted);
            step->frames = Int(v, "frames", 1, config->frames, -2);
            break;
        }
        case TAP:
            step->x = Int(v, "x", 0, 239, -2);
            step->y = Int(v, "y", 0, GBA_SCREEN_HEIGHT - 1, -2);
            step->frames = Int(v, "frames", 1, config->frames, -2);
            step->touch = Flag(v, "touch", 0);
            step->pad = Flag(v, "pad", 0);
            break;
        case WIN:
            if (config->start.sweep)
                Invalid("op", JsonGet(v, "op"), "sweep victory is implicit");
            step->recruit = CHOICE(v, "recruitment", sRecruit, 0) == 1;
            break;
        case DUMP:
        case DUMP_SCREEN:
            step->name = String(v, "name", true);
            if (!SafeName(step->name)) {
                Invalid("name", JsonGet(v, "name"), "expected safe capture basename");
                break;
            }
            for (int j = 0; j < i; ++j)
                if (config->steps[j].name && !strcmp(step->name, config->steps[j].name))
                    Invalid("name", JsonGet(v, "name"), "duplicate capture name");
            break;
        case SUSPEND:
            if (config->start.sweep)
                Invalid("op", JsonGet(v, "op"), "suspend operations require scenario mode");
            break;
        case STOP:
            if (config->start.sweep)
                Invalid("op", JsonGet(v, "op"), "sweep controls its own ending");
            break;
        case SAVE_STATE:
        case LOAD_STATE:
            if (config->start.sweep || step->at.frame < 0)
                Invalid("at", JsonGet(v, "at"), "state operations require an exact scenario frame");
            break;
        }
    }
    sPath = "$";
}

static void Assertions(Scenario *config, const Json *array)
{
    static const char *const kinds[] = {
        "reach_chapter","survive_frames","unit","popup","ppm","campaign_end","capture","settings",
#ifdef FE8_GAME_CERULEAN
        "battle_damage","battle_forecast",
#endif
    };
    static const char *const fields[] = {
        "id kind chapter_id visit by_frame turn","id kind frames","id kind at select exists equals",
        "id kind chapter_id text msg_ids by_frame","id kind name width height sha256","id kind route by_frame",
        "id kind name frame_sha256","id kind section key value initial",
#ifdef FE8_GAME_CERULEAN
        "id kind chapter_id actor target weapon initial_hp final_hp by_frame",
        "id kind chapter_id actor target weapon attacker defender by_frame",
#endif
    };
    int count = JsonCount(array);
    if (!count)
        return;
    config->observations = calloc(count, sizeof(*config->observations));
    if (!config->observations) {
        Harness_Fail(5, "out of memory allocating unit observations");
        return;
    }
    char path[100];
    int i = 0;
    for (const Json *v = array->child; v && !Harness_Status(); v = v->next, ++i) {
        snprintf(path, sizeof(path), "$.assertions[%d]", i);
        sPath = path;
        int kind = CHOICE(v, "kind", kinds, -2);
        if (kind < 0)
            break;
        Object(v, fields[kind]);
        const char *id = String(v, "id", true);
        if (!id)
            break;
        for (const Json *prior = array->child; prior != v; prior = prior->next)
            if (!strcmp(JsonGet(prior, "id")->string, id))
                Invalid("id", JsonGet(v, "id"), "duplicate assertion id");
        if (kind == 0 || kind == 3)
            Int(v, "chapter_id", 0, 126, -2);
        if (kind == 0 || kind == 3 || kind == 5)
            Int(v, "by_frame", 0, config->frames, -2);
        switch (kind) {
        case 0:
            Int(v, "visit", 1, INT_MAX, 1);
            Int(v, "turn", 1, 65535, -1);
            break;
        case 1:
            Int(v, "frames", 1, config->frames, -2);
            break;
        case 2: {
            Observation *obs = &config->observations[config->observation_count++];
            obs->id = id;
            obs->at = At(JsonGet(v, "at"), config->frames);
            obs->select = Selector(JsonGet(v, "select"));
            Flag(v, "exists", true);
            const Json *equals = Field(v, "equals", JSON_OBJECT, false);
            if (equals) {
                HarnessEdit unused;
                Object(equals, UNIT_FIELDS);
                UnitFields(equals, &unused);
            }
            break;
        }
        case 3: {
            String(v, "text", true);
            const Json *ids = Field(v, "msg_ids", JSON_ARRAY, false);
            for (const Json *msg = ids ? ids->child : NULL; msg; msg = msg->next)
                Range(msg, "msg_ids[]", 0, 65535, -1);
            break;
        }
        case 4: {
            if (!SafeName(String(v, "name", true)))
                Invalid("name", JsonGet(v, "name"), "expected safe capture basename");
            Int(v, "width", 240, PORT_MAX_SCREEN_WIDTH, -2);
            Int(v, "height", GBA_SCREEN_HEIGHT, GBA_SCREEN_HEIGHT, -2);
            const char *hash = String(v, "sha256", false);
            if (hash && (strlen(hash) != 64 || hash[strspn(hash, "0123456789abcdefABCDEF")]))
                Invalid("sha256", JsonGet(v, "sha256"), "expected 64 hex digits");
            break;
        }
        case 5:
            CHOICE(v, "route", HarnessRoutes, -2);
            break;
        case 6:
            if (!SafeName(String(v, "name", true)))
                Invalid("name", JsonGet(v, "name"), "expected safe capture basename");
            String(v, "frame_sha256", false);
            break;
        case 7:
            String(v, "section", true);
            String(v, "key", true);
            String(v, "value", true);
            String(v, "initial", false);
            break;
#ifdef FE8_GAME_CERULEAN
        case 8: {
            Int(v, "chapter_id", 0, 126, -2);
            Int(v, "by_frame", 0, config->frames, -2);
            Int(v, "actor", 1, 255, -2);
            Int(v, "target", 1, 255, -2);
            Int(v, "weapon", 1, 255, -2);
            int initial = Int(v, "initial_hp", 1, 127, -2);
            Int(v, "final_hp", 0, initial - 1, -2);
            break;
        }
        case 9: {
            Int(v, "chapter_id", 0, 126, -2);
            Int(v, "by_frame", 0, config->frames, -2);
            Int(v, "actor", 1, 255, -2);
            Int(v, "target", 1, 255, -2);
            Int(v, "weapon", 1, 255, -2);
            const Json *attacker = Field(v, "attacker", JSON_OBJECT, true);
            const Json *defender = Field(v, "defender", JSON_OBJECT, true);
            const Json *sides[] = {attacker, defender};
            for (int side = 0; side < 2; ++side) {
                const Json *stats = sides[side];
                Object(stats, "attack defense damage hit crit speed");
                Int(stats, "attack", -32768, 32767, -2);
                Int(stats, "defense", -32768, 32767, -2);
                Int(stats, "damage", 0, 32767, -2);
                Int(stats, "hit", 0, 255, -2);
                Int(stats, "crit", 0, 32767, -2);
                Int(stats, "speed", 0, 32767, -2);
            }
            break;
        }
#endif
        }
    }
    sPath = "$";
}

static void Sweep(Scenario *config, const Json *v)
{
    sPath = "$.sweep";
    Object(v, "routes recruitment expected_chapters advance");
    const Json *routes = Field(v, "routes", JSON_ARRAY, true);
    const Json *route = routes ? routes->child : NULL;
#ifdef FE8_GAME_CERULEAN
    // Cerulean Crescent has one campaign, which stays on the common route.
    const bool known = route && route->type == JSON_STRING && !strcmp(route->string, "common");
#else
    const bool known = route && route->type == JSON_STRING &&
                       (!strcmp(route->string, "eirika") || !strcmp(route->string, "ephraim"));
#endif
    if (!route || route->next || !known) {
        Invalid("routes", routes, "headless expects one route, use the runner for multiple routes");
        return;
    }
    #ifdef FE8_GAME_CERULEAN
    config->start.sweep_route = 1;
#else
    config->start.sweep_route = !strcmp(route->string, "eirika") ? 2 : 3;
#endif
    static const char *const advance[] = {"prompts","manual"};
    config->manual = CHOICE(v, "advance", advance, 0) == 1;
    config->recruit = CHOICE(v, "recruitment", sRecruit, 1) == 1;
    const Json *expected = Field(v, "expected_chapters", JSON_OBJECT, true);
    Object(expected, route->string);
    const Json *chapters = Field(expected, route->string, JSON_ARRAY, true);
    config->chapter_count = JsonCount(chapters);
    if (!config->chapter_count || config->chapter_count > 128) {
        Invalid("expected_chapters", chapters, "expected 1 to 128 chapters");
        return;
    }
    int i = 0;
    for (const Json *chapter = chapters->child; chapter; chapter = chapter->next)
        config->chapters[i++] = Range(chapter, "expected_chapters[]", 0, 126, -1);
    const HarnessStart *start = &config->start;
    if (start->resume_suspend)
        Harness_Fail(2, "$.start.resume_suspend is not supported in sweep mode");
#ifdef FE8_GAME_CERULEAN
    // A fresh file opens on Sightseeing (0), which redirects to First Blood (57).
    else if ((!start->from_file && (start->chapter != 0 || config->chapters[0] != 57)) ||
#else
    else if ((!start->from_file && (start->chapter != 0 || config->chapters[0] != 0)) ||
#endif
        (start->from_file && start->chapter >= 0) || start->route > 1 || start->turn != 1)
        Harness_Fail(2, "$.start must be a common-route Prologue or an unwarped save for sweep mode");
}

void Harness_Parse(Scenario *config, const Json *v, const char *path)
{
    sPath = "$";
    Object(v, "version mode save start display settings seed limits sweep steps assertions expect fast_forward probe_ui");
    config->fast_forward = Int(v, "fast_forward", 1, 1000, 1);
    const char *override = getenv("FE8_SWEEP_FF");
    if (override && *override) {
        char *end;
        long value = strtol(override, &end, 10);
        if (*end || value < 1 || value > 1000)
            Harness_Fail(2, "FE8_SWEEP_FF must be an integer from 1 to 1000");
        else
            config->fast_forward = (int)value;
    }
    config->probe_ui = Flag(v, "probe_ui", 0);
    const char *probe = getenv("FE8_SWEEP_PROBE_UI");
    if (probe && *probe) {
        if (strcmp(probe, "0") && strcmp(probe, "1"))
            Harness_Fail(2, "FE8_SWEEP_PROBE_UI must be 0 or 1");
        else
            config->probe_ui = *probe == '1';
    }
    Int(v, "version", 1, 1, -2);
    const Json *expect = JsonGet(v, "expect");
    if (expect) {
        sPath = "$.expect";
        Object(expect, "exit_status");
        Int(expect, "exit_status", 0, 5, -2);
    }
    static const char *const modes[] = {"scenario","sweep"};
    static const char *const source[] = {"new","file"};
    static const char *const difficulty[] = {"easy","normal","hard"};
    static const char *const language[] = {"en","de","fr","es","it"};
    HarnessStart *opts = &config->start;
    opts->sweep = CHOICE(v, "mode", modes, -2) == 1;
    opts->seed = Int(v, "seed", 0, INT_MAX, 1);
    const Json *save = JsonGet(v, "save");
    sPath = "$.save";
    Object(save, "source slot path from_scenario");
    opts->from_file = CHOICE(save, "source", source, -2) == 1;
    opts->slot = Int(save, "slot", 0, 2, -2);
    const char *producer = String(save, "from_scenario", false);
    const char *fixture = String(save, "path", opts->from_file && !producer);
    if (producer && (!opts->from_file || fixture)) {
        Invalid("from_scenario", JsonGet(save, "from_scenario"),
                opts->from_file ? "cannot be combined with path" : "requires source file");
    } else if (producer) {
        Harness_Fail(2, "$.save.from_scenario must be resolved by tools/port/test_harness.py");
    }
    if (fixture) {
        if (!opts->from_file)
            Invalid("path", JsonGet(save, "path"), "source file required");
        size_t parent = 0;
        if (*fixture != '/' && *fixture != '\\' && fixture[1] != ':')
            for (size_t i = 0; path[i]; ++i)
                if (path[i] == '/' || path[i] == '\\')
                    parent = i + 1;
        if (parent + strlen(fixture) >= sizeof(config->fixture))
            Invalid("path", JsonGet(save, "path"), "path too long");
        else {
            memcpy(config->fixture, path, parent);
            strcpy(config->fixture + parent, fixture);
        }
    }

    const Json *start = JsonGet(v, "start");
    sPath = "$.start";
    Object(start, "chapter_id difficulty route gold turn animations language resume_suspend title"
#ifdef FE8_GAME_CERULEAN
                  " cc_chapter_jump skip_opening flags"
#endif
    );
    opts->resume_suspend = Flag(start, "resume_suspend", 0);
    // title: boot the game normally (startup prompts, title, class reel, ...) instead of
    // warping into a chapter; steps are then driven by exact frames.
    opts->title = Flag(start, "title", 0);
#ifdef FE8_GAME_CERULEAN
    opts->cc_chapter_jump = Flag(start, "cc_chapter_jump", 0);
    if (opts->cc_chapter_jump && (opts->title || opts->from_file || opts->resume_suspend || opts->sweep))
        Invalid("cc_chapter_jump", JsonGet(start, "cc_chapter_jump"), "requires a fresh chapter start");
    opts->cc_skip_opening = Flag(start, "skip_opening", 0);
    if (opts->cc_skip_opening && !opts->cc_chapter_jump)
        Invalid("skip_opening", JsonGet(start, "skip_opening"), "requires cc_chapter_jump");
    const Json *flags = Field(start, "flags", JSON_ARRAY, false);
    if (flags && JsonCount(flags) > 8)
        Invalid("flags", flags, "at most eight flags");
    else
        for (const Json *flag = flags ? flags->child : NULL; flag; flag = flag->next)
            opts->cc_flags[opts->cc_flag_count++] = Range(flag, "flags[]", 1, 0x12F, -2);
#endif
    // title + source file boots normally with that SRAM (main-menu Copy, etc.).
    if (opts->title && (opts->resume_suspend || opts->sweep))
        Invalid("title", JsonGet(start, "title"), "cannot be combined with resume_suspend or sweep");
    bool loaded = opts->from_file || opts->resume_suspend || opts->title;
    opts->chapter = Int(start, "chapter_id", 0, 126, loaded ? -1 : -2);
    opts->difficulty = CHOICE(start, "difficulty", difficulty, loaded ? -1 : 1);
    int route = CHOICE(start, "route", HarnessRoutes, -1);
    opts->route = route >= 0 ? route + 1 : -1;
    opts->gold = Int(start, "gold", 0, 999999, loaded ? -1 : 0);
    opts->turn = Int(start, "turn", 1, 65535, opts->resume_suspend ? HARNESS_UNSET : 1);
    opts->animations = Flag(start, "animations", loaded ? -1 : 1);
    opts->language = CHOICE(start, "language", language, -1);

    sPath = "$.display";
    const Json *display = JsonGet(v, "display");
    if (display)
        Object(display, "widescreen width unit_panel threat_indicators map_battle_stats");
    bool wide = Flag(display, "widescreen", false);
    bool panel = Flag(display, "unit_panel", false);
    int width = Int(display, "width", 240, PORT_MAX_SCREEN_WIDTH, wide ? 284 : 240);
    if ((width & 1) || (JsonGet(display, "widescreen") && wide != (width > 240)) || (panel && width < 284))
        Invalid("width", JsonGet(display, "width"), "display settings conflict with renderer width");
    Port_WideSetWidth(width);
    Port_WideSetUnitPanel(panel);
    Port_ThreatSetEnabled(Flag(display, "threat_indicators", false));
    Port_MapBattleSetEnabled(Flag(display, "map_battle_stats", false));

    // Optional host settings staged into settings.ini by tools/port/test_harness.py
    // before launch, then verified after the run with the settings assertion.
    const Json *settings = JsonGet(v, "settings");
    if (settings) {
        sPath = "$.settings";
        if (settings->type != JSON_OBJECT) {
            Invalid("", settings, "expected object");
        } else {
            for (const Json *section = settings->child; section && !Harness_Status(); section = section->next) {
                if (!section->key || !*section->key || section->type != JSON_OBJECT) {
                    Invalid(section->key ? section->key : "", section, "expected section object");
                    break;
                }
                for (const Json *entry = section->child; entry; entry = entry->next) {
                    if (!entry->key || !*entry->key ||
                        (entry->type != JSON_STRING && entry->type != JSON_INTEGER && entry->type != JSON_BOOLEAN)) {
                        Invalid(entry->key ? entry->key : "", entry, "expected scalar setting value");
                        break;
                    }
                }
            }
        }
    }

    sPath = "$.limits";
    const Json *limits = JsonGet(v, "limits");
    if (limits)
        Object(limits, "frames step_frames wall_seconds");
    config->frames = Int(limits, "frames", 1, INT_MAX, 200000);
    config->step_frames = Int(limits, "step_frames", 1, INT_MAX, 12000);
    Int(limits, "wall_seconds", 1, INT_MAX, 180);

    sPath = "$";
    const Json *sweep = Field(v, "sweep", JSON_OBJECT, opts->sweep);
    if (sweep && !opts->sweep)
        Invalid("sweep", sweep, "sweep mode required");
    if (sweep)
        Sweep(config, sweep);
    sPath = "$";
    if (!Harness_Status())
        Steps(config, Field(v, "steps", JSON_ARRAY, false));
    if (!Harness_Status())
        Assertions(config, Field(v, "assertions", JSON_ARRAY, false));
}
