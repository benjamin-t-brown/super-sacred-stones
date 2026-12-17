// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — SDL3 frontend (desktop and Android).
//
// Video: the 240x160 frame (wider with the widescreen option) is uploaded to
// a streaming texture and scaled to the window (aspect-correct, optional
// integer scaling / smooth filter / LCD or CRT effect).
// Audio: the port's 48 kHz output goes to an SDL audio stream.
// Input: keyboard, gamepads (the AYN Thor's built-in controls show up as one)
// and, on touch screens, an on-screen pad drawn over the game.
// Menu: Esc / F1, Select+Start, the Android back button or the touch menu
// button open the options menu (port/src/menu.cpp) with save states.
// Second screen: the battle map, unit info or army list (port/src/second_screen.c)
// on a second display (AYN Thor) or in a second window.
// Pacing: by default one game frame every 1/59.73 s by the clock. Optionally
// the game is locked to the display's refresh rate (60/120 Hz...) with the
// sound resampled to match, or frames are blended on 90/144 Hz screens
// (port_pacing.h). Neither changes the game's logic.
// Everything configurable lives in settings.ini in the app's pref folder.
#include "port.h"
#include "port_config.h"
#include "port_assets.h"
#include "port_menu.h"
#include "port_pacing.h"
#include "port_screen2.h"
#ifdef FE8_TEST_HARNESS
#include "port_harness.h"
#endif
#include "../../include/port/unit_panel_assets.h"

#include <SDL3/SDL.h>
#ifdef _WIN32
#define SDL_MAIN_HANDLED
#endif
#include <SDL3/SDL_main.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef __vita__
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/types.h>
#endif

#define GBA_FRAME_NS PORT_GBA_FRAME_NS // 280896 cycles / 16.777216 MHz
#define THUMB_BYTES (GBA_SCREEN_WIDTH * GBA_SCREEN_HEIGHT * 4)

#ifdef __vita__
#define VITA_DATA_DIR "ux0:data/super-sacred-stones"
#define VITA_TEST_DIR VITA_DATA_DIR "/test"
#define VITA_TEST_RUN_DIR VITA_TEST_DIR "/run"
#define VITA_SCREEN_W 960
#define VITA_SCREEN_H 544
static char sVitaRegion[4];
static uint64_t sHostFrames;
static uint64_t sVitaStartNs;
static uint16_t sLastKeys;
#endif

#ifdef FE8_VITA_TEST
#define VITA_INPUT_SEGMENTS 512
#define VITA_INPUT_MAX_BYTES 16384
typedef struct VitaInputSeg { uint64_t start, end; uint16_t keys; } VitaInputSeg;
static VitaInputSeg sInputSegs[VITA_INPUT_SEGMENTS];
static int sInputSegCount;
static bool sInputScript;
static int sDumpCount;
static bool sSnapSet;
static uint64_t sSnapStart, sSnapEnd, sSnapStep;
static unsigned sAudioPeak;
static unsigned long long sAudioAbsSum;
static unsigned long long sAudioSampleCount;
static bool sPaceScenarios, sRealSaves;
static unsigned sRealSaveCount;
#ifdef FE8_VITA_TEST
static void VitaLogStress(void);
#endif
static unsigned long long sPerfFrames, sPerfStartFrame, sPerfLastFrame;
static uint64_t sPerfTotalNs, sPerfWorstNs, sPerfPrevNs;
static unsigned long long sPerfSlowFrames;
static unsigned sVitaAudioDry, sVitaAudioDropped;
// Per-stage frame timing (ns summed over the window) and audio queue depth.
enum { PS_GAME, PS_RENDER, PS_APU, PS_PRESENT, PS_INPUT, PS_WAIT, PS_PUMP, PS_UPLOAD, PS_DRAW, PS_FLIP, PS_PPU, PS_HARNESS, PS_COPY, PS_SCREEN2, PS_COUNT };
extern uint32_t virtuappu_vita_prof_us[4];
extern uint32_t virtuappu_vita_prof_mismatch;
extern uint8_t virtuappu_vita_paced;
static uint64_t sStageNs[PS_COUNT], sStageMarkNs, sStageWaitEndNs, sStageWaitInPresentNs;
#define STAGE_BEGIN() const uint64_t stageT0 = SDL_GetTicksNS()
#define STAGE_END(id) (sStageNs[id] += SDL_GetTicksNS() - stageT0)
static unsigned long long sStageFrames, sStageQueuedSum, sStageQueuedMax;
#endif

static SDL_Window* sWindow;
static SDL_Renderer* sRenderer;
static SDL_Texture* sTexture;
static SDL_Gamepad* sGamepad;
static SDL_AudioStream* sAudio;
static bool sNoAudio;
static char* sPrefPath;
static char sDataDir[1024]; // settings.ini and save states (the run directory in scenarios)
#ifdef FE8_VITA_TEST
static bool sLastFastForward; // for input diagnostics
#endif
static char sRegionSuffix[8]; // "" for US, "_eu" / "_jp" otherwise
static char sSavePath[1024];
static char sConfigPath[1024];
static const char* sRomArgPath; // fe8 [--no-audio | --mute] [path/to/rom.gba]

static PortConfig sConfig;
static bool sFastForwardHeld;
static bool sFastForwardOn; // toggle mode
#ifdef __vita__
static bool sFastForwardAxisHeld; // fast-forward stick direction was past the threshold
#endif
static bool sTouchVisible;
static uint64_t sNextFrameNs;
static uint32_t sLastFrame[PORT_MAX_SCREEN_WIDTH * GBA_SCREEN_HEIGHT];
static PortWideLayout sLastLayout;
static int sFrameW = GBA_SCREEN_WIDTH; // width of sTexture / sLastFrame

static bool sMenuRequested; // opened at the next frame boundary
static bool sMenuReady;
static bool sInputLatch;    // ignore the game's input until everything is released
static int sStateSlot = 1;  // F5 / F8
static int sPendingState;   // 0, or +slot (save) / -slot (load), from hotkeys
#if defined(__vita__) || defined(FE8_TEST_HARNESS)
static bool sPrevMenuCombo, sPrevSaveCombo, sPrevLoadCombo;
#endif

static char sToast[96];
static uint64_t sToastUntilNs;

static SDL_Texture* sMask;         // LCD/CRT pattern, multiplied over the game
static SDL_Texture* sEffectTarget; // the game, scaled up for the pattern
static int sMaskW, sMaskH, sMaskFilter;

// Display pacing (port_pacing.h).
static double sRefreshHz;         // current display, 0 if unknown
static uint64_t sRefreshNs;       // one refresh, 0 if unknown
static int sSyncDivisor;          // > 0: locked, one game frame every N refreshes
static double sSyncSpeed = 1.0;   // game speed while locked (1.0046 at 60 Hz)
static uint64_t sSyncFrameNs;     // game frame while locked
static int sAudioChunk;           // sound device buffer, in 48 kHz sample frames
static double sAudioQueued;       // smoothed queue level, in sample frames
static double sAudioRatio = 1.0;  // playback speed given to the stream
static SDL_Texture* sPrevTexture; // previous game frame, for frame blending
static bool sPrevValid;
static bool sBlendActive;         // frames are being blended right now
static uint64_t sFrameShownNs;    // when the newest game frame was first presented
static float sVsyncScore = 1.0f;  // ~fraction of recent presents that waited for VSync
static double sMeasuredHz;        // refresh rate seen while locked, if not the reported one
static uint64_t sLastPresentNs;
static uint32_t sIntervals[64];   // recent present-to-present times while locked
static int sIntervalCount;
static bool sSyncLog;             // FE8_SYNC_LOG: print pacing stats
static uint64_t sSyncLogNs, sSyncLogFrames;
static int sAudioDry, sAudioDropped; // for FE8_SYNC_LOG

static SDL_Texture* sThumbs[PORT_STATE_SLOTS + 1];
static bool sThumbsValid[PORT_STATE_SLOTS + 1];

static void Toast(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    SDL_vsnprintf(sToast, sizeof(sToast), fmt, ap);
    va_end(ap);
    sToastUntilNs = SDL_GetTicksNS() + 2000000000ull;
}

#ifdef __vita__
static void MakeVitaRegionLower(const char* name, char out[4])
{
    int i = 0;
    for (; i < 3 && name && name[i]; i++) {
        char c = name[i];
        out[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    out[i] = '\0';
    if (i == 0) {
        out[0] = 'v'; out[1] = 'i'; out[2] = 't'; out[3] = '\0';
    }
}
#endif

#ifdef FE8_VITA_TEST
static bool ParseU64(const char* s, uint64_t* out)
{
    if (!s || !*s)
        return false;
    uint64_t v = 0;
    for (const char* p = s; *p; p++) {
        if (*p < '0' || *p > '9')
            return false;
        const unsigned digit = (unsigned)(*p - '0');
        if (v > (~(uint64_t)0 - digit) / 10)
            return false;
        v = v * 10 + digit;
    }
    *out = v;
    return true;
}

static bool ParseKeyList(const char* s, uint16_t* out)
{
    uint16_t keys = 0;
    for (; *s; s++) {
        switch (*s) {
        case 'A': keys |= PORT_KEY_A; break;
        case 'B': keys |= PORT_KEY_B; break;
        case 'S': keys |= PORT_KEY_START; break;
        case 's': keys |= PORT_KEY_SELECT; break;
        case 'R': keys |= PORT_KEY_RIGHT; break;
        case 'L': keys |= PORT_KEY_LEFT; break;
        case 'U': keys |= PORT_KEY_UP; break;
        case 'D': keys |= PORT_KEY_DOWN; break;
        case 'r': keys |= PORT_KEY_R; break;
        case 'l': keys |= PORT_KEY_L; break;
        case '0': keys = 0; break;
        default: return false;
        }
    }
    *out = keys;
    return true;
}

static void LoadInputScript(void)
{
    SceUID fd = sceIoOpen(VITA_DATA_DIR "/input.txt", SCE_O_RDONLY, 0);
    if (fd < 0)
        return;
    char* buf = (char*)malloc(VITA_INPUT_MAX_BYTES + 1);
    if (!buf) {
        Port_Log("input script: out of memory");
        sceIoClose(fd);
        return;
    }
    size_t n = 0;
    bool readError = false;
    bool byteTruncated = false;
    for (;;) {
        if (n == VITA_INPUT_MAX_BYTES) {
            char extra;
            SceSSize more = sceIoRead(fd, &extra, 1);
            if (more > 0)
                byteTruncated = true;
            else if (more < 0)
                readError = true;
            break;
        }
        SceSSize r = sceIoRead(fd, buf + n, (SceSize)(VITA_INPUT_MAX_BYTES - n));
        if (r < 0) {
            readError = true;
            break;
        }
        if (r == 0)
            break;
        n += (size_t)r;
    }
    sceIoClose(fd);
    if (readError) {
        Port_Log("input script: read error; ignoring file");
        free(buf);
        return;
    }
    if (n == 0) {
        Port_Log("input script: empty");
        free(buf);
        return;
    }
    if (byteTruncated) {
        // Only parse lines that were read completely.
        char* lastNl = NULL;
        for (size_t i = 0; i < n; i++)
            if (buf[i] == '\n')
                lastNl = &buf[i];
        n = lastNl ? (size_t)(lastNl - buf) + 1 : 0;
        Port_Log("input script: truncated at %u bytes; parsing complete-line prefix",
            (unsigned)VITA_INPUT_MAX_BYTES);
        if (n == 0) {
            Port_Log("input script: no complete lines before truncation");
            free(buf);
            return;
        }
    }
    buf[n] = 0;
    sInputScript = true;
    uint64_t cur = 0;
    int malformed = 0;
    bool truncatedSegments = false;
    int lineNo = 0;
    char* line = buf;
    char* end = buf + n;
    while (line < end) {
        lineNo++;
        char* nl = memchr(line, '\n', (size_t)(end - line));
        if (nl)
            *nl = 0;
        char* hash = strchr(line, '#');
        if (hash)
            *hash = 0;
        char* p = line;
        while (*p == ' ' || *p == '\t' || *p == '\r')
            p++;
        char* e = p + strlen(p);
        while (e > p && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r'))
            *--e = 0;
        if (*p) {
            char* tok[5];
            int ntok = 0;
            bool tooMany = false;
            char* q = p;
            for (;;) {
                while (*q == ' ' || *q == '\t' || *q == '\r')
                    q++;
                if (!*q)
                    break;
                if (ntok < 5)
                    tok[ntok++] = q;
                else
                    tooMany = true;
                while (*q && *q != ' ' && *q != '\t' && *q != '\r')
                    q++;
                if (*q)
                    *q++ = 0;
            }
            const char* why = NULL;
            if (tooMany)
                why = "too many fields";
            else if (strcmp(tok[0], "wait") == 0) {
                uint64_t frames = 0;
                if (ntok != 2 || !ParseU64(tok[1], &frames))
                    why = "expected wait <frames>";
                else if (frames > (~(uint64_t)0) - cur)
                    why = "frame count overflow";
                else
                    cur += frames;
            } else if (strcmp(tok[0], "press") == 0 || strcmp(tok[0], "tap") == 0) {
                uint16_t keys = 0;
                uint64_t frames = 4;
                if (ntok < 2 || ntok > 3)
                    why = "expected press <keys> [frames]";
                else if (!ParseKeyList(tok[1], &keys))
                    why = "unknown key in key list";
                else if (ntok == 3 && (!ParseU64(tok[2], &frames) || frames == 0))
                    why = "invalid frame count";
                else if (frames > (~(uint64_t)0) - cur)
                    why = "frame count overflow";
                else if (sInputSegCount >= VITA_INPUT_SEGMENTS) {
                    truncatedSegments = true;
                } else {
                    sInputSegs[sInputSegCount].start = cur;
                    sInputSegs[sInputSegCount].end = cur + frames;
                    sInputSegs[sInputSegCount].keys = keys;
                    sInputSegCount++;
                    cur += frames;
                }
            } else if (strcmp(tok[0], "snapshot") == 0) {
                uint64_t start_frame = 0, end_frame = 0, step = 0;
                if (ntok != 4 || !ParseU64(tok[1], &start_frame) ||
                    !ParseU64(tok[2], &end_frame) || !ParseU64(tok[3], &step) ||
                    start_frame > end_frame || step == 0)
                    why = "expected snapshot <start> <end> <step>";
                else if (sSnapSet)
                    why = "duplicate snapshot range";
                else {
                    sSnapSet = true;
                    sSnapStart = start_frame;
                    sSnapEnd = end_frame;
                    sSnapStep = step;
                }
            } else {
                why = "unknown command";
            }
            if (why) {
                malformed++;
                if (malformed <= 8)
                    Port_Log("input script: line %d malformed: %s", lineNo, why);
            }
            if (truncatedSegments)
                break;
        }
        line = nl ? nl + 1 : end;
    }
    if (truncatedSegments)
        Port_Log("input script: truncated at %d segment limit", VITA_INPUT_SEGMENTS);
    if (malformed > 8)
        Port_Log("input script: %d additional malformed lines not shown", malformed - 8);
    Port_Log("input script: %d segments (%llu frames), %d malformed lines",
        sInputSegCount, (unsigned long long)cur, malformed);
    if (sSnapSet)
        Port_Log("input snapshot: frames %llu..%llu every %llu",
            (unsigned long long)sSnapStart, (unsigned long long)sSnapEnd,
            (unsigned long long)sSnapStep);
    free(buf);
}

static uint16_t ScriptedKeys(uint64_t frame)
{
    uint16_t keys = 0;
    for (int i = 0; i < sInputSegCount; i++)
        if (frame >= sInputSegs[i].start && frame < sInputSegs[i].end)
            keys |= sInputSegs[i].keys;
    return keys;
}
#endif

// ---- layout -------------------------------------------------------------------

static void OutputSize(int* w, int* h)
{
    if (!SDL_GetCurrentRenderOutputSize(sRenderer, w, h))
        SDL_GetWindowSizeInPixels(sWindow, w, h);
}

// Where the GBA screen goes in the window (pixels).
static SDL_FRect GameRect(void)
{
    int w, h;
    OutputSize(&w, &h);
#ifdef __vita__
    // The Vita display is 960x544 (30:17). Widescreen frames are already wider
    // than the GBA's 3:2 picture: fill the whole panel (unless integer scaling
    // asks for whole-pixel multiples, which intentionally leaves margins).
    if (sFrameW > GBA_SCREEN_WIDTH && !sConfig.integerScaling)
        return (SDL_FRect){ 0.0f, 0.0f, (float)w, (float)h };
#endif
    float scale = SDL_min((float)w / sFrameW, (float)h / GBA_SCREEN_HEIGHT);
    if (sConfig.integerScaling && scale >= 1.0f)
        scale = SDL_floorf(scale);
    const float gw = SDL_floorf(sFrameW * scale), gh = SDL_floorf(GBA_SCREEN_HEIGHT * scale);
    return (SDL_FRect){ SDL_floorf((w - gw) * 0.5f), SDL_floorf((h - gh) * 0.5f), gw, gh };
}

// ---- touch pad ----------------------------------------------------------------

#define MAX_FINGERS 10
static struct {
    SDL_FingerID id;
    bool down;
    float x, y; // window pixels
} sFingers[MAX_FINGERS];

static void TouchButtonCircle(int i, float* x, float* y, float* r)
{
    const PortTouchButton* b = &sConfig.touch[i];
    int w, h;
    OutputSize(&w, &h);
    *r = b->r * (float)h;
    *y = b->y * (float)h;
    switch (b->anchor) {
    case PORT_ANCHOR_LEFT:
        *x = b->x * (float)h;
        break;
    case PORT_ANCHOR_RIGHT:
        *x = (float)w - b->x * (float)h;
        break;
    default:
        *x = (float)w * 0.5f + b->x * (float)h;
        break;
    }
}

// Layout editor: put button i's center at (x, y), anchored to the nearest
// third of the screen.
static void MoveTouchButton(int i, float x, float y)
{
    PortTouchButton* b = &sConfig.touch[i];
    int w, h;
    OutputSize(&w, &h);
    if (h <= 0)
        return;
    x = SDL_clamp(x, 0.0f, (float)w);
    y = SDL_clamp(y, 0.0f, (float)h);
    if (x < w / 3.0f) {
        b->anchor = PORT_ANCHOR_LEFT;
        b->x = x / h;
    } else if (x > w * 2.0f / 3.0f) {
        b->anchor = PORT_ANCHOR_RIGHT;
        b->x = (w - x) / h;
    } else {
        b->anchor = PORT_ANCHOR_CENTER;
        b->x = (x - w * 0.5f) / h;
    }
    b->y = y / h;
}

// Touch button under (x, y), or -1. Generous hit area so thumbs can roll
// between buttons.
static bool TouchHit(int i, float px, float py)
{
    float x, y, r;
    TouchButtonCircle(i, &x, &y, &r);
    const float dx = px - x, dy = py - y;
    return dx * dx + dy * dy <= (r * 1.35f) * (r * 1.35f);
}

static uint16_t TouchKeys(void)
{
    uint16_t keys = 0;

    if (!sTouchVisible)
        return 0;
    for (int f = 0; f < MAX_FINGERS; f++) {
        if (!sFingers[f].down)
            continue;
        for (int i = 0; i < PORT_TOUCH_BUTTON_COUNT; i++) {
            const int input = sConfig.touch[i].input;
            if (input >= 0 && input < PORT_INPUT_GBA_COUNT && TouchHit(i, sFingers[f].x, sFingers[f].y))
                keys |= (uint16_t)(1u << input);
        }
    }
    return keys;
}

static void DrawCircle(float cx, float cy, float r)
{
    // Filled circle from horizontal spans; cheap enough for ~10 buttons.
    for (float dy = -r; dy <= r; dy += 1.0f) {
        const float dx = SDL_sqrtf(SDL_max(r * r - dy * dy, 0.0f));
        SDL_RenderLine(sRenderer, cx - dx, cy + dy, cx + dx, cy + dy);
    }
}

static void DrawRing(float cx, float cy, float r)
{
    for (int i = 0; i < 48; i++) {
        const float a0 = (float)i * SDL_PI_F * 2.0f / 48.0f, a1 = (float)(i + 1) * SDL_PI_F * 2.0f / 48.0f;
        SDL_RenderLine(sRenderer, cx + r * SDL_cosf(a0), cy + r * SDL_sinf(a0), cx + r * SDL_cosf(a1),
                       cy + r * SDL_sinf(a1));
    }
}

static void DrawButtonLabel(int i, float x, float y, float r)
{
    static const char* const labels[PORT_INPUT_GBA_COUNT] = { "A", "B", "SEL", "STA", ">", "<", "^", "v", "R", "L" };
    const int input = sConfig.touch[i].input;
    const char* text = input >= 0 ? labels[input] : "=";
    const float scale = SDL_max(1.0f, SDL_floorf(r / 12.0f));
    const float tw = (float)SDL_strlen(text) * SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE * scale;

    SDL_SetRenderScale(sRenderer, scale, scale);
    SDL_RenderDebugText(sRenderer, (x - tw * 0.5f) / scale, (y - 4.0f * scale) / scale, text);
    SDL_SetRenderScale(sRenderer, 1.0f, 1.0f);
}

// highlight >= 0: layout editor, draws every button with outlines and labels.
static void DrawTouchPad(uint16_t pressed, int highlight)
{
    const bool editing = highlight >= -1 && PortMenu_EditingTouchPad();
    const int opacity = editing ? SDL_max(sConfig.touchOpacity, 25) : sConfig.touchOpacity;

    if (opacity <= 0)
        return;
    SDL_SetRenderDrawBlendMode(sRenderer, SDL_BLENDMODE_BLEND);
    for (int i = 0; i < PORT_TOUCH_BUTTON_COUNT; i++) {
        float x, y, r;
        const int input = sConfig.touch[i].input;
        const bool down = input >= 0 && (pressed & (1u << input)) != 0;
        const Uint8 alpha = (Uint8)SDL_min(255.0f, opacity * (down ? 2.0f : 1.0f) * 255.0f / 100.0f);
        TouchButtonCircle(i, &x, &y, &r);
        SDL_SetRenderDrawColor(sRenderer, 255, 255, 255, alpha);
        DrawCircle(x, y, r);
        if (i == PORT_TOUCH_MENU || editing) {
            SDL_SetRenderDrawColor(sRenderer, 255, 255, 255, (Uint8)SDL_min(255, alpha * 3));
            DrawButtonLabel(i, x, y, r);
        }
        if (editing) {
            if (i == highlight)
                SDL_SetRenderDrawColor(sRenderer, 255, 200, 40, 255);
            else
                SDL_SetRenderDrawColor(sRenderer, 255, 255, 255, 160);
            DrawRing(x, y, r);
            DrawRing(x, y, r + 1.0f);
        }
    }
}

static void MenuDrawTouchPad(int highlight)
{
    DrawTouchPad(0, highlight);
}

// ---- video --------------------------------------------------------------------

static void OpenAudio(void)
{
    if (sNoAudio)
        return;

    const SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, PORT_AUDIO_RATE };
    sAudio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (sAudio) {
        SDL_AudioSpec deviceSpec;
        int frames = 0;
        if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(sAudio), &deviceSpec, &frames) && frames > 0)
            sAudioChunk = (int)((double)frames * PORT_AUDIO_RATE / SDL_max(deviceSpec.freq, 1));
        SDL_SetAudioStreamFrequencyRatio(sAudio, (float)sAudioRatio);
        SDL_ResumeAudioStreamDevice(sAudio);
    } else {
        Port_Log("no sound: %s", SDL_GetError()); // the game still runs
    }
}

