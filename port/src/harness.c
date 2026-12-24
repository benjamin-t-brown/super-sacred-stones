// SPDX-License-Identifier: GPL-3.0-or-later
#include "port.h"
#include "port_assets.h"
#include "port_game.h"
#include "harness_config.h"
#include "../gpu/gpu.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/time.h>
#ifdef _WIN32
#include <direct.h>
#elif defined(__vita__)
#include <psp2/io/stat.h>
#else
#include <sys/stat.h>
#endif

static struct {
    Scenario config;
    Json *json;
    bool active, booted, stop, complete, ready, prep, won, ending, save_owned, scripted;
    bool probing;
    uint16_t probe_keys;
    int status, chapter, phase, route, language, progress, visits[128];
    uint64_t sequence, boundary, transition, action_start, press_end;
    unsigned boundaries;
    uint16_t press_keys;
    Step *action;
    FILE *trace;
    const char *out;
    char save[4096];
    uint8_t *state;
    size_t state_size;
} sRun;

static unsigned long long Frame(void)
{
    return (unsigned long long)Port_FrameCount();
}

static const char *const sLanguages[] = {"en", "de", "fr", "es", "it"};

static bool MakeDirectory(const char *path)
{
#ifdef _WIN32
    return _mkdir(path) == 0 || errno == EEXIST;
#elif defined(__vita__)
    SceIoStat status;
    memset(&status, 0, sizeof(status));
    if (sceIoGetstat(path, &status) >= 0)
        return true;
    return sceIoMkdir(path, 0777) >= 0;
#else
    return mkdir(path, 0755) == 0 || errno == EEXIST;
#endif
}

#ifdef __vita__
// "wx" is not available in Vita newlib, so check first and then create.
static FILE *OpenFresh(const char *path)
{
    FILE *existing = fopen(path, "rb");
    if (existing) {
        fclose(existing);
        errno = EEXIST;
        return NULL;
    }
    return fopen(path, "wb");
}
#else
static FILE *OpenFresh(const char *path)
{
    return fopen(path, "wbx");
}
#endif

#if defined(__vita__) && defined(FE8_VITA_TEST)
// Real-time hardware runs keep the isolated SRAM in memory while frames are
// being timed: writing and re-reading it on the memory card takes 50 ms and
// would show up as a stalled frame. The last copy is written and verified
// when the run ends.
static uint8_t *sDeferredSave;
static size_t sDeferredSaveSize;
static bool sDeferredSavePending;
#endif

static void WriteSaveNow(const uint8_t *data, size_t size);
#if defined(__vita__) && defined(FE8_VITA_TEST)
static bool sRealSavesUsed;
// Successful write completions the paced save scenario must show inside the
// timed frames (tools/port/test_harness.py requires the same minimum).
#define VITA_PERF_MIN_SAVES 5
static void VerifySaveFile(const uint8_t *data, size_t size);
#endif

static bool sTraceFinal; // the record being written is run_end

static void Trace(const char *type)
{
    sTraceFinal = !strcmp(type, "run_end");
#if defined(__vita__) && defined(FE8_VITA_TEST)
    // Frame-time windows end exactly on the trace events that delimit
    // map play, battles and the ending, so no window straddles a boundary.
    if (!strcmp(type, "map_ready") || !strcmp(type, "battle_start") ||
        !strcmp(type, "battle_end") || !strcmp(type, "ending_start")) {
        if (!strcmp(type, "map_ready"))
            Port_HostPerfSaveBaseline();
        Port_HostPerfBoundary(Frame());
    }
    else if (!strcmp(type, "run_end")) {
        if (sRealSavesUsed) {
            // The writes ran on the background writer during the timed
            // frames. Count the ones that completed (reached the card) in
            // that range before flushing, so the flush cannot inflate it,
            // then wait for the newest one and check what is on the card.
            const unsigned completed = Port_HostPerfNoteSaveCompletions();
            if (completed < VITA_PERF_MIN_SAVES && !sRun.status)
                Harness_Fail(5, "only %u real save writes completed during the timed frames, need %u", completed,
                             (unsigned)VITA_PERF_MIN_SAVES);
            if (!Port_VitaWriteFlush() && !sRun.status)
                Harness_Fail(5, "the save writer could not commit the newest write (%s)", sRun.save);
            VerifySaveFile(sDeferredSave, sDeferredSaveSize);
        }
        if (sDeferredSavePending) {
            sDeferredSavePending = false;
            WriteSaveNow(sDeferredSave, sDeferredSaveSize);
        }
        Port_HostPerfWrite();
    }
#endif
    fprintf(sRun.trace, "{\"type\":\"%s\",\"version\":1,\"seq\":%llu,\"frame\":%llu,\"chapter_id\":",
            type, (unsigned long long)++sRun.sequence, Frame());
    if (sRun.chapter < 0)
        fputs("null,\"visit\":null", sRun.trace);
    else
        fprintf(sRun.trace, "%d,\"visit\":%d", sRun.chapter, sRun.visits[sRun.chapter]);
    fputs(",\"route\":", sRun.trace);
    if (sRun.route >= 1 && sRun.route <= 3)
        JsonWriteString(sRun.trace, HarnessRoutes[sRun.route - 1]);
    else
        fputs("null", sRun.trace);
}

// Sweep records that delimit chapters carry the wall clock and the GPU frame
// counters, so tools/port/e2e_campaign.py can report speed and GPU % per chapter.
static void SweepTiming(void)
{
    if (!sRun.config.start.sweep)
        return;
    struct timeval now;
    gettimeofday(&now, NULL);
    const GpuStats *gpu = Gpu_Stats();
    fprintf(sRun.trace, ",\"ms\":%llu,\"gpu_total\":%llu,\"gpu_drawn\":%llu",
            (unsigned long long)now.tv_sec * 1000u + (unsigned long long)(now.tv_usec / 1000),
            (unsigned long long)gpu->frames, (unsigned long long)gpu->gpuFrames);
}