// ---- pacing -------------------------------------------------------------------

// Locking to the display and blending only make sense if presenting waits
// for the refresh, so both turn VSync on.
static bool VsyncWanted(void)
{
    return sConfig.vsync || sConfig.syncToDisplay || sConfig.frameBlend;
}

static bool FastForwarding(void)
{
    return sConfig.fastForwardToggle ? sFastForwardOn : sFastForwardHeld;
}

#ifdef FE8_VITA_TEST
static void LogFastForwardState(void)
{
    const bool now = FastForwarding();
    if (now == sLastFastForward)
        return;
    sLastFastForward = now;
    Port_Log("fast_forward=%s", now ? "on" : "off");
}
#endif

static void SetAudioRatio(double ratio)
{
    if (ratio == sAudioRatio)
        return;
    sAudioRatio = ratio;
    if (sAudio)
        SDL_SetAudioStreamFrequencyRatio(sAudio, (float)ratio);
}

// Reads the display's refresh rate and decides how to pace the game.
static void UpdateDisplaySync(void)
{
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(sWindow));
    const char* forced = SDL_getenv("FE8_REFRESH_HZ"); // testing: pretend another refresh rate
    double hz = 0;
    int divisor = 0;
    double speed = 1.0;

    if (sMeasuredHz > 0)
        hz = sMeasuredHz;
    else if (forced)
        hz = SDL_atof(forced);
    else if (mode && mode->refresh_rate_numerator > 0 && mode->refresh_rate_denominator > 0)
        hz = (double)mode->refresh_rate_numerator / mode->refresh_rate_denominator;
    else if (mode)
        hz = mode->refresh_rate;

    const bool lockable = PortPacing_LockToDisplay(hz, &divisor, &speed);
    const int oldDivisor = sSyncDivisor;
    const double oldHz = sRefreshHz;
    sRefreshHz = hz > 0 ? hz : 0;
    sRefreshNs = hz > 0 ? (uint64_t)(1e9 / hz) : 0;
    sSyncDivisor = sConfig.syncToDisplay && lockable ? divisor : 0;
    sSyncSpeed = sSyncDivisor ? speed : 1.0;
    sSyncFrameNs = sSyncDivisor ? (uint64_t)(1e9 * divisor / hz) : GBA_FRAME_NS;
    if (!sSyncDivisor)
        SetAudioRatio(1.0);
    sVsyncScore = 1.0f;
    sLastPresentNs = 0;
    sIntervalCount = 0;
    if (oldDivisor != sSyncDivisor || oldHz != sRefreshHz) {
        if (sSyncDivisor)
            Port_Log("display %.2f Hz: game locked to it (1 frame every %d refreshes, speed %+.2f %%)", hz, divisor,
                     (speed - 1.0) * 100.0);
        else
            Port_Log("display %.2f Hz: game paced by the GBA clock (59.73 Hz)", hz);
    }
}

// For the menu: what the pacing options do on this screen (ASCII).
static void SyncStatus(char* text, size_t size)
{
    int divisor;
    double speed;

    if (sRefreshHz <= 0)
        SDL_snprintf(text, size, "Unknown refresh rate: the GBA clock is used (59.73 Hz).");
    else if (sSyncDivisor)
        SDL_snprintf(text, size, "Screen at %.2f Hz: the game runs at %.2f fps (%+.2f %%).", sRefreshHz,
                     sRefreshHz / sSyncDivisor, (sSyncSpeed - 1.0) * 100.0);
    else if (PortPacing_LockToDisplay(sRefreshHz, &divisor, &speed))
        SDL_snprintf(text, size, "Screen at %.2f Hz: the game runs at 59.73 fps (GBA clock).", sRefreshHz);
    else
        SDL_snprintf(text, size, "Screen at %.2f Hz: not a multiple of 60 Hz, the GBA clock is used.",
                     sRefreshHz);
}

// Sound queue to keep while locked: two device buffers and a frame, at least
// 40 ms (well under the 100 ms where new sound is dropped).
static double AudioTarget(void)
{
    const double frame = PORT_AUDIO_RATE / PORT_GBA_FRAME_RATE;
    return SDL_min(PORT_AUDIO_RATE * 0.07, SDL_max(PORT_AUDIO_RATE * 0.04, 2.0 * sAudioChunk + frame));
}

// Picture width for the widescreen setting ("auto" follows the window).
static int WantedFrameWidth(void)
{
    int w = 0, h = 0;
    if (sConfig.widescreen == PORT_WIDE_AUTO)
        OutputSize(&w, &h);
    return PortConfig_WideWidth(sConfig.widescreen, h > 0 ? (float)w / h : 1.5f);
}

// (Re)creates the game texture for a picture `width` pixels wide.
static bool SetFrameWidth(int width)
{
    if (sTexture && width == sFrameW)
        return true;
    SDL_Texture* t = SDL_CreateTexture(sRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, width,
                                       GBA_SCREEN_HEIGHT);
    if (!t) {
        Port_Log("SDL_CreateTexture: %s", SDL_GetError());
        return false;
    }
    if (sTexture)
        SDL_DestroyTexture(sTexture);
    sTexture = t;
    SDL_SetTextureScaleMode(sTexture, sConfig.smoothScaling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
    // Until the next frame: the last one, centered (or cropped).
    static uint32_t old[PORT_MAX_SCREEN_WIDTH * GBA_SCREEN_HEIGHT];
    const int oldW = sFrameW;
    const bool hadPanel = sLastLayout.panelWidth != 0;
    const int oldOrigin = hadPanel ? sLastLayout.nativeOrigin : 0;
    const int span = hadPanel ? GBA_SCREEN_WIDTH : oldW;
    memcpy(old, sLastFrame, sizeof(old));
    for (int y = 0; y < GBA_SCREEN_HEIGHT; y++) {
        for (int x = 0; x < width; x++) {
            const int ox = x - (width - span) / 2;
            sLastFrame[y * width + x] = (ox >= 0 && ox < span)
                ? old[y * oldW + ox + oldOrigin] : 0xFF000000u;
        }
    }
    sFrameW = width;
    sLastLayout.panelWidth = 0;
    sLastLayout.mode = PORT_PANEL_NONE;
    SDL_UpdateTexture(sTexture, NULL, sLastFrame, sFrameW * 4);
    // Frame blending's previous frame must have the same size.
    if (sPrevTexture) {
        SDL_DestroyTexture(sPrevTexture);
        sPrevTexture =
            SDL_CreateTexture(sRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, width, GBA_SCREEN_HEIGHT);
        if (sPrevTexture)
            SDL_SetTextureScaleMode(sPrevTexture, sConfig.smoothScaling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
        sPrevValid = false;
    }
    return true;
}

static void ApplyVideoConfig(void)
{
    const SDL_ScaleMode scale = sConfig.smoothScaling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST;
    Port_WideSetUnitPanel(sConfig.widescreenUnitPanel);
    Port_ThreatSetEnabled(sConfig.engageIndicators);
    Port_MapBattleSetEnabled(sConfig.mapBattleStats);
    Port_WideSetWidth(WantedFrameWidth());
    SetFrameWidth(Port_WideWidth());
#ifdef FE8_TEST_HARNESS
    SDL_SetRenderVSync(sRenderer, !Harness_Active() && VsyncWanted() ? 1 : 0);
#else
    SDL_SetRenderVSync(sRenderer, VsyncWanted() ? 1 : 0);
#endif
    SDL_SetTextureScaleMode(sTexture, scale);
    if (sConfig.frameBlend && !sPrevTexture) {
        sPrevTexture = SDL_CreateTexture(sRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING,
                                         sFrameW, GBA_SCREEN_HEIGHT);
        sPrevValid = false;
    }
    if (sPrevTexture)
        SDL_SetTextureScaleMode(sPrevTexture, scale);
    UpdateDisplaySync();
    if (sAudio)
        SDL_SetAudioStreamGain(sAudio, sConfig.volume / 100.0f);
}

// The LCD/CRT effect. The game is drawn k times its size into sEffectTarget
// (k = output pixels per GBA pixel, rounded down), a k x k pattern per GBA pixel
// is multiplied over it, and the result is scaled up to the game rect with
// linear filtering. Every GBA pixel gets exactly the same pattern, so the grid
// stays even at any scale: drawing the pattern straight at the output size
// gave gaps of one or two pixels at 6.75x (1080p), which beat into bigger
// blocks over the picture.
static int EffectScale(const SDL_FRect* dst)
{
    const int k = (int)SDL_floorf(dst->h / GBA_SCREEN_HEIGHT + 0.01f);
    return SDL_clamp(k, 1, 12);
}

// Brightness of row/column i of a k-pixel cell.
static float LcdProfile(int i, int k)
{
    if (i == k - 1)
        return 0.70f; // the gap between two LCD cells
    if (k >= 6 && (i == 0 || i == k - 2))
        return 0.92f; // soft edges on big cells
    return 1.0f;
}

static void UpdateMask(int k)
{
    const int w = sFrameW * k, h = GBA_SCREEN_HEIGHT * k;
    if (sMask && sMaskW == w && sMaskH == h && sMaskFilter == sConfig.filter)
        return;
    if (sMask)
        SDL_DestroyTexture(sMask);
    if (sEffectTarget)
        SDL_DestroyTexture(sEffectTarget);
    if (sEffectTarget)
        SDL_DestroyTexture(sEffectTarget);
    sMask = sEffectTarget = NULL;
    sMaskW = w;
    sMaskH = h;
    sMaskFilter = sConfig.filter;
    // Too small for a pattern: one pixel of gap or scanline would be half
    // of each GBA pixel.
    if (k < (sConfig.filter == PORT_FILTER_LCD ? 3 : 2))
        return;

    uint32_t tile[12 * 12];
    for (int y = 0; y < k; y++) {
        for (int x = 0; x < k; x++) {
            float r = 1.0f, g = 1.0f, b = 1.0f;
            if (sConfig.filter == PORT_FILTER_LCD) {
                r = g = b = LcdProfile(x, k) * LcdProfile(y, k);
            } else if (sConfig.filter == PORT_FILTER_CRT) {
                // Scanlines plus a faint aperture grille.
                const float line = 0.68f + 0.32f * SDL_sinf(SDL_PI_F * (y + 0.5f) / k);
                r = g = b = line;
                switch (x % 3) {
                case 0: g *= 0.9f; b *= 0.9f; break;
                case 1: r *= 0.9f; b *= 0.9f; break;
                default: r *= 0.9f; g *= 0.9f; break;
                }
            }
            tile[y * k + x] = 0xFF000000u | (uint32_t)(b * 255.0f) << 16 | (uint32_t)(g * 255.0f) << 8 |
                              (uint32_t)(r * 255.0f);
        }
    }
    uint32_t* px = malloc((size_t)w * h * 4);
    if (!px)
        return;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            px[(size_t)y * w + x] = tile[(y % k) * k + x % k];
    sMask = SDL_CreateTexture(sRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h);
    sEffectTarget = SDL_CreateTexture(sRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, w, h);
    if (sMask && sEffectTarget) {
        SDL_UpdateTexture(sMask, NULL, px, w * 4);
        SDL_SetTextureBlendMode(sMask, SDL_BLENDMODE_MOD);
        SDL_SetTextureScaleMode(sMask, SDL_SCALEMODE_NEAREST);
        SDL_SetTextureBlendMode(sEffectTarget, SDL_BLENDMODE_NONE);
    } else {
        if (sMask)
            SDL_DestroyTexture(sMask);
        if (sEffectTarget)
            SDL_DestroyTexture(sEffectTarget);
        sMask = sEffectTarget = NULL;
    }
    free(px);
}

// Where the game picture is drawn: straight into `dst`, or into the effect
// target (returns it) when an effect is on.
static SDL_Texture* BeginEffect(const SDL_FRect* dst, SDL_FRect* gameDst)
{
    *gameDst = *dst;
    if (sConfig.filter == PORT_FILTER_NONE)
        return NULL;
    const int k = EffectScale(dst);
    UpdateMask(k);
    if (!sEffectTarget || !SDL_SetRenderTarget(sRenderer, sEffectTarget))
        return NULL;
    *gameDst = (SDL_FRect){ 0, 0, (float)sMaskW, (float)sMaskH };
    return sEffectTarget;
}

static void EndEffect(SDL_Texture* target, const SDL_FRect* dst)
{
    if (!target)
        return;
    SDL_RenderTexture(sRenderer, sMask, NULL, NULL);
    SDL_SetRenderTarget(sRenderer, NULL);
    const bool exact = (int)dst->w == sMaskW && (int)dst->h == sMaskH;
    SDL_SetTextureScaleMode(target, exact ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
    SDL_RenderTexture(sRenderer, target, NULL, dst);
}

static void DrawToast(void)
{
    int w, h;
    if (sToast[0] == '\0' || SDL_GetTicksNS() > sToastUntilNs)
        return;
    OutputSize(&w, &h);
    const float scale = SDL_max(1.0f, SDL_floorf(h / 240.0f));
    const float tw = (float)SDL_strlen(sToast) * SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE * scale;
    SDL_SetRenderDrawBlendMode(sRenderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(sRenderer, 0, 0, 0, 170);
    SDL_RenderFillRect(sRenderer, &(SDL_FRect){ 8 * scale, 8 * scale, tw + 8 * scale, 16 * scale });
    SDL_SetRenderDrawColor(sRenderer, 255, 255, 255, 255);
    SDL_SetRenderScale(sRenderer, scale, scale);
    SDL_RenderDebugText(sRenderer, 12, 12, sToast);
    SDL_SetRenderScale(sRenderer, 1.0f, 1.0f);
}

// Game screen (+ effect), touch pad and messages. The caller presents.
// `blend` < 1 mixes in the previous game frame (frame blending).
static void DrawScene(bool touchPad, float blend)
{
    const SDL_FRect dst = GameRect();

    SDL_SetRenderDrawColor(sRenderer, 0, 0, 0, 255);
    SDL_RenderClear(sRenderer);
    SDL_FRect game;
    SDL_Texture* effect = BeginEffect(&dst, &game);
    if (blend < 1.0f && sPrevTexture && sPrevValid) {
        SDL_RenderTexture(sRenderer, sPrevTexture, NULL, &game);
        SDL_SetTextureAlphaModFloat(sTexture, blend);
        SDL_RenderTexture(sRenderer, sTexture, NULL, &game);
        SDL_SetTextureAlphaModFloat(sTexture, 1.0f);
    } else {
        SDL_RenderTexture(sRenderer, sTexture, NULL, &game);
    }
    EndEffect(effect, &dst);
    if (touchPad && sTouchVisible)
        DrawTouchPad(TouchKeys(), -2);
    DrawToast();
}

// ---- save states -----------------------------------------------------------------

static void StatePath(int slot, char* out, size_t size)
{
    SDL_snprintf(out, size, "%sstate%s_%d.fe8state", sDataDir, sRegionSuffix, slot);
}

// File: the port's state image followed by a 240x160 thumbnail (ABGR8888;
// the native map core with the panel, otherwise the middle of a wide picture).
static bool SaveState(int slot, char* error, size_t errorSize)
{
    char path[1100];
    const size_t size = Port_StateSize();
    uint8_t* buf = malloc(size + THUMB_BYTES);

    if (!buf) {
        SDL_snprintf(error, errorSize, "out of memory");
        return false;
    }
    Port_StateSave(buf);
    const int origin = sLastLayout.panelWidth ? sLastLayout.nativeOrigin : (sFrameW - GBA_SCREEN_WIDTH) / 2;
    for (int y = 0; y < GBA_SCREEN_HEIGHT; y++)
        memcpy(buf + size + (size_t)y * GBA_SCREEN_WIDTH * 4,
               sLastFrame + (size_t)y * sFrameW + origin, GBA_SCREEN_WIDTH * 4);
    StatePath(slot, path, sizeof(path));
    const bool ok = SDL_SaveFile(path, buf, size + THUMB_BYTES);
    free(buf);
    if (!ok) {
        SDL_snprintf(error, errorSize, "%s", SDL_GetError());
        return false;
    }
    sThumbsValid[slot] = false;
    sStateSlot = slot;
    return true;
}

static bool LoadState(int slot, char* error, size_t errorSize)
{
    char path[1100];
    size_t len = 0;
    StatePath(slot, path, sizeof(path));
    void* buf = SDL_LoadFile(path, &len);
    if (!buf) {
        SDL_snprintf(error, errorSize, "empty slot");
        return false;
    }
    const size_t size = Port_StateSize();
    const PortStateResult r = Port_StateLoad(buf, len < size ? len : size);
    if (r == PORT_STATE_OK && len >= size + THUMB_BYTES) {
        // Show the saved picture until the game draws the next frame.
        const uint32_t* thumb = (const uint32_t*)((uint8_t*)buf + size);
        for (int y = 0; y < GBA_SCREEN_HEIGHT; y++) {
            for (int x = 0; x < sFrameW; x++) {
                const int tx = x - (sFrameW - GBA_SCREEN_WIDTH) / 2;
                uint32_t p = 0xFF000000u;
                if (tx >= 0 && tx < GBA_SCREEN_WIDTH)
                    memcpy(&p, &thumb[y * GBA_SCREEN_WIDTH + tx], sizeof(p));
                sLastFrame[y * sFrameW + x] = p;
            }
        }
        SDL_UpdateTexture(sTexture, NULL, sLastFrame, sFrameW * 4);
    }
    sPrevValid = false; // don't blend with the frame from before the load
    if (r == PORT_STATE_OK)
        sLastLayout = (PortWideLayout){0};
    SDL_free(buf);
    if (r != PORT_STATE_OK) {
        Port_Log("state %s: %s", path, Port_StateResultText(r));
        SDL_snprintf(error, errorSize, "%s",
                     r == PORT_STATE_OTHER_BUILD ? "made by another version of the game" : "not a save state");
        return false;
    }
    sStateSlot = slot;
    if (sAudio)
        SDL_ClearAudioStream(sAudio);
    return true;
}

static bool StateInfo(int slot, char* text, size_t textSize, SDL_Texture** thumbnail)
{
    char path[1100];
    SDL_PathInfo info;
    SDL_DateTime dt;

    *thumbnail = NULL;
    StatePath(slot, path, sizeof(path));
    if (!SDL_GetPathInfo(path, &info) || info.type != SDL_PATHTYPE_FILE) {
        sThumbsValid[slot] = false;
        return false;
    }
    if (SDL_TimeToDateTime(info.modify_time, &dt, true))
        SDL_snprintf(text, textSize, "%02d/%02d/%04d %02d:%02d", dt.day, dt.month, dt.year, dt.hour, dt.minute);
    else
        SDL_snprintf(text, textSize, "?");

    if (!sThumbsValid[slot]) {
        const size_t size = Port_StateSize();
        size_t len = 0;
        void* buf = SDL_LoadFile(path, &len);
        if (buf && len >= size + THUMB_BYTES) {
            if (!sThumbs[slot])
                sThumbs[slot] = SDL_CreateTexture(sRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
                                                  GBA_SCREEN_WIDTH, GBA_SCREEN_HEIGHT);
            if (sThumbs[slot]) {
                SDL_UpdateTexture(sThumbs[slot], NULL, (uint8_t*)buf + size, GBA_SCREEN_WIDTH * 4);
                SDL_SetTextureScaleMode(sThumbs[slot], SDL_SCALEMODE_LINEAR);
            }
        }
        SDL_free(buf);
        sThumbsValid[slot] = true;
    }
    *thumbnail = sThumbs[slot];
    return true;
}

// ---- rumble ---------------------------------------------------------------------
// port/src/rumble.c turns battle hits into motor levels every frame. Gamepads
// get them with SDL_RumbleGamepad; the device's own vibrator (the phone's, or
// the AYN Thor's) is an SDL haptic device that plays one-shot pulses.

static SDL_Haptic* sHaptic;
static bool sHapticTried;
static float sRumbleLow, sRumbleHigh; // last levels sent to the gamepad
static int sRumbleRefresh;

static void OpenDeviceHaptic(void)
{
    int count = 0;
    SDL_HapticID* ids;

    if (sHapticTried)
        return;
    sHapticTried = true;
    if (!SDL_InitSubSystem(SDL_INIT_HAPTIC)) {
        Port_Log("rumble: no haptics: %s", SDL_GetError());
        return;
    }
    ids = SDL_GetHaptics(&count);
    // On Android the device vibrator is "VIBRATOR_SERVICE"; gamepads rumble
    // through SDL_RumbleGamepad instead.
    for (int pass = 0; pass < 2 && !sHaptic && ids; pass++) {
        for (int i = 0; i < count && !sHaptic; i++) {
            const char* name = SDL_GetHapticNameForID(ids[i]);
            if (pass == 0 && !(name && SDL_strstr(name, "VIBRATOR")))
                continue;
            sHaptic = SDL_OpenHaptic(ids[i]);
            if (sHaptic && !SDL_InitHapticRumble(sHaptic)) {
                SDL_CloseHaptic(sHaptic);
                sHaptic = NULL;
            }
            if (sHaptic)
                Port_Log("rumble: vibrator %s", name ? name : "?");
        }
    }
    SDL_free(ids);
}

static void StopRumble(void)
{
#ifdef __vita__
    return; // the PS Vita has no rumble motor
#endif
    if (sGamepad && (sRumbleLow > 0.0f || sRumbleHigh > 0.0f))
        SDL_RumbleGamepad(sGamepad, 0, 0, 0);
    sRumbleLow = sRumbleHigh = 0.0f;
    if (sHaptic)
        SDL_StopHapticRumble(sHaptic);
}

void Port_HostRumble(float low, float high, float pulse, int pulseMs)
{
#ifdef __vita__
    (void)low;
    (void)high;
    (void)pulse;
    (void)pulseMs;
    return; // the PS Vita has no rumble motor: rumble is a no-op
#endif
    const float k = sConfig.rumbleStrength / 100.0f;

    if (sConfig.rumbleGamepad && sGamepad) {
        // Sent when it changes, and refreshed while it lasts.
        const bool changed = SDL_fabsf(low - sRumbleLow) > 0.02f || SDL_fabsf(high - sRumbleHigh) > 0.02f;
        const bool on = low > 0.0f || high > 0.0f;
        if (changed || (on && --sRumbleRefresh <= 0)) {
            SDL_RumbleGamepad(sGamepad, (Uint16)(SDL_min(low * k, 1.0f) * 0xFFFF),
                              (Uint16)(SDL_min(high * k, 1.0f) * 0xFFFF), on ? 150 : 0);
            sRumbleLow = low;
            sRumbleHigh = high;
            sRumbleRefresh = 5;
        }
    } else if (sRumbleLow > 0.0f || sRumbleHigh > 0.0f) {
        StopRumble();
    }

    if (sConfig.rumbleDevice && pulse > 0.0f && k > 0.0f) {
        OpenDeviceHaptic();
        if (sHaptic)
            SDL_PlayHapticRumble(sHaptic, SDL_min(pulse * k, 1.0f), (Uint32)pulseMs);
    }
}

// ---- second screen ------------------------------------------------------------
// PC: a second window (on the second monitor if there is one), clicked with the
// mouse. Android: the Java side (Fe8Activity) shows it on the secondary display
// as a Presentation, pulls the pixels and sends the touches through JNI; on a
// device with one screen it does nothing. The picture is drawn and the touches
// are handled on the game thread, between two frames.

#ifndef __vita__
#define SCREEN2_MAX_H 448
static uint32_t sScreen2Px[256 * SCREEN2_MAX_H];

// A tab on the second screen was tapped: that view becomes the setting.
static void Screen2Touch(int x, int y, int action)
{
    const int mode = Port_SecondScreenTouch(x, y, action);
    if (mode > 0 && mode != sConfig.secondScreen) {
        sConfig.secondScreen = mode;
        PortConfig_Save(&sConfig, sConfigPath);
    }
}
#endif

#ifdef __ANDROID__
#include <jni.h>

static SDL_Mutex* sScreen2Lock;
static int sScreen2W, sScreen2H;    // canvas the Java side asked for
static uint64_t sScreen2Frame;      // frame drawn in sScreen2Px
static uint64_t sScreen2Copied;     // last frame handed to Java
static uint64_t sScreen2PolledNs;   // Java asked recently: keep drawing
static SDL_AtomicInt sScreen2Mode;  // sConfig.secondScreen, readable from the UI thread
static struct { int x, y, action; } sScreen2Touches[32]; // from the UI thread
static int sScreen2TouchCount;

// Fe8Activity (UI thread): PORT_SCREEN2_*, OFF until the game has started.
static jint JNICALL NativeSecondScreenMode(JNIEnv* env, jclass cls)
{
    (void)env;
    (void)cls;
    return sScreen2Lock ? SDL_GetAtomicInt(&sScreen2Mode) : PORT_SCREEN2_OFF;
}

// Called by Fe8Activity's second-screen view on the UI thread. Returns the
// canvas size for that display ((width << 16) | height), or 0 when the second
// screen is off.
static jint JNICALL NativeSecondScreenCanvas(JNIEnv* env, jclass cls, jint displayW, jint displayH)
{
    int w, h;
    (void)env;
    (void)cls;
    if (!sScreen2Lock || SDL_GetAtomicInt(&sScreen2Mode) == PORT_SCREEN2_OFF || displayW <= 0 || displayH <= 0)
        return 0;
    Port_SecondScreenSize(displayW, displayH, &w, &h);
    SDL_LockMutex(sScreen2Lock);
    if (w != sScreen2W || h != sScreen2H) {
        sScreen2W = w;
        sScreen2H = h;
        sScreen2Frame = sScreen2Copied = 0;
    }
    sScreen2PolledNs = SDL_GetTicksNS();
    SDL_UnlockMutex(sScreen2Lock);
    return (jint)((w << 16) | h);
}

// Copies the latest picture (ARGB, as android.graphics.Bitmap wants) into
// `pixels` (width * height of the canvas). Returns false if there is no new one.
static jboolean JNICALL NativeSecondScreenPixels(JNIEnv* env, jclass cls, jintArray pixels)
{
    jboolean copied = JNI_FALSE;
    (void)cls;
    if (!sScreen2Lock)
        return JNI_FALSE;
    SDL_LockMutex(sScreen2Lock);
    const int count = sScreen2W * sScreen2H;
    if (sScreen2Frame != 0 && sScreen2Frame != sScreen2Copied && pixels &&
        (*env)->GetArrayLength(env, pixels) == count) {
        jint* dst = (*env)->GetIntArrayElements(env, pixels, NULL);
        if (dst) {
            for (int i = 0; i < count; i++) {
                const uint32_t p = sScreen2Px[i]; // 0xAABBGGRR
                dst[i] = (jint)((p & 0xFF00FF00u) | (p & 0xFFu) << 16 | (p >> 16 & 0xFFu));
            }
            (*env)->ReleaseIntArrayElements(env, pixels, dst, 0);
            sScreen2Copied = sScreen2Frame;
            copied = JNI_TRUE;
        }
    }
    SDL_UnlockMutex(sScreen2Lock);
    return copied;
}

// A touch on the second screen, in canvas pixels (PORT_TOUCH2_*).
static void JNICALL NativeSecondScreenTouch(JNIEnv* env, jclass cls, jint x, jint y, jint action)
{
    (void)env;
    (void)cls;
    if (!sScreen2Lock)
        return;
    SDL_LockMutex(sScreen2Lock);
    if (sScreen2TouchCount < (int)SDL_arraysize(sScreen2Touches)) {
        sScreen2Touches[sScreen2TouchCount].x = x;
        sScreen2Touches[sScreen2TouchCount].y = y;
        sScreen2Touches[sScreen2TouchCount].action = action;
        sScreen2TouchCount++;
    } else if (action != PORT_TOUCH2_MOVE) {
        // Never lose a finger going up (a button would stay held).
        sScreen2Touches[sScreen2TouchCount - 1].x = x;
        sScreen2Touches[sScreen2TouchCount - 1].y = y;
        sScreen2Touches[sScreen2TouchCount - 1].action = action;
    }
    SDL_UnlockMutex(sScreen2Lock);
}

// The game is in libgame.so, which the launcher loads by hand: Java can't find
// these by their names, so they are registered on the activity's class.
static void RegisterScreen2Natives(void)
{
    static const JNINativeMethod methods[] = {
        { "nativeSecondScreenMode", "()I", (void*)NativeSecondScreenMode },
        { "nativeSecondScreenCanvas", "(II)I", (void*)NativeSecondScreenCanvas },
        { "nativeSecondScreenPixels", "([I)Z", (void*)NativeSecondScreenPixels },
        { "nativeSecondScreenTouch", "(III)V", (void*)NativeSecondScreenTouch },
    };
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    jobject activity = (jobject)SDL_GetAndroidActivity();

    if (!env || !activity) {
        Port_Log("second screen: no activity");
        return;
    }
    jclass cls = (*env)->GetObjectClass(env, activity);
    if (cls && (*env)->RegisterNatives(env, cls, methods, (jint)SDL_arraysize(methods)) != 0) {
        Port_Log("second screen: can't register the native methods");
        (*env)->ExceptionClear(env);
    }
    if (cls)
        (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, activity);
}

static void Screen2Init(void)
{
    sScreen2Lock = SDL_CreateMutex();
    SDL_SetAtomicInt(&sScreen2Mode, sConfig.secondScreen);
    RegisterScreen2Natives();
}

static void Screen2Apply(void)
{
    SDL_SetAtomicInt(&sScreen2Mode, sConfig.secondScreen);
}

static void Screen2Present(void)
{
    int touches[SDL_arraysize(sScreen2Touches)][3];
    int count;

    if (!sScreen2Lock || sConfig.secondScreen == PORT_SCREEN2_OFF)
        return;
    SDL_LockMutex(sScreen2Lock);
    count = sScreen2TouchCount;
    for (int i = 0; i < count; i++) {
        touches[i][0] = sScreen2Touches[i].x;
        touches[i][1] = sScreen2Touches[i].y;
        touches[i][2] = sScreen2Touches[i].action;
    }
    sScreen2TouchCount = 0;
    SDL_UnlockMutex(sScreen2Lock);
    for (int i = 0; i < count; i++)
        Screen2Touch(touches[i][0], touches[i][1], touches[i][2]);
    SDL_SetAtomicInt(&sScreen2Mode, sConfig.secondScreen);

    SDL_LockMutex(sScreen2Lock);
    if (sScreen2W > 0 && SDL_GetTicksNS() - sScreen2PolledNs < 1000000000ull) {
        Port_SecondScreenRender(sScreen2Px, sScreen2W, sScreen2H, sConfig.secondScreen);
        sScreen2Frame = Port_FrameCount() + 1;
    }
    SDL_UnlockMutex(sScreen2Lock);
}

static bool Screen2Event(const SDL_Event* e)
{
    (void)e;
    return false;
}

static void Screen2Shutdown(void)
{
    SDL_SetAtomicInt(&sScreen2Mode, PORT_SCREEN2_OFF);
}

#elif defined(__vita__)
// The PS Vita has a single display: the second-screen feature is N/A.
static void Screen2Init(void) {}
static void Screen2Apply(void) {}
static void Screen2Present(void) {}
static bool Screen2Event(const SDL_Event* e) { (void)e; return false; }
static void Screen2Shutdown(void) {}

#else // desktop: a second window

static SDL_Window* sScreen2Window;
static SDL_Renderer* sScreen2Renderer;
static SDL_Texture* sScreen2Texture;
static int sScreen2W, sScreen2H;
static SDL_FRect sScreen2Dst; // where the canvas is drawn, in render pixels
static bool sScreen2MouseDown;

static void Screen2Close(void)
{
    if (sScreen2Texture)
        SDL_DestroyTexture(sScreen2Texture);
    if (sScreen2Renderer)
        SDL_DestroyRenderer(sScreen2Renderer);
    if (sScreen2Window)
        SDL_DestroyWindow(sScreen2Window);
    sScreen2Texture = NULL;
    sScreen2Renderer = NULL;
    sScreen2Window = NULL;
    sScreen2MouseDown = false;
}

static void Screen2Open(void)
{
    int count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&count);
    const SDL_DisplayID main = SDL_GetDisplayForWindow(sWindow);
    SDL_DisplayID target = 0;

    // Another monitor if there is one; next to the game otherwise.
    for (int i = 0; displays && i < count; i++) {
        if (displays[i] != main) {
            target = displays[i];
            break;
        }
    }
    SDL_free(displays);

    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING,
                          "Fire Emblem: The Sacred Stones - second screen");
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, 512);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, 448);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
    if (target) {
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(target));
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(target));
    } else {
        int x = 0, y = 0, w = 0;
        SDL_GetWindowPosition(sWindow, &x, &y);
        SDL_GetWindowSize(sWindow, &w, NULL);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, x + w + 16);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, y);
    }
    sScreen2Window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (sScreen2Window)
        sScreen2Renderer = SDL_CreateRenderer(sScreen2Window, NULL);
    if (!sScreen2Renderer) {
        Port_Log("second window: %s", SDL_GetError());
        Screen2Close();
        return;
    }
    // The game's window sets the pace (vsync there, if any).
    SDL_SetRenderVSync(sScreen2Renderer, 0);
    SDL_RaiseWindow(sWindow);
}

static void Screen2Init(void)
{
}

static void Screen2Apply(void)
{
    if (sConfig.secondScreen != PORT_SCREEN2_OFF && !sScreen2Window)
        Screen2Open();
    else if (sConfig.secondScreen == PORT_SCREEN2_OFF && sScreen2Window)
        Screen2Close();
}