static void RecordEnd(void)
{
    fputs("}\n", sRun.trace);
#if defined(__vita__) && defined(FE8_VITA_TEST)
    // Real-time hardware runs keep the trace in a large stdio buffer until the
    // run ends: flushing a record to the memory card takes 20-45 ms, and each
    // step/boundary record would show up as a stalled frame.
    if (Port_HostScenarioPaced() && !sTraceFinal) {
        if (ferror(sRun.trace) && !sRun.status) {
            sRun.status = 5;
            Port_Log("cannot write scenario trace");
        }
        return;
    }
#endif
    if ((fflush(sRun.trace) || ferror(sRun.trace)) && !sRun.status) {
        sRun.status = 5;
        Port_Log("cannot write scenario trace");
    }
}

// A stable breakpoint for bounded diagnostic replay of logical failures.
__attribute__((noinline)) void Harness_DiagnosticFailure(void)
{
    if (sRun.booted)
        Harness_GameDiagnostic();
}

void Harness_Fail(int status, const char *format, ...)
{
    if (sRun.status)
        return;

    char message[1024];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);

    sRun.status = status;
    Port_Log("harness frame %llu chapter %d: %s", Frame(), sRun.chapter, message);
    if (sRun.trace) {
        Trace("error");
        fprintf(sRun.trace, ",\"status\":%d,\"message\":", status);
        JsonWriteString(sRun.trace, message);
        RecordEnd();
    }
    if (status == 3 || status == 4)
        Harness_DiagnosticFailure();
}

bool Harness_Active(void) { return sRun.active; }
int Harness_FastForward(void) { return sRun.active ? sRun.config.fast_forward : 1; }
bool Harness_UiProbeActive(void) { return sRun.probing && !sRun.status; }
unsigned Harness_BoundaryCount(void) { return sRun.boundaries; }
int Harness_Status(void) { return sRun.status; }
const HarnessStart *Harness_Options(void) { return sRun.active ? &sRun.config.start : NULL; }

static FILE *OpenOutput(const char *name, const char *suffix)
{
    char path[4096];
    int n = snprintf(path, sizeof(path), "%s/%s%s", sRun.out, name, suffix);
    return n >= 0 && (size_t)n < sizeof(path) ? OpenFresh(path) : NULL;
}

int Harness_Open(const char *exe, const char *scenario, const char *out, const char *save)
{
    sRun.active = true;
    sRun.chapter = sRun.phase = -1;
    sRun.out = out;
    sRun.json = JsonLoad(scenario);
    if (sRun.json)
        Harness_Parse(&sRun.config, sRun.json, scenario);
    if (sRun.status)
        return sRun.status;

    const char *name = "run.sav";
    if (save) {
        size_t prefix = strlen(out);
        name = !strncmp(save, out, prefix) ? save + prefix : "";
        if (*name == '/' || *name == '\\')
            ++name;
        else
            name = "";
        if (!*name || strpbrk(name, "/\\:") || !strcmp(name, ".") || !strcmp(name, "..")) {
            Harness_Fail(2, "--save must name a file directly inside --out");
            return sRun.status;
        }
    }
    int n = snprintf(sRun.save, sizeof(sRun.save), "%s/%s", out, name);
    if (n < 0 || (size_t)n >= sizeof(sRun.save)) {
        Harness_Fail(2, "save path is too long");
        return sRun.status;
    }

    if (!MakeDirectory(out)) {
        Harness_Fail(5, "cannot create run directory %s", out);
        return sRun.status;
    }
    FILE *existing = fopen(sRun.save, "rb");
    if (existing) {
        fclose(existing);
        Harness_Fail(2, "save destination already exists: %s", sRun.save);
        return sRun.status;
    }
    sRun.trace = OpenOutput("trace", ".jsonl");
#if defined(__vita__) && defined(FE8_VITA_TEST)
    if (sRun.trace && Port_HostScenarioPaced())
        setvbuf(sRun.trace, NULL, _IOFBF, 256 * 1024);
#endif
    if (!sRun.trace) {
        Harness_Fail(5, "cannot create a fresh trace.jsonl in %s", out);
        return sRun.status;
    }
    Trace("run_start");
    fprintf(sRun.trace, ",\"seed\":%d,\"mode\":\"%s\"", sRun.config.start.seed,
            sRun.config.start.sweep ? "sweep" : "scenario");
    fputs(",\"exe\":", sRun.trace);
    JsonWriteString(sRun.trace, exe);
    fputs(",\"scenario\":", sRun.trace);
    JsonWriteString(sRun.trace, scenario);
    RecordEnd();
    return sRun.status;
}

void Harness_RomAccepted(void)
{
    Trace("rom_accepted");
    fprintf(sRun.trace, ",\"sha1\":\"%s\",\"region\":\"%s\"",
            Port_RomExpectedSha1(), Port_RomRegionName());
    RecordEnd();
    Harness_GameValidate(&sRun.config.start);
    for (int i = 0; i < sRun.config.chapter_count && !sRun.status; ++i) {
        HarnessStart check = {.chapter = sRun.config.chapters[i], .route = -1, .language = -1};
        Harness_GameValidate(&check);
    }
}

void Harness_LoadSave(uint8_t *data, size_t size)
{
    if (sRun.status)
        return;
    if (sRun.config.start.from_file) {
        FILE *input = fopen(sRun.config.fixture, "rb");
        if (!input) {
            Harness_Fail(5, "cannot read source SRAM %s", sRun.config.fixture);
            return;
        }
        bool exact = fread(data, 1, size, input) == size && fgetc(input) == EOF && !ferror(input);
        fclose(input);
        if (!exact) {
            Harness_Fail(2, "$.save.path must contain exactly %zu bytes", size);
            return;
        }
    }
    Harness_WriteSave(data, size);
    sRun.booted = !sRun.status;
}