static void Screen2Present(void)
{
    int ww, wh, w, h;

    if (!sScreen2Renderer)
        return;
    if (!SDL_GetCurrentRenderOutputSize(sScreen2Renderer, &ww, &wh) || ww <= 0 || wh <= 0)
        return;
    Port_SecondScreenSize(ww, wh, &w, &h);
    if (!sScreen2Texture || w != sScreen2W || h != sScreen2H) {
        if (sScreen2Texture)
            SDL_DestroyTexture(sScreen2Texture);
        sScreen2Texture =
            SDL_CreateTexture(sScreen2Renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, w, h);
        if (!sScreen2Texture)
            return;
        SDL_SetTextureScaleMode(sScreen2Texture, SDL_SCALEMODE_NEAREST);
        sScreen2W = w;
        sScreen2H = h;
    }
    Port_SecondScreenRender(sScreen2Px, w, h, sConfig.secondScreen);
    SDL_UpdateTexture(sScreen2Texture, NULL, sScreen2Px, w * 4);

    // Aspect-correct, whole pixels when it fits.
    float scale = SDL_min((float)ww / w, (float)wh / h);
    if (scale >= 1.0f)
        scale = SDL_floorf(scale);
    sScreen2Dst = (SDL_FRect){ SDL_floorf((ww - w * scale) * 0.5f), SDL_floorf((wh - h * scale) * 0.5f), w * scale,
                               h * scale };
    SDL_SetRenderDrawColor(sScreen2Renderer, 0, 0, 0, 255);
    SDL_RenderClear(sScreen2Renderer);
    SDL_RenderTexture(sScreen2Renderer, sScreen2Texture, NULL, &sScreen2Dst);
    SDL_RenderPresent(sScreen2Renderer);
}

// Mouse (or touch) on the second window. Returns true if the event was its.
static bool Screen2Event(const SDL_Event* e)
{
    SDL_WindowID id;
    float x, y;
    int action;

    if (!sScreen2Window)
        return false;
    switch (e->type) {
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (e->window.windowID != SDL_GetWindowID(sScreen2Window))
            return false;
        Screen2Close();
        sConfig.secondScreen = PORT_SCREEN2_OFF;
        PortConfig_Save(&sConfig, sConfigPath);
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e->button.button != SDL_BUTTON_LEFT)
            return e->button.windowID == SDL_GetWindowID(sScreen2Window);
        id = e->button.windowID;
        x = e->button.x;
        y = e->button.y;
        action = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN ? PORT_TOUCH2_DOWN : PORT_TOUCH2_UP;
        break;
    case SDL_EVENT_MOUSE_MOTION:
        id = e->motion.windowID;
        x = e->motion.x;
        y = e->motion.y;
        action = PORT_TOUCH2_MOVE;
        break;
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        // Touch screens send mouse events too.
        return e->tfinger.windowID == SDL_GetWindowID(sScreen2Window);
    default:
        return false;
    }
    if (id != SDL_GetWindowID(sScreen2Window))
        return false;
    if (action == PORT_TOUCH2_MOVE && !sScreen2MouseDown)
        return true;
    sScreen2MouseDown = action != PORT_TOUCH2_UP;
    SDL_RenderCoordinatesFromWindow(sScreen2Renderer, x, y, &x, &y);
    if (sScreen2Dst.w > 0 && sScreen2Dst.h > 0)
        Screen2Touch((int)((x - sScreen2Dst.x) * sScreen2W / sScreen2Dst.w),
                     (int)((y - sScreen2Dst.y) * sScreen2H / sScreen2Dst.h), action);
    return true;
}

static void Screen2Shutdown(void)
{
    Screen2Close();
}

#endif // __ANDROID__

// ---- menu -----------------------------------------------------------------------

static void MenuQuit(void)
{
    Port_RequestQuit();
}

static void MenuToast(const char* text)
{
    Toast("%s", text);
}

static void MenuApplyConfig(void)
{
    if (!sAudio && sConfig.volume > 0) {
        OpenAudio();
        if (sAudio)
            SDL_PauseAudioStreamDevice(sAudio); // resumed when the menu closes
    }
    ApplyVideoConfig();
    if (sConfig.touchControls == PORT_TOUCH_ON)
        sTouchVisible = true;
    else if (sConfig.touchControls == PORT_TOUCH_OFF)
        sTouchVisible = false;
#if !defined(__ANDROID__) && !defined(__vita__)
    SDL_SetWindowFullscreen(sWindow, sConfig.fullscreen);
#endif
    Screen2Apply();
}

static void InitMenu(void)
{
    const PortMenuHost host = {
        .window = sWindow,
        .renderer = sRenderer,
        .config = &sConfig,
        .applyConfig = MenuApplyConfig,
        .saveState = SaveState,
        .loadState = LoadState,
        .stateInfo = StateInfo,
        .touchButtonCircle = TouchButtonCircle,
        .moveTouchButton = MoveTouchButton,
        .drawTouchPad = MenuDrawTouchPad,
        .toast = MenuToast,
        .quit = MenuQuit,
        .syncStatus = SyncStatus,
    };
    sMenuReady = PortMenu_Init(&host);
    if (!sMenuReady)
        Port_Log("options menu unavailable");
}

// Puts the game into the menu state (paused audio/rumble, input latched after).
static void BeginMenuSession(void)
{
    StopRumble();
    if (sAudio) {
        SDL_PauseAudioStreamDevice(sAudio);
        SDL_ClearAudioStream(sAudio);
    }
    PortMenu_Open();
}

// Saves settings.ini and returns the game to normal play.
static void FinishMenuSession(void)
{
    if (!PortConfig_Save(&sConfig, sConfigPath)) {
        Port_Log("can't write settings: %s", sConfigPath);
        Toast("Could not save settings.ini");
    }
    ApplyVideoConfig();
    if (sAudio)
        SDL_ResumeAudioStreamDevice(sAudio);
    for (int i = 0; i < MAX_FINGERS; i++)
        sFingers[i].down = false;
    sInputLatch = true;
    sFastForwardHeld = false;
#ifdef __vita__
    sFastForwardAxisHeld = false;
#endif
    sPrevValid = false;
    sAudioQueued = 0;
    sLastPresentNs = 0;
    sNextFrameNs = SDL_GetTicksNS();
}

// Runs the menu until it closes; the game is paused meanwhile.
static void RunMenu(void)
{
    BeginMenuSession();
    while (PortMenu_IsOpen() && !Port_QuitRequested()) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT ||
                (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && e.window.windowID == SDL_GetWindowID(sWindow))) {
                Port_RequestQuit();
                break;
            }
            if (e.type == SDL_EVENT_GAMEPAD_ADDED && !sGamepad)
                sGamepad = SDL_OpenGamepad(e.gdevice.which);
            PortMenu_HandleEvent(&e);
        }
        DrawScene(false, 1.0f);
        PortMenu_Render();
        SDL_RenderPresent(sRenderer);
        if (!VsyncWanted())
            SDL_Delay(16);
    }
    FinishMenuSession();
}

static void RunPendingState(void)
{
    if (sPendingState == 0)
        return;
    char error[128];
    const int slot = sPendingState > 0 ? sPendingState : -sPendingState;
    const bool load = sPendingState < 0;
    sPendingState = 0;
    if (load ? LoadState(slot, error, sizeof(error)) : SaveState(slot, error, sizeof(error))) {
        Toast(load ? "State %d loaded" : "State %d saved", slot);
        Port_Log(load ? "state %d loaded" : "state %d saved", slot);
    } else {
        Toast("State %d: %s", slot, error);
        Port_Log("state %d: %s", slot, error);
    }
}

void Port_HostFrameBoundary(void)
{
#ifdef FE8_TEST_HARNESS
    if (Harness_Active()) {
        Harness_Boundary();
        RunPendingState();
        // The scenario harness keeps driving game frames while the menu is
        // open, so menu steps and screen captures can run without blocking.
        if (sMenuRequested) {
            sMenuRequested = false;
            if (sMenuReady) {
                BeginMenuSession();
            }
        }
        return;
    }
#endif
    RunPendingState();
    if (sMenuRequested) {
        sMenuRequested = false;
        if (sMenuReady)
            RunMenu();
    }
}

// ---- host interface -------------------------------------------------------------

#if defined(_WIN32) || defined(__vita__)
int Port_HostSkipIntro(void)
{
    return sConfig.skipIntro;
}
#endif

#ifdef __vita__
// Free user/CDRAM/phycont memory, logged around renderer creation so a GXM
// allocation failure can be traced to whatever consumed the budget.
static void LogVitaMemory(const char* tag)
{
    SceKernelFreeMemorySizeInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (sceKernelGetFreeMemorySize(&info) >= 0)
        Port_Log("free memory (%s): user=%d cdram=%d phycont=%d", tag, info.size_user, info.size_cdram,
                 info.size_phycont);
}
#endif

#ifdef __vita__
// The system tells an app about a coming suspend or power-off through a power
// callback (the one hook that runs before the process is frozen; SDL's Vita
// backend never turns it into SDL_EVENT_*_BACKGROUND). It drains the save
// writer so everything the game already handed over is on the card.
static int VitaPowerCallback(int notifyId, int notifyCount, int powerInfo, void* common)
{
    (void)notifyCount;
    (void)common;
    Port_Log("power callback: id=%d info=0x%x, flushing saves", notifyId, (unsigned)powerInfo);
    Port_VitaWriteFlush();
    Port_VitaLogFlush();
    return 0;
}

static int VitaPowerThread(SceSize args, void* argp)
{
    (void)args;
    (void)argp;
    const SceUID cb = sceKernelCreateCallback("fe8_power_cb", 0, VitaPowerCallback, NULL);
    if (cb >= 0 && scePowerRegisterCallback(cb) >= 0) {
        for (;;)
            sceKernelDelayThreadCB(100000);
    }
    return 0;
}

static void VitaStartPowerCallback(void)
{
    const SceUID thread = sceKernelCreateThread("fe8_power", VitaPowerThread, 0x10000100, 16 * 1024, 0, 0, NULL);
    if (thread >= 0)
        sceKernelStartThread(thread, 0, NULL);
}
#endif

bool Port_HostInit(const PortHostConfig* cfg)
{
#ifdef __vita__
    LogVitaMemory("startup");
    VitaStartPowerCallback();
    // Apps start at the power-saving 333 MHz; the software PPU needs the full
    // clocks to hold 60 fps. Same values the system's own games run at.
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
    Port_Log("clocks: arm=%d bus=%d gpu=%d xbar=%d MHz", scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency(),
             scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency());
#endif
    const char* noAudio = SDL_getenv("FE8_NO_AUDIO");
    sNoAudio = noAudio && *noAudio && SDL_strcmp(noAudio, "0") != 0;
    sRomArgPath = NULL;
    bool scenarioArgs = false;
#ifdef FE8_TEST_HARNESS
    const char* scenarioPath = NULL;
    const char* scenarioOut = NULL;
    const char* scenarioSave = NULL;
#ifndef __vita__
    for (int i = 1; i < cfg->argc; i++) {
        if (SDL_strcmp(cfg->argv[i], "--scenario") == 0)
            scenarioArgs = true;
    }
    if (scenarioArgs) {
        for (int i = 1; i < cfg->argc; i++) {
            const char* option = cfg->argv[i];
            if (SDL_strcmp(option, "--no-audio") == 0 || SDL_strcmp(option, "--mute") == 0) {
                sNoAudio = true;
                continue;
            }
            const char* value = i + 1 < cfg->argc ? cfg->argv[i + 1] : "";
            if (!*value || SDL_strncmp(value, "--", 2) == 0) {
                Harness_Fail(2, "%s requires a value in scenario mode", option);
                return false;
            }
            const char** destination = NULL;
            if (SDL_strcmp(option, "--scenario") == 0)
                destination = &scenarioPath;
            else if (SDL_strcmp(option, "--out") == 0)
                destination = &scenarioOut;
            else if (SDL_strcmp(option, "--save") == 0)
                destination = &scenarioSave;
            else if (SDL_strcmp(option, "--rom") == 0)
                destination = &sRomArgPath;
            else {
                Harness_Fail(2, "%s conflicts with --scenario", option);
                return false;
            }
            if (*destination) {
                Harness_Fail(2, "%s can only be supplied once", option);
                return false;
            }
            *destination = value;
            i++;
        }
        if (!scenarioOut) {
            Harness_Fail(2, "--scenario requires --out");
            return false;
        }
    }
#endif
#endif
    if (!scenarioArgs) {
        for (int i = 1; i < cfg->argc; i++) {
            const char* arg = cfg->argv[i];
            if (SDL_strcmp(arg, "--no-audio") == 0 || SDL_strcmp(arg, "--mute") == 0)
                sNoAudio = true;
            else if (!sRomArgPath)
                sRomArgPath = arg;
        }
#ifdef FE8_TEST_HARNESS
#ifdef __vita__
        SceIoStat status;
        memset(&status, 0, sizeof(status));
        if (sceIoGetstat(VITA_TEST_DIR "/scenario.json", &status) >= 0) {
            scenarioPath = VITA_TEST_DIR "/scenario.json";
            scenarioOut = VITA_TEST_RUN_DIR;
        }
#endif
#endif
    }

#ifdef __vita__
    MakeVitaRegionLower(Port_RomRegionName(), sVitaRegion);
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(VITA_DATA_DIR, 0777);
#ifdef FE8_TEST_HARNESS
    sceIoMkdir(VITA_TEST_DIR, 0777);
    sceIoMkdir(VITA_TEST_RUN_DIR, 0777);
#endif
    // Keep SDL's touch-to-mouse events enabled (the default): the shared
    // ImGui Options menu receives pointer input through mouse events, while
    // in-game touch controls read SDL_EVENT_FINGER_* directly.
    SDL_SetHint(SDL_HINT_VITA_ENABLE_BACK_TOUCH, "0");
#endif

    SDL_InitFlags initFlags = SDL_INIT_VIDEO | SDL_INIT_GAMEPAD;
    if (!sNoAudio)
        initFlags |= SDL_INIT_AUDIO;
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    if (!SDL_Init(initFlags)) {
        Port_Log("SDL_Init: %s", SDL_GetError());
        return false;
    }

#ifdef __vita__
    LogVitaMemory("after SDL_Init");
    sPrefPath = SDL_strdup(VITA_DATA_DIR "/");
#else
    sPrefPath = SDL_GetPrefPath("fire-emblem-ss-recomp", "fe8");
#endif
    // Each region keeps its own save and ROM copy: on PC all builds share this
    // folder. The US build keeps the original names.
    const char* suffix = SDL_strcmp(Port_RomRegionName(), "US") == 0 ? "" : Port_RomRegionName();
    SDL_snprintf(sRegionSuffix, sizeof(sRegionSuffix), "%s%s", suffix[0] ? "_" : "", suffix);
    for (char* c = sRegionSuffix; *c; c++)
        *c = (char)SDL_tolower(*c);
#ifdef __vita__
    SDL_snprintf(sSavePath, sizeof(sSavePath), VITA_DATA_DIR "/fe8_%s.sav", sVitaRegion);
#else
    SDL_snprintf(sSavePath, sizeof(sSavePath), "%sfe8%s.sav", sPrefPath ? sPrefPath : "", sRegionSuffix);
#endif
    SDL_snprintf(sDataDir, sizeof(sDataDir), "%s", sPrefPath ? sPrefPath : "");
#ifdef FE8_TEST_HARNESS
    // Scenario runs keep settings.ini and save states in the run directory so
    // they never read or change the player's own files.
    if (scenarioPath)
        SDL_snprintf(sDataDir, sizeof(sDataDir), "%s/", scenarioOut);
#endif
    SDL_snprintf(sConfigPath, sizeof(sConfigPath), "%ssettings.ini", sDataDir);
    PortConfig_Defaults(&sConfig);
    if (!PortConfig_Load(&sConfig, sConfigPath))
        PortConfig_Save(&sConfig, sConfigPath); // first run: write the defaults
    Port_Log("settings: %s", sConfigPath);

#ifdef __vita__
    if (!SDL_CreateWindowAndRenderer("Fire Emblem: The Sacred Stones", VITA_SCREEN_W, VITA_SCREEN_H,
                                     SDL_WINDOW_FULLSCREEN, &sWindow, &sRenderer)) {
        Port_Log("SDL_CreateWindowAndRenderer: %s", SDL_GetError());
        LogVitaMemory("renderer failed");
        return false;
    }
    Port_Log("renderer: %s", SDL_GetRendererName(sRenderer));
    LogVitaMemory("after renderer");
#else
    const SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                  (sConfig.fullscreen ? SDL_WINDOW_FULLSCREEN : 0);
    const int startW = PortConfig_WideWidth(sConfig.widescreen == PORT_WIDE_AUTO ? PORT_WIDE_OFF : sConfig.widescreen, 1.5f);
    if (!SDL_CreateWindowAndRenderer("Fire Emblem: The Sacred Stones", startW * sConfig.windowScale,
                                     GBA_SCREEN_HEIGHT * sConfig.windowScale, flags, &sWindow, &sRenderer)) {
        Port_Log("SDL_CreateWindowAndRenderer: %s", SDL_GetError());
        return false;
    }
#endif
    if (!SetFrameWidth(GBA_SCREEN_WIDTH))
        return false;

    if (sConfig.volume > 0)
        OpenAudio();
    ApplyVideoConfig();

#ifdef __ANDROID__
    sTouchVisible = sConfig.touchControls != PORT_TOUCH_OFF;
#else
    sTouchVisible = sConfig.touchControls == PORT_TOUCH_ON;
#endif
    InitMenu();
    Screen2Init();
    Screen2Apply();
    sSyncLog = SDL_getenv("FE8_SYNC_LOG") != NULL;
    sNextFrameNs = SDL_GetTicksNS();
    sSyncLogNs = sNextFrameNs;
#ifdef __vita__
    sVitaStartNs = sNextFrameNs;
    Port_Log("host init: region=%s save=%s", sVitaRegion, sSavePath);
#endif
#ifdef FE8_VITA_TEST
    // Hardware performance runs may pace scenario runs in real time by staging
    // this file (the default scenario mode skips pacing). Decided before the
    // harness opens its trace so it can buffer it.
    {
        SceIoStat status;
        memset(&status, 0, sizeof(status));
        sPaceScenarios = sceIoGetstat(VITA_TEST_DIR "/realtime.txt", &status) >= 0;
        if (sPaceScenarios) {
            virtuappu_vita_paced = 1;
            Port_Log("scenario realtime pacing enabled");
            sRealSaves = sceIoGetstat(VITA_TEST_DIR "/realsaves.txt", &status) >= 0;
            if (sRealSaves)
                Port_Log("scenario real save writes enabled");
        }
    }
#endif
#if defined(__vita__) && defined(FE8_VITA_TEST)
    VitaLogStress();
#endif
#ifdef FE8_TEST_HARNESS
    if (scenarioPath) {
        if (Harness_Open(cfg->argv[0], scenarioPath, scenarioOut, scenarioSave) != 0)
            return false;
        // Scenario runs skip the host's frame pacing. Drop any VSync enabled
        // by settings before the first frame is presented.
        SDL_SetRenderVSync(sRenderer, 0);
        Port_Log("harness: %s -> %s", scenarioPath, scenarioOut);
    }
#endif
#ifdef FE8_VITA_TEST
    if (!Harness_Active())
        LoadInputScript();
#endif
    return true;
}

#if defined(__vita__) && defined(FE8_VITA_TEST)
bool Port_HostScenarioPaced(void)
{
    return sPaceScenarios;
}

bool Port_HostScenarioRealSaves(void)
{
    return sRealSaves;
}

void Port_HostPerfNoteSave(void)
{
    sRealSaveCount++;
}
#endif