void Harness_WriteSave(const uint8_t *data, size_t size)
{
#if defined(__vita__) && defined(FE8_VITA_TEST)
    if (Port_HostScenarioPaced() && !sRun.status) {
        if (Port_HostScenarioRealSaves() && sRun.save_owned) {
            // Real writes during timed frames: queue them for the background
            // writer; the copy only serves the check at run_end.
            if (sDeferredSaveSize != size) {
                free(sDeferredSave);
                sDeferredSave = malloc(size);
                sDeferredSaveSize = sDeferredSave ? size : 0;
            }
            if (sDeferredSave) {
                memcpy(sDeferredSave, data, size);
                sRealSavesUsed = true;
                Port_VitaWriteFileAsync(sRun.save, data, size);
                return;
            }
        }
        if (Port_HostScenarioRealSaves()) {
            // The first write creates the isolated file before frames are timed.
            WriteSaveNow(data, size);
            return;
        }
        if (sDeferredSaveSize != size) {
            free(sDeferredSave);
            sDeferredSave = malloc(size);
            sDeferredSaveSize = sDeferredSave ? size : 0;
        }
        if (sDeferredSave) {
            memcpy(sDeferredSave, data, size);
            sDeferredSavePending = true;
            return;
        }
    }
#endif
    WriteSaveNow(data, size);
}

#if defined(__vita__) && defined(FE8_VITA_TEST)
static void VerifySaveFile(const uint8_t *data, size_t size)
{
    FILE *file = fopen(sRun.save, "rb");
    bool ok = file != NULL && data != NULL;
    if (file) {
        uint8_t chunk[4096];
        for (size_t offset = 0; ok && offset < size; offset += sizeof(chunk)) {
            size_t length = size - offset < sizeof(chunk) ? size - offset : sizeof(chunk);
            ok = fread(chunk, 1, length, file) == length && !memcmp(chunk, data + offset, length);
        }
        ok = ok && fgetc(file) == EOF && !ferror(file);
        fclose(file);
    }
    if (!ok && !sRun.status)
        Harness_Fail(5, "the newest real save write is not what is on the card (%s)", sRun.save);
}
#endif

static void WriteSaveNow(const uint8_t *data, size_t size)
{
    if (sRun.status)
        return;
    FILE *file = sRun.save_owned ? fopen(sRun.save, "wb") : OpenFresh(sRun.save);
    if (!file) {
        Harness_Fail(errno == EEXIST ? 2 : 5, "cannot write isolated SRAM %s", sRun.save);
        return;
    }
    sRun.save_owned = true;
    bool ok = fwrite(data, 1, size, file) == size;
    ok = fclose(file) == 0 && ok;
    if (ok) {
        file = fopen(sRun.save, "rb");
        ok = file != NULL;
        if (file) {
            uint8_t chunk[4096];
            for (size_t offset = 0; ok && offset < size; offset += sizeof(chunk)) {
                size_t length = size - offset < sizeof(chunk) ? size - offset : sizeof(chunk);
                ok = fread(chunk, 1, length, file) == length && !memcmp(chunk, data + offset, length);
            }
            ok = ok && fgetc(file) == EOF && !ferror(file);
            fclose(file);
        }
    }
    if (!ok)
        Harness_Fail(5, "could not verify isolated SRAM %s", sRun.save);
}

static void StepRecord(const Step *step, const char *result)
{
    Trace("step");
    fputs(",\"id\":", sRun.trace);
    JsonWriteString(sRun.trace, step->id);
    fprintf(sRun.trace, ",\"op\":\"%s\",\"result\":\"%s\"", HarnessOperations[step->op], result);
    RecordEnd();
}

static void Finished(Step *step)
{
    step->state = FINISHED;
    StepRecord(step, "ok");
}

enum { KEY_START = 1 << 3 };

static bool Due(Checkpoint at)
{
    if (Port_FrameCount() > (unsigned)sRun.config.frames)
        return false;
    return at.frame >= 0 ? (uint64_t)at.frame == Port_FrameCount() :
           (at.prep ? sRun.prep : sRun.ready) && sRun.chapter == at.chapter &&
               sRun.visits[sRun.chapter] == at.visit;
}

static void Observe(Observation *obs)
{
    HarnessUnit unit;
    int matches = Harness_GameUnit(&obs->select, &unit);
    obs->seen = true;
    Trace("unit");
    fputs(",\"id\":", sRun.trace);
    JsonWriteString(sRun.trace, obs->id);
    fprintf(sRun.trace, ",\"matches\":%d", matches);
    if (matches == 1) {
        fprintf(sRun.trace, ",\"unit\":{\"unitId\":%d,\"charId\":%d,\"classId\":%d,\"faction\":\"%s\","
                "\"level\":%d,\"exp\":", unit.unit, unit.character, unit.class_id,
                HarnessFactions[unit.faction / 64], unit.level);
        if (unit.exp == 255)
            fputs("\"disabled\"", sRun.trace);
        else
            fprintf(sRun.trace, "%d", unit.exp);
#ifdef FE8_GAME_CERULEAN
        fprintf(sRun.trace, ",\"acted\":%s,\"status\":%d,\"statusDuration\":%d", unit.acted ? "true" : "false",
                unit.status, unit.status_duration);
#endif
        fprintf(sRun.trace, ",\"x\":%d,\"y\":%d,\"deployment\":\"%s\",\"stats\":{",
                unit.x, unit.y, unit.reserve ? "reserve" : "map");
        for (int i = 0; i < HARNESS_STAT_COUNT; ++i)
            fprintf(sRun.trace, "%s\"%s\":%d", i ? "," : "", HarnessStats[i], unit.stats[i]);
        fputs("},\"ranks\":{", sRun.trace);
        for (int i = 0; i < HARNESS_RANK_COUNT; ++i)
            fprintf(sRun.trace, "%s\"%s\":%d", i ? "," : "", HarnessRanks[i], unit.ranks[i]);
        fputs("},\"items\":[", sRun.trace);
        for (int i = 0; i < HARNESS_ITEM_COUNT && unit.items[i].id; ++i)
            fprintf(sRun.trace, "%s{\"itemId\":%d,\"uses\":%d}", i ? "," : "", unit.items[i].id, unit.items[i].uses);
        fputs("]}", sRun.trace);
    }
    RecordEnd();
}

static void Win(bool recruit, bool turn_one)
{
    if (sRun.won) {
        Harness_Fail(3, "victory already requested for this chapter visit");
        return;
    }
    if (!Harness_GameWin(recruit, turn_one))
        return;
    sRun.won = true;
    sRun.transition = Port_FrameCount();
    Trace("victory");
    fprintf(sRun.trace, ",\"turn\":%d", Harness_GameTurnNumber());
    RecordEnd();
}

static void Dispatch(Step *step)
{
    step->state = RUNNING;
    StepRecord(step, "start");
    switch (step->op) {
#ifdef FE8_GAME_CERULEAN
    case CC_HOVER: {
        int unit = Harness_HoverUnit(step->event.faction);
        if (!unit) {
            Harness_Fail(3, "step \"%s\" found no visible unit of the selected faction", step->id);
            break;
        }
        Trace("cc_hover");
        fprintf(sRun.trace, ",\"unit_id\":%d,\"faction\":%d", unit, step->event.faction);
        RecordEnd();
        break;
    }
    case CC_CHECK_STAT_SCREEN:
        if (!Harness_CcStatScreenOpen())
            Harness_Fail(3, "step \"%s\" expected an open stat screen", step->id);
        break;
#endif
    case EDIT:
        Harness_GameEdit(step->units, step->count);
        break;
    case MAP_EVENT:
        if (!Harness_GameMapEvent(&step->event))
            Harness_Fail(3, "step \"%s\" could not dispatch the selected map event", step->id);
        sRun.action = step;
        sRun.action_start = Port_FrameCount();
        return;
    case PRESS:
        sRun.press_keys = step->keys;
        sRun.press_end = Port_FrameCount() + step->frames;
        return;
    case TAP:
        Port_HostInjectTap(step->x, step->y, step->touch, step->pad);
        sRun.press_keys = 0;
        sRun.press_end = Port_FrameCount() + step->frames;
        return;
    case WIN:
        Win(step->recruit, false);
        break;
    case SUSPEND:
        if (!Harness_GameSuspend())
            Harness_Fail(3, "step \"%s\" could not write the suspend save", step->id);
        break;
    case DUMP:
    case DUMP_SCREEN:
        return;
    case STOP:
        sRun.stop = true;
        break;
    case SAVE_STATE:
        // Keep one same-run checkpoint. Harness timing and steps continue
        // forward when the game's serialized state is restored.
        if (!sRun.state) {
            sRun.state_size = Port_StateSize();
            sRun.state = malloc(sRun.state_size);
        }
        if (sRun.state)
            Port_StateSave(sRun.state);
        else
            Harness_Fail(5, "cannot allocate scenario save state");
        break;
    case LOAD_STATE:
        if (!sRun.state) {
            Harness_Fail(3, "step \"%s\" requires an earlier save_state", step->id);
        } else {
            const PortStateResult result = Port_StateLoad(sRun.state, sRun.state_size);
            if (result != PORT_STATE_OK)
                Harness_Fail(3, "step \"%s\" failed to restore state: %s", step->id, Port_StateResultText(result));
        }
        break;
    }
    if (!sRun.status)
        Finished(step);
}

static bool Busy(void)
{
    return sRun.probing || sRun.action || (sRun.press_end && Port_FrameCount() <= sRun.press_end);
}

bool Harness_CapturePending(void)
{
    for (int i = 0; i < sRun.config.step_count; ++i) {
        const Step *step = &sRun.config.steps[i];
        if ((step->op == DUMP || step->op == DUMP_SCREEN) && step->state == RUNNING)
            return true;
    }
    return false;
}

bool Harness_RawCapturePending(void)
{
    for (int i = 0; i < sRun.config.step_count; ++i)
        if (sRun.config.steps[i].op == DUMP && sRun.config.steps[i].state == RUNNING)
            return true;
    return false;
}

bool Harness_ScreenCapturePending(void)
{
    for (int i = 0; i < sRun.config.step_count; ++i)
        if (sRun.config.steps[i].op == DUMP_SCREEN && sRun.config.steps[i].state == RUNNING)
            return true;
    return false;
}

static void FinishAction(void)
{
    Step *action = sRun.action;
    if (!action)
        return;
    if (Harness_GameMapEventDone()) {
        for (const Json *pid = action->joins ? action->joins->child : NULL; pid; pid = pid->next) {
            HarnessSelector select = {-1, pid->integer, 0, -1, -1};
            if (Harness_GameUnit(&select, NULL) != 1) {
                Harness_Fail(3, "step \"%s\" expected living blue PID %d", action->id, pid->integer);
                break;
            }
        }
        if (!sRun.status)
            Finished(action);
        sRun.action = NULL;
    } else if (Port_FrameCount() - sRun.action_start >= (unsigned)sRun.config.step_frames) {
        Harness_Fail(4, "step \"%s\" exceeded its frame deadline", action->id);
    }
}