#if defined(__vita__) && defined(FE8_VITA_TEST)
// Log stress check (staged as test/logstress.txt): four threads log numbered
// lines while flushing concurrently; tools/vita/deploy.py --check-log-stress
// verifies the log afterwards has every line exactly once, in order per thread.
enum { STRESS_THREADS = 4, STRESS_LINES = 300 };
static volatile int sStressDone;

static int VitaStressThread(SceSize args, void* argp)
{
    const int id = *(const int*)argp;
    (void)args;
    for (int n = 0; n < STRESS_LINES; n++) {
        Port_Log("stress t=%d n=%04d", id, n);
        if (n % 7 == id)
            Port_VitaLogFlush();
        if (n % 40 == 0)
            sceKernelDelayThread(1000);
    }
    __sync_fetch_and_add(&sStressDone, 1);
    return 0;
}

static void VitaLogStress(void)
{
    static int ids[STRESS_THREADS] = { 0, 1, 2, 3 };
    SceIoStat status;
    memset(&status, 0, sizeof(status));
    if (sceIoGetstat(VITA_TEST_DIR "/logstress.txt", &status) < 0)
        return;
    Port_Log("log stress begin threads=%d lines=%d", STRESS_THREADS, STRESS_LINES);
    Port_VitaLogFlush();
    for (int i = 0; i < STRESS_THREADS; i++) {
        const SceUID t = sceKernelCreateThread("fe8_stress", VitaStressThread, 100 + i, 16 * 1024, 0, 0, NULL);
        if (t >= 0)
            sceKernelStartThread(t, sizeof(int), &ids[i]);
        else
            __sync_fetch_and_add(&sStressDone, 1);
    }
    for (int i = 0; i < 20000 && sStressDone < STRESS_THREADS; i++) {
        Port_VitaLogFlush();
        sceKernelDelayThread(1000);
    }
    Port_Log("log stress end");
    Port_VitaLogFlush();
}
#endif

void Port_HostShutdown(void)
{
#ifdef __vita__
    Port_VitaWriteFlush();
#endif
#if defined(__vita__) && defined(FE8_VITA_TEST)
    Port_HostPerfWrite();
#endif
#ifdef FE8_TEST_HARNESS
    if (Harness_Active())
        Harness_Close();
#endif
    StopRumble();
    if (sHaptic)
        SDL_CloseHaptic(sHaptic);
    Screen2Shutdown();
    if (sMenuReady)
        PortMenu_Shutdown();
    for (int i = 0; i <= PORT_STATE_SLOTS; i++) {
        if (sThumbs[i])
            SDL_DestroyTexture(sThumbs[i]);
    }
    if (sMask)
        SDL_DestroyTexture(sMask);
    if (sPrevTexture)
        SDL_DestroyTexture(sPrevTexture);
    if (sEffectTarget)
        SDL_DestroyTexture(sEffectTarget);
    if (sAudio)
        SDL_DestroyAudioStream(sAudio);
    if (sGamepad)
        SDL_CloseGamepad(sGamepad);
    SDL_DestroyTexture(sTexture);
    SDL_DestroyRenderer(sRenderer);
    SDL_DestroyWindow(sWindow);
    SDL_free(sPrefPath);
    SDL_Quit();
}

static void OpenFirstGamepad(void)
{
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (ids && count > 0 && !sGamepad) {
        sGamepad = SDL_OpenGamepad(ids[0]);
        if (sGamepad)
            Port_Log("gamepad: %s", SDL_GetGamepadName(sGamepad));
    }
    SDL_free(ids);
}

static void HandleFinger(const SDL_TouchFingerEvent* e, bool down, bool pressed)
{
    int w, h;
    int slot = -1;
    OutputSize(&w, &h);
    for (int i = 0; i < MAX_FINGERS; i++) {
        if (sFingers[i].down && sFingers[i].id == e->fingerID) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (!down)
            return;
        for (int i = 0; i < MAX_FINGERS; i++) {
            if (!sFingers[i].down) {
                slot = i;
                break;
            }
        }
        if (slot < 0)
            return;
    }
    sFingers[slot].id = e->fingerID;
    sFingers[slot].down = down;
    sFingers[slot].x = e->x * (float)w;
    sFingers[slot].y = e->y * (float)h;
    if (pressed && sTouchVisible && TouchHit(PORT_TOUCH_MENU, sFingers[slot].x, sFingers[slot].y))
        sMenuRequested = true;
    if (sConfig.touchControls == PORT_TOUCH_AUTO)
        sTouchVisible = true;
}

static bool IsFastForwardButton(SDL_GamepadButton button)
{
    return button != SDL_GAMEPAD_BUTTON_INVALID && button == sConfig.bindings[PORT_INPUT_FAST_FORWARD].button;
}

#ifdef __vita__
// Fast-forward bound to an analog stick direction: active while past the same
// dead zone used for gameplay axis bindings.
static bool FastForwardAxisDown(void)
{
    const PortBinding* ff = &sConfig.bindings[PORT_INPUT_FAST_FORWARD];
    if (!sGamepad || ff->axis == SDL_GAMEPAD_AXIS_INVALID)
        return false;
    const int v = SDL_GetGamepadAxis(sGamepad, ff->axis);
    const int threshold = 32767 * sConfig.stickDeadzone / 100;
    return (ff->axisSign > 0 && v > threshold) || (ff->axisSign < 0 && v < -threshold);
}

// Hold uses the thresholded axis level; Toggle flips once per threshold
// crossing (not once per frame while the stick stays held).
static void UpdateVitaFastForwardAxis(bool axisBound, bool axisDown, bool* held)
{
    if (sConfig.fastForwardToggle) {
        if (axisBound && axisDown && !sFastForwardAxisHeld)
            sFastForwardOn = !sFastForwardOn;
    } else if (axisBound && axisDown) {
        *held = true;
    }
    sFastForwardAxisHeld = axisBound && axisDown;
}
#endif

#if defined(__vita__) && defined(FE8_TEST_HARNESS)
// Scenario press tokens x/X/y/Y simulate right-stick directions for the
// configured fast-forward axis binding on the Vita test target.
static bool HarnessFastForwardAxisDown(uint16_t keys)
{
    const PortBinding* ff = &sConfig.bindings[PORT_INPUT_FAST_FORWARD];
    if (ff->axisSign > 0) {
        if (ff->axis == SDL_GAMEPAD_AXIS_RIGHTX)
            return (keys & HARNESS_AXIS_RIGHTX_POS) != 0;
        if (ff->axis == SDL_GAMEPAD_AXIS_RIGHTY)
            return (keys & HARNESS_AXIS_RIGHTY_POS) != 0;
    } else if (ff->axisSign < 0) {
        if (ff->axis == SDL_GAMEPAD_AXIS_RIGHTX)
            return (keys & HARNESS_AXIS_RIGHTX_NEG) != 0;
        if (ff->axis == SDL_GAMEPAD_AXIS_RIGHTY)
            return (keys & HARNESS_AXIS_RIGHTY_NEG) != 0;
    }
    return false;
}
#endif

#ifdef __vita__
// Physical controller buttons as GBA key bits, independent of the user's
// remapping (used for menu and save-state combos).
static uint16_t GamepadComboKeys(SDL_Gamepad* pad)
{
    uint16_t keys = 0;
    if (!pad)
        return 0;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK))
        keys |= PORT_KEY_SELECT;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START))
        keys |= PORT_KEY_START;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER))
        keys |= PORT_KEY_L;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER))
        keys |= PORT_KEY_R;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP))
        keys |= PORT_KEY_UP;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN))
        keys |= PORT_KEY_DOWN;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT))
        keys |= PORT_KEY_LEFT;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT))
        keys |= PORT_KEY_RIGHT;
    const SDL_GamepadButton a = sConfig.bindings[PORT_INPUT_A].button;
    const SDL_GamepadButton b = sConfig.bindings[PORT_INPUT_B].button;
    if (a != SDL_GAMEPAD_BUTTON_INVALID && SDL_GetGamepadButton(pad, a))
        keys |= PORT_KEY_A;
    if (b != SDL_GAMEPAD_BUTTON_INVALID && SDL_GetGamepadButton(pad, b))
        keys |= PORT_KEY_B;
    return keys;
}
#endif

#if defined(__vita__) || defined(FE8_TEST_HARNESS)
// Controller combos, edge-triggered (Vita, and test harness): menu opens with
// L+R+Select on Vita (plus the existing Select+Start), L+R+Up saves a state and
// L+R+Down loads one. Scenario key presses use the same combos on every test
// build. Returns true while a combo is held, so it doesn't reach the game.
static bool UpdateControllerHotkeys(uint16_t keys, bool allowMenuCombo)
{
    const uint16_t lr = PORT_KEY_L | PORT_KEY_R;
    bool menu = false;
    bool save = false;
    bool load = false;

    if (allowMenuCombo) {
        if ((keys & lr) == lr && (keys & PORT_KEY_SELECT))
            menu = true;
        // Select+Start (not A+B+Select+Start: that is the game's soft reset).
        if ((keys & (PORT_KEY_SELECT | PORT_KEY_START)) == (PORT_KEY_SELECT | PORT_KEY_START) &&
            !(keys & (PORT_KEY_A | PORT_KEY_B)))
            menu = true;
    }
    if (!PortMenu_IsOpen()) {
        save = (keys & (lr | PORT_KEY_UP)) == (lr | PORT_KEY_UP);
        load = (keys & (lr | PORT_KEY_DOWN)) == (lr | PORT_KEY_DOWN);
    }
    if (menu && !sPrevMenuCombo)
        sMenuRequested = true;
    if (save && !sPrevSaveCombo)
        sPendingState = sStateSlot;
    if (load && !sPrevLoadCombo)
        sPendingState = -sStateSlot;
    sPrevMenuCombo = menu;
    sPrevSaveCombo = save;
    sPrevLoadCombo = load;
    return menu || save || load;
}
#endif

static bool PumpEvents(void)
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (Screen2Event(&e))
            continue;
#ifdef FE8_TEST_HARNESS
        // The scenario harness renders the menu in its normal frame loop;
        // pointer/touch events still go to ImGui while it is open.
        if (Harness_Active() && PortMenu_IsOpen()) {
            if (e.type == SDL_EVENT_QUIT)
                return false;
            if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && e.window.windowID == SDL_GetWindowID(sWindow))
                return false;
            if (e.type == SDL_EVENT_GAMEPAD_ADDED)
                OpenFirstGamepad();
            PortMenu_HandleEvent(&e);
            continue;
        }
#endif
        switch (e.type) {
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
            sMeasuredHz = 0;
            UpdateDisplaySync();
            break;
#ifdef __vita__
        case SDL_EVENT_TERMINATING:
        case SDL_EVENT_WILL_ENTER_BACKGROUND:
        case SDL_EVENT_DID_ENTER_BACKGROUND:
            // Suspending or being closed: everything the game saved must be
            // on the card before the system may freeze or kill the app.
            Port_FlushSave();
            Port_VitaWriteFlush();
            Port_VitaLogFlush();
            break;
#endif
        case SDL_EVENT_QUIT:
#ifdef __vita__
            Port_FlushSave();
            Port_VitaWriteFlush();
#endif
            return false;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            // With the second window open, closing the game's doesn't quit by itself.
            if (e.window.windowID == SDL_GetWindowID(sWindow))
                return false;
            break;
        case SDL_EVENT_KEY_DOWN:
            if (e.key.repeat)
                break;
            if (e.key.key == SDLK_F11) {
                sConfig.fullscreen = !sConfig.fullscreen;
                SDL_SetWindowFullscreen(sWindow, sConfig.fullscreen);
                PortConfig_Save(&sConfig, sConfigPath);
            } else if (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_F1 || e.key.key == SDLK_AC_BACK) {
                sMenuRequested = true;
            } else if (e.key.key == SDLK_F5) {
                sPendingState = sStateSlot;
            } else if (e.key.key == SDLK_F8) {
                sPendingState = -sStateSlot;
            } else if (sConfig.fastForwardToggle && e.key.scancode == sConfig.bindings[PORT_INPUT_FAST_FORWARD].key) {
                sFastForwardOn = !sFastForwardOn;
            }
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            OpenFirstGamepad();
            if (sConfig.touchControls == PORT_TOUCH_AUTO)
                sTouchVisible = false;
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (sGamepad && SDL_GetGamepadID(sGamepad) == e.gdevice.which) {
                SDL_CloseGamepad(sGamepad);
                sGamepad = NULL;
                OpenFirstGamepad();
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
            SDL_Gamepad* pad = SDL_GetGamepadFromID(e.gbutton.which);
            if (sConfig.touchControls == PORT_TOUCH_AUTO)
                sTouchVisible = false;
            if (e.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE)
                sMenuRequested = true;
            // Select+Start (not A+B+Select+Start: that is the game's soft reset).
            if (pad && (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK || e.gbutton.button == SDL_GAMEPAD_BUTTON_START) &&
                SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK) && SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START) &&
                !SDL_GetGamepadButton(pad, sConfig.bindings[PORT_INPUT_A].button) &&
                !SDL_GetGamepadButton(pad, sConfig.bindings[PORT_INPUT_B].button))
                sMenuRequested = true;
            if (sConfig.fastForwardToggle && IsFastForwardButton((SDL_GamepadButton)e.gbutton.button))
                sFastForwardOn = !sFastForwardOn;
            break;
        }
        case SDL_EVENT_FINGER_DOWN:
            HandleFinger(&e.tfinger, true, true);
            break;
        case SDL_EVENT_FINGER_MOTION:
            HandleFinger(&e.tfinger, true, false);
            break;
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            HandleFinger(&e.tfinger, false, false);
            break;
        default:
            break;
        }
    }
    return true;
}

// Did presenting wait for VSync lately? Pacing by VSync only works if it does
// (not with a hidden window, or a driver that ignores it).
static bool VsyncWorks(void)
{
    return VsyncWanted() && sRefreshNs > 0 && sVsyncScore > 0.5f;
}

static int CompareU32(const void* a, const void* b)
{
    const uint32_t x = *(const uint32_t*)a, y = *(const uint32_t*)b;
    return x < y ? -1 : x > y;
}

// While locked, checks that VSync really ticks at the reported rate (a phone
// may report its 120 Hz mode but give the app 60 Hz). Refreshes missed when a
// frame runs late only make intervals longer, so the lower quartile of the
// time between presents is the real refresh period.
static void CheckRefreshRate(uint64_t now)
{
    if (sLastPresentNs && now - sLastPresentNs < 200000000ull)
        sIntervals[sIntervalCount++] = (uint32_t)(now - sLastPresentNs);
    sLastPresentNs = now;
    if (sIntervalCount < (int)SDL_arraysize(sIntervals))
        return;
    sIntervalCount = 0;
    qsort(sIntervals, SDL_arraysize(sIntervals), sizeof(sIntervals[0]), CompareU32);
    const double hz = 1e9 / sIntervals[SDL_arraysize(sIntervals) / 4];
    if (SDL_fabs(hz - sRefreshHz) > sRefreshHz * 0.05) {
        Port_Log("VSync runs at %.2f Hz, not %.2f Hz", hz, sRefreshHz);
        sMeasuredHz = hz;
        UpdateDisplaySync();
    }
}

#ifdef __vita__
static void WaitTick(uint64_t frameNs);
static bool sVitaTickWaited; // this frame's tick wait already ran, before the flip

// On the Vita the GBA-clock wait runs just before the flip instead of after
// it. Waiting after left the present time at the mercy of the frame's work
// (a 4 ms game update moved the flip 4 ms later), so frames came out as
// 13/20 ms pairs; waiting before puts every flip on the 59.73 Hz tick.
static bool VitaTickBeforeFlip(void)
{
#ifdef FE8_TEST_HARNESS
    if (Harness_Active()) {
#ifdef FE8_VITA_TEST
        if (!sPaceScenarios)
            return false;
#else
        return false;
#endif
    }
#endif
    return !(sSyncDivisor && !FastForwarding()) && !sBlendActive;
}
#endif

// SDL_RenderPresent, watching whether it waited for the refresh. `start` is
// when drawing this frame began.
static bool Present(uint64_t start)
{
#ifdef __vita__
    if (!sVitaTickWaited && VitaTickBeforeFlip()) {
#ifdef FE8_VITA_TEST
        const uint64_t waitStart = SDL_GetTicksNS();
#endif
        sVitaTickWaited = true;
        WaitTick(FastForwarding() ? GBA_FRAME_NS / (uint64_t)sConfig.fastForwardSpeed : GBA_FRAME_NS);
        start = SDL_GetTicksNS();
#ifdef FE8_VITA_TEST
        sStageNs[PS_WAIT] += start - waitStart;
        sStageWaitInPresentNs += start - waitStart;
#endif
    }
#endif
#ifdef FE8_VITA_TEST
    STAGE_BEGIN();
#endif
    SDL_RenderPresent(sRenderer);
#ifdef FE8_VITA_TEST
    STAGE_END(PS_FLIP);
#endif
    const uint64_t now = SDL_GetTicksNS();
    const bool waited = now - start >= sRefreshNs / 4;
    sVsyncScore += ((waited ? 1.0f : 0.0f) - sVsyncScore) * 0.1f;
    if (sSyncDivisor && VsyncWorks() && !FastForwarding())
        CheckRefreshRate(now);
    else
        sLastPresentNs = 0;
    return waited;
}

#ifdef FE8_VITA_TEST
static void DumpFrame(const uint32_t* abgr, int width, int height)
{
    if (!sInputScript || sDumpCount >= 96)
        return;
    char path[128];
    snprintf(path, sizeof(path), VITA_DATA_DIR "/frame_%s_%03d.ppm", sVitaRegion, sDumpCount);
    SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd < 0)
        return;
    char hdr[32];
    int hl = snprintf(hdr, sizeof(hdr), "P6\n%d %d\n255\n", width, height);
    sceIoWrite(fd, hdr, (SceSize)hl);
    unsigned char row[PORT_MAX_SCREEN_WIDTH * 3];
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            uint32_t c = abgr[y * width + x];
            row[x * 3 + 0] = (unsigned char)((c >> 0) & 0xFF);
            row[x * 3 + 1] = (unsigned char)((c >> 8) & 0xFF);
            row[x * 3 + 2] = (unsigned char)((c >> 16) & 0xFF);
        }
        sceIoWrite(fd, row, (SceSize)(width * 3));
    }
    sceIoClose(fd);
    Port_Log("frame dump %s (%dx%d)", path, width, height);
    sDumpCount++;
}
#endif

#ifdef FE8_TEST_HARNESS
// Read the completed renderer output. The desktop renderer backbuffer holds
// DrawScene plus the ImGui overlay; on Vita the display queue must finish and
// the next framebuffer must be active before reading the displayed image.
static bool ReadRendererOutput(uint32_t** pixels, int* width, int* height)
{
    *pixels = NULL;
    *width = *height = 0;
#ifdef __vita__
    if (sceGxmDisplayQueueFinish() < 0) {
        SDL_SetError("Vita display queue did not finish");
        return false;
    }
    uint32_t* data = NULL;
    size_t capacity = 0;
    for (int attempt = 0; attempt < 12; ++attempt) {
        sceDisplayWaitVblankStart();
        SceDisplayFrameBuf fb;
        memset(&fb, 0, sizeof(fb));
        fb.size = sizeof(fb);
        if (sceDisplayGetFrameBuf(&fb, SCE_DISPLAY_SETBUF_IMMEDIATE) < 0 || !fb.base ||
            fb.width == 0 || fb.height == 0 || fb.pitch < fb.width)
            continue;
        const size_t count = (size_t)fb.width * (size_t)fb.height;
        if (count > capacity) {
            uint32_t* grown = realloc(data, count * sizeof(*data));
            if (!grown) {
                free(data);
                SDL_SetError("out of memory reading Vita display output");
                return false;
            }
            data = grown;
            capacity = count;
        }
        bool visible = false;
        for (uint32_t y = 0; y < fb.height; ++y) {
            memcpy(data + (size_t)y * fb.width,
                   (const uint32_t*)fb.base + (size_t)y * fb.pitch,
                   (size_t)fb.width * sizeof(*data));
            for (uint32_t x = 0; x < fb.width; ++x)
                visible |= (data[(size_t)y * fb.width + x] & 0xFFFFFFu) != 0;
        }
        if (visible) {
            *pixels = data;
            *width = (int)fb.width;
            *height = (int)fb.height;
            return true;
        }
    }
    free(data);
    SDL_SetError("Vita display readback returned a black frame");
    return false;
#else
    SDL_Surface* surface = SDL_RenderReadPixels(sRenderer, NULL);
    if (!surface)
        return false;
    SDL_Surface* converted = surface;
    if (surface->format != SDL_PIXELFORMAT_ABGR8888)
        converted = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_ABGR8888);
    bool ok = false;
    if (converted && converted->w > 0 && converted->h > 0 && SDL_LockSurface(converted)) {
        const size_t count = (size_t)converted->w * (size_t)converted->h;
        uint32_t* data = malloc(count * sizeof(*data));
        if (data) {
            for (int y = 0; y < converted->h; ++y)
                memcpy(data + (size_t)y * converted->w,
                       (const uint8_t*)converted->pixels + (size_t)y * converted->pitch,
                       (size_t)converted->w * sizeof(*data));
            bool visible = false;
            for (size_t i = 0; i < count && !visible; ++i)
                visible = (data[i] & 0xFFFFFFu) != 0;
            if (visible) {
                *pixels = data;
                *width = converted->w;
                *height = converted->h;
                ok = true;
            } else {
                SDL_SetError("renderer readback returned a black frame");
                free(data);
            }
        } else {
            SDL_SetError("out of memory reading renderer output");
        }
        SDL_UnlockSurface(converted);
    } else if (!converted) {
        // Keep SDL's conversion error.
    } else if (converted->w <= 0 || converted->h <= 0) {
        SDL_SetError("renderer readback returned an empty frame");
    }
    if (converted && converted != surface)
        SDL_DestroySurface(converted);
    SDL_DestroySurface(surface);
    return ok;
#endif
}
#endif

#ifdef FE8_VITA_TEST
void Port_HostPerfMark(int stage)
{
    const uint64_t now = SDL_GetTicksNS();
    switch (stage) {
    case PORT_PERF_START:
        sStageWaitInPresentNs = 0;
        if (sStageWaitEndNs)
            sStageNs[PS_GAME] += now - sStageWaitEndNs;
        sStageFrames++;
        break;
    case PORT_PERF_RENDERED:
        sStageNs[PS_RENDER] += now - sStageMarkNs;
        break;
    case PORT_PERF_AUDIO:
        sStageNs[PS_APU] += now - sStageMarkNs;
        break;
    case PORT_PERF_PRESENTED:
        sStageNs[PS_PRESENT] += now - sStageMarkNs - sStageWaitInPresentNs;
        break;
    case PORT_PERF_INPUT:
        sStageNs[PS_INPUT] += now - sStageMarkNs;
        break;
    }
    sStageMarkNs = now;
}

uint64_t Port_HostPerfNowNs(void)
{
    return SDL_GetTicksNS();
}

void Port_HostPerfAdd(int sub, uint64_t ns)
{
    if (sub == PORT_PERFSUB_PPU)
        sStageNs[PS_PPU] += ns;

}

static void StageWaitDone(uint64_t waitStart)
{
    sStageWaitEndNs = SDL_GetTicksNS();
    sStageNs[PS_WAIT] += sStageWaitEndNs - waitStart;
}

// One closed frame-time window. Windows are kept in memory and written to the
// log in one block at the end of the run: a log line costs ~30 ms on the Vita
// (open/append/close on the memory card), which would itself stall the frames
// and drain the audio queue being measured.
typedef struct PerfWindow {
    unsigned long long start, end, frames, slow;
    uint64_t totalNs, worstNs;
    unsigned dry, dropped;
    unsigned long long stageFrames, queuedSum, queuedMax;
    uint64_t stageNs[PS_COUNT];
    uint32_t profUs[3];
} PerfWindow;
typedef struct SlowFrame {
    unsigned long long index;
    uint32_t deltaUs, stageUs[PS_COUNT];
} SlowFrame;
static SlowFrame sSlowFrames[96];
static int sSlowFrameCount;
static uint64_t sSlowPrevStage[PS_COUNT];

enum { PERF_MAX_WINDOWS = 1024, PERF_STAGE_EVERY = 8 };
static PerfWindow sPerfWindows[PERF_MAX_WINDOWS];
static int sPerfWindowCount;
static unsigned sPerfWindowsLost;
// Audio underruns by the frame they happened in (the frame being presented).
typedef struct DryFrame {
    unsigned long long index;
    unsigned count;
} DryFrame;
static DryFrame sDryFrames[128];
static int sDryFrameCount;
static unsigned sDryFramesLost;

void Port_HostPerfFlush(void)
{
    if (sPerfFrames) {
        if (sPerfWindowCount < PERF_MAX_WINDOWS) {
            PerfWindow* w = &sPerfWindows[sPerfWindowCount++];
            w->start = sPerfStartFrame;
            w->end = sPerfLastFrame + 1;
            w->frames = sPerfFrames;
            w->slow = sPerfSlowFrames;
            w->totalNs = sPerfTotalNs;
            w->worstNs = sPerfWorstNs;
            w->dry = sVitaAudioDry;
            w->dropped = sVitaAudioDropped;
            w->stageFrames = sStageFrames;
            w->queuedSum = sStageQueuedSum;
            w->queuedMax = sStageQueuedMax;
            memcpy(w->stageNs, sStageNs, sizeof(sStageNs));
            for (int i = 0; i < 3; i++)
                w->profUs[i] = virtuappu_vita_prof_us[i];
        } else {
            sPerfWindowsLost++;
        }
    }
    memset(virtuappu_vita_prof_us, 0, sizeof(virtuappu_vita_prof_us));
    memset(sStageNs, 0, sizeof(sStageNs));
    memset(sSlowPrevStage, 0, sizeof(sSlowPrevStage));
    sStageFrames = sStageQueuedSum = sStageQueuedMax = 0;
    sPerfFrames = 0;
    sPerfTotalNs = 0;
    sPerfWorstNs = 0;
    sPerfSlowFrames = 0;
    sVitaAudioDry = 0;
    sVitaAudioDropped = 0;
}

// Writes every closed window to the log (one block) and starts over.
void Port_HostPerfWrite(void)
{
    static char text[PERF_MAX_WINDOWS * 170 + PERF_MAX_WINDOWS / PERF_STAGE_EVERY * 480 + 96 * 150 + 128 * 48 + 512];
    size_t len = 0;
    PerfWindow sum;
    int summed = 0;

    Port_HostPerfFlush();
    memset(&sum, 0, sizeof(sum));
    for (int i = 0; i < sPerfWindowCount; i++) {
        const PerfWindow* w = &sPerfWindows[i];
        len += (size_t)snprintf(text + len, sizeof(text) - len,
            "perf window: start=%llu end=%llu frames=%llu avg_frame_ms=%.2f worst_frame_ms=%.2f slow_frames=%llu dry=%u dropped=%u total_ms=%.3f\n",
            w->start, w->end, w->frames, (double)w->totalNs / 1e6 / (double)w->frames,
            (double)w->worstNs / 1e6, w->slow, w->dry, w->dropped, (double)w->totalNs / 1e6);
        sum.stageFrames += w->stageFrames;
        sum.queuedSum += w->queuedSum;
        if (w->queuedMax > sum.queuedMax)
            sum.queuedMax = w->queuedMax;
        for (int k = 0; k < PS_COUNT; k++)
            sum.stageNs[k] += w->stageNs[k];
        for (int k = 0; k < 3; k++)
            sum.profUs[k] += w->profUs[k];
        if (++summed == PERF_STAGE_EVERY || i == sPerfWindowCount - 1) {
            if (sum.stageFrames) {
                const double n = (double)sum.stageFrames * 1e6;
                len += (size_t)snprintf(text + len, sizeof(text) - len,
                    "perf stages: frames=%llu game=%.2f render=%.2f (ppu=%.2f bg=%.2f obj=%.2f composite=%.2f cpu-ms summed over threads) apu=%.2f present=%.2f (pump=%.2f upload=%.2f draw=%.2f flip=%.2f harness=%.2f copy=%.2f screen2=%.2f) input=%.2f wait=%.2f audio_queue_ms avg=%.1f max=%.1f mismatches=%u\n",
                    sum.stageFrames, sum.stageNs[PS_GAME] / n, sum.stageNs[PS_RENDER] / n, sum.stageNs[PS_PPU] / n,
                    sum.profUs[0] / (n / 1e3), sum.profUs[1] / (n / 1e3), sum.profUs[2] / (n / 1e3),
                    sum.stageNs[PS_APU] / n, sum.stageNs[PS_PRESENT] / n, sum.stageNs[PS_PUMP] / n,
                    sum.stageNs[PS_UPLOAD] / n, sum.stageNs[PS_DRAW] / n, sum.stageNs[PS_FLIP] / n,
                    sum.stageNs[PS_HARNESS] / n, sum.stageNs[PS_COPY] / n, sum.stageNs[PS_SCREEN2] / n,
                    sum.stageNs[PS_INPUT] / n, sum.stageNs[PS_WAIT] / n,
                    sum.queuedSum / (double)sum.stageFrames / 4.0 * 1000.0 / PORT_AUDIO_RATE,
                    sum.queuedMax / 4.0 * 1000.0 / PORT_AUDIO_RATE, virtuappu_vita_prof_mismatch);
            }
            memset(&sum, 0, sizeof(sum));
            summed = 0;
        }
    }
    for (int i = 0; i < sSlowFrameCount; i++) {
        const SlowFrame* f = &sSlowFrames[i];
        len += (size_t)snprintf(text + len, sizeof(text) - len,
            "perf slow frame: index=%llu delta_ms=%.2f game=%.2f render=%.2f apu=%.2f present=%.2f input=%.2f wait=%.2f\n",
            f->index, f->deltaUs / 1e3, f->stageUs[PS_GAME] / 1e3, f->stageUs[PS_RENDER] / 1e3,
            f->stageUs[PS_APU] / 1e3, f->stageUs[PS_PRESENT] / 1e3, f->stageUs[PS_INPUT] / 1e3,
            f->stageUs[PS_WAIT] / 1e3);
    }
    sSlowFrameCount = 0;
    for (int i = 0; i < sDryFrameCount; i++)
        len += (size_t)snprintf(text + len, sizeof(text) - len,
            "perf dry frame: index=%llu count=%u\n", sDryFrames[i].index, sDryFrames[i].count);
    sDryFrameCount = 0;
    if (sDryFramesLost)
        len += (size_t)snprintf(text + len, sizeof(text) - len, "perf dry frames lost: %u\n", sDryFramesLost);
    sDryFramesLost = 0;
    if (sRealSaveCount)
        len += (size_t)snprintf(text + len, sizeof(text) - len, "perf real saves: %u\n", sRealSaveCount);
    sRealSaveCount = 0;
    if (sPerfWindowsLost)
        len += (size_t)snprintf(text + len, sizeof(text) - len, "perf windows lost: %u\n", sPerfWindowsLost);
    sPerfWindowCount = 0;
    sPerfWindowsLost = 0;
    if (len)
        Port_VitaLogBlock(text, len);
}
#endif

#ifdef FE8_VITA_TEST
// One frame-time sample per game frame, indexed by Port_FrameCount() when the
// frame was presented: time since the previous frame was presented. A window holds the samples with
// start <= index < end, so windows closed on a trace event at frame E end at E.
static void PerfSample(void)
{
    const uint64_t now = SDL_GetTicksNS();
    const unsigned long long index = (unsigned long long)Port_FrameCount();

    if (sPerfPrevNs) {
        const uint64_t delta = now - sPerfPrevNs;
        if (delta > 20000000ull && sSlowFrameCount < (int)SDL_arraysize(sSlowFrames)) {
            SlowFrame* f = &sSlowFrames[sSlowFrameCount++];
            f->index = index;
            f->deltaUs = (uint32_t)(delta / 1000);
            for (int i = 0; i < PS_COUNT; i++)
                f->stageUs[i] = (uint32_t)((sStageNs[i] - sSlowPrevStage[i]) / 1000);
        }
        if (!sPerfFrames)
            sPerfStartFrame = index;
        sPerfTotalNs += delta;
        if (delta > sPerfWorstNs)
            sPerfWorstNs = delta;
        if (delta > 20000000ull)
            sPerfSlowFrames++;
        sPerfFrames++;
        sPerfLastFrame = index;
    }
    sPerfPrevNs = now;
    memcpy(sSlowPrevStage, sStageNs, sizeof(sSlowPrevStage));
    if (sPerfFrames >= 15)
        Port_HostPerfFlush();
}
#endif

bool Port_HostPresent(const uint32_t* abgr, int width, int height)
{
    const PortWideLayout layout = Port_WideLastLayout();
#ifdef FE8_VITA_TEST
    uint64_t stagePump = SDL_GetTicksNS();
#endif
    if (!PumpEvents())
        return false;
#ifdef FE8_VITA_TEST
    sStageNs[PS_PUMP] += SDL_GetTicksNS() - stagePump;
#endif
#ifdef FE8_TEST_HARNESS
    if (Harness_Active()) {
        const bool capture = Harness_CapturePending();
#ifdef FE8_VITA_TEST
        const uint64_t stageHarness = SDL_GetTicksNS();
#endif
        if (!Harness_Present(abgr, width, height))
            return false;
#ifdef FE8_VITA_TEST
        sStageNs[PS_HARNESS] += SDL_GetTicksNS() - stageHarness;
#endif
        const bool screenCapture = Harness_ScreenCapturePending();
#if defined(__vita__) && defined(FE8_VITA_TEST)
        // Real-time hardware runs present every frame so the GPU path is timed.
        if (!sPaceScenarios && (Port_FrameCount() % 4) != 0 && !capture && !screenCapture)
            return true;
#else
        if ((Port_FrameCount() % 4) != 0 && !capture && !screenCapture)
            return true;
#endif
#ifdef FE8_VITA_TEST
        const uint64_t stageCopy = SDL_GetTicksNS();
#endif
        if (!SetFrameWidth(width))
            return false;
        memcpy(sLastFrame, abgr, (size_t)width * GBA_SCREEN_HEIGHT * sizeof(uint32_t));
        sLastLayout = layout;
        sBlendActive = false;
        sPrevValid = false;
#ifdef FE8_VITA_TEST
        sStageNs[PS_COPY] += SDL_GetTicksNS() - stageCopy;
        const uint64_t stageUp = SDL_GetTicksNS();
#endif
        SDL_UpdateTexture(sTexture, NULL, abgr, width * (int)sizeof(uint32_t));
        sFrameShownNs = SDL_GetTicksNS();
#ifdef FE8_VITA_TEST
        sStageNs[PS_UPLOAD] += sFrameShownNs - stageUp;
#endif
        DrawScene(true, 1.0f);
#ifdef FE8_VITA_TEST
        sStageNs[PS_DRAW] += SDL_GetTicksNS() - sFrameShownNs;
#endif
#ifdef FE8_TEST_HARNESS
        if (Harness_Active() && PortMenu_IsOpen()) {
            PortMenu_SetTestKeys(Harness_Keys());
            PortMenu_Render();
            if (!PortMenu_IsOpen())
                FinishMenuSession();
        } else if (PortMenu_IsOpen()) {
            PortMenu_Render();
        }
#else
        if (PortMenu_IsOpen())
            PortMenu_Render();
#endif
        bool presented = false;
#ifdef __vita__
        if (screenCapture) {
            // The Vita GXM readback reads the display buffer, so present the
            // finished frame before capturing it.
            Present(sFrameShownNs);
            presented = true;
        }
#endif
        if (screenCapture) {
            uint32_t* pixels = NULL;
            int pixelsW = 0, pixelsH = 0;
            if (!ReadRendererOutput(&pixels, &pixelsW, &pixelsH)) {
                Harness_Fail(5, "presented screen capture failed: %s", SDL_GetError());
                return false;
            }
            Harness_CaptureScreen(pixels, pixelsW, pixelsH);
            free(pixels);
        }
        if (!presented)
            Present(sFrameShownNs);
#ifdef FE8_VITA_TEST
        const uint64_t stageS2 = SDL_GetTicksNS();
#endif
        Screen2Present();
#ifdef FE8_VITA_TEST
        sStageNs[PS_SCREEN2] += SDL_GetTicksNS() - stageS2;
        PerfSample();
#endif
        return !Harness_Status();
    }
#endif
#ifdef FE8_VITA_TEST
    if (sInputScript && (sHostFrames == 0 || (sHostFrames % 600) == 0 || sHostFrames == 2400 ||
            sHostFrames == 3000 ||
            (sSnapSet && sHostFrames >= sSnapStart && sHostFrames <= sSnapEnd &&
                ((sHostFrames - sSnapStart) % sSnapStep) == 0))) {
        DumpFrame(abgr, width, height);
    }
#endif

    if (!SetFrameWidth(width))
        return false;
    // Frame blending keeps the previous frame in a second texture. Only on
    // screens clearly faster than the GBA (at 60 Hz there is nothing to mix).
    sBlendActive = sConfig.frameBlend && sPrevTexture && !sSyncDivisor && !FastForwarding() && sRefreshNs > 0 &&
                   sRefreshNs < GBA_FRAME_NS * 9 / 10 && VsyncWorks();
    if (sBlendActive && layout.panelWidth == sLastLayout.panelWidth && layout.mode == sLastLayout.mode &&
        layout.resetSerial == sLastLayout.resetSerial && layout.overlay == sLastLayout.overlay) {
        SDL_Texture* t = sPrevTexture;
        sPrevTexture = sTexture;
        sTexture = t;
        sPrevValid = true;
    } else {
        sPrevValid = false;
    }
    memcpy(sLastFrame, abgr, (size_t)width * GBA_SCREEN_HEIGHT * sizeof(uint32_t));
    sLastLayout = layout;
#ifdef FE8_VITA_TEST
    const uint64_t stageUp2 = SDL_GetTicksNS();
#endif
    SDL_UpdateTexture(sTexture, NULL, abgr, width * (int)sizeof(uint32_t));
#ifdef FE8_VITA_TEST
    sStageNs[PS_UPLOAD] += SDL_GetTicksNS() - stageUp2;
#endif
    (void)height;
    // "auto" widescreen follows the window (the next frame uses it).
#ifdef FE8_TEST_HARNESS
    if (!Harness_Active() && sConfig.widescreen == PORT_WIDE_AUTO)
#else
    if (sConfig.widescreen == PORT_WIDE_AUTO)
#endif
        Port_WideSetWidth(WantedFrameWidth());
    sFrameShownNs = SDL_GetTicksNS();
    DrawScene(true, sBlendActive ? PortPacing_BlendAlpha(sFrameShownNs + sRefreshNs, sFrameShownNs, GBA_FRAME_NS)
                                 : 1.0f);
#ifdef FE8_VITA_TEST
    sStageNs[PS_DRAW] += SDL_GetTicksNS() - sFrameShownNs;
#endif
    Present(sFrameShownNs);
    Screen2Present();
#ifdef FE8_VITA_TEST
    PerfSample();
#endif
    return true;
}