static void UiProbe(void)
{
    HarnessUiProbe result;
    sRun.probe_keys = 0;
    if (!Harness_GameUiProbe(&sRun.probe_keys, &result) || sRun.status)
        return;
    sRun.probing = false;
    sRun.transition = Port_FrameCount();
    Trace("ui_probe");
    fprintf(sRun.trace, ",\"unit_id\":%d,\"charId\":%d,\"enemy_id\":%d,\"items_checked\":%d,"
            "\"skills_checked\":%d,\"frames\":%d", result.unit, result.character, result.enemy,
            result.items_checked, result.skills_checked, result.frames);
    fputs(",\"items\":[", sRun.trace);
    for (int i = 0; i < HARNESS_ITEM_COUNT && result.items[i]; ++i)
        fprintf(sRun.trace, "%s%d", i ? "," : "", result.items[i]);
    fputc(']', sRun.trace);
    RecordEnd();
}

static void Ready(void)
{
    Scenario *config = &sRun.config;
    sRun.ready = true;
    ++sRun.boundaries;
    sRun.transition = Port_FrameCount();
    if (!sRun.progress && config->start.turn != HARNESS_UNSET)
        Harness_GameTurn(config->start.turn);
#ifdef FE8_GAME_CERULEAN
    for (int i = 0; !sRun.progress && i < config->start.cc_flag_count; ++i)
        Harness_GameSetFlag(config->start.cc_flags[i]);
#endif
    int x, y;
    Harness_GameCursor(&x, &y);
    Trace("map_ready");
    fprintf(sRun.trace, ",\"turn\":%d,\"cursor_x\":%d,\"cursor_y\":%d",
            Harness_GameTurnNumber(), x, y);
    RecordEnd();
    if (config->start.sweep) {
        Harness_GameVerifyRecruits();
        int expected = sRun.progress < config->chapter_count ? config->chapters[sRun.progress] : -1;
        if (sRun.chapter != expected)
            Harness_Fail(3, "sweep expected chapter %d at position %d, reached %d",
                         expected, sRun.progress, sRun.chapter);
        if (config->probe_ui && !sRun.status) {
            sRun.probing = true;
            Harness_GameUiProbeBegin();
        }
    }
    ++sRun.progress;
}

void Harness_Boundary(void)
{
    if (sRun.status || sRun.complete) {
        Port_ExitToMain();
    }
    Scenario *config = &sRun.config;
    uint64_t frame = Port_FrameCount();
    sRun.boundary = frame;
    bool idle = Harness_GameIdle();
    int phase = Harness_GamePhase();
    int route = Harness_GameRoute();
    if (sRun.chapter >= 0 && phase != sRun.phase) {
        sRun.phase = phase;
        Trace("phase");
        fprintf(sRun.trace, ",\"faction\":%d,\"turn\":%d", phase, Harness_GameTurnNumber());
        RecordEnd();
    }
    if (route != sRun.route && route >= 1 && route <= 3) {
        sRun.route = route;
        Trace("route");
        RecordEnd();
    }
    if (!sRun.ready && sRun.chapter >= 0 && idle && !sRun.ending)
        Ready();
    if (sRun.probing && !sRun.status)
        UiProbe();

    // Input is polled during presentation and consumed by the following update.
    if (sRun.press_end && frame > sRun.press_end) {
        for (int i = 0; i < config->step_count; ++i)
            if ((config->steps[i].op == PRESS || config->steps[i].op == TAP) && config->steps[i].state == RUNNING)
                Finished(&config->steps[i]);
        sRun.press_end = 0;
    }
    FinishAction();
    if (!sRun.prep && sRun.chapter >= 0 && Harness_GamePrepReady())
        sRun.prep = true;
    idle = !sRun.probing && Harness_GameIdle();
    bool milestone_blocked = false;
    for (int i = 0; i < config->step_count && !sRun.status; ++i) {
        Step *step = &config->steps[i];
        if (step->state != PENDING || !Due(step->at))
            continue;
        bool needs_idle = step->op == EDIT || step->op == MAP_EVENT || step->op == WIN ||
                          step->op == SUSPEND;
#ifdef FE8_GAME_CERULEAN
        needs_idle = needs_idle || step->op == CC_HOVER;
#endif
        if (step->at.frame < 0 && milestone_blocked)
            continue;
        // Edits may also run on the preparations screen ("prep_ready").
        bool prep_edit = step->op == EDIT && step->at.prep && Harness_GamePrepReady();
        if (Busy() || (needs_idle && !idle && !prep_edit)) {
            if (step->at.frame >= 0)
                Harness_Fail(3, "step \"%s\" has an unsafe or conflicting exact-frame checkpoint", step->id);
            else
                milestone_blocked = true;
            continue;
        }
        Dispatch(step);
        if (step->op == WIN || step->op == MAP_EVENT
#ifdef FE8_GAME_CERULEAN
            || step->op == CC_HOVER
#endif
        )
            idle = false;
    }
    for (int i = 0; i < config->observation_count && !sRun.status; ++i) {
        Observation *obs = &config->observations[i];
        if (obs->seen || !Due(obs->at))
            continue;
        // The map-ready checkpoint can include input that opens movement
        // selection. Read-only observations are safe after those steps drain.
        if (!Busy() && (obs->at.frame >= 0 ? idle || sRun.won : !milestone_blocked))
            Observe(obs);
        else if (obs->at.frame >= 0)
            Harness_Fail(3, "unit assertion \"%s\" has an unsafe exact-frame checkpoint", obs->id);
    }

    if (config->start.sweep && idle && sRun.ready && !sRun.won && !Busy() && !milestone_blocked &&
        !Harness_CapturePending() && !sRun.status)
        Win(config->recruit, true);
    if (!config->start.title && (!sRun.ready || sRun.won) && frame - sRun.transition >= (unsigned)config->step_frames)
        Harness_Fail(4, "chapter transition exceeded its frame deadline");
    if (milestone_blocked && frame - sRun.transition >= (unsigned)config->step_frames)
        Harness_Fail(4, "map-ready step could not run before its frame deadline");

    if (frame >= (unsigned)config->frames) {
        if (config->start.sweep)
            Harness_Fail(4, "sweep reached its frame limit");
        sRun.stop = true;
    }
    // In a focused scenario, the ending can be the scene being sampled.
    // Victory has already completed when that scene starts.
    const bool endingScene = sRun.ending && !config->start.sweep;
    if ((sRun.stop && !Harness_CapturePending() && !Busy() && !Harness_GameVictoryQueued() &&
         (!sRun.won || endingScene || !Harness_GameEventActive())) || sRun.status)
        Port_ExitToMain();
}

// Writes pixels as <name><suffix> (a binary PPM). The size comes from the
// caller: dump_screen passes the renderer's output size (960 wide on Vita, any
// size for a resized desktop window), so the row is sized from the capture.
static bool WritePpm(const char *name, const char *suffix, const uint32_t *pixels, int width, int height)
{
    enum { MAX_CAPTURE_SIDE = 8192 };
    if (width <= 0 || height <= 0 || width > MAX_CAPTURE_SIDE || height > MAX_CAPTURE_SIDE) {
        Harness_Fail(5, "capture %s has invalid size %dx%d", name, width, height);
        return false;
    }
    FILE *file = OpenOutput(name, suffix);
    if (!file) {
        Harness_Fail(5, "cannot create capture %s%s", name, suffix);
        return false;
    }
    uint8_t *row = malloc((size_t)width * 3);
    bool ok = row && fprintf(file, "P6\n%d %d\n255\n", width, height) > 0;
    for (int y = 0; ok && y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            uint32_t pixel = pixels[y * width + x];
            row[x * 3] = pixel;
            row[x * 3 + 1] = pixel >> 8;
            row[x * 3 + 2] = pixel >> 16;
        }
        ok = fwrite(row, 3, width, file) == (size_t)width;
    }
    free(row);
    ok = fclose(file) == 0 && ok;
    if (!ok)
        Harness_Fail(5, "failed writing capture %s%s", name, suffix);
    return ok;
}

static void Capture(Step *step, const uint32_t *pixels, int width, int height)
{
    if (!WritePpm(step->name, ".ppm", pixels, width, height))
        return;
    Trace("ppm");
    fprintf(sRun.trace, ",\"name\":\"%s\",\"width\":%d,\"height\":%d", step->name, width, height);
    RecordEnd();
    Finished(step);
}

void Harness_WriteImage(const char *name, const uint32_t *pixels, int width, int height)
{
    if (sRun.active)
        WritePpm(name, ".ppm", pixels, width, height);
}

bool Harness_Present(const uint32_t *pixels, const uint32_t *screen_frame, int width, int height)
{
    if (sRun.status || sRun.complete)
        return false;
    if (Frame() % 600 == 0) {
        Trace("heartbeat");
        fprintf(sRun.trace, ",\"last_boundary\":%llu,\"phase\":%d,\"turn\":%d",
                (unsigned long long)sRun.boundary, sRun.phase, Harness_GameTurnNumber());
        RecordEnd();
    }
    for (int i = 0; i < sRun.config.step_count; ++i) {
        Step *step = &sRun.config.steps[i];
        if (step->op == DUMP && step->state == RUNNING)
            Capture(step, pixels, width, height);
        // Capture the game picture before scaling, with its display overlays.
        // Headless has just the software frame.
        if (step->op == DUMP_SCREEN && step->state == RUNNING)
            WritePpm(step->name, ".frame.ppm", screen_frame ? screen_frame : pixels, width, height);
    }
    if (Frame() > (unsigned)sRun.config.frames)
        Harness_Fail(4, "frame limit reached inside engine update");
    return !sRun.status;
}

void Harness_GpuCheckpoint(bool gpu, const char *reason, bool software_reference)
{
    if (!sRun.trace || sRun.status || sRun.complete)
        return;
    Trace("gpu_frame");
    fprintf(sRun.trace, ",\"gpu\":%s,\"reason\":\"%s\",\"software_reference\":%s",
            gpu ? "true" : "false", reason, software_reference ? "true" : "false");
    RecordEnd();
}

void Harness_CaptureScreen(const uint32_t *pixels, int width, int height)
{
    if (sRun.status || sRun.complete)
        return;
    for (int i = 0; i < sRun.config.step_count; ++i) {
        Step *step = &sRun.config.steps[i];
        if (step->op == DUMP_SCREEN && step->state == RUNNING)
            Capture(step, pixels, width, height);
    }
}

// Whether this chapter has "prep_ready" steps still to run: the preparations
// screen is then left to them instead of pressing Start.
static bool PrepPending(void)
{
    for (int i = 0; i < sRun.config.step_count; ++i) {
        const Step *step = &sRun.config.steps[i];
        if (step->at.prep && step->at.chapter == sRun.chapter && step->state != FINISHED)
            return true;
    }
    return false;
}

bool Harness_AutoAdvance(void)
{
    return sRun.active && !sRun.config.manual && !sRun.config.start.title && !sRun.scripted && !sRun.probing &&
           !sRun.status;
}

uint16_t Harness_AutoKeys(uint16_t keys)
{
    return (Frame() & 1) ? keys : 0;
}

uint16_t Harness_Keys(void)
{
    if (sRun.probing)
        return sRun.status ? 0 : sRun.probe_keys;
    sRun.scripted = sRun.press_end > Port_FrameCount();
    if (sRun.scripted)
        return sRun.press_keys;
    if (!Harness_AutoAdvance())
        return 0;
#ifdef FE8_GAME_CERULEAN
    /* skip_opening: Start-skip the opening events until the map is ready,
     * still answering choices and prompts that Start cannot skip. */
    if (sRun.config.start.cc_skip_opening && !sRun.ready && Harness_GameEventActive() && (Frame() & 3) == 1)
        return 0x0008; /* GBA Start */
#endif
    uint16_t keys = Harness_GamePromptKeys();
    if (keys == KEY_START && PrepPending())
        keys = 0; // only the preparations prompt presses Start
    return Harness_AutoKeys(keys);
}