// Shows the current game frame again for one more refresh. Returns false if
// presenting did not wait for VSync.
static bool PresentAgain(void)
{
    const uint64_t start = SDL_GetTicksNS();
    const float blend = sBlendActive ? PortPacing_BlendAlpha(start + sRefreshNs, sFrameShownNs, GBA_FRAME_NS) : 1.0f;

    DrawScene(true, blend);
    return Present(start);
}

uint16_t Port_HostPollKeys(void)
{
#ifdef FE8_TEST_HARNESS
    if (Harness_Active()) {
        const uint16_t rawKeys = Harness_Keys();
        const uint16_t keys = rawKeys & PORT_KEY_MASK;
        if (PortMenu_IsOpen())
            return 0; // game stays paused while the scenario drives the menu
#ifdef __vita__
        {
            bool held = false;
            const PortBinding* ff = &sConfig.bindings[PORT_INPUT_FAST_FORWARD];
            UpdateVitaFastForwardAxis(ff->axis != SDL_GAMEPAD_AXIS_INVALID,
                                      HarnessFastForwardAxisDown(rawKeys), &held);
            sFastForwardHeld = held;
        }
#endif
        if (UpdateControllerHotkeys(keys, true))
            sInputLatch = true;
        if (sInputLatch) {
            if (keys != 0)
                return 0;
            sInputLatch = false;
        }
#ifdef FE8_VITA_TEST
        LogFastForwardState();
#endif
        return keys;
    }
#endif
    const bool* kb = SDL_GetKeyboardState(NULL);
    uint16_t keys = 0;

    for (int k = 0; k < PORT_INPUT_GBA_COUNT; k++) {
        const PortBinding* b = &sConfig.bindings[k];
        bool down = false;
        if (b->key != SDL_SCANCODE_UNKNOWN && kb[b->key])
            down = true;
        if (sGamepad && b->button != SDL_GAMEPAD_BUTTON_INVALID && SDL_GetGamepadButton(sGamepad, b->button))
            down = true;
        if (sGamepad && b->axis != SDL_GAMEPAD_AXIS_INVALID) {
            const int v = SDL_GetGamepadAxis(sGamepad, b->axis);
            const int threshold = 32767 * sConfig.stickDeadzone / 100;
            if ((b->axisSign > 0 && v > threshold) || (b->axisSign < 0 && v < -threshold))
                down = true;
        }
        if (down)
            keys |= (uint16_t)(1u << k);
    }

    {
        const PortBinding* ff = &sConfig.bindings[PORT_INPUT_FAST_FORWARD];
        bool held = (ff->key != SDL_SCANCODE_UNKNOWN && kb[ff->key]) ||
                    (sGamepad && ff->button != SDL_GAMEPAD_BUTTON_INVALID && SDL_GetGamepadButton(sGamepad, ff->button));
#ifdef __vita__
        // The Vita has no clickable R3 stick, so Controls also offers analog
        // stick directions. Hold uses the axis level; Toggle flips once per
        // threshold crossing instead of repeating while held.
        UpdateVitaFastForwardAxis(ff->axis != SDL_GAMEPAD_AXIS_INVALID, FastForwardAxisDown(), &held);
#endif
        sFastForwardHeld = held;
    }

#ifdef __vita__
    if (UpdateControllerHotkeys(GamepadComboKeys(sGamepad), true))
        sInputLatch = true;
#endif

    keys |= TouchKeys();

#ifdef FE8_VITA_TEST
    keys |= ScriptedKeys(sHostFrames);
#endif

    // After the menu closes, the buttons that closed it may still be held:
    // the game only sees input again once everything was released.
    if (sInputLatch) {
        if (keys != 0)
            return 0;
        sInputLatch = false;
    }

    // Opposite directions can't be held on a real d-pad; the game misbehaves.
    if ((keys & (PORT_KEY_LEFT | PORT_KEY_RIGHT)) == (PORT_KEY_LEFT | PORT_KEY_RIGHT))
        keys &= ~(PORT_KEY_LEFT | PORT_KEY_RIGHT);
    if ((keys & (PORT_KEY_UP | PORT_KEY_DOWN)) == (PORT_KEY_UP | PORT_KEY_DOWN))
        keys &= ~(PORT_KEY_UP | PORT_KEY_DOWN);
#ifdef __vita__
    if (keys != sLastKeys) {
        sLastKeys = keys;
        Port_Log("input keys=0x%03x", (unsigned)keys);
    }
#endif
#ifdef FE8_VITA_TEST
    LogFastForwardState();
#endif
    return keys;
}

void Port_HostQueueAudio(const int16_t* samples, int frames)
{
    // At most ~100 ms queued: in fast-forward (or if the device falls behind)
    // the extra sound is dropped instead of building up a delay.
    const int maxQueued = PORT_AUDIO_RATE / 10 * 4;

#ifdef FE8_VITA_TEST
    if (frames > 0) {
        for (int i = 0; i < frames * 2; i++) {
            int v = samples[i];
            unsigned mag = (unsigned)(v < 0 ? -v : v);
            if (mag > sAudioPeak)
                sAudioPeak = mag;
            sAudioAbsSum += mag;
        }
        sAudioSampleCount += (unsigned long long)frames * 2;
    }
#endif

    if (!sAudio || frames <= 0)
        return;
#ifdef __vita__
    {
        // The device drains the stream in whole buffers, and the Vita's frames
        // take a large share of the 16.7 ms budget, so a frame that runs a
        // little late would find the queue empty and click. Start with a few
        // frames of silence so the queue always holds a cushion.
        static bool sPrimed;
        if (!sPrimed) {
            sPrimed = true;
            static const int16_t silence[2 * 800 * 3];
            SDL_PutAudioStreamData(sAudio, silence, (int)sizeof(silence));
        }
    }
#endif
    const int queuedBefore = SDL_GetAudioStreamQueued(sAudio);
#ifdef FE8_VITA_TEST
    if (queuedBefore > 0) {
        sStageQueuedSum += (unsigned long long)queuedBefore;
        if ((unsigned long long)queuedBefore > sStageQueuedMax)
            sStageQueuedMax = (unsigned long long)queuedBefore;
    }
#endif
    if (sSyncLog) {
        sAudioDry += queuedBefore == 0;
        sAudioDropped += queuedBefore > maxQueued;
    }
#ifdef FE8_VITA_TEST
    if (queuedBefore == 0) {
        sVitaAudioDry++;
        const unsigned long long frame = (unsigned long long)Port_FrameCount();
        if (sDryFrameCount && sDryFrames[sDryFrameCount - 1].index == frame)
            sDryFrames[sDryFrameCount - 1].count++;
        else if (sDryFrameCount < (int)SDL_arraysize(sDryFrames))
            sDryFrames[sDryFrameCount++] = (DryFrame){ frame, 1 };
        else
            sDryFramesLost++;
    }
    if (queuedBefore > maxQueued)
        sVitaAudioDropped++;
#endif
    if (queuedBefore > maxQueued)
        return;
    SDL_PutAudioStreamData(sAudio, samples, frames * 4);

    // Locked to the display, the game makes sound a little faster than real
    // time: play it that much faster, nudged to keep the queue at its target.
    if (sSyncDivisor && !FastForwarding()) {
        const int queued = SDL_GetAudioStreamQueued(sAudio);
        if (queued >= 0)
            sAudioQueued += (queued / 4.0 - sAudioQueued) * 0.05;
        SetAudioRatio(PortPacing_AudioRatio(sSyncSpeed, sAudioQueued, AudioTarget()));
    }
}

static void LogSyncStats(void)
{
    const uint64_t now = SDL_GetTicksNS();
    sSyncLogFrames++;
    if (now - sSyncLogNs < 5000000000ull)
        return;
    Port_Log("pacing: %.3f game fps, sound queue %.1f ms (target %.1f), ratio %.5f, ran dry %d, dropped %d, %s",
             sSyncLogFrames * 1e9 / (double)(now - sSyncLogNs),
             sAudio ? SDL_GetAudioStreamQueued(sAudio) / 4.0 / PORT_AUDIO_RATE * 1000 : 0.0,
             AudioTarget() / PORT_AUDIO_RATE * 1000, sAudioRatio, sAudioDry, sAudioDropped,
             sSyncDivisor ? "locked to the display" : sBlendActive ? "blending" : "GBA clock");
    sSyncLogNs = now;
    sSyncLogFrames = 0;
    sAudioDry = sAudioDropped = 0;
}

// Sleeps until the next tick of a `frameNs` clock.
static void WaitTick(uint64_t frameNs)
{
    const uint64_t now = SDL_GetTicksNS();

    sNextFrameNs += frameNs;
    if (sNextFrameNs > now) {
#ifdef __vita__
        // SDL_DelayPrecise overshoots by 3+ ms here (the kernel sleeps in
        // coarse steps), which turned one frame in fifteen into 20 ms. Sleep
        // until ~4 ms before the tick and spin the rest.
        const uint64_t slackNs = 4000000ull;
        if (sNextFrameNs - now > slackNs + 1000000ull)
            sceKernelDelayThread((SceUInt32)((sNextFrameNs - now - slackNs) / 1000ull));
        while (SDL_GetTicksNS() < sNextFrameNs) {
        }
#else
        SDL_DelayPrecise(sNextFrameNs - now);
#endif
    } else if (now - sNextFrameNs > 4 * GBA_FRAME_NS) {
        sNextFrameNs = now; // fell far behind (debugger, app suspended): resync
    }
}

// Locked to the display: VSync paces the game (presenting waited for the
// refresh). If it does not wait (hidden window, driver that ignores VSync),
// a clock at the display's rate takes over.
static void WaitLocked(void)
{
    for (int i = 1; i < sSyncDivisor; i++)
        PresentAgain();
    if (VsyncWorks())
        sNextFrameNs = SDL_GetTicksNS();
    else
        WaitTick(sSyncFrameNs);
}

#ifdef __vita__
static void VitaAfterFrame(void)
{
    sHostFrames++;
    if (sHostFrames == 1) {
        sVitaStartNs = SDL_GetTicksNS();
        Port_Log("host frames=1");
#ifdef FE8_VITA_TEST
        Port_Log("audio window: peak=%u avg=%llu samples=%llu",
            sAudioPeak,
            sAudioSampleCount ? sAudioAbsSum / sAudioSampleCount : 0,
            sAudioSampleCount);
        sAudioPeak = 0;
        sAudioAbsSum = 0;
        sAudioSampleCount = 0;
#endif
    } else if ((sHostFrames % 600) == 0) {
        const uint64_t now = SDL_GetTicksNS();
        const double seconds = (double)(now - sVitaStartNs) / 1e9;
        const double fps = seconds > 0.0 ? (double)(sHostFrames - 1) / seconds : 0.0;
        Port_Log("host frames=%llu fps=%.2f", (unsigned long long)sHostFrames, fps);
#ifdef FE8_VITA_TEST
        Port_Log("audio window: peak=%u avg=%llu samples=%llu",
            sAudioPeak,
            sAudioSampleCount ? sAudioAbsSum / sAudioSampleCount : 0,
            sAudioSampleCount);
        sAudioPeak = 0;
        sAudioAbsSum = 0;
        sAudioSampleCount = 0;
#endif
    }
}
#endif

static void WaitFrameBody(void)
{
#ifdef FE8_TEST_HARNESS
    if (Harness_Active()) {
#ifdef FE8_VITA_TEST
        if (!sPaceScenarios)
            return;
#else
        return;
#endif
    }
#endif
#ifdef __vita__
    if (sVitaTickWaited) {
        // The tick wait already ran before the flip.
        sVitaTickWaited = false;
        if (sSyncLog)
            LogSyncStats();
        VitaAfterFrame();
        return;
    }
#endif
    const bool fast = FastForwarding();
    const uint64_t frameNs = fast ? GBA_FRAME_NS / (uint64_t)sConfig.fastForwardSpeed : GBA_FRAME_NS;

    if (sSyncLog)
        LogSyncStats();
    if (sSyncDivisor && !fast) {
        WaitLocked();
#ifdef __vita__
        VitaAfterFrame();
#endif
        return;
    }
    // Frame blending: show the in-between refreshes until the next game frame.
    if (sBlendActive) {
        while (SDL_GetTicksNS() + sRefreshNs <= sNextFrameNs + frameNs) {
            if (!PresentAgain())
                break;
        }
    }

    WaitTick(frameNs);
#ifdef __vita__
    VitaAfterFrame();
#endif
}

void Port_HostWaitFrame(void)
{
#ifdef FE8_VITA_TEST
    const uint64_t waitStart = SDL_GetTicksNS();
    WaitFrameBody();
    StageWaitDone(waitStart);
#else
    WaitFrameBody();
#endif
}

// ---- ROM selection ----------------------------------------------------------------

static char sRomCachePath[1024];
#ifndef __vita__
static SDL_AtomicInt sDialogState; // 0 idle, 1 open, 2 done
static char sPickedPath[2048];

static void SDLCALL OnRomPicked(void* userdata, const char* const* files, int filter)
{
    (void)userdata;
    (void)filter;
    sPickedPath[0] = '\0';
    if (files && files[0])
        SDL_strlcpy(sPickedPath, files[0], sizeof(sPickedPath));
    SDL_SetAtomicInt(&sDialogState, 2);
}
#endif

static uint8_t* LoadWholeFile(const char* path, size_t* size)
{
#ifdef __vita__
    SceIoStat st;
    memset(&st, 0, sizeof(st));
    if (sceIoGetstat(path, &st) < 0) {
        Port_Log("file missing: %s", path);
        return NULL;
    }
    if (st.st_size <= 0 || st.st_size > 32 * 1024 * 1024) {
        Port_Log("file has invalid size %lld: %s", (long long)st.st_size, path);
        return NULL;
    }
    const size_t len = (size_t)st.st_size;
    uint8_t* buf = (uint8_t*)malloc(len ? len : 1);
    if (!buf)
        return NULL;
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) {
        Port_Log("cannot open %s: 0x%08x", path, (unsigned)fd);
        free(buf);
        return NULL;
    }
    size_t got = 0;
    while (got < len) {
        SceSSize n = sceIoRead(fd, buf + got, (SceSize)(len - got));
        if (n <= 0) {
            Port_Log("read failed for %s at %u: %d", path, (unsigned)got, (int)n);
            sceIoClose(fd);
            free(buf);
            return NULL;
        }
        got += (size_t)n;
    }
    sceIoClose(fd);
    *size = len;
    Port_Log("ROM file: %s (%u bytes)", path, (unsigned)len);
    return buf;
#else
    size_t len = 0;
    void* data = SDL_LoadFile(path, &len);
    if (!data)
        return NULL;
    // Hand back a malloc'd buffer (the port frees it with free()).
    uint8_t* copy = malloc(len ? len : 1);
    if (copy)
        memcpy(copy, data, len);
    SDL_free(data);
    *size = len;
    return copy;
#endif
}

#ifndef __vita__
// The first .gba file in the AppImage's folder that is this build's ROM.
static uint8_t* FindRomNextToAppImage(size_t* size)
{
    const char* appImage = SDL_getenv("APPIMAGE");
    char dir[1024];
    int count = 0;
    uint8_t* found = NULL;

    if (!appImage || !*appImage)
        return NULL;
    SDL_strlcpy(dir, appImage, sizeof(dir));
    char* slash = SDL_strrchr(dir, '/');
    if (!slash)
        return NULL;
    slash[1] = '\0';

    char** files = SDL_GlobDirectory(dir, "*.gba", SDL_GLOB_CASEINSENSITIVE, &count);
    for (int i = 0; files && i < count && !found; i++) {
        char path[2048];
        SDL_snprintf(path, sizeof(path), "%s%s", dir, files[i]);
        uint8_t* data = LoadWholeFile(path, size);
        if (!data)
            continue;
        if (Port_CheckRom(data, *size) == PORT_ROM_OK) {
            Port_Log("ROM: %s", path);
            found = data;
        } else {
            free(data);
        }
    }
    SDL_free(files);
    return found;
}
#endif

static void DrawRomScreen(const char* error)
{
    float scale;
    int w, h;

    SDL_GetWindowSizeInPixels(sWindow, &w, &h);
#ifdef __vita__
    scale = (float)h / 260.0f;
#else
    scale = (float)h / 200.0f;
#endif
    if (scale < 1.0f)
        scale = 1.0f;
    SDL_SetRenderLogicalPresentation(sRenderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_SetRenderScale(sRenderer, scale, scale);
    SDL_SetRenderDrawColor(sRenderer, 8, 8, 24, 255);
    SDL_RenderClear(sRenderer);

    SDL_SetRenderDrawColor(sRenderer, 255, 255, 255, 255);
    SDL_RenderDebugText(sRenderer, 8, 8, "Fire Emblem: The Sacred Stones");
#ifdef __vita__
    SDL_SetRenderDrawColor(sRenderer, 255, 180, 120, 255);
    SDL_RenderDebugText(sRenderer, 8, 28, error ? "The ROM file was rejected:" : "ROM file missing or unreadable:");
    if (error) {
        SDL_SetRenderDrawColor(sRenderer, 255, 120, 120, 255);
        SDL_RenderDebugText(sRenderer, 8, 40, error);
    }
    SDL_SetRenderDrawColor(sRenderer, 180, 180, 200, 255);
    SDL_RenderDebugText(sRenderer, 8, 60, "Copy your own game ROM to:");
    SDL_RenderDebugText(sRenderer, 8, 72, sRomCachePath);
    SDL_RenderDebugText(sRenderer, 8, 92, "Expected SHA-1:");
    SDL_RenderDebugText(sRenderer, 8, 104, Port_RomExpectedSha1());
    SDL_RenderDebugText(sRenderer, 8, 132, "Restart the game after adding the ROM.");
    SDL_SetRenderDrawColor(sRenderer, 255, 255, 255, 255);
    SDL_RenderDebugText(sRenderer, 8, 156, "Press B or Start to exit.");
#else
    SDL_SetRenderDrawColor(sRenderer, 180, 180, 200, 255);
    SDL_RenderDebugText(sRenderer, 8, 28, "Choose your own ROM dump:");
    SDL_RenderDebugTextFormat(sRenderer, 8, 40, "Fire Emblem: The Sacred Stones (%s)", Port_RomRegionName());
    SDL_RenderDebugText(sRenderer, 8, 60, "Press A / Enter or tap to browse.");
    SDL_RenderDebugText(sRenderer, 8, 72, "Press B / Esc to quit.");
    if (SDL_getenv("APPIMAGE"))
        SDL_RenderDebugText(sRenderer, 8, 92, "Or put the .gba next to the AppImage and restart.");
    if (error) {
        SDL_SetRenderDrawColor(sRenderer, 255, 120, 120, 255);
        SDL_RenderDebugText(sRenderer, 8, 96, error);
    }
    SDL_SetRenderDrawColor(sRenderer, 120, 120, 140, 255);
    SDL_RenderDebugText(sRenderer, 8, 120, "SHA-1:");
    SDL_RenderDebugText(sRenderer, 8, 132, Port_RomExpectedSha1());
#endif

    SDL_SetRenderScale(sRenderer, 1.0f, 1.0f);
    SDL_RenderPresent(sRenderer);
    ApplyVideoConfig();
}

uint8_t* Port_HostLoadRom(size_t* size, const char* error)
{
#ifdef __vita__
    SDL_snprintf(sRomCachePath, sizeof(sRomCachePath), "%sfe8_%s.gba", sPrefPath ? sPrefPath : "", sVitaRegion);
    if (!error) {
        const char* candidates[2] = { sRomArgPath, sRomCachePath };
        for (int i = 0; i < 2; i++) {
            if (!candidates[i] || !*candidates[i])
                continue;
            uint8_t* data = LoadWholeFile(candidates[i], size);
            if (data) {
                Port_Log("ROM: %s", candidates[i]);
                return data;
            }
        }
        Port_Log("ROM missing: %s", sRomCachePath);
    }
    // Friendly error screen; there is no file picker on Vita.
    const uint64_t started = SDL_GetTicksNS();
    for (;;) {
        SDL_Event e;
        DrawRomScreen(error);
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT)
                return NULL;
            if (e.type == SDL_EVENT_GAMEPAD_ADDED)
                OpenFirstGamepad();
            if (e.type == SDL_EVENT_KEY_DOWN) {
                if (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK || e.key.key == SDLK_B ||
                    e.key.key == SDLK_BACKSPACE)
                    return NULL;
            } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                if (e.gbutton.button == sConfig.bindings[PORT_INPUT_B].button ||
                    e.gbutton.button == SDL_GAMEPAD_BUTTON_START)
                    return NULL;
            } else if (e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                return NULL;
            }
        }
        if (SDL_GetTicksNS() - started >= 5000000000ull)
            return NULL;
        SDL_Delay(16);
    }