void Harness_ChapterStarted(int chapter, int route, int kind)
{
    if (!sRun.active || sRun.ending || sRun.status)
        return;
    if (chapter < 0 || chapter >= (int)(sizeof(sRun.visits) / sizeof(*sRun.visits))) {
        Harness_Fail(3, "unexpected map ID %d", chapter);
        return;
    }
    Scenario *config = &sRun.config;
    if (config->start.sweep && sRun.progress == config->chapter_count && sRun.won) {
        int last = config->chapters[config->chapter_count - 1];
        if (last == 0x16 || last == 0x23 || last == chapter) {
            Harness_Fail(3, "unexpected chapter %d after final expected chapter %d", chapter, last);
            return;
        }
        Trace("sweep_end");
        fprintf(sRun.trace, ",\"next_chapter\":%d,\"chapters\":%d", chapter, sRun.progress);
        RecordEnd();
        sRun.complete = true;
        return;
    }
    if (config->start.sweep && sRun.chapter >= 0 && !sRun.won) {
        Harness_Fail(3, "sweep left chapter %d before turn-one victory", sRun.chapter);
        return;
    }
    sRun.chapter = chapter;
    sRun.route = route;
    sRun.ready = sRun.won = sRun.prep = false;
    sRun.phase = -1;
    sRun.transition = Port_FrameCount();
    ++sRun.visits[chapter];
    ++sRun.boundaries;
    Trace("chapter_entry");
    fprintf(sRun.trace, ",\"map_kind\":%d", kind);
    SweepTiming();
    RecordEnd();
}

void Harness_InterludeStarted(int chapter)
{
    if (!sRun.status) {
        sRun.transition = Port_FrameCount();
        Trace("interlude");
        fprintf(sRun.trace, ",\"map_id\":%d", chapter);
        RecordEnd();
    }
}

void Harness_EndingStarted(void)
{
    if (!sRun.active || sRun.status)
        return;
    sRun.ending = true;
    ++sRun.boundaries;
    sRun.transition = Port_FrameCount();
    Trace("ending_start");
    RecordEnd();
}

void Harness_EndingFinished(void)
{
    if (!sRun.active || sRun.status)
        return;
    if (sRun.config.start.sweep && (!sRun.ending || sRun.progress != sRun.config.chapter_count ||
                                   sRun.route != sRun.config.start.sweep_route)) {
        Harness_Fail(3, "campaign ended after %d of %d expected maps on route %d",
                     sRun.progress, sRun.config.chapter_count, sRun.route);
        return;
    }
    Trace("campaign_end");
    RecordEnd();
    sRun.complete = true;
}

void Harness_UnitMoved(int character, int before, int after)
{
    Trace("unit_transfer");
    fprintf(sRun.trace, ",\"charId\":%d,\"old_unitId\":%d,\"new_unitId\":%d", character, before, after);
    RecordEnd();
}

void Harness_Recruitment(int character, const char *result, const char *reason)
{
    Trace("recruitment");
    fprintf(sRun.trace, ",\"charId\":%d,\"result\":\"%s\",\"reason\":", character, result);
    JsonWriteString(sRun.trace, reason);
    RecordEnd();
}

void Harness_EventStarted(unsigned address, int execution)
{
    if (!sRun.active || !sRun.trace)
        return;
    Trace("event_start");
    fprintf(sRun.trace, ",\"event\":%u,\"execution\":%d", address, execution);
    RecordEnd();
}

void Harness_EventEnded(unsigned address)
{
    if (!sRun.active || !sRun.trace)
        return;
    Trace("event_end");
    fprintf(sRun.trace, ",\"event\":%u", address);
    RecordEnd();
}

void Harness_BattleStarted(int actor, int target, int hits, int actor_hp, int target_hp)
{
    if (!sRun.active || !sRun.trace)
        return;
    Trace("battle_start");
    fprintf(sRun.trace, ",\"actor\":%d,\"target\":%d,\"hits\":%d,\"actor_hp\":%d,\"target_hp\":%d",
            actor, target, hits, actor_hp, target_hp);
    RecordEnd();
}

void Harness_BattleEnded(int actor, int target, int actor_hp, int target_hp)
{
    if (!sRun.active || !sRun.trace)
        return;
    Trace("battle_end");
    fprintf(sRun.trace, ",\"actor\":%d,\"target\":%d,\"actor_hp\":%d,\"target_hp\":%d",
            actor, target, actor_hp, target_hp);
    RecordEnd();
}

#ifdef FE8_GAME_CERULEAN
static void TraceForecastStats(const char *name, const HarnessForecast *side, int defense)
{
    int damage = side->attack - defense;
    fprintf(sRun.trace, ",\"%s\":{\"attack\":%d,\"defense\":%d,\"damage\":%d,"
            "\"hit\":%d,\"crit\":%d,\"speed\":%d}", name, side->attack, side->defense,
            damage > 0 ? damage : 0, side->hit, side->crit, side->speed);
}

void Harness_BattleForecast(int actor, int target, int weapon,
                            const HarnessForecast *attacker, const HarnessForecast *defender)
{
    if (!sRun.active || !sRun.trace)
        return;
    Trace("battle_forecast");
    fprintf(sRun.trace, ",\"actor\":%d,\"target\":%d,\"weapon\":%d", actor, target, weapon);
    TraceForecastStats("attacker", attacker, defender->defense);
    TraceForecastStats("defender", defender, attacker->defense);
    RecordEnd();
}

void Harness_BattleAnimationEnded(int actor, int target, int weapon, int initial_hp, int displayed_hp)
{
    if (!sRun.active || !sRun.trace)
        return;
    Trace("battle_animation_end");
    fprintf(sRun.trace, ",\"actor\":%d,\"target\":%d,\"weapon\":%d,\"initial_hp\":%d,\"displayed_hp\":%d",
            actor, target, weapon, initial_hp, displayed_hp);
    RecordEnd();
}
#endif

void Harness_Language(int language)
{
    if (language < 0 || language >= (int)(sizeof(sLanguages) / sizeof(*sLanguages))) {
        Harness_Fail(3, "invalid game language %d", language);
        return;
    }
    sRun.language = language;
    Trace("language");
    fprintf(sRun.trace, ",\"language\":\"%s\"", sLanguages[language]);
    RecordEnd();
}

size_t Harness_PopupAppend(char *line, size_t capacity, size_t length, const char *text)
{
    for (const unsigned char *character = (const unsigned char *)text;
         *character && length + 2 < capacity; ++character) {
        unsigned c = *character;
        if (c >= 0xc0) {
            line[length++] = 0xc0 | (c >> 6);
            line[length++] = 0x80 | (c & 63);
        } else if (c > ' ' && c < 0x7f) {
            if (c == '.' && length && line[length - 1] == ' ')
                --length;
            line[length++] = c;
        } else if (length && line[length - 1] != ' ') {
            line[length++] = ' ';
        }
    }
    line[length] = 0;
    return length;
}

void Harness_Popup(const char *line, const int *messages, size_t count)
{
    if (!sRun.active || !sRun.trace)
        return;
    Trace("popup");
    fprintf(sRun.trace, ",\"language\":\"%s\",\"text\":", sLanguages[sRun.language]);
    JsonWriteString(sRun.trace, line);
    fputs(",\"msg_ids\":[", sRun.trace);
    for (size_t i = 0; i < count; ++i)
        fprintf(sRun.trace, "%s%d", i ? "," : "", messages[i]);
    fputc(']', sRun.trace);
    RecordEnd();
}

void Harness_MapTrigger(int kind, int ordinal, int flag, int actor, int target)
{
    Trace("map_trigger");
    fprintf(sRun.trace, ",\"kind\":%d,\"ordinal\":%d,\"flag\":%d,\"actor\":%d,\"target\":%d",
            kind, ordinal, flag, actor, target);
    RecordEnd();
}

void Harness_Close(void)
{
    if (!sRun.active)
        return;
    Scenario *config = &sRun.config;
    if (sRun.trace) {
        if (!sRun.status && !sRun.booted)
            Harness_Fail(5, "game did not boot with an accepted ROM and isolated SRAM");
        if (!sRun.status && config->start.sweep && !sRun.complete)
            Harness_Fail(4, "sweep ended before the expected chapter sequence completed");
        for (int i = 0; i < config->step_count && !sRun.status; ++i)
            if (config->steps[i].state != FINISHED)
                Harness_Fail(3, "step \"%s\" did not complete", config->steps[i].id);
        for (int i = 0; i < config->observation_count && !sRun.status; ++i)
            if (!config->observations[i].seen)
                Harness_Fail(3, "unit observation \"%s\" was not reached", config->observations[i].id);

        const GpuStats *gpu = Gpu_Stats();
        if (Gpu_SnapshotEnabled() || gpu->frames) {
            // GPU renderer: how many frames it drew itself (the rest fell back
            // to the software picture), bands per frame and the oracle's work.
            Trace("gpu");
            fprintf(sRun.trace,
                    ",\"frames\":%llu,\"gpu_frames\":%llu,\"fallback_frames\":%llu,\"gpu_percent\":%.2f,"
                    "\"bands\":%llu,\"max_bands\":%d,\"multi_band_frames\":%llu,"
                    "\"oracle_frames\":%llu,\"oracle_fallback_frames\":%llu,\"oracle_mismatches\":%llu,"
                    "\"bg_layer_checks\":%llu,\"bg_layer_hits\":%llu,\"bg_cells\":%llu,"
                    "\"bg_cells_converted\":%llu,\"bg_uploads\":%llu,\"bg2_scroll_batched_frames\":%llu",
                    (unsigned long long)gpu->frames, (unsigned long long)gpu->gpuFrames,
                    (unsigned long long)gpu->fallbackFrames, gpu->frames ? 100.0 * (double)gpu->gpuFrames / (double)gpu->frames : 0.0,
                    (unsigned long long)gpu->bands, gpu->maxBands, (unsigned long long)gpu->multiBandFrames,
                    (unsigned long long)gpu->oracleFrames, (unsigned long long)gpu->oracleFallbackFrames,
                    (unsigned long long)gpu->oracleMismatches, (unsigned long long)gpu->bgLayerChecks,
                    (unsigned long long)gpu->bgLayerHits, (unsigned long long)gpu->bgCells,
                    (unsigned long long)gpu->bgCellsConverted, (unsigned long long)gpu->bgUploads,
                    (unsigned long long)gpu->bg2ScrollBatchedFrames);
            fputs(",\"fallback_reasons\":{", sRun.trace);
            for (int r = 1, first = 1; r < GPU_FB_COUNT; r++) {
                if (!gpu->fallbackReason[r])
                    continue;
                fprintf(sRun.trace, "%s\"%s\":%llu", first ? "" : ",", Gpu_FallbackName(r),
                        (unsigned long long)gpu->fallbackReason[r]);
                first = 0;
            }
            fputc('}', sRun.trace);
            RecordEnd();
        }
        Trace("run_end");
        fprintf(sRun.trace, ",\"status\":%d,\"chapters\":%d", sRun.status, sRun.progress);
        SweepTiming();
        RecordEnd();
        if (fclose(sRun.trace) && !sRun.status)
            sRun.status = 5;
        sRun.trace = NULL;
    }
    if (config->steps)
        for (int i = 0; i < config->step_count; ++i)
            free(config->steps[i].units);
    free(config->steps);
    free(config->observations);
    free(sRun.state);
    JsonFree(sRun.json);
}