#else
    static const SDL_DialogFileFilter filters[] = {
        { "GBA ROM", "gba;bin;agb" },
        { "All files", "*" },
    };
    const char* candidates[4];
    char nextToExe[1024];
    int n = 0;

    SDL_snprintf(sRomCachePath, sizeof(sRomCachePath), "%srom%s.gba", sPrefPath ? sPrefPath : "", sRegionSuffix);
    {
        // Upstream's file name for the dump: fe8_us.gba, next to the exe.
        char region[8];
        SDL_strlcpy(region, Port_RomRegionName(), sizeof(region));
        for (char* c = region; *c; c++)
            *c = (char)SDL_tolower(*c);
        SDL_snprintf(nextToExe, sizeof(nextToExe), "%sfe8_%s.gba",
                     SDL_GetBasePath() ? SDL_GetBasePath() : "", region);
    }

    if (!error) {
        if (sRomArgPath)
            candidates[n++] = sRomArgPath;
        candidates[n++] = sRomCachePath;
        candidates[n++] = nextToExe;
        for (int i = 0; i < n; i++) {
            uint8_t* data = LoadWholeFile(candidates[i], size);
            if (data) {
                Port_Log("ROM: %s", candidates[i]);
                return data;
            }
        }
        // Linux AppImage: any matching .gba next to the .AppImage file (the
        // executable itself runs from a temporary mount).
        uint8_t* data = FindRomNextToAppImage(size);
        if (data)
            return data;
    }

    // Nothing found (or it was rejected): ask the player.
    for (;;) {
        SDL_Event e;
        bool browse = false;

        DrawRomScreen(error);
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT)
                return NULL;
            if (e.type == SDL_EVENT_GAMEPAD_ADDED)
                OpenFirstGamepad();
            if (SDL_GetAtomicInt(&sDialogState) != 0)
                continue;
            if (e.type == SDL_EVENT_KEY_DOWN) {
                if (e.key.key == SDLK_RETURN || e.key.key == SDLK_SPACE)
                    browse = true;
                else if (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK)
                    return NULL;
            } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                if (e.gbutton.button == sConfig.bindings[PORT_INPUT_A].button ||
                    e.gbutton.button == SDL_GAMEPAD_BUTTON_START)
                    browse = true;
                else if (e.gbutton.button == sConfig.bindings[PORT_INPUT_B].button)
                    return NULL;
            } else if (e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                browse = true;
            }
        }

        if (browse) {
            SDL_SetAtomicInt(&sDialogState, 1);
            SDL_ShowOpenFileDialog(OnRomPicked, NULL, sWindow, filters, SDL_arraysize(filters), NULL, false);
        }

        if (SDL_GetAtomicInt(&sDialogState) == 2) {
            SDL_SetAtomicInt(&sDialogState, 0);
            if (sPickedPath[0] != '\0') {
                uint8_t* data = LoadWholeFile(sPickedPath, size);
                if (data) {
                    Port_Log("ROM picked: %s", sPickedPath);
                    return data;
                }
                error = "Can't read that file";
            }
        }
        SDL_Delay(16);
    }
#endif
}

#if !defined(__vita__) && !defined(_WIN32)
static void ApplyFimbulvetrWindowIcon(void)
{
    if (!sWindow)
        return;
    // ITEM_ANIMA_FIMBULVETR iconId = 0x3A (decoded directly from the player's ROM).
    const uint32_t* src = Port_UnitPanelIcon(0x3A);
    if (!src)
        return;
    enum { SCALE = 4, SIZE = 16 * SCALE };
    static uint32_t sIconPx[SIZE * SIZE];
    for (int y = 0; y < SIZE; y++) {
        const uint32_t* srow = src + (y / SCALE) * 16;
        uint32_t* drow = sIconPx + y * SIZE;
        for (int x = 0; x < SIZE; x++)
            drow[x] = srow[x / SCALE];
    }
    SDL_Surface* surf = SDL_CreateSurfaceFrom(SIZE, SIZE, SDL_PIXELFORMAT_ABGR8888, sIconPx, SIZE * 4);
    if (surf) {
        SDL_SetWindowIcon(sWindow, surf);
        SDL_DestroySurface(surf);
    }
}
#endif

void Port_HostRomAccepted(const uint8_t* rom, size_t size)
{
#ifdef FE8_TEST_HARNESS
    if (Harness_Active())
        Harness_RomAccepted();
#endif
#ifdef __vita__
    // On Vita the ROM is always read in place from ux0:data; no private copy.
    (void)rom;
    (void)size;
#else
#ifndef _WIN32
    // Windows keeps the exe's icon resource (packaging/windows/fe8.ico), which
    // SDL uses as the window icon by default.
    ApplyFimbulvetrWindowIcon();
#endif
    // Keep a private copy so the player only picks the file once (on Android
    // the picked content:// URI is not readable after a restart).
    size_t len = 0;
    void* existing = SDL_LoadFile(sRomCachePath, &len);
    const bool same = existing && len == size && memcmp(existing, rom, size) == 0;
    SDL_free(existing);
    if (!same && !SDL_SaveFile(sRomCachePath, rom, size))
        Port_Log("can't cache the ROM in %s: %s", sRomCachePath, SDL_GetError());
#endif
}

#ifdef __vita__
// Save writes happen on a worker thread: opening, writing and renaming a file
// on the memory card takes 50+ ms, which would stall the frame (and underrun
// the audio) whenever the game saves. A request copies the data and returns;
// a newer request for the same file replaces one that has not started yet, so
// the newest data is always what ends up on disk, in order. The file is
// written complete to <path>.tmp first and then renamed over the target, so a
// reader never sees a torn file. Quit, suspend and the harness flush before
// they proceed.
typedef struct VitaFileWrite {
    char path[1024];
    uint8_t* data;
    size_t size;
    unsigned gen; /* request number; later requests have larger numbers */
} VitaFileWrite;
// Lock order: sVitaWriteIo, then sVitaWriteMutex. sVitaWriteIo is held for a
// whole file write (worker or synchronous fallback), so two writes never run
// at once and never land out of order. sVitaWriteMutex guards the queue state.
static VitaFileWrite sVitaWritePending;
static bool sVitaWriteHasPending, sVitaWriteBusy;
static unsigned sVitaWriteQueuedGen;  /* newest request made */
static unsigned sVitaWriteSettledGen; /* newest request that was written, replaced or given up on */
static unsigned sVitaWriteFailedGen;  /* newest request whose last attempt failed and is retained */
static SceUID sVitaWriteMutex = -1, sVitaWriteIo = -1, sVitaWriteWake = -1;
static int sVitaWriteState; /* 0 = not started, 1 = thread running, -1 = synchronous */

static bool VitaPathExists(const char* path)
{
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}

// Replaces w->path with the data without ever leaving the card without a
// complete copy: the new data is written to <path>.tmp, the committed file is
// moved to <path>.bak, the new file renamed into place, and only then is the
// backup removed. Startup (Port_HostLoadSave) recovers from any interruption.
static bool VitaWriteFileNow(const VitaFileWrite* w)
{
    char tmp[1040], bak[1040];
    snprintf(tmp, sizeof(tmp), "%s.tmp", w->path);
    snprintf(bak, sizeof(bak), "%s.bak", w->path);
    SceUID fd = sceIoOpen(tmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd < 0)
        return false;
    size_t done = 0;
    bool ok = true;
    while (ok && done < w->size) {
        const int n = sceIoWrite(fd, w->data + done, (SceSize)(w->size - done));
        if (n <= 0)
            ok = false;
        else
            done += (size_t)n;
    }
    if (sceIoClose(fd) < 0)
        ok = false;
    if (!ok)
        return false;
    if (VitaPathExists(w->path)) {
        sceIoRemove(bak);
        if (sceIoRename(w->path, bak) < 0)
            return false;
    }
    if (sceIoRename(tmp, w->path) < 0)
        return false;
    sceIoRemove(bak);
    return true;
}

static int VitaWriteThread(SceSize args, void* argp)
{
    (void)args;
    (void)argp;
    for (;;) {
        if (sceKernelWaitSema(sVitaWriteWake, 1, NULL) < 0)
            break;
        sceKernelLockMutex(sVitaWriteIo, 1, NULL);
        sceKernelLockMutex(sVitaWriteMutex, 1, NULL);
        if (!sVitaWriteHasPending) {
            sceKernelUnlockMutex(sVitaWriteMutex, 1);
            sceKernelUnlockMutex(sVitaWriteIo, 1);
            continue;
        }
        VitaFileWrite job = sVitaWritePending;
        sVitaWriteHasPending = false;
        sVitaWriteBusy = true;
        sceKernelUnlockMutex(sVitaWriteMutex, 1);
        const bool ok = VitaWriteFileNow(&job);
        if (ok)
            Port_Log("save written: %s (%u bytes)", job.path, (unsigned)job.size);
        else
            Port_Log("can't write %s", job.path);
        sceKernelLockMutex(sVitaWriteMutex, 1, NULL);
        if (!ok && !sVitaWriteHasPending) {
            // Keep the newest data for a retry (Port_VitaWriteFlush); a newer
            // request, if one arrived meanwhile, already supersedes it.
            sVitaWritePending = job;
            sVitaWriteHasPending = true;
            sVitaWriteFailedGen = job.gen;
        } else {
            free(job.data);
            if (job.gen > sVitaWriteSettledGen)
                sVitaWriteSettledGen = job.gen;
        }
        sVitaWriteBusy = false;
        sceKernelUnlockMutex(sVitaWriteMutex, 1);
        sceKernelUnlockMutex(sVitaWriteIo, 1);
    }
    return 0;
}

static bool VitaWriteStart(void)
{
    sVitaWriteMutex = sceKernelCreateMutex("fe8_save_queue", 0, 0, NULL);
    sVitaWriteIo = sceKernelCreateMutex("fe8_save_io", 0, 0, NULL);
    sVitaWriteWake = sceKernelCreateSema("fe8_save_wake", 0, 0, 1, NULL);
    if (sVitaWriteMutex < 0 || sVitaWriteIo < 0 || sVitaWriteWake < 0)
        return false;
    const SceUID thread = sceKernelCreateThread("fe8_save", VitaWriteThread, 191, 32 * 1024, 0, 0, NULL);
    return thread >= 0 && sceKernelStartThread(thread, 0, NULL) >= 0;
}

// Returns once every write queued before the call has been written, or after
// retrying a failed one a few times and giving up (logged). A write that
// failed stays queued, so a later flush or request still tries again.
void Port_VitaWriteFlush(void)
{
    if (sVitaWriteState != 1)
        return;
    sceKernelLockMutex(sVitaWriteMutex, 1, NULL);
    const unsigned target = sVitaWriteQueuedGen;
    sceKernelUnlockMutex(sVitaWriteMutex, 1);
    int retries = 0;
    // Bounded so a wedged card cannot hang quit/suspend forever.
    for (int i = 0; i < 20000; i++) {
        sceKernelLockMutex(sVitaWriteMutex, 1, NULL);
        const bool done = sVitaWriteSettledGen >= target;
        const bool failed = !done && !sVitaWriteBusy && sVitaWriteHasPending && sVitaWriteFailedGen != 0
            && sVitaWriteFailedGen >= target;
        sceKernelUnlockMutex(sVitaWriteMutex, 1);
        if (done)
            return;
        if (failed) {
            if (retries++ >= 3) {
                Port_Log("save flush gave up: write keeps failing");
                return;
            }
            sceKernelSignalSema(sVitaWriteWake, 1);
        }
        sceKernelDelayThread(failed ? 20000 : 1000);
    }
    Port_Log("save flush timed out");
}

// Queues `data` for `path`; copies it, so the caller's buffer may change.
void Port_VitaWriteFileAsync(const char* path, const uint8_t* data, size_t size)
{
    if (sVitaWriteState == 0)
        sVitaWriteState = VitaWriteStart() ? 1 : -1;
    VitaFileWrite job;
    SDL_snprintf(job.path, sizeof(job.path), "%s", path);
    job.size = size;
    job.gen = 0;
    job.data = sVitaWriteState == 1 ? malloc(size) : NULL;
    if (!job.data) {
        // No thread (or no memory): write synchronously rather than lose it.
        // The io lock serializes this with the worker, and the newer data
        // replaces whatever was still waiting.
        if (sVitaWriteState == 1) {
            sceKernelLockMutex(sVitaWriteIo, 1, NULL);
            sceKernelLockMutex(sVitaWriteMutex, 1, NULL);
            if (sVitaWriteHasPending) {
                free(sVitaWritePending.data);
                sVitaWriteHasPending = false;
            }
            job.gen = ++sVitaWriteQueuedGen;
            sceKernelUnlockMutex(sVitaWriteMutex, 1);
        }
        job.data = (uint8_t*)data;
        if (!VitaWriteFileNow(&job))
            Port_Log("can't write %s", path);
        if (sVitaWriteState == 1) {
            sceKernelLockMutex(sVitaWriteMutex, 1, NULL);
            sVitaWriteSettledGen = job.gen;
            sVitaWriteFailedGen = 0;
            sceKernelUnlockMutex(sVitaWriteMutex, 1);
            sceKernelUnlockMutex(sVitaWriteIo, 1);
        }
        return;
    }
    memcpy(job.data, data, size);
    sceKernelLockMutex(sVitaWriteMutex, 1, NULL);
    if (sVitaWriteHasPending && strcmp(sVitaWritePending.path, job.path) != 0) {
        // A different file is waiting: let it land first so no write is lost.
        sceKernelUnlockMutex(sVitaWriteMutex, 1);
        Port_VitaWriteFlush();
        sceKernelLockMutex(sVitaWriteMutex, 1, NULL);
    }
    job.gen = ++sVitaWriteQueuedGen;
    if (sVitaWriteHasPending) {
        // Superseded before it started (or after a failed attempt).
        free(sVitaWritePending.data);
        if (sVitaWritePending.gen > sVitaWriteSettledGen)
            sVitaWriteSettledGen = sVitaWritePending.gen;
    }
    sVitaWritePending = job;
    sVitaWriteHasPending = true;
    sVitaWriteFailedGen = 0;
    sceKernelUnlockMutex(sVitaWriteMutex, 1);
    sceKernelSignalSema(sVitaWriteWake, 1);
}
#endif

void Port_HostLoadSave(uint8_t* data, size_t size)
{
#ifdef FE8_TEST_HARNESS
    if (Harness_Active()) {
        Harness_LoadSave(data, size);
        return;
    }
#endif
    size_t len = 0;
    void* buf = SDL_LoadFile(sSavePath, &len);
#ifdef __vita__
    if (!buf) {
        // A write that died between moving the old file aside and renaming the
        // new one leaves complete copies beside it: prefer the finished
        // <path>.tmp (full size), else the previous <path>.bak, and put the
        // chosen one back as the save.
        static const char* const kSuffix[] = { ".tmp", ".bak" };
        for (int i = 0; i < 2 && !buf; i++) {
            char alt[1040];
            snprintf(alt, sizeof(alt), "%s%s", sSavePath, kSuffix[i]);
            buf = SDL_LoadFile(alt, &len);
            if (buf && len != size) {
                SDL_free(buf);
                buf = NULL;
            }
            if (buf && sceIoRename(alt, sSavePath) < 0)
                Port_Log("can't restore %s", alt);
        }
    }
    if (!buf) {
        Port_Log("no save yet: %s", sSavePath);
        return;
    }
#else
    if (!buf)
        return;
#endif
    memcpy(data, buf, len < size ? len : size);
    SDL_free(buf);
#ifdef __vita__
    Port_Log("save loaded: %s (%u bytes)", sSavePath, (unsigned)len);
#else
    Port_Log("save loaded: %s", sSavePath);
#endif
}

void Port_HostWriteSave(const uint8_t* data, size_t size)
{
#ifdef FE8_TEST_HARNESS
    if (Harness_Active()) {
        Harness_WriteSave(data, size);
        return;
    }
#endif
#ifdef __vita__
    Port_VitaWriteFileAsync(sSavePath, data, size);
#else
    if (!SDL_SaveFile(sSavePath, data, size))
        Port_Log("can't write %s: %s", sSavePath, SDL_GetError());
#endif
}

static int HostMain(int argc, char** argv)
{
    int status = Port_Main(argc, argv);
#ifdef __vita__
    Port_VitaWriteFlush();
    Port_VitaLogFlush();
#endif
#ifdef FE8_TEST_HARNESS
    if (Harness_Status())
        status = Harness_Status();
#ifdef __vita__
    // Leave the process (and Vita3K's SDL frontend) after a harness run.
    sceKernelExitProcess(status);
#endif
#endif
    return status;
}

int main(int argc, char** argv)
{
#ifdef _WIN32
    (void)argc;
    (void)argv;
    // Reserve the fixed GBA addresses before SDL_RunApp loads the GUI DLLs.
    if (!Port_MapGbaMemory())
        return 1;
    // SDL supplies UTF-8 argv from the Windows command line.
    return SDL_RunApp(0, NULL, HostMain, NULL);
#else
    return HostMain(argc, argv);
#endif
}
