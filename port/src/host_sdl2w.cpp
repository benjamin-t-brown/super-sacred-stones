// SPDX-License-Identifier: GPL-3.0-or-later
// sdl2w host (docs/DESIGN-SDL2W-PORT.md, section 3), part 1: the software PPU
// frame on an sdl2w window, input, audio, saves, settings.ini and the scenario
// harness hooks. Ported from host_sdl.c (SDL3) to SDL2 / sdl2w. The ImGui
// options menu, save-state thumbnails in a menu, touch pad and ROM picker come
// with the next part.
//
// sdl2w's loop calls LoopStep once per frame (Port_GameStep, then draw).
// SDL_mixer copies audio on its thread. Vita also uses workers for card I/O.
#include <algorithm>
#include <cmath>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <ctime>
#include <memory>
#include <string>
#include <vector>

#include <sys/stat.h>
#ifdef FE8_VITA
#ifdef FE8_VITA_TEST
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#endif
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/power.h>
#endif

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <SDL2/SDL_mixer.h>
#ifdef _WIN32
#include <SDL2/SDL_syswm.h>
#endif

#include "sdl2w/Store.h"
#include "sdl2w/Window.h"

#ifdef FE8_TEST_HARNESS
#define _Bool bool
#endif
extern "C" {
#include "../gpu/gpu.h"
#include "port.h"
#include "port_assets.h"
#include "port_config.h"
#include "port_pacing.h"
#ifdef FE8_VITA
#include "save_writer.h"
#ifdef FE8_VITA_TEST
extern uint8_t virtuappu_vita_paced;
#endif
#endif
#ifdef FE8_TEST_HARNESS
#include "port_harness.h"
#endif
}
#include "../gpu/gpu_render.h"
#include "font8x8.h"
#include "port_branding.h"
#include "port_menu.h"

namespace {

#ifdef FE8_VITA
#ifdef FE8_VITA_TEST
#define VITA_TEST_DIR VITA_DATA_DIR "/test"
#endif
constexpr int kVitaWidth = 960;
constexpr int kVitaHeight = 544;

bool VitaPathExists(const char* path)
{
    SceIoStat st{};
    return sceIoGetstat(path, &st) >= 0;
}

SDL_mutex* sSaveLocks[2];
SDL_sem* sSaveWake;
SDL_Thread* sSaveThread;
SDL_atomic_t sSaveStopping;
bool sSaveWriterReady;
#ifdef FE8_VITA_TEST
bool sRealSaves;
bool sPerfSaveBaselineSet;
unsigned sPerfSaveBaseline, sPerfRealSaves;

constexpr size_t kPerfWindowFrames = 15;
struct PerfWindow {
    uint64_t start, end, ns, worst, stageNs[PORT_PERF_INPUT + 1], ppuNs, gpuNs, waitNs;
    unsigned slow, dry, dropped, dryCounts[kPerfWindowFrames];
    int maxBands;
};
struct PerfSlowFrame {
    uint64_t frame, ns, stageNs[PORT_PERF_INPUT + 1], gpuNs, waitNs;
    int bands;
    uint16_t dispcnt, bldcnt, alpha;
};
constexpr size_t kPerfWindows = 512;
constexpr size_t kPerfSlowFrames = 256;
constexpr uint64_t kSlowFrameNs = 20000000;
PerfWindow sPerfWindow;
PerfWindow sPerfWindows[kPerfWindows];
PerfSlowFrame sPerfSlowFrames[kPerfSlowFrames];
size_t sPerfWindowCount, sPerfSlowCount;
unsigned sPerfWindowsLost, sPerfSlowLost, sPerfLastDropped;
uint64_t sPerfTick, sPerfStageBegin, sPerfFrameBegin;
uint64_t sPerfFrameStages[PORT_PERF_INPUT + 1], sPerfFramePpu;
uint64_t sPerfFrameGpu;
int sPerfFrameBands;
uint16_t sPerfDispcnt, sPerfBldcnt, sPerfAlpha;
uint64_t sPerfBoundary = UINT64_MAX;
#endif
#endif

constexpr uint64_t kGbaFrameNs = PORT_GBA_FRAME_NS;
constexpr size_t kThumbBytes = GBA_SCREEN_WIDTH * GBA_SCREEN_HEIGHT * 4;

std::unique_ptr<sdl2w::Store> sStore;
std::unique_ptr<sdl2w::Window> sWindow;
SDL_Window* sSdlWindow;
SDL_Renderer* sRenderer;
#ifdef FE8_TEST_HARNESS
bool sGpuOracle;
bool sGpuBreak;
#endif
bool sInitialized;

PortConfig sConfig;
std::string sDataDir; // settings.ini and save states (the run directory in scenarios)
std::string sConfigPath;
std::string sSavePath;
std::string sRomArgPath;
std::string sRomCachePath;
char sRegionSuffix[8];
bool sNoAudio;
bool sSkipIntroArg;
#if !defined(FE8_VITA) || defined(FE8_VITA_TEST)
uint64_t sMaxFrames; // 0 = run until the window is closed
uint64_t sComboAt;   // test aid: hold A+B+Start+Select from this frame on (0 = off)
#endif
bool sHarness;
bool sPaceScenario; // FE8_PACE_SCENARIO: a scenario run at the GBA clock (audio checks)

// Options menu (menu.cpp) and on-screen messages.
bool sMenuReady;
bool sMenuSession;          // BeginMenuSession ran and FinishMenuSession did not
bool sSceneDrawn;           // harness: Port_HostPresent already drew this step's scene and menu
char sToast[96];
uint64_t sToastUntilMs;
SDL_Texture* sThumbs[PORT_STATE_SLOTS + 1];
bool sThumbsValid[PORT_STATE_SLOTS + 1];

// Touch pad (finger events; the mouse only drives the layout editor).
constexpr int kMaxFingers = 10;
struct Finger {
    SDL_FingerID id;
    bool down;
    float x, y; // output pixels
    bool direct; // inspects the game picture: no touch-pad input
};
Finger sFingers[kMaxFingers];
bool sTouchVisible;

// The frame Port_RunFrame produced during this step.
int sFrameW = GBA_SCREEN_WIDTH;
PortWideLayout sLastLayout;
uint64_t sPresented;
#ifdef FE8_VITA
const uint32_t* sVitaFrame;
int sVitaFrameWidth, sVitaFrameOrigin;
#endif

// Input.
SDL_GameController* sPad;
bool sFastForwardHeld;
bool sFastForwardOn;        // toggle mode
bool sFastForwardAxisHeld;  // the fast-forward stick direction was past the dead zone
bool sMenuRequested;        // opened at the next frame boundary
bool sInputLatch;           // ignore the game's input until everything is released
int sSkipPhase;             // 0=off, 1=fading out, 2=skipping burst, 3=fading in
int sSkipMode;              // 1=enemy phase, 2=battle animation
float sSkipFade;            // 0..1 black overlay opacity during skip
bool sSkipFrame;            // true while stepping a non-rendered skip burst frame
#ifdef FE8_TEST_HARNESS
bool sHarnessBatch;         // scenario fast-forward: several game steps per present
#endif
int sSkipDeadBlueBaseline;  // blue unit death count when skip began
bool sPrevMenuCombo, sPrevSaveCombo, sPrevLoadCombo;
int sStateSlot = 1;         // F5 / F8
int sPendingState;          // 0, or +slot (save) / -slot (load)

// Display pacing (port_pacing.h).
double sRefreshHz;
uint64_t sRefreshNs;
int sSyncDivisor;           // > 0: locked, one game frame every N refreshes
double sSyncSpeed = 1.0;
uint64_t sSyncFrameNs;
int sAudioChunk;            // sound device buffer, in 48 kHz sample frames
double sAudioQueued;        // smoothed queue level, in 48 kHz sample frames
double sAudioRatio = 1.0;
bool sPrevValid;
bool sBlendActive;
uint64_t sFrameShownNs;
float sVsyncScore = 1.0f;
double sMeasuredHz;
uint64_t sLastPresentNs;
uint32_t sIntervals[64];
int sIntervalCount;
uint64_t sNextFrameNs;
uint64_t sStepEndNs;        // when the last loop step finished (the present follows)
bool sSyncLog;
uint64_t sSyncLogNs, sSyncLogFrames;

// LCD / CRT effect.
SDL_Texture* sMask;
SDL_Texture* sEffectTarget;
int sMaskW, sMaskH, sMaskFilter;
SDL_Texture* sTopBevelTex;
SDL_Texture* sBotBevelTex;
int sBevelW, sBevelH, sBevelColor = -1;

// ---- audio ----------------------------------------------------------------
// Port_HostQueueAudio resamples each frame's 48 kHz stereo sound to the mixer's
// rate (with the pacing code's drift correction) into a ring buffer. SDL_mixer
// keeps the device; its Mix_HookMusic callback, on SDL's audio thread, only
// copies out of the ring. SDL_LockAudio() locks a legacy device that SDL_mixer
// does not use, so the two sides share an SDL_mutex instead.
constexpr int kRingFrames = 16384;
#ifdef FE8_VITA
// Keep enough queued for a 1024-frame mixer callback even during a burst of
// expensive frames. The producer corrects drift toward the prefill level.
constexpr int kAudioTargetMs = 85;
constexpr int kAudioQueueLimitMs = 140;
#else
constexpr int kAudioQueueLimitMs = 100;
#endif
SDL_mutex* sAudioLock;
int16_t sRing[kRingFrames * 2];
int sRingRead, sRingCount;      // frames; guarded by sAudioLock
bool sAudioOn;
bool sAudioPlaying;             // the hook is playing the ring; guarded by sAudioLock
int sAudioPrefill;              // frames queued before playing starts or resumes
int sAudioRate = 44100;
double sResamplePos;            // input position carried between blocks
int16_t sResamplePrev[2];
unsigned sAudioDry;             // hook ran out of data (audio thread, under lock)
unsigned sAudioDropped;         // blocks dropped because the ring was full
unsigned sAudioDryTotal, sAudioDroppedTotal;
int sAudioMaxQueued;
// Keep transitions to and from silence continuous when resuming or running dry.
constexpr int kAudioRampFrames = 64;
int sAudioFadeIn, sAudioFadeOut;
int16_t sAudioLast[2];

void SDLCALL AudioHook(void*, Uint8* stream, int len)
{
    const int want = len / 4;
    SDL_LockMutex(sAudioLock);
    // Silence until enough is queued (at the start, and again after running dry).
    if (!sAudioPlaying && !sAudioFadeOut && sRingCount >= std::max(sAudioPrefill, want)) {
        sAudioPlaying = true;
        sAudioFadeIn = kAudioRampFrames;
    }
    const int n = sAudioPlaying ? std::min(want, sRingCount) : 0;
    const int contiguous = std::min(n, kRingFrames - sRingRead);
    memcpy(stream, sRing + sRingRead * 2, contiguous * 4);
    memcpy(stream + contiguous * 4, sRing, (n - contiguous) * 4);
    for (int i = 0; i < n && sAudioFadeIn; i++) {
        int16_t sample[2];
        memcpy(sample, stream + i * 4, sizeof(sample));
        const int gain = kAudioRampFrames - --sAudioFadeIn;
        for (int c = 0; c < 2; c++)
            sample[c] = sample[c] * gain / kAudioRampFrames;
        memcpy(stream + i * 4, sample, sizeof(sample));
    }
    if (n)
        memcpy(sAudioLast, stream + (n - 1) * 4, sizeof(sAudioLast));
    sRingRead = (sRingRead + n) % kRingFrames;
    sRingCount -= n;
    if (n < want) {
        if (sAudioPlaying) {
            sAudioDry++;
            sAudioPlaying = false;
            sAudioFadeOut = kAudioRampFrames;
        }
        int i = n;
        for (; i < want && sAudioFadeOut; i++) {
            const int gain = --sAudioFadeOut;
            const int16_t sample[2] = {
                (int16_t)(sAudioLast[0] * gain / kAudioRampFrames),
                (int16_t)(sAudioLast[1] * gain / kAudioRampFrames),
            };
            memcpy(stream + i * 4, sample, sizeof(sample));
        }
        if (!sAudioFadeOut)
            sAudioLast[0] = sAudioLast[1] = 0;
        memset(stream + i * 4, 0, (size_t)(want - i) * 4);
    }
    SDL_UnlockMutex(sAudioLock);
}

void SetAudioRatio(double ratio)
{
    sAudioRatio = ratio;
}

void OpenAudio()
{
    if (sNoAudio || !sdl2w::Window::_soundEnabled) {
        Port_Log("audio off (%s)", sNoAudio ? "--no-audio" : "SDL_mixer could not open a device");
        return;
    }
    int freq = 0, channels = 0;
    Uint16 format = 0;
    if (!Mix_QuerySpec(&freq, &format, &channels) || channels != 2 || format != AUDIO_S16SYS || freq <= 0) {
        Port_Log("no sound: unsupported mixer format (%d Hz, %d ch, 0x%x)", freq, channels, (unsigned)format);
        return;
    }
    sAudioRate = freq;
    sAudioLock = SDL_CreateMutex();
    if (!sAudioLock)
        return;
    sAudioChunk = (int)((double)1024 * PORT_AUDIO_RATE / freq); // sdl2w opens the mixer with 1024-frame buffers
#ifdef FE8_VITA
    sAudioPrefill = sAudioRate * kAudioTargetMs / 1000;
#else
    sAudioPrefill = sAudioRate / 20; // 50 ms
#endif
    sAudioOn = true;
    Mix_HookMusic(AudioHook, nullptr);
    Port_Log("audio: SDL_mixer %d Hz, hook ring %d frames", freq, kRingFrames);
}

void CloseAudio()
{
    if (!sAudioOn)
        return;
    Mix_HookMusic(nullptr, nullptr);
    // The hook is detached, so the final counters are stable.
    sAudioDryTotal += sAudioDry;
    sAudioDroppedTotal += sAudioDropped;
    sAudioOn = false;
    SDL_DestroyMutex(sAudioLock);
    sAudioLock = nullptr;
}

void ClearAudio()
{
    if (!sAudioOn)
        return;
    SDL_LockMutex(sAudioLock);
    sRingRead = sRingCount = 0;
    if (sAudioPlaying)
        sAudioFadeOut = kAudioRampFrames;
    sAudioPlaying = false;
    SDL_UnlockMutex(sAudioLock);
    sResamplePos = 0;
    sResamplePrev[0] = sResamplePrev[1] = 0;
    sAudioQueued = 0;
}

int AudioQueuedFrames()
{
    SDL_LockMutex(sAudioLock);
    const int n = sRingCount;
    SDL_UnlockMutex(sAudioLock);
    return n;
}

// ---- helpers ----------------------------------------------------------------

std::vector<uint8_t> LoadWholeFile(const std::string& path);

bool VsyncWanted()
{
    return sConfig.vsync || sConfig.syncToDisplay || sConfig.frameBlend;
}

bool FastForwarding()
{
    return sConfig.fastForwardToggle ? sFastForwardOn : sFastForwardHeld;
}

void OutputSize(int* w, int* h)
{
    if (SDL_GetRendererOutputSize(sRenderer, w, h) != 0 || *w <= 0 || *h <= 0)
        SDL_GetWindowSize(sSdlWindow, w, h);
}

// Where the GBA screen goes in the window (pixels).
SDL_FRect GameRect()
{
    int w, h;
    OutputSize(&w, &h);
    float scale = std::min((float)w / sFrameW, (float)h / GBA_SCREEN_HEIGHT);
    if (sConfig.integerScaling && scale >= 1.0f)
        scale = std::floor(scale);
    const float gw = std::floor(sFrameW * scale), gh = std::floor(GBA_SCREEN_HEIGHT * scale);
    return SDL_FRect{ std::floor((w - gw) * 0.5f), std::floor((h - gh) * 0.5f), gw, gh };
}

SDL_ScaleMode ScaleMode()
{
    return sConfig.smoothScaling ? SDL_ScaleModeLinear : SDL_ScaleModeNearest;
}

// Picture width for the widescreen setting ("auto" follows the window).
int WantedFrameWidth()
{
    int w = 0, h = 0;
    if (sConfig.widescreen == PORT_WIDE_AUTO) {
        OutputSize(&w, &h);
        if (sConfig.integerScaling && h >= GBA_SCREEN_HEIGHT) {
            const int scale = h / GBA_SCREEN_HEIGHT;
            const int targetH = scale * GBA_SCREEN_HEIGHT;
            return PortConfig_WideWidth(sConfig.widescreen, (float)w / (float)targetH);
        }
    }
    return PortConfig_WideWidth(sConfig.widescreen, h > 0 ? (float)w / h : 1.5f);
}

// Reads the display's refresh rate and decides how to pace the game.
void UpdateDisplaySync()
{
    SDL_DisplayMode mode;
    const char* forced = SDL_getenv("FE8_REFRESH_HZ"); // testing: pretend another refresh rate
    double hz = 0;
    int divisor = 0;
    double speed = 1.0;

    if (sMeasuredHz > 0)
        hz = sMeasuredHz;
    else if (forced)
        hz = SDL_atof(forced);
    else if (SDL_GetWindowDisplayMode(sSdlWindow, &mode) == 0 && mode.refresh_rate > 0)
        hz = mode.refresh_rate;
    // The window's own mode is the fullscreen mode; ask the desktop instead.
    if (hz <= 0 && !forced && SDL_GetDesktopDisplayMode(std::max(SDL_GetWindowDisplayIndex(sSdlWindow), 0), &mode) == 0)
        hz = mode.refresh_rate;

    const bool lockable = PortPacing_LockToDisplay(hz, &divisor, &speed);
    const int oldDivisor = sSyncDivisor;
    const double oldHz = sRefreshHz;
    sRefreshHz = hz > 0 ? hz : 0;
    sRefreshNs = hz > 0 ? (uint64_t)(1e9 / hz) : 0;
    sSyncDivisor = sConfig.syncToDisplay && lockable ? divisor : 0;
    sSyncSpeed = sSyncDivisor ? speed : 1.0;
    sSyncFrameNs = sSyncDivisor ? (uint64_t)(1e9 * divisor / hz) : kGbaFrameNs;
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

// Sound queue to keep while locked: two device buffers and a frame, at least
// 40 ms (well under the 100 ms where new sound is dropped).
double AudioTarget()
{
#ifdef FE8_VITA
    return PORT_AUDIO_RATE * kAudioTargetMs / 1000.0;
#else
    const double frame = PORT_AUDIO_RATE / PORT_GBA_FRAME_RATE;
    return std::min(PORT_AUDIO_RATE * 0.07, std::max(PORT_AUDIO_RATE * 0.04, 2.0 * sAudioChunk + frame));
#endif
}

void ApplyVideoConfig()
{
    Port_WideSetUnitPanel(sConfig.widescreenUnitPanel);
    Port_ThreatSetEnabled(sConfig.engageIndicators);
    Port_MapBattleSetEnabled(sConfig.mapBattleStats);
    Port_WideSetWidth(WantedFrameWidth());
    SDL_RenderSetVSync(sRenderer, !sHarness && VsyncWanted() ? 1 : 0);
    UpdateDisplaySync();
}

// ---- text and messages ----------------------------------------------------------------

// ASCII text from the 8x8 font (port/src/font8x8.h) as filled rectangles; (x, y)
// is the top-left corner, `scale` output pixels per font pixel.
void DrawText(float x, float y, float scale, const char* text)
{
    static std::vector<SDL_FRect> rects;
    rects.clear();
    for (const char* c = text; *c; c++, x += 8 * scale) {
        if (*c < PORT_FONT_FIRST || *c > PORT_FONT_LAST)
            continue;
        const uint8_t* glyph = &kPortFont8x8[(*c - PORT_FONT_FIRST) * 8];
        for (int row = 0; row < 8; row++)
            for (int col = 0; col < 8; col++)
                if (glyph[row] & (1u << col))
                    rects.push_back(SDL_FRect{ x + col * scale, y + row * scale, scale, scale });
    }
    if (!rects.empty())
        SDL_RenderFillRectsF(sRenderer, rects.data(), (int)rects.size());
}

void Toast(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(sToast, sizeof(sToast), fmt, ap);
    va_end(ap);
    sToastUntilMs = SDL_GetTicks64() + 2000;
}

void DrawToast()
{
    int w, h;
    if (sToast[0] == '\0' || SDL_GetTicks64() > sToastUntilMs)
        return;
    OutputSize(&w, &h);
    const float scale = std::max(1.0f, std::floor(h / 240.0f));
    const float tw = (float)strlen(sToast) * 8 * scale;
    SDL_SetRenderDrawBlendMode(sRenderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(sRenderer, 0, 0, 0, 170);
    const SDL_FRect box{ 8 * scale, 8 * scale, tw + 8 * scale, 16 * scale };
    SDL_RenderFillRectF(sRenderer, &box);
    SDL_SetRenderDrawColor(sRenderer, 255, 255, 255, 255);
    DrawText(12 * scale, 12 * scale, scale, sToast);
}

void DrawSkipOverlay()
{
    if (sSkipFade <= 0.0f)
        return;
    int w, h;
    OutputSize(&w, &h);
    const Uint8 a = (Uint8)std::clamp((int)std::lround(sSkipFade * 255.0f), 0, 255);
    SDL_SetRenderDrawBlendMode(sRenderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(sRenderer, 0, 0, 0, a);
    const SDL_FRect full{ 0, 0, (float)w, (float)h };
    SDL_RenderFillRectF(sRenderer, &full);
    if (sSkipPhase == 1 || sSkipPhase == 2) {
        const char* msg = sSkipMode == 2 ? "Skipping battle..." : "Skipping enemy phase...";
        const float scale = std::max(1.0f, std::floor(h / 240.0f));
        const float tw = (float)strlen(msg) * 8 * scale;
        const float tx = std::floor(((float)w - tw) * 0.5f);
        const float ty = std::floor(((float)h - 8 * scale) * 0.5f);
        SDL_SetRenderDrawColor(sRenderer, 255, 255, 255, a);
        DrawText(tx, ty, scale, msg);
    }
}

// ---- touch pad ------------------------------------------------------------------------

void TouchButtonCircle(int i, float* x, float* y, float* r)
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
void MoveTouchButton(int i, float x, float y)
{
    PortTouchButton* b = &sConfig.touch[i];
    int w, h;
    OutputSize(&w, &h);
    if (h <= 0)
        return;
    x = std::clamp(x, 0.0f, (float)w);
    y = std::clamp(y, 0.0f, (float)h);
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

// Generous hit area so thumbs can roll between buttons.
bool TouchHit(int i, float px, float py)
{
    float x, y, r;
    TouchButtonCircle(i, &x, &y, &r);
    const float dx = px - x, dy = py - y;
    return dx * dx + dy * dy <= (r * 1.35f) * (r * 1.35f);
}

uint16_t TouchKeys()
{
    uint16_t keys = 0;
    if (!sTouchVisible)
        return 0;
    for (const Finger& f : sFingers) {
        if (!f.down || f.direct)
            continue;
        for (int i = 0; i < PORT_TOUCH_BUTTON_COUNT; i++) {
            const int input = sConfig.touch[i].input;
            if (input >= 0 && input < PORT_INPUT_GBA_COUNT && TouchHit(i, f.x, f.y))
                keys |= (uint16_t)(1u << input);
        }
    }
    return keys;
}

void DrawCircle(float cx, float cy, float r)
{
    constexpr int kSegs = 32;
    constexpr float kTau = 6.2831853f;
    Uint8 cr = 255, cg = 255, cb = 255, ca = 255;
    SDL_GetRenderDrawColor(sRenderer, &cr, &cg, &cb, &ca);
    const SDL_Color col = { cr, cg, cb, ca };
    SDL_Vertex verts[kSegs + 1];
    int idx[kSegs * 3];
    verts[0] = { { cx, cy }, col, { 0.0f, 0.0f } };
    for (int i = 0; i < kSegs; i++) {
        const float a = i * (kTau / kSegs);
        verts[i + 1] = { { cx + r * std::cos(a), cy + r * std::sin(a) }, col, { 0.0f, 0.0f } };
        idx[i * 3 + 0] = 0;
        idx[i * 3 + 1] = i + 1;
        idx[i * 3 + 2] = (i + 1) % kSegs + 1;
    }
    SDL_RenderGeometry(sRenderer, nullptr, verts, kSegs + 1, idx, kSegs * 3);
}

void DrawRing(float cx, float cy, float r)
{
    constexpr float kTau = 6.2831853f;
    SDL_FPoint pts[49];
    for (int i = 0; i <= 48; i++)
        pts[i] = SDL_FPoint{ cx + r * std::cos(i * kTau / 48), cy + r * std::sin(i * kTau / 48) };
    SDL_RenderDrawLinesF(sRenderer, pts, 49);
}

void DrawButtonLabel(int i, float x, float y, float r)
{
    static const char* const labels[PORT_INPUT_GBA_COUNT] = { "A", "B", "SEL", "STA", ">", "<", "^", "v", "R", "L" };
    const int input = sConfig.touch[i].input;
    const char* text = input >= 0 ? labels[input] : "=";
    const float scale = std::max(1.0f, std::floor(r / 12.0f));
    const float tw = (float)strlen(text) * 8 * scale;
    DrawText(x - tw * 0.5f, y - 4.0f * scale, scale, text);
}

// highlight >= 0: layout editor, draws every button with outlines and labels.
void DrawTouchPad(uint16_t pressed, int highlight)
{
    const bool editing = highlight >= -1 && PortMenu_EditingTouchPad();
    const int opacity = editing ? std::max(sConfig.touchOpacity, 25) : sConfig.touchOpacity;

    if (opacity <= 0)
        return;
    SDL_SetRenderDrawBlendMode(sRenderer, SDL_BLENDMODE_BLEND);
    for (int i = 0; i < PORT_TOUCH_BUTTON_COUNT; i++) {
        float x, y, r;
        const int input = sConfig.touch[i].input;
        const bool down = input >= 0 && (pressed & (1u << input)) != 0;
        const Uint8 alpha = (Uint8)std::min(255.0f, opacity * (down ? 2.0f : 1.0f) * 255.0f / 100.0f);
        TouchButtonCircle(i, &x, &y, &r);
        SDL_SetRenderDrawColor(sRenderer, 255, 255, 255, alpha);
        DrawCircle(x, y, r);
        if (i == PORT_TOUCH_MENU || editing) {
            SDL_SetRenderDrawColor(sRenderer, 255, 255, 255, (Uint8)std::min(255, alpha * 3));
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

void MenuDrawTouchPad(int highlight)
{
    DrawTouchPad(0, highlight);
}

// Whether a finger here would work the touch pad. The mouse never does.
bool OverTouchPad(float px, float py)
{
    if (!sTouchVisible)
        return false;
    for (int i = 0; i < PORT_TOUCH_BUTTON_COUNT; i++) {
        if (TouchHit(i, px, py))
            return true;
    }
    return false;
}

// ---- pointer taps ------------------------------------------------------------------
// A click or a touch on the game picture, in GBA pixels, for the game's tap
// targets (port/game/statscreen_tap.c, screen_tap.c). (px, py) are output pixels; taps outside
// the GBA picture are not game taps. Returns whether (px, py) is on that picture.
bool QueuePointerTap(float px, float py)
{
    const SDL_FRect dst = GameRect();
    if (dst.w <= 0 || dst.h <= 0 || px < dst.x || py < dst.y || px >= dst.x + dst.w || py >= dst.y + dst.h)
        return false;
    // A widescreen frame holds the GBA screen at nativeOrigin.
    const int x = (int)((px - dst.x) * sFrameW / dst.w) - sLastLayout.nativeOrigin;
    const int y = (int)((py - dst.y) * GBA_SCREEN_HEIGHT / dst.h);
    if (x < 0 || x >= GBA_SCREEN_WIDTH || y < 0 || y >= GBA_SCREEN_HEIGHT)
        return false;
    Port_PointerQueueTap(x, y);
    return true;
}

void HandleFinger(const SDL_TouchFingerEvent& e, bool down, bool pressed)
{
#ifdef FE8_VITA
    // Ignore the PS Vita rear touchpad (SDL_vitatouch registers front as
    // touchId 1 / DIRECT and rear as touchId 2 / INDIRECT_ABSOLUTE).
    if (SDL_GetTouchDeviceType(e.touchId) == SDL_TOUCH_DEVICE_INDIRECT_ABSOLUTE)
        return;
#endif
    int w, h;
    int slot = -1;
    OutputSize(&w, &h);
    for (int i = 0; i < kMaxFingers; i++) {
        if (sFingers[i].down && sFingers[i].id == e.fingerId) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (!down)
            return;
        for (int i = 0; i < kMaxFingers; i++) {
            if (!sFingers[i].down) {
                slot = i;
                break;
            }
        }
        if (slot < 0)
            return;
        sFingers[slot].direct = false;
    }
    // Decided at finger-down, before the pad can appear, and kept until release:
    // a contact either inspects the game picture or works the touch pad.
    if (pressed) {
        const float px = e.x * (float)w, py = e.y * (float)h;
        sFingers[slot].direct =
            !OverTouchPad(px, py) && QueuePointerTap(px, py) && Port_PointerTakesTaps();
    }
    sFingers[slot].id = e.fingerId;
    sFingers[slot].down = down;
    sFingers[slot].x = e.x * (float)w;
    sFingers[slot].y = e.y * (float)h;
    if (pressed && sTouchVisible && TouchHit(PORT_TOUCH_MENU, sFingers[slot].x, sFingers[slot].y))
        sMenuRequested = true;
    if (sConfig.touchControls == PORT_TOUCH_AUTO)
        sTouchVisible = true;
}

// ---- LCD / CRT effect -----------------------------------------------------------
// The game is drawn k times its size into sEffectTarget (k = output pixels per
// GBA pixel, rounded down), a k x k pattern per GBA pixel is multiplied over
// it, and the result is scaled up to the game rect with linear filtering.

int EffectScale(const SDL_FRect* dst)
{
    const int k = (int)std::floor(dst->h / GBA_SCREEN_HEIGHT + 0.01f);
    return std::clamp(k, 1, 12);
}

float LcdProfile(int i, int k)
{
    if (i == k - 1)
        return 0.70f; // the gap between two LCD cells
    if (k >= 6 && (i == 0 || i == k - 2))
        return 0.92f; // soft edges on big cells
    return 1.0f;
}

void UpdateMask(int k)
{
    const int w = sFrameW * k, h = GBA_SCREEN_HEIGHT * k;
    if (sMask && sMaskW == w && sMaskH == h && sMaskFilter == sConfig.filter)
        return;
    if (sMask)
        SDL_DestroyTexture(sMask);
    if (sEffectTarget)
        SDL_DestroyTexture(sEffectTarget);
    sMask = sEffectTarget = nullptr;
    sMaskW = w;
    sMaskH = h;
    sMaskFilter = sConfig.filter;
    // Too small for a pattern: one pixel of gap or scanline would be half of each GBA pixel.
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
                const float line = 0.68f + 0.32f * std::sin(3.14159265f * (y + 0.5f) / k);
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
    std::vector<uint32_t> px((size_t)w * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            px[(size_t)y * w + x] = tile[(y % k) * k + x % k];
    sMask = SDL_CreateTexture(sRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h);
    sEffectTarget = SDL_CreateTexture(sRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, w, h);
    if (sMask && sEffectTarget) {
        SDL_UpdateTexture(sMask, nullptr, px.data(), w * 4);
        SDL_SetTextureBlendMode(sMask, SDL_BLENDMODE_MOD);
        SDL_SetTextureScaleMode(sMask, SDL_ScaleModeNearest);
        SDL_SetTextureBlendMode(sEffectTarget, SDL_BLENDMODE_NONE);
    } else {
        if (sMask)
            SDL_DestroyTexture(sMask);
        if (sEffectTarget)
            SDL_DestroyTexture(sEffectTarget);
        sMask = sEffectTarget = nullptr;
    }
}

// Where the game picture is drawn: straight into `dst`, or into the effect
// target (returned) when an effect is on.
SDL_Texture* BeginEffect(const SDL_FRect* dst, SDL_FRect* gameDst)
{
    *gameDst = *dst;
    if (sConfig.filter == PORT_FILTER_NONE)
        return nullptr;
    UpdateMask(EffectScale(dst));
    if (!sEffectTarget || SDL_SetRenderTarget(sRenderer, sEffectTarget) != 0)
        return nullptr;
    *gameDst = SDL_FRect{ 0, 0, (float)sMaskW, (float)sMaskH };
    return sEffectTarget;
}

void EndEffect(SDL_Texture* target, const SDL_FRect* dst)
{
    if (!target)
        return;
    SDL_RenderCopyF(sRenderer, sMask, nullptr, nullptr);
#ifdef FE8_VITA
    SDL_SetRenderTarget(sRenderer, sWindow->getDraw().getIntermediate());
#else
    SDL_SetRenderTarget(sRenderer, nullptr);
#endif
    const bool exact = (int)dst->w == sMaskW && (int)dst->h == sMaskH;
    SDL_SetTextureScaleMode(target, exact ? SDL_ScaleModeNearest : SDL_ScaleModeLinear);
    SDL_RenderCopyF(sRenderer, target, nullptr, dst);
}

void DrawLetterboxBevels(const SDL_FRect& dst)
{
#ifdef FE8_TEST_HARNESS
    if (Harness_Active())
        return;
#endif
    if (dst.y <= 0.5f || sConfig.widescreen == PORT_WIDE_OFF || sFrameW <= 0)
        return;
    const int level = Port_WideSideLevel();
    if (level <= 0)
        return;
    const float scale = dst.h / (float)GBA_SCREEN_HEIGHT;
    if (scale <= 0.0f)
        return;
    const int barH = (int)std::ceil(dst.y / scale);
    const int barW = sFrameW;
    const int color = Port_WideSideColor();
    if (!sTopBevelTex || !sBotBevelTex || sBevelW != barW || sBevelH != barH || sBevelColor != color) {
        if (sTopBevelTex)
            SDL_DestroyTexture(sTopBevelTex);
        if (sBotBevelTex)
            SDL_DestroyTexture(sBotBevelTex);
        sTopBevelTex = SDL_CreateTexture(sRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, barW, barH);
        sBotBevelTex = SDL_CreateTexture(sRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, barW, barH);
        if (sTopBevelTex && sBotBevelTex) {
            std::vector<uint32_t> px((size_t)barW * barH);
            Port_UnitPanelDrawHorizontalBar(px.data(), barW, barH, color, true);
            SDL_UpdateTexture(sTopBevelTex, nullptr, px.data(), barW * 4);
            SDL_SetTextureScaleMode(sTopBevelTex, SDL_ScaleModeNearest);
            SDL_SetTextureBlendMode(sTopBevelTex, SDL_BLENDMODE_NONE);

            Port_UnitPanelDrawHorizontalBar(px.data(), barW, barH, color, false);
            SDL_UpdateTexture(sBotBevelTex, nullptr, px.data(), barW * 4);
            SDL_SetTextureScaleMode(sBotBevelTex, SDL_ScaleModeNearest);
            SDL_SetTextureBlendMode(sBotBevelTex, SDL_BLENDMODE_NONE);
            sBevelW = barW;
            sBevelH = barH;
            sBevelColor = color;
        }
    }
    if (!sTopBevelTex || !sBotBevelTex)
        return;
    const Uint8 mod = (Uint8)level;
    SDL_SetTextureColorMod(sTopBevelTex, mod, mod, mod);
    SDL_SetTextureColorMod(sBotBevelTex, mod, mod, mod);
    const float hPx = barH * scale;
    const SDL_FRect topDst = { dst.x, dst.y - hPx, dst.w, hPx };
    const SDL_FRect botDst = { dst.x, dst.y + dst.h, dst.w, hPx };
    SDL_RenderCopyF(sRenderer, sTopBevelTex, nullptr, &topDst);
    SDL_RenderCopyF(sRenderer, sBotBevelTex, nullptr, &botDst);
}

// Game screen (+ effect). The caller presents. `blend` < 1 mixes in the
// previous game frame (frame blending).
void DrawScene(float blend, bool touchPad = true)
{
    const SDL_FRect dst = GameRect();

#ifdef FE8_VITA
    // SDL2W scales this texture to the Vita display after the loop step.
    SDL_SetRenderTarget(sRenderer, sWindow->getDraw().getIntermediate());
#else
    SDL_SetRenderTarget(sRenderer, nullptr);
#endif
    SDL_SetRenderDrawColor(sRenderer, 0, 0, 0, 255);
    SDL_RenderClear(sRenderer);
    DrawLetterboxBevels(dst);
    SDL_FRect game;
    SDL_Texture* effect = BeginEffect(&dst, &game);
    SDL_Texture* picture = gpu::Target();
    SDL_Texture* before = gpu::Previous();
    if (picture)
        SDL_SetTextureScaleMode(picture, ScaleMode());
    if (picture && blend < 1.0f && before && sPrevValid) {
        SDL_SetTextureScaleMode(before, ScaleMode());
        SDL_RenderCopyF(sRenderer, before, nullptr, &game);
        SDL_SetTextureAlphaMod(picture, (Uint8)(blend * 255.0f + 0.5f));
        SDL_SetTextureBlendMode(picture, SDL_BLENDMODE_BLEND);
        SDL_RenderCopyF(sRenderer, picture, nullptr, &game);
        SDL_SetTextureAlphaMod(picture, 255);
        SDL_SetTextureBlendMode(picture, SDL_BLENDMODE_NONE);
    } else if (picture) {
        SDL_RenderCopyF(sRenderer, picture, nullptr, &game);
    }
    EndEffect(effect, &dst);
    if (touchPad && sTouchVisible)
        DrawTouchPad(TouchKeys(), -2);
    DrawToast();
    DrawSkipOverlay();
}

// ---- save states -----------------------------------------------------------------

std::string StatePath(int slot)
{
    char name[64];
    snprintf(name, sizeof(name), "state%s_%d.fe8state", sRegionSuffix, slot);
    return sDataDir + name;
}

// File: the port's state image followed by a 240x160 thumbnail (ABGR8888; the
// native map core with the panel, otherwise the middle of a wide picture).
bool SaveState(int slot, char* error, size_t errorSize)
{
    const size_t size = Port_StateSize();
    std::vector<uint8_t> buf(size + kThumbBytes);

    Port_StateSave(buf.data());
#ifdef FE8_VITA
    // The software PPU picture is already available here. A thumbnail should
    // never require putting a scratch GPU readback on the player's display.
    if (sVitaFrame) {
        for (int y = 0; y < GBA_SCREEN_HEIGHT; ++y)
            memcpy(buf.data() + size + (size_t)y * GBA_SCREEN_WIDTH * 4,
                   sVitaFrame + (size_t)y * sVitaFrameWidth + sVitaFrameOrigin, GBA_SCREEN_WIDTH * 4);
    }
#else
    if (gpu::Target()) {
        std::vector<uint32_t> pixels;
        int width;
        if (!gpu::ReadBack(sRenderer, &pixels, &width, true)) {
            snprintf(error, errorSize, "can't read the state thumbnail");
            Port_Log("sdl2w state thumbnail: %s", SDL_GetError());
            return false;
        }
        const int origin = sLastLayout.panelWidth ? sLastLayout.nativeOrigin : (width - GBA_SCREEN_WIDTH) / 2;
        for (int y = 0; y < GBA_SCREEN_HEIGHT; y++)
            memcpy(buf.data() + size + (size_t)y * GBA_SCREEN_WIDTH * 4, pixels.data() + (size_t)y * width + origin,
                   GBA_SCREEN_WIDTH * 4);
    }
#endif
    FILE* f = fopen(StatePath(slot).c_str(), "wb");
    const bool ok = f && fwrite(buf.data(), 1, buf.size(), f) == buf.size();
    if (f && fclose(f) != 0)
        return snprintf(error, errorSize, "write failed"), false;
    if (!ok) {
        snprintf(error, errorSize, "can't write the state file");
        return false;
    }
    sStateSlot = slot;
    sThumbsValid[slot] = false;
    return true;
}

bool LoadState(int slot, char* error, size_t errorSize)
{
    const std::string path = StatePath(slot);
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        snprintf(error, errorSize, "empty slot");
        return false;
    }
    std::vector<uint8_t> buf;
    uint8_t chunk[65536];
    size_t got;
    while ((got = fread(chunk, 1, sizeof(chunk), f)) > 0)
        buf.insert(buf.end(), chunk, chunk + got);
    fclose(f);
    const size_t size = Port_StateSize();
    const size_t len = buf.size();
    const PortStateResult r = Port_StateLoad(buf.data(), len < size ? len : size);
    sPrevValid = false; // don't blend with the frame from before the load
    if (r == PORT_STATE_OK)
        sLastLayout = PortWideLayout{};
    if (r != PORT_STATE_OK) {
        Port_Log("state %s: %s", path.c_str(), Port_StateResultText(r));
        snprintf(error, errorSize, "%s",
                 r == PORT_STATE_OTHER_BUILD ? "made by another version of the game" : "not a save state");
        return false;
    }
    sStateSlot = slot;
    ClearAudio();
    return true;
}

void RunPendingState()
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

// Slot description ("17/10/2026 21:30") and thumbnail for the menu.
bool StateInfo(int slot, char* text, size_t textSize, SDL_Texture** thumbnail)
{
    *thumbnail = nullptr;
    struct stat st;
    const std::string path = StatePath(slot);
    if (stat(path.c_str(), &st) != 0 || !(st.st_mode & S_IFREG)) {
        sThumbsValid[slot] = false;
        return false;
    }
    const time_t modified = st.st_mtime;
    if (const struct tm* tm = localtime(&modified))
        snprintf(text, textSize, "%02d/%02d/%04d %02d:%02d", tm->tm_mday, tm->tm_mon + 1, tm->tm_year + 1900,
                 tm->tm_hour, tm->tm_min);
    else
        snprintf(text, textSize, "?");

    if (!sThumbsValid[slot]) {
        const size_t size = Port_StateSize();
        const std::vector<uint8_t> buf = LoadWholeFile(path);
        if (buf.size() >= size + kThumbBytes) {
            if (!sThumbs[slot])
                sThumbs[slot] = SDL_CreateTexture(sRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
                                                  GBA_SCREEN_WIDTH, GBA_SCREEN_HEIGHT);
            if (sThumbs[slot]) {
                SDL_UpdateTexture(sThumbs[slot], nullptr, buf.data() + size, GBA_SCREEN_WIDTH * 4);
                SDL_SetTextureScaleMode(sThumbs[slot], SDL_ScaleModeLinear);
            }
        }
        sThumbsValid[slot] = true;
    }
    *thumbnail = sThumbs[slot];
    return true;
}

// For the menu: what the pacing options do on this screen (ASCII).
void SyncStatus(char* text, size_t size)
{
    int divisor;
    double speed;

    if (sRefreshHz <= 0)
        snprintf(text, size, "Unknown refresh rate: the GBA clock is used (59.73 Hz).");
    else if (sSyncDivisor)
        snprintf(text, size, "Screen at %.2f Hz: the game runs at %.2f fps (%+.2f %%).", sRefreshHz,
                 sRefreshHz / sSyncDivisor, (sSyncSpeed - 1.0) * 100.0);
    else if (PortPacing_LockToDisplay(sRefreshHz, &divisor, &speed))
        snprintf(text, size, "Screen at %.2f Hz: the game runs at 59.73 fps (GBA clock).", sRefreshHz);
    else
        snprintf(text, size, "Screen at %.2f Hz: not a multiple of 60 Hz, the GBA clock is used.", sRefreshHz);
}

// ---- options menu -------------------------------------------------------------------
// menu.cpp draws it with ImGui (SDL2 + SDL_Renderer backends). It opens at a
// frame boundary; while it is open the loop stops stepping the game (a scenario
// run keeps stepping, with the input held back, so its steps keep their frames).

#if !defined(FE8_VITA) || defined(FE8_TEST_HARNESS)
void SetFullscreen(bool on);
#endif
uint64_t NowNs();

void MenuApplyConfig()
{
    if (!sAudioOn && sConfig.volume > 0)
        OpenAudio();
    ApplyVideoConfig();
    if (sConfig.touchControls == PORT_TOUCH_ON)
        sTouchVisible = true;
    else if (sConfig.touchControls == PORT_TOUCH_OFF)
        sTouchVisible = false;
#ifndef FE8_VITA
    const bool full = (SDL_GetWindowFlags(sSdlWindow) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0;
    if (full != sConfig.fullscreen)
        SetFullscreen(sConfig.fullscreen);
#endif
}

void MenuToast(const char* text)
{
    Toast("%s", text);
}

void MenuQuit()
{
    Port_RequestQuit();
}

void InitMenu()
{
    const PortMenuHost host = {
        .window = sSdlWindow,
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

// Puts the game into the menu state (audio and rumble stopped, input latched after).
void BeginMenuSession()
{
    Port_HostRumble(0, 0, 0, 0);
    ClearAudio();
    sMenuSession = true;
    PortMenu_Open();
}

// Saves settings.ini and returns the game to normal play.
void FinishMenuSession()
{
    sMenuSession = false;
#ifdef FE8_VITA
    char buf[4096];
    const size_t len = PortConfig_Format(&sConfig, buf, sizeof(buf));
    if (len < sizeof(buf)) {
        Port_VitaWriteFileAsync(sConfigPath.c_str(), reinterpret_cast<const uint8_t*>(buf), len);
    } else if (!PortConfig_Save(&sConfig, sConfigPath.c_str())) {
        Port_Log("can't write settings: %s", sConfigPath.c_str());
        Toast("Could not save settings.ini");
    }
#else
    if (!PortConfig_Save(&sConfig, sConfigPath.c_str())) {
        Port_Log("can't write settings: %s", sConfigPath.c_str());
        Toast("Could not save settings.ini");
    }
#endif
    ApplyVideoConfig();
    for (Finger& f : sFingers)
        f.down = false;
    sInputLatch = true;
    sFastForwardHeld = false;
    sFastForwardAxisHeld = false;
    sSkipPhase = 0;
    sSkipMode = 0;
    sSkipFade = 0.0f;
    sPrevValid = false;
    sAudioQueued = 0;
    sLastPresentNs = 0;
}

// ---- input ------------------------------------------------------------------------

void OpenFirstGamepad()
{
    if (sPad)
        return;
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (!SDL_IsGameController(i))
            continue;
        sPad = SDL_GameControllerOpen(i);
        if (sPad) {
            Port_Log("gamepad: %s", SDL_GameControllerName(sPad));
            return;
        }
    }
}

bool IsFastForwardButton(SDL_GamepadButton button)
{
    return button != SDL_GAMEPAD_BUTTON_INVALID && button == sConfig.bindings[PORT_INPUT_FAST_FORWARD].button;
}

bool PadButton(SDL_GamepadButton button)
{
    return sPad && button != SDL_GAMEPAD_BUTTON_INVALID && SDL_GameControllerGetButton(sPad, button);
}

bool AxisPast(const PortBinding& b)
{
    if (!sPad || b.axis == SDL_GAMEPAD_AXIS_INVALID)
        return false;
    const int v = SDL_GameControllerGetAxis(sPad, b.axis);
    const int threshold = 32767 * sConfig.stickDeadzone / 100;
    return (b.axisSign > 0 && v > threshold) || (b.axisSign < 0 && v < -threshold);
}

#ifdef FE8_TEST_HARNESS
// Scenario press tokens x/X/y/Y simulate right-stick directions for the
// configured fast-forward axis binding.
bool HarnessFastForwardAxisDown(uint16_t keys)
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

// Hold uses the thresholded axis level; Toggle flips once per threshold
// crossing (not once per frame while the stick stays held).
void UpdateFastForwardAxis(bool axisBound, bool axisDown, bool* held)
{
    if (sConfig.fastForwardToggle) {
        if (axisBound && axisDown && !sFastForwardAxisHeld)
            sFastForwardOn = !sFastForwardOn;
    } else if (axisBound && axisDown) {
        *held = true;
    }
    sFastForwardAxisHeld = axisBound && axisDown;
}

// Controller combos, edge-triggered (gamepad buttons, and harness scenario presses): menu opens with
// L+R+Select or Select+Start, L+R+Up saves a state and L+R+Down loads one.
// Returns true while a combo is held, so it doesn't reach the game.
bool UpdateControllerHotkeys(uint16_t keys, bool allowMenuCombo)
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
    save = (keys & (lr | PORT_KEY_UP)) == (lr | PORT_KEY_UP);
    load = (keys & (lr | PORT_KEY_DOWN)) == (lr | PORT_KEY_DOWN);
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

// Keyboard (raw scancodes), gamepad buttons and sticks, with the settings.ini
// bindings; also updates the fast-forward state.
uint16_t PollRealKeys()
{
    uint16_t keys = 0;
#ifndef FE8_VITA
    uint16_t padKeys = 0; // the controller's share, for its combos
#endif
    const Uint8* kb = SDL_GetKeyboardState(nullptr);
    for (int k = 0; k < PORT_INPUT_GBA_COUNT; k++) {
        const PortBinding* b = &sConfig.bindings[k];
        bool down = false;
        if (b->key != SDL_SCANCODE_UNKNOWN && kb[b->key])
            down = true;
        if (PadButton(b->button) || AxisPast(*b)) {
            down = true;
#ifndef FE8_VITA
            padKeys |= (uint16_t)(1u << k);
#endif
        }
        if (down)
            keys |= (uint16_t)(1u << k);
    }
#ifdef FE8_VITA
    // Keep the documented hardware chords usable after remapping game inputs.
    uint16_t padKeys = keys & (PORT_KEY_A | PORT_KEY_B);
    if (PadButton(SDL_CONTROLLER_BUTTON_BACK))
        padKeys |= PORT_KEY_SELECT;
    if (PadButton(SDL_CONTROLLER_BUTTON_START))
        padKeys |= PORT_KEY_START;
    if (PadButton(SDL_CONTROLLER_BUTTON_LEFTSHOULDER))
        padKeys |= PORT_KEY_L;
    if (PadButton(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER))
        padKeys |= PORT_KEY_R;
    if (PadButton(SDL_CONTROLLER_BUTTON_DPAD_UP))
        padKeys |= PORT_KEY_UP;
    if (PadButton(SDL_CONTROLLER_BUTTON_DPAD_DOWN))
        padKeys |= PORT_KEY_DOWN;
#endif
    if (UpdateControllerHotkeys(padKeys, true))
        sInputLatch = true;
    {
        const PortBinding* ff = &sConfig.bindings[PORT_INPUT_FAST_FORWARD];
        bool held = (ff->key != SDL_SCANCODE_UNKNOWN && kb[ff->key]) || PadButton(ff->button);
        UpdateFastForwardAxis(ff->axis != SDL_GAMEPAD_AXIS_INVALID, AxisPast(*ff), &held);
        sFastForwardHeld = held;
    }
    keys |= TouchKeys();
#if !defined(FE8_VITA) || defined(FE8_VITA_TEST)
    if (sComboAt && Port_FrameCount() >= sComboAt && Port_FrameCount() < sComboAt + 10)
        keys |= PORT_KEY_A | PORT_KEY_B | PORT_KEY_START | PORT_KEY_SELECT;
#endif

    // After a menu closes, the buttons that closed it may still be held: the
    // game only sees input again once everything was released.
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
    return keys;
}

#if !defined(FE8_VITA) || defined(FE8_TEST_HARNESS)
void SetFullscreen(bool on)
{
#ifdef FE8_VITA
    (void)on; // The native 960x544 window always covers the panel.
#else
    sConfig.fullscreen = on;
    SDL_SetWindowFullscreen(sSdlWindow, on ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
#endif
}
#endif

// sdl2w forwards every raw event here (controllerAsKeys is off, so controller
// buttons never become keyboard keys).
void HandleEvent(const SDL_Event& e)
{
    if (PortMenu_IsOpen()) {
        // The menu has the keyboard, mouse, touch and gamepad; the game is paused.
        if (e.type == SDL_CONTROLLERDEVICEADDED)
            OpenFirstGamepad();
        else if (e.type == SDL_CONTROLLERDEVICEREMOVED && sPad &&
                 SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(sPad)) == e.cdevice.which) {
            SDL_GameControllerClose(sPad);
            sPad = nullptr;
            OpenFirstGamepad();
        } else if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED) {
            sMeasuredHz = 0;
            UpdateDisplaySync();
        }
        PortMenu_HandleEvent(&e);
        return;
    }
    switch (e.type) {
    case SDL_WINDOWEVENT:
        if (e.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED) {
            sMeasuredHz = 0;
            UpdateDisplaySync();
        }
        break;
    case SDL_KEYDOWN:
        if (e.key.repeat)
            break;
        if (e.key.keysym.sym == SDLK_F11) {
#ifndef FE8_VITA
            SetFullscreen(!sConfig.fullscreen);
            if (!sHarness)
                PortConfig_Save(&sConfig, sConfigPath.c_str());
#endif
        } else if (e.key.keysym.sym == SDLK_ESCAPE || e.key.keysym.sym == SDLK_F1 ||
                   e.key.keysym.sym == SDLK_AC_BACK) {
            sMenuRequested = true;
        } else if (e.key.keysym.sym == SDLK_F5) {
            sPendingState = sStateSlot;
        } else if (e.key.keysym.sym == SDLK_F8) {
            sPendingState = -sStateSlot;
        } else if (sConfig.fastForwardToggle &&
                   e.key.keysym.scancode == sConfig.bindings[PORT_INPUT_FAST_FORWARD].key) {
            sFastForwardOn = !sFastForwardOn;
        } else if (!sHarness && !PortMenu_IsOpen()) {
            const SDL_Scancode sc = e.key.keysym.scancode;
            const bool isStart = sc != SDL_SCANCODE_UNKNOWN && sc == sConfig.bindings[PORT_INPUT_START].key;
            const bool isB = sc != SDL_SCANCODE_UNKNOWN && sc == sConfig.bindings[PORT_INPUT_B].key;
            const Uint8* kb = SDL_GetKeyboardState(nullptr);
            const SDL_Scancode selSc = sConfig.bindings[PORT_INPUT_SELECT].key;
            const bool selHeld = selSc != SDL_SCANCODE_UNKNOWN && kb[selSc];
            if ((sSkipPhase == 1 || sSkipPhase == 2) && (isStart || isB)) {
                sSkipPhase = 3;
                ClearAudio();
                sInputLatch = true;
            } else if (sSkipPhase == 0 && sc == SDL_SCANCODE_D && !e.key.repeat) {
                Port_DangerZoneToggle();
            } else if (sSkipPhase == 0 && isStart && !selHeld) {
                const int mode = Port_SkipCanStart();
                if (mode) {
                    sSkipMode = mode;
                    sSkipPhase = 1;
                    sSkipFade = 0.0f;
                    sSkipDeadBlueBaseline = Port_CountDeadBlueUnits();
                    ClearAudio();
                    sInputLatch = true;
                }
            }
        }
        break;
    case SDL_FINGERDOWN:
        HandleFinger(e.tfinger, true, true);
        break;
#ifndef __vita__
    case SDL_MOUSEBUTTONDOWN:
        // A touchscreen's synthetic mouse was already handled as a finger.
        if (e.button.button == SDL_BUTTON_LEFT && e.button.which != SDL_TOUCH_MOUSEID) {
            int w, h, ww = 0, wh = 0;
            OutputSize(&w, &h);
            SDL_GetWindowSize(sSdlWindow, &ww, &wh);
            if (ww > 0 && wh > 0)
                QueuePointerTap((float)e.button.x * w / ww, (float)e.button.y * h / wh);
        }
        break;
#endif
    case SDL_FINGERMOTION:
        HandleFinger(e.tfinger, true, false);
        break;
    case SDL_FINGERUP:
        HandleFinger(e.tfinger, false, false);
        break;
    case SDL_CONTROLLERDEVICEADDED:
        OpenFirstGamepad();
        if (sConfig.touchControls == PORT_TOUCH_AUTO)
            sTouchVisible = false;
        break;
    case SDL_CONTROLLERDEVICEREMOVED:
        if (sPad && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(sPad)) == e.cdevice.which) {
            SDL_GameControllerClose(sPad);
            sPad = nullptr;
            OpenFirstGamepad();
        }
        break;
    case SDL_CONTROLLERBUTTONDOWN: {
        const auto button = (SDL_GamepadButton)e.cbutton.button;
        if (sConfig.touchControls == PORT_TOUCH_AUTO)
            sTouchVisible = false;
        if (button == SDL_GAMEPAD_BUTTON_GUIDE)
            sMenuRequested = true;
        // Select+Start (not A+B+Select+Start: that is the game's soft reset).
        if ((button == SDL_GAMEPAD_BUTTON_BACK || button == SDL_GAMEPAD_BUTTON_START) &&
            PadButton(SDL_GAMEPAD_BUTTON_BACK) && PadButton(SDL_GAMEPAD_BUTTON_START) &&
            !PadButton(sConfig.bindings[PORT_INPUT_A].button) && !PadButton(sConfig.bindings[PORT_INPUT_B].button))
            sMenuRequested = true;
        if (sConfig.fastForwardToggle && IsFastForwardButton(button))
            sFastForwardOn = !sFastForwardOn;
        if (!sHarness && !PortMenu_IsOpen()) {
            const bool isStart = button == sConfig.bindings[PORT_INPUT_START].button;
            const bool isB = button == sConfig.bindings[PORT_INPUT_B].button;
            const bool selHeld = PadButton(sConfig.bindings[PORT_INPUT_SELECT].button) ||
                                 PadButton(SDL_GAMEPAD_BUTTON_BACK);
            if ((sSkipPhase == 1 || sSkipPhase == 2) && (isStart || isB)) {
                sSkipPhase = 3;
                ClearAudio();
                sInputLatch = true;
            } else if (sSkipPhase == 0 && button == SDL_GAMEPAD_BUTTON_WEST) {
                Port_DangerZoneToggle();
            } else if (sSkipPhase == 0 && isStart && !selHeld) {
                const int mode = Port_SkipCanStart();
                if (mode) {
                    sSkipMode = mode;
                    sSkipPhase = 1;
                    sSkipFade = 0.0f;
                    sSkipDeadBlueBaseline = Port_CountDeadBlueUnits();
                    ClearAudio();
                    sInputLatch = true;
                }
            }
        }
        break;
    }
    default:
        break;
    }
}

#ifdef FE8_TEST_HARNESS
// Input self-test (FE8_INPUT_SELFTEST=1 in a scenario run): drives the real
// keyboard/gamepad path with a virtual SDL joystick and the raw keyboard state,
// before the game starts. Returns an error text, or null when everything held.
const char* InputSelfTest()
{
    static char error[160];
    auto fail = [](const char* what, unsigned got, unsigned want) {
        snprintf(error, sizeof(error), "%s: got 0x%03x, want 0x%03x", what, got, want);
        return error;
    };
    const Uint8* kb = SDL_GetKeyboardState(nullptr);
    Uint8* keyState = const_cast<Uint8*>(kb);

    // Keyboard: every bound scancode reaches exactly its GBA key.
    for (int k = 0; k < PORT_INPUT_GBA_COUNT; k++) {
        const SDL_Scancode sc = sConfig.bindings[k].key;
        if (sc == SDL_SCANCODE_UNKNOWN)
            continue;
        keyState[sc] = 1;
        const uint16_t got = PollRealKeys();
        keyState[sc] = 0;
        if (got != (1u << k))
            return fail(PortConfig_InputName(k), got, 1u << k);
    }
    if (PollRealKeys() != 0)
        return fail("idle keyboard", PollRealKeys(), 0);

    // Gamepad: a virtual joystick with a standard controller layout. The test
    // window has no focus (hidden desktop), and SDL drops unfocused input.
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (sPad) {
        SDL_GameControllerClose(sPad);
        sPad = nullptr;
    }
    SDL_VirtualJoystickDesc desc;
    SDL_zero(desc);
    desc.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
    desc.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    desc.naxes = 6;
    desc.nbuttons = 15;
    desc.name = "FE8 selftest pad";
    int index = SDL_JoystickAttachVirtualEx(&desc);
    if (index < 0)
        return "can't attach a virtual joystick";
    char guid[64];
    SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(index), guid, sizeof(guid));
    char mapping[512];
    snprintf(mapping, sizeof(mapping),
             "%s,FE8 selftest pad,a:b0,b:b1,x:b2,y:b3,back:b4,guide:b5,start:b6,leftstick:b7,rightstick:b8,"
             "leftshoulder:b9,rightshoulder:b10,dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,leftx:a0,lefty:a1,"
             "rightx:a2,righty:a3,lefttrigger:a4,righttrigger:a5,",
             guid);
    SDL_GameControllerAddMapping(mapping);
    SDL_Event e;
    auto pump = [&] {
        SDL_PumpEvents();
        while (SDL_PollEvent(&e))
            HandleEvent(e); // hot-plug: SDL_CONTROLLERDEVICEADDED / REMOVED
    };
    pump();
    if (!sPad)
        sPad = SDL_GameControllerOpen(index);
    if (!sPad)
        return "the virtual controller did not open";
    SDL_Joystick* joy = SDL_GameControllerGetJoystick(sPad);
    // The controller must not leak into the keyboard path.
    for (int b = 0; b < 15; b++) {
        SDL_JoystickSetVirtualButton(joy, b, 1);
        SDL_GameControllerUpdate();
        for (int sc = 0; sc < SDL_NUM_SCANCODES; sc++)
            if (kb[sc])
                return "a controller button became a keyboard key";
        SDL_JoystickSetVirtualButton(joy, b, 0);
    }
    SDL_GameControllerUpdate();
    // Each bound button reaches its GBA key (b0..b14 follow SDL's button order).
    for (int k = 0; k < PORT_INPUT_GBA_COUNT; k++) {
        const SDL_GamepadButton button = sConfig.bindings[k].button;
        if (button == SDL_GAMEPAD_BUTTON_INVALID)
            continue;
        SDL_JoystickSetVirtualButton(joy, button, 1);
        SDL_GameControllerUpdate();
        uint16_t want = 0;
        for (int j = 0; j < PORT_INPUT_GBA_COUNT; j++)
            if (sConfig.bindings[j].button == button)
                want |= (uint16_t)(1u << j);
        const uint16_t got = PollRealKeys();
        SDL_JoystickSetVirtualButton(joy, button, 0);
        SDL_GameControllerUpdate();
        if (got != want)
            return fail(PortConfig_InputName(k), got, want);
    }
    // Stick dead zone: just inside is ignored, just past it counts.
    const PortBinding* right = &sConfig.bindings[PORT_INPUT_RIGHT];
    if (right->axis != SDL_GAMEPAD_AXIS_INVALID && right->axisSign > 0) {
        const int threshold = 32767 * sConfig.stickDeadzone / 100;
        SDL_JoystickSetVirtualAxis(joy, right->axis, (Sint16)(threshold - 50));
        SDL_GameControllerUpdate();
        if (PollRealKeys() & PORT_KEY_RIGHT)
            return "stick inside the dead zone counted";
        SDL_JoystickSetVirtualAxis(joy, right->axis, (Sint16)std::min(threshold + 50, 32767));
        SDL_GameControllerUpdate();
        if (!(PollRealKeys() & PORT_KEY_RIGHT))
            return "stick past the dead zone was ignored";
        SDL_JoystickSetVirtualAxis(joy, right->axis, 0);
        SDL_GameControllerUpdate();
    }
    // Real controller combos: L+R+Up requests a state save, L+R+Down a load,
    // each once per press, and the game sees none of it.
    {
        const SDL_GamepadButton l = sConfig.bindings[PORT_INPUT_L].button, r = sConfig.bindings[PORT_INPUT_R].button;
        const SDL_GamepadButton up = sConfig.bindings[PORT_INPUT_UP].button,
                                down = sConfig.bindings[PORT_INPUT_DOWN].button;
        if (l != SDL_GAMEPAD_BUTTON_INVALID && r != SDL_GAMEPAD_BUTTON_INVALID && up != SDL_GAMEPAD_BUTTON_INVALID &&
            down != SDL_GAMEPAD_BUTTON_INVALID) {
            const SDL_GamepadButton third[2] = { up, down };
            for (int i = 0; i < 2; i++) {
                sPendingState = 0;
                for (SDL_GamepadButton b : { l, r, third[i] })
                    SDL_JoystickSetVirtualButton(joy, b, 1);
                SDL_GameControllerUpdate();
                const uint16_t first = PollRealKeys();
                const int requested = sPendingState;
                sPendingState = 0;
                const uint16_t again = PollRealKeys(); // held: no second request
                const int repeated = sPendingState;
                for (SDL_GamepadButton b : { l, r, third[i] })
                    SDL_JoystickSetVirtualButton(joy, b, 0);
                SDL_GameControllerUpdate();
                PollRealKeys();
                PollRealKeys();
                sPendingState = 0;
                if (requested != (i == 0 ? sStateSlot : -sStateSlot))
                    return fail(i == 0 ? "L+R+Up save request" : "L+R+Down load request", (unsigned)requested, 0);
                if (first != 0 || again != 0 || repeated != 0)
                    return fail("controller combo reached the game or repeated", first | again, repeated);
            }
        }
    }
    // Fast-forward: hold mode follows the button; toggle mode flips per press.
    const PortBinding* ff = &sConfig.bindings[PORT_INPUT_FAST_FORWARD];
    if (ff->button != SDL_GAMEPAD_BUTTON_INVALID) {
        const bool toggleWas = sConfig.fastForwardToggle;
        sConfig.fastForwardToggle = false;
        SDL_JoystickSetVirtualButton(joy, ff->button, 1);
        SDL_GameControllerUpdate();
        PollRealKeys();
        if (!FastForwarding())
            return "fast-forward button did not hold fast-forward";
        SDL_JoystickSetVirtualButton(joy, ff->button, 0);
        SDL_GameControllerUpdate();
        PollRealKeys();
        if (FastForwarding())
            return "fast-forward stayed on after release";
        sConfig.fastForwardToggle = true;
        sFastForwardOn = false;
        for (int press = 0; press < 2; press++) {
            SDL_JoystickSetVirtualButton(joy, ff->button, 1);
            pump();
            SDL_JoystickSetVirtualButton(joy, ff->button, 0);
            pump();
            if (FastForwarding() != (press == 0))
                return "fast-forward toggle did not flip";
        }
        sConfig.fastForwardToggle = toggleWas;
        sFastForwardOn = false;
    }
    // Rumble through the gamepad (virtual devices have no motors: must not crash).
    Port_HostRumble(0.5f, 0.5f, 0, 0);
    Port_HostRumble(0, 0, 0, 0);
    // Unplug: the controller closes; plug it back in: it reopens.
    SDL_JoystickDetachVirtual(index);
    pump();
    if (sPad)
        return "the controller stayed open after it was removed";
    if (PollRealKeys() != 0)
        return "keys held with no controller";
    index = SDL_JoystickAttachVirtualEx(&desc);
    SDL_GameControllerAddMapping(mapping);
    pump();
    if (!sPad)
        sPad = SDL_GameControllerOpen(index);
    if (!sPad)
        return "the controller did not reopen after being plugged in again";
    SDL_JoystickDetachVirtual(index);
    pump();
    return nullptr;
}
#endif

// ---- pacing -----------------------------------------------------------------------

// Did presenting wait for VSync lately? Pacing by VSync only works if it does
// (not with a hidden window, or a driver that ignores it).
bool VsyncWorks()
{
    return VsyncWanted() && sRefreshNs > 0 && sVsyncScore > 0.5f;
}

int CompareU32(const void* a, const void* b)
{
    const uint32_t x = *(const uint32_t*)a, y = *(const uint32_t*)b;
    return x < y ? -1 : x > y;
}

// While locked, checks that VSync really ticks at the reported rate. Refreshes
// missed when a frame runs late only make intervals longer, so the lower
// quartile of the time between presents is the real refresh period.
void CheckRefreshRate(uint64_t now)
{
    constexpr int kCount = (int)(sizeof(sIntervals) / sizeof(sIntervals[0]));
    if (sLastPresentNs && now - sLastPresentNs < 200000000ull)
        sIntervals[sIntervalCount++] = (uint32_t)(now - sLastPresentNs);
    sLastPresentNs = now;
    if (sIntervalCount < kCount)
        return;
    sIntervalCount = 0;
    qsort(sIntervals, kCount, sizeof(sIntervals[0]), CompareU32);
    const double hz = 1e9 / sIntervals[kCount / 4];
    if (std::fabs(hz - sRefreshHz) > sRefreshHz * 0.05) {
        Port_Log("VSync runs at %.2f Hz, not %.2f Hz", hz, sRefreshHz);
        sMeasuredHz = hz;
        UpdateDisplaySync();
    }
}

// Called at the start of a loop step: the present of the previous step
// (sdl2w's SDL_RenderPresent) just returned, so how long it took tells whether
// it waited for the refresh. The extra presents of a locked step are timed in
// PresentAgain, so the refresh check sees every refresh, not one per game frame.
void NotePresent(uint64_t now)
{
    if (!sStepEndNs)
        return;
    const bool waited = now - sStepEndNs >= sRefreshNs / 4;
    sVsyncScore += ((waited ? 1.0f : 0.0f) - sVsyncScore) * 0.1f;
    if (sSyncDivisor && VsyncWorks() && !FastForwarding())
        CheckRefreshRate(now);
    else
        sLastPresentNs = 0;
}

uint64_t NowNs()
{
    const uint64_t c = SDL_GetPerformanceCounter(), f = SDL_GetPerformanceFrequency();
    return (c / f) * 1000000000ull + (c % f) * 1000000000ull / f;
}

// Sleeps until the next tick of a `frameNs` clock.
void WaitTick(uint64_t frameNs)
{
    const uint64_t now = NowNs();
    sNextFrameNs += frameNs;
    if (sNextFrameNs > now) {
        const uint64_t waitNs = sNextFrameNs - now;
        if (waitNs > 2000000ull)
            SDL_Delay((Uint32)((waitNs - 1500000ull) / 1000000ull));
        while (NowNs() < sNextFrameNs) {
        }
    } else if (now - sNextFrameNs > 4 * kGbaFrameNs) {
        sNextFrameNs = now; // fell far behind (debugger, window drag): resync
    }
}

// Presents the drawn scene as one more refresh and draws it again for the next
// present (sdl2w's own, after the loop step).
void PresentAgain()
{
#ifdef FE8_VITA
    sWindow->getDraw().renderIntermediate();
#else
    SDL_RenderPresent(sRenderer);
#endif
    if (sSyncDivisor && VsyncWorks() && !FastForwarding())
        CheckRefreshRate(NowNs());
    const float blend =
        sBlendActive ? PortPacing_BlendAlpha(NowNs() + sRefreshNs, sFrameShownNs, kGbaFrameNs) : 1.0f;
    DrawScene(blend);
}

void LogSyncStats()
{
    const uint64_t now = NowNs();
    sSyncLogFrames++;
    if (now - sSyncLogNs < 5000000000ull)
        return;
    unsigned dry = 0;
    if (sAudioOn) {
        SDL_LockMutex(sAudioLock);
        dry = sAudioDry;
        sAudioDry = 0;
        SDL_UnlockMutex(sAudioLock);
        sAudioDryTotal += dry;
    }
    Port_Log("pacing: %.3f game fps, sound queue %.1f ms (max %.1f), target %.1f, ratio %.5f, ran dry %u, dropped %u, %s",
             sSyncLogFrames * 1e9 / (double)(now - sSyncLogNs),
             sAudioOn ? AudioQueuedFrames() * 1000.0 / sAudioRate : 0.0, sAudioMaxQueued * 1000.0 / sAudioRate,
             AudioTarget() / PORT_AUDIO_RATE * 1000, sAudioRatio, dry, sAudioDropped,
             sSyncDivisor ? "locked to the display" : sBlendActive ? "blending" : "GBA clock");
    sAudioDroppedTotal += sAudioDropped;
    sAudioDropped = 0;
    sAudioMaxQueued = 0;
    sSyncLogNs = now;
    sSyncLogFrames = 0;
}

// Opens a UTF-8 path for reading. Windows' narrow fopen uses the ANSI code
// page, so a file the Open dialog returns from a non-ASCII folder needs the
// wide API.
FILE* OpenForReading(const std::string& path)
{
#ifdef _WIN32
    const int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    if (n <= 0)
        return nullptr;
    std::wstring wide((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wide.data(), n);
    return _wfopen(wide.c_str(), L"rb");
#else
    return fopen(path.c_str(), "rb");
#endif
}

std::vector<uint8_t> LoadWholeFile(const std::string& path)
{
    std::vector<uint8_t> data;
    FILE* f = OpenForReading(path);
    if (!f)
        return data;
    constexpr long kMaxRomSize = 32 * 1024 * 1024; // GBA cartridge address space
    if (fseek(f, 0, SEEK_END) == 0) {
        const long len = ftell(f);
        if (len > 0 && len <= kMaxRomSize && fseek(f, 0, SEEK_SET) == 0) {
            data.resize((size_t)len);
            if (fread(data.data(), 1, data.size(), f) != data.size())
                data.clear();
        } else if (len > kMaxRomSize) {
            Port_Log("bad file size for %s", path.c_str());
        }
    }
    fclose(f);
    return data;
}

#ifndef FE8_VITA
// Writes `data` as `path`, so a reader never sees a torn file and no failure
// loses the last complete copy. The data is written to <path>.new, which only a
// write creates, so a complete <path>.tmp left by an earlier failure (perhaps the
// only good copy) is never truncated. The finished file then becomes <path>.tmp,
// the old primary moves to <path>.bak, and <path>.tmp is renamed over it. When a
// rename fails, the newest complete copy stays as <path>.new or <path>.tmp, where
// Port_HostLoadSave looks for it.
// Moves a complete <path>.new to <path>.tmp (replacing an older one there).
bool UnstageFile(const std::string& path)
{
    const std::string staged = path + ".new", tmp = path + ".tmp";
    remove(tmp.c_str());
    return rename(staged.c_str(), tmp.c_str()) == 0;
}

bool WriteFileSafely(const std::string& path, const uint8_t* data, size_t size)
{
    const std::string staged = path + ".new", tmp = path + ".tmp", bak = path + ".bak";
    // A complete <path>.new left by an earlier failure is the newest copy: move
    // it out of the way before writing, or give up rather than truncate it. One
    // of another size was cut short and is dropped.
    FILE* left = fopen(staged.c_str(), "rb");
    if (left) {
        const bool complete = fseek(left, 0, SEEK_END) == 0 && ftell(left) == (long)size;
        fclose(left);
        if (!complete) {
            remove(staged.c_str());
        } else if (!UnstageFile(path)) {
            Port_Log("can't move %s out of the way (kept)", staged.c_str());
            return false;
        }
    }
    FILE* f = fopen(staged.c_str(), "wb");
    if (!f)
        return false;
    bool ok = fwrite(data, 1, size, f) == size;
    ok = fflush(f) == 0 && ok;
    ok = fclose(f) == 0 && ok;
    if (!ok) {
        remove(staged.c_str());
        return false;
    }
    // The staged file is newer than any <path>.tmp, so that one can go.
    if (!UnstageFile(path)) {
        Port_Log("can't rename %s (kept)", staged.c_str());
        return false;
    }
    FILE* existing = fopen(path.c_str(), "rb");
    bool movedAside = false;
    if (existing) {
        fclose(existing);
        remove(bak.c_str());
        if (rename(path.c_str(), bak.c_str()) != 0) {
            Port_Log("can't move %s aside (%s kept)", path.c_str(), tmp.c_str());
            return false;
        }
        movedAside = true;
    }
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        Port_Log("can't replace %s (%s kept)", path.c_str(), tmp.c_str());
        if (movedAside && rename(bak.c_str(), path.c_str()) != 0)
            Port_Log("can't restore %s from %s", path.c_str(), bak.c_str());
        return false;
    }
    return true;
}
#endif

#ifdef FE8_VITA_TEST
// GXM only exposes the displayed buffer. Blit the texture at 1:1 and
// wait until the buffer is displayed before reading the requested region.
bool ReadVitaTexture(SDL_Texture* texture, int width, int height, std::vector<uint32_t>* pixels)
{
    // Drain prior flips before recording which buffer is currently displayed.
    SceDisplayFrameBuf previous{};
    previous.size = sizeof(previous);
    if (sceGxmDisplayQueueFinish() < 0 || sceDisplayWaitVblankStart() < 0 ||
        sceDisplayGetFrameBuf(&previous, SCE_DISPLAY_SETBUF_IMMEDIATE) < 0) {
        SDL_SetError("Vita display framebuffer is unavailable");
        return false;
    }
    const SDL_Rect region{0, 0, width, height};
    if (!texture || SDL_SetRenderTarget(sRenderer, nullptr) != 0 ||
        SDL_RenderSetViewport(sRenderer, nullptr) != 0 ||
        SDL_RenderSetClipRect(sRenderer, nullptr) != 0)
        return false;
    // A queued window flip can latch while this scratch frame is being
    // submitted. Tag the scratch frame outside the rectangle we return.
    static uint8_t captureId;
    const bool scratch = width < kVitaWidth && height < kVitaHeight;
    if (scratch)
        ++captureId;
    // Use the center of each color band to tolerate channel rounding.
    constexpr uint32_t markerMask = 0x00f0f0f0u;
    const uint32_t marker = 0x00b80808u | ((captureId & 0xf0u) << 8) | ((captureId & 0x0fu) << 4);
    const SDL_Rect tagRect{kVitaWidth - 4, kVitaHeight - 4, 4, 4};
    const auto tagAt = [](const SceDisplayFrameBuf& fb) {
        const auto* source = static_cast<const uint32_t*>(fb.base);
        return source[(size_t)(kVitaHeight - 2) * fb.pitch + kVitaWidth - 2] & 0x00ffffffu;
    };
    const bool previousWasScratch = !scratch && previous.base && previous.width == kVitaWidth &&
        previous.height == kVitaHeight && previous.pitch >= previous.width &&
        (tagAt(previous) & markerMask) == (marker & markerMask);
    // The compositor can expose the marker before all tiles reach guest
    // memory. A scannable clear color detects tiles the blit hasn't replaced.
    constexpr uint32_t clear = 0x00f612dbu;
    pixels->resize((size_t)width * height);
    uint32_t tag = 0;
    for (int attempt = 0; attempt < 24; ++attempt) {
        if (SDL_SetRenderDrawColor(sRenderer, clear & 255, (clear >> 8) & 255, clear >> 16, 255) != 0 ||
            SDL_RenderClear(sRenderer) != 0 ||
            SDL_RenderCopy(sRenderer, texture, nullptr, &region) != 0)
            return false;
        if (scratch && (SDL_SetRenderDrawColor(sRenderer, marker & 255, (marker >> 8) & 255, marker >> 16, 255) != 0 ||
                        SDL_RenderFillRect(sRenderer, &tagRect) != 0))
            return false;
        SDL_RenderPresent(sRenderer);
        if (sceGxmDisplayQueueFinish() < 0 || sceDisplayWaitVblankStart() < 0)
            break;
        // Depending on the vblank boundary, the finished buffer is either
        // pending scanout or already on the display.
        for (const auto sync : {SCE_DISPLAY_SETBUF_NEXTFRAME, SCE_DISPLAY_SETBUF_IMMEDIATE}) {
            SceDisplayFrameBuf fb{};
            fb.size = sizeof(fb);
            if (sceDisplayGetFrameBuf(&fb, sync) < 0 || !fb.base ||
                fb.width != kVitaWidth || fb.height != kVitaHeight || fb.pitch < fb.width)
                continue;
            tag = tagAt(fb);
            const bool tagged = (tag & markerMask) == (marker & markerMask);
            // A reused display address is fresh if the preceding scratch tag
            // at that address disappeared when the final output replaced it.
            if (scratch ? !tagged : (tagged || (fb.base == previous.base && !previousWasScratch)))
                continue;
            const auto* source = static_cast<const uint32_t*>(fb.base);
            for (int y = 0; y < height; ++y)
                memcpy(pixels->data() + (size_t)y * width, source + (size_t)y * fb.pitch, width * sizeof(uint32_t));
            if (std::none_of(pixels->begin(), pixels->end(), [](uint32_t pixel) {
                    return (pixel & 0x00ffffffu) == clear;
                }))
                return true;
        }
    }
    SDL_SetError("Vita display did not produce a complete %s capture (tag %06x, expected %06x)",
                 scratch ? "game-frame" : "screen", (unsigned)tag, (unsigned)marker);
    return false;
}
#endif

#ifdef FE8_TEST_HARNESS
// Window capture for the harness's dump_screen: the renderer's output as ABGR.
bool ReadRendererOutput(std::vector<uint32_t>* pixels, int* width, int* height)
{
#ifdef FE8_VITA_TEST
    *width = kVitaWidth;
    *height = kVitaHeight;
    return ReadVitaTexture(sWindow->getDraw().getIntermediate(), *width, *height, pixels);
#else
    int w = 0, h = 0;
    if (SDL_GetRendererOutputSize(sRenderer, &w, &h) != 0 || w <= 0 || h <= 0) {
        SDL_SetError("renderer has no output size");
        return false;
    }
    pixels->assign((size_t)w * h, 0);
    if (SDL_RenderReadPixels(sRenderer, nullptr, SDL_PIXELFORMAT_ABGR8888, pixels->data(), w * 4) != 0)
        return false;
    bool visible = false;
    for (size_t i = 0; i < pixels->size() && !visible; ++i)
        visible = ((*pixels)[i] & 0xFFFFFFu) != 0;
    if (!visible) {
        SDL_SetError("renderer readback returned a black frame");
        return false;
    }
    *width = w;
    *height = h;
    return true;
#endif
}
#endif

// One sdl2w loop step: the game runs until it produced a frame, then the
// frame is drawn (sdl2w presents it after this returns).
#ifdef FE8_TEST_HARNESS
// Window test aid (FE8_TEST_WINDOW="4000:1280x720,4050:fs" in a scenario run):
// at the given frame, resize the window or toggle fullscreen, like the player
// dragging an edge or pressing F11. Auto widescreen then follows the window.
struct WindowAction {
    uint64_t frame;
    int w, h; // 0 = toggle fullscreen
};
std::vector<WindowAction> sWindowActions;

void ParseWindowActions(const char* text)
{
    while (text && *text) {
        WindowAction a{};
        char kind[8] = "";
        int n = 0;
        if (sscanf(text, "%llu:%dx%d%n", (unsigned long long*)&a.frame, &a.w, &a.h, &n) >= 3) {
        } else if (sscanf(text, "%llu:%7[a-z]%n", (unsigned long long*)&a.frame, kind, &n) == 2 &&
                   strcmp(kind, "fs") == 0) {
        } else {
            break;
        }
        sWindowActions.push_back(a);
        text += n;
        if (*text == ',')
            text++;
    }
}

void RunWindowActions()
{
    for (auto it = sWindowActions.begin(); it != sWindowActions.end();) {
        if (Port_FrameCount() < it->frame) {
            ++it;
            continue;
        }
        if (it->w > 0)
            SDL_SetWindowSize(sSdlWindow, it->w, it->h);
        else
            SetFullscreen(!sConfig.fullscreen);
        Port_Log("test window action at frame %llu: %s", (unsigned long long)Port_FrameCount(),
                 it->w > 0 ? "resize" : "fullscreen toggle");
        it = sWindowActions.erase(it);
    }
}
#endif

// Frame pacing, run by the loop after the frame is drawn: VSync plus the
// display-sync code, or the GBA clock. Frame blending shows the in-between
// refreshes first.
void PaceStep()
{
    // Scenario runs skip the host's frame pacing.
    if (sHarness && !sPaceScenario)
        return;
    const bool fast = FastForwarding();
    const uint64_t frameNs = fast ? kGbaFrameNs / (uint64_t)std::max(sConfig.fastForwardSpeed, 1) : kGbaFrameNs;

    if (sSyncLog)
        LogSyncStats();
    if (sSyncDivisor && !fast) {
        // Locked to the display: VSync (the present after this step) paces the
        // game. If it does not wait, a clock at the display's rate takes over.
        if (VsyncWorks())
            sNextFrameNs = NowNs();
        else
            WaitTick(sSyncFrameNs);
        return;
    }
    // The menu is drawn once per step on top of the paused game: redrawing the
    // game alone for the in-between refreshes would present a frame without it.
    if (sBlendActive && !PortMenu_IsOpen()) {
        while (NowNs() + sRefreshNs <= sNextFrameNs + frameNs) {
            const uint64_t before = NowNs();
            PresentAgain();
            if (NowNs() - before < sRefreshNs / 4)
                break; // presenting did not wait for VSync
        }
    }
    WaitTick(frameNs);
}

#ifdef FE8_VITA_TEST
int VitaLogStressWorker(void* data)
{
    const int id = *static_cast<const int*>(data);
    for (int n = 0; n < 300; ++n) {
        Port_Log("stress t=%d n=%04d", id, n);
        if (n % 7 == id)
            Port_VitaLogFlush();
        if (n % 40 == 0)
            SDL_Delay(1);
    }
    return 0;
}

void VitaLogStress()
{
    if (!VitaPathExists(VITA_TEST_DIR "/logstress.txt"))
        return;
    int ids[] = {0, 1, 2, 3};
    SDL_Thread* threads[4]{};
    Port_Log("log stress begin threads=4 lines=300");
    Port_VitaLogFlush();
    for (int id : ids) {
        threads[id] = SDL_CreateThread(VitaLogStressWorker, "fe8_log_stress", &ids[id]);
        if (!threads[id])
            Port_Log("stress worker %d failed to start: %s", id, SDL_GetError());
    }
    for (SDL_Thread* thread : threads)
        if (thread)
            SDL_WaitThread(thread, nullptr);
    Port_Log("log stress end");
    Port_VitaLogFlush();
}

void FlushPerfWindow()
{
    if (sPerfWindow.end > sPerfWindow.start) {
        if (sPerfWindowCount < kPerfWindows)
            sPerfWindows[sPerfWindowCount++] = sPerfWindow;
        else
            sPerfWindowsLost++;
    }
    sPerfWindow = {};
}

void SampleVitaFrame(uint64_t frame, uint64_t waitNs)
{
    const uint64_t now = NowNs();
    const uint64_t elapsed = sPerfTick ? now - sPerfTick : now - sPerfFrameBegin;
    sPerfTick = now;

    // A trace event can arrive after the game increments its frame count,
    // before the loop records that frame's time. Split at the trace index.
    if (frame >= sPerfBoundary) {
        FlushPerfWindow();
        sPerfBoundary = UINT64_MAX;
    }
    if (sPerfWindow.end != sPerfWindow.start && frame != sPerfWindow.end)
        FlushPerfWindow();
    if (sPerfWindow.end == sPerfWindow.start)
        sPerfWindow.start = frame;
    sPerfWindow.end = frame + 1;
    sPerfWindow.ns += elapsed;
    sPerfWindow.worst = std::max(sPerfWindow.worst, elapsed);
    for (int stage = PORT_PERF_START; stage <= PORT_PERF_INPUT; ++stage)
        sPerfWindow.stageNs[stage] += sPerfFrameStages[stage];
    sPerfWindow.ppuNs += sPerfFramePpu;
    sPerfWindow.gpuNs += sPerfFrameGpu;
    sPerfWindow.maxBands = std::max(sPerfWindow.maxBands, sPerfFrameBands);
    sPerfWindow.waitNs += waitNs;
    if (elapsed > kSlowFrameNs) {
        sPerfWindow.slow++;
        if (sPerfSlowCount < kPerfSlowFrames) {
            PerfSlowFrame& slow = sPerfSlowFrames[sPerfSlowCount++];
            slow.frame = frame;
            slow.ns = elapsed;
            slow.waitNs = waitNs;
            slow.gpuNs = sPerfFrameGpu;
            slow.bands = sPerfFrameBands;
            slow.dispcnt = sPerfDispcnt;
            slow.bldcnt = sPerfBldcnt;
            slow.alpha = sPerfAlpha;
            std::copy_n(sPerfFrameStages, PORT_PERF_INPUT + 1, slow.stageNs);
        } else {
            sPerfSlowLost++;
        }
    }
    sPerfWindow.dropped += sAudioDropped - sPerfLastDropped;
    sPerfLastDropped = sAudioDropped;
    if (sAudioOn) {
        SDL_LockMutex(sAudioLock);
        const unsigned dry = sAudioDry;
        sAudioDry = 0;
        SDL_UnlockMutex(sAudioLock);
        sAudioDryTotal += dry;
        sPerfWindow.dry += dry;
        sPerfWindow.dryCounts[frame - sPerfWindow.start] = dry;
    }
    if (sPerfWindow.end - sPerfWindow.start >= kPerfWindowFrames)
        FlushPerfWindow();
}
#endif

bool LoopStep()
{
    const uint64_t begin = NowNs();
    NotePresent(begin);
#ifdef FE8_TEST_HARNESS
    if (sHarness)
        RunWindowActions();
#endif
    // The menu closed by an event (Esc, Start) since the last step.
    if (sMenuSession && !PortMenu_IsOpen())
        FinishMenuSession();
#ifdef FE8_VITA_TEST
    sPerfFrameBegin = begin;
    sPerfFramePpu = 0;
    sPerfFrameGpu = 0;
    sPerfFrameBands = 0;
    sPerfDispcnt = sPerfBldcnt = sPerfAlpha = 0;
    std::fill_n(sPerfFrameStages, PORT_PERF_INPUT + 1, 0);
    const uint64_t frameBefore = Port_FrameCount();
#endif
    const bool menuPause = PortMenu_IsOpen() && !sHarness;
    if (sSkipPhase == 1 && !menuPause && !sHarness) {
        sSkipFade = std::min(1.0f, sSkipFade + 1.0f / 8.0f);
        if (sSkipFade >= 1.0f)
            sSkipPhase = 2;
        if (sPresented > 0)
            DrawScene(1.0f, true);
        PaceStep();
        return true;
    }
    if (sSkipPhase == 2 && !menuPause && !sHarness) {
        const uint64_t skipStart = NowNs();
        for (int i = 0; i < 96; i++) {
            sSkipFrame = true;
            const bool ok = Port_GameStep();
            sSkipFrame = false;
            if (!ok || Port_QuitRequested()) {
                sSkipPhase = 0;
                sSkipFade = 0.0f;
                return false;
            }
            if (!Port_SkipStillActive(sSkipMode, sSkipDeadBlueBaseline)) {
                sSkipPhase = 3;
                ClearAudio();
                break;
            }
            if (NowNs() - skipStart >= 10000000ULL)
                break;
        }
        if (sSkipPhase == 2) {
            if (sPresented > 0)
                DrawScene(1.0f, true);
            return true;
        }
    }
    if (sSkipPhase == 3 && !menuPause && !sHarness) {
        sSkipFade = std::max(0.0f, sSkipFade - 1.0f / 8.0f);
        if (sSkipFade <= 0.0f)
            sSkipPhase = 0;
    }
    bool stepped = menuPause;
#ifdef FE8_TEST_HARNESS
    if (sHarness && Harness_Active()) {
#ifdef __vita__
        // Unattended runs must not dim the screen or auto-suspend.
        static unsigned powerTick;
        if (powerTick++ % 60 == 0)
            sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
#endif
        const int batch = !sPaceScenario && !sGpuOracle && !PortMenu_IsOpen() ? Harness_FastForward() : 1;
        sHarnessBatch = batch > 1;
        // All but the last step of a batch skip drawing. A capture request,
        // the UI probe or a chapter boundary makes the next step the drawn, final one.
        bool draw = false;
        for (int i = 0;; ++i) {
            // The UI probe draws every frame.
            const bool last = draw || i >= batch - 1 || Harness_CapturePending() || Harness_UiProbeActive();
            const unsigned boundaries = Harness_BoundaryCount();
            sSkipFrame = !last;
            stepped = Port_GameStep();
            sSkipFrame = false;
            if (!stepped || last || Harness_Status() || Port_QuitRequested())
                break;
            draw = Harness_BoundaryCount() != boundaries || PortMenu_IsOpen();
        }
    } else
#endif
    if (!menuPause)
        stepped = Port_GameStep();
    const bool running = stepped && !Port_QuitRequested();
    if (!running
#ifdef FE8_VITA_TEST
        && !(sPaceScenario && Port_FrameCount() > frameBefore)
#endif
    )
        return false;
    if (sPresented == 0)
        return running; // nothing to show yet
    const bool menu = PortMenu_IsOpen();
    const bool locked = sSyncDivisor && !FastForwarding() && !menu;
#ifdef FE8_VITA_TEST
    const uint64_t drawBegin = sPaceScenario ? NowNs() : 0;
#endif
    if (!sSceneDrawn) {
        DrawScene(sBlendActive ? PortPacing_BlendAlpha(sFrameShownNs + sRefreshNs, sFrameShownNs, kGbaFrameNs) : 1.0f,
                  !menu);
        if (menu) {
            PortMenu_Render();
            if (!PortMenu_IsOpen())
                FinishMenuSession();
        }
    }
    sSceneDrawn = false;
    // Locked to the display: show the frame again for the other refreshes.
    if (locked && !sHarness) {
        for (int i = 1; i < sSyncDivisor; i++)
            PresentAgain();
    }
#ifdef FE8_VITA_TEST
    const uint64_t waitBegin = sPaceScenario ? NowNs() : 0;
#endif
    PaceStep();
#ifdef FE8_VITA_TEST
    if (sPaceScenario && Port_FrameCount() > frameBefore) {
        // sdl2w flips and pumps SDL events between LoopStep callbacks.
        const uint64_t hostOverhead = sPerfTick ? begin - sPerfTick : 0;
        sPerfFrameStages[PORT_PERF_PRESENTED] += waitBegin - drawBegin + hostOverhead;
        SampleVitaFrame(frameBefore, NowNs() - waitBegin);
    }
#endif
    sStepEndNs = NowNs();
#if !defined(FE8_VITA) || defined(FE8_VITA_TEST)
    // Frame limit applied after drawing, so the last frame is presented.
    return running && !(sMaxFrames && sPresented >= sMaxFrames);
#else
    return true;
#endif
}

#ifdef _WIN32
// The system "Open" dialog. comdlg32 is loaded on demand: linking it would
// load the Win32 GUI DLLs before the GBA mappings exist.
std::string PickRomFile()
{
    struct OpenFileName { // OPENFILENAMEW, declared here to keep windows.h out of this file
        DWORD lStructSize;
        void* hwndOwner;
        void* hInstance;
        const wchar_t* lpstrFilter;
        wchar_t* lpstrCustomFilter;
        DWORD nMaxCustFilter, nFilterIndex;
        wchar_t* lpstrFile;
        DWORD nMaxFile;
        wchar_t* lpstrFileTitle;
        DWORD nMaxFileTitle;
        const wchar_t* lpstrInitialDir;
        const wchar_t* lpstrTitle;
        DWORD Flags;
        WORD nFileOffset, nFileExtension;
        const wchar_t* lpstrDefExt;
        LPARAM lCustData;
        void* lpfnHook;
        const wchar_t* lpTemplateName;
        void* pvReserved;
        DWORD dwReserved, FlagsEx;
    };
    std::string result;
    HMODULE lib = LoadLibraryW(L"comdlg32.dll");
    if (!lib)
        return result;
    using OpenFn = BOOL(WINAPI*)(OpenFileName*);
    OpenFn open = (OpenFn)(void*)GetProcAddress(lib, "GetOpenFileNameW");
    if (open) {
        static wchar_t path[1024];
        path[0] = 0;
        SDL_SysWMinfo wm;
        SDL_VERSION(&wm.version);
        OpenFileName ofn{};
        ofn.lStructSize = sizeof(ofn);
        if (sSdlWindow && SDL_GetWindowWMInfo(sSdlWindow, &wm))
            ofn.hwndOwner = (void*)wm.info.win.window;
        ofn.lpstrFilter = L"GBA ROM (*.gba;*.bin;*.agb)\0*.gba;*.bin;*.agb\0All files\0*.*\0";
        ofn.nFilterIndex = 1;
        ofn.lpstrFile = path;
        ofn.nMaxFile = 1024;
        ofn.lpstrTitle = L"Choose your own ROM dump";
        ofn.Flags = 0x00001000 /*FILEMUSTEXIST*/ | 0x00000800 /*PATHMUSTEXIST*/ | 0x00000008 /*NOCHANGEDIR*/;
        if (open(&ofn)) {
            char utf8[4096];
            if (WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), nullptr, nullptr) > 0)
                result = utf8;
        }
    }
    FreeLibrary(lib);
    return result;
}
#elif !defined(FE8_VITA)
std::string PickRomFile()
{
    return std::string();
}
#endif

// The ROM-missing screen: shown until the player browses (Enter, A, click or
// tap) or quits (Esc, B).
void DrawRomScreen(const char* error)
{
    int w = 0, h = 0;
    SDL_GetRendererOutputSize(sRenderer, &w, &h);
    const int scale = std::max(1, h / 200);
    SDL_RenderSetLogicalSize(sRenderer, 0, 0);
    SDL_SetRenderDrawColor(sRenderer, 8, 8, 24, 255);
    SDL_RenderClear(sRenderer);
    int y = 8 * scale;
    auto text = [&](const char* t, SDL_Color c) {
        SDL_SetRenderDrawColor(sRenderer, c.r, c.g, c.b, 255);
        DrawText(8.0f * scale, (float)y, (float)scale, t);
        y += 12 * scale;
    };
    text(PORT_WINDOW_TITLE, { 255, 255, 255, 255 });
    y += 8 * scale;
#ifdef FE8_VITA
    text(error ? "The ROM could not be loaded." : "The game ROM is missing.", { 255, 160, 140, 255 });
    text("Copy your region-matched ROM dump to:", { 180, 180, 200, 255 });
    text(sRomCachePath.c_str(), { 180, 180, 200, 255 });
    text("Press Circle or Start to exit, then relaunch.", { 180, 180, 200, 255 });
#else
    char line[160];
    text("Choose your own ROM dump:", { 180, 180, 200, 255 });
#ifdef FE8_GAME_CERULEAN
    snprintf(line, sizeof(line), "Cerulean Crescent v2.12 (%s base)", Port_RomRegionName());
#else
    snprintf(line, sizeof(line), "Fire Emblem: The Sacred Stones (%s)", Port_RomRegionName());
#endif
    text(line, { 180, 180, 200, 255 });
    y += 8 * scale;
    text("Press A / Enter or click to browse.", { 180, 180, 200, 255 });
    text("Press B / Esc to quit.", { 180, 180, 200, 255 });
#endif
    if (error) {
        y += 8 * scale;
        text(error, { 255, 120, 120, 255 });
    }
    y += 8 * scale;
    text("SHA-1:", { 120, 120, 140, 255 });
    text(Port_RomExpectedSha1(), { 120, 120, 140, 255 });
    SDL_RenderPresent(sRenderer);
    ApplyVideoConfig();
}

} // namespace

extern "C" {

int Port_HostSkipIntro(void)
{
    return sConfig.skipIntro || sSkipIntroArg;
}

#ifdef FE8_VITA
static void VitaSaveShutdown();
#endif

bool Port_HostInit(const PortHostConfig* cfg)
{
    const char* noAudio = SDL_getenv("FE8_NO_AUDIO");
    sNoAudio = noAudio && *noAudio && strcmp(noAudio, "0") != 0;
    const char* saveArg = nullptr;
#if !defined(FE8_VITA) || defined(FE8_VITA_TEST)
    const char* scenarioPath = nullptr;
    const char* scenarioOut = nullptr;
#endif
#ifdef FE8_TEST_HARNESS
    const char* sRomArgCStr = nullptr;
#endif
    bool scenarioArgs = false;
#if !defined(FE8_VITA) || defined(FE8_VITA_TEST)
    for (int i = 1; i < cfg->argc; i++) {
        if (strcmp(cfg->argv[i], "--scenario") == 0)
            scenarioArgs = true;
    }
#ifdef FE8_TEST_HARNESS
    if (scenarioArgs) {
        // Strict parsing, before anything touches the player's settings, save
        // or ROM cache paths: only these options, each once, each with a value.
        for (int i = 1; i < cfg->argc; i++) {
            const char* option = cfg->argv[i];
            if (strcmp(option, "--no-audio") == 0 || strcmp(option, "--mute") == 0) {
                sNoAudio = true;
                continue;
            }
            const char* value = i + 1 < cfg->argc ? cfg->argv[i + 1] : "";
            if (!*value || strncmp(value, "--", 2) == 0) {
                Harness_Fail(2, "%s requires a value in scenario mode", option);
                return false;
            }
            const char** destination = nullptr;
            if (strcmp(option, "--scenario") == 0)
                destination = &scenarioPath;
            else if (strcmp(option, "--out") == 0)
                destination = &scenarioOut;
            else if (strcmp(option, "--save") == 0)
                destination = &saveArg;
            else if (strcmp(option, "--rom") == 0)
                destination = &sRomArgCStr;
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
        if (!scenarioPath || !scenarioOut) {
            Harness_Fail(2, "--scenario requires --out");
            return false;
        }
        if (sRomArgCStr)
            sRomArgPath = sRomArgCStr;
        // Opt-in sound for real-time scenario runs (the runner passes --no-audio).
        const char* keepAudio = SDL_getenv("FE8_TEST_AUDIO");
        if (keepAudio && *keepAudio && strcmp(keepAudio, "0") != 0)
            sNoAudio = false;
    }
#else
    if (scenarioArgs) {
        Port_Log("--scenario needs a harness build");
        return false;
    }
#endif
#endif
    for (int i = 1; !scenarioArgs && i < cfg->argc; i++) {
        const std::string a = cfg->argv[i];
        const bool hasValue = i + 1 < cfg->argc;
        if (a == "--no-audio" || a == "--mute")
            sNoAudio = true;
        else if (a == "--skip-intro")
            sSkipIntroArg = true;
#if !defined(FE8_VITA) || defined(FE8_VITA_TEST)
        else if (a == "--frames" && hasValue)
            sMaxFrames = strtoull(cfg->argv[++i], nullptr, 10);
        else if (a == "--combo-at" && hasValue)
            sComboAt = strtoull(cfg->argv[++i], nullptr, 10);
        else if (a == "--scenario" && hasValue)
            scenarioPath = cfg->argv[++i];
        else if (a == "--out" && hasValue)
            scenarioOut = cfg->argv[++i];
#endif
        else if (a == "--save" && hasValue)
            saveArg = cfg->argv[++i];
        else if (a == "--rom" && hasValue)
            sRomArgPath = cfg->argv[++i];
        else if (a.rfind("--", 0) != 0)
            sRomArgPath = a;
    }
#ifdef FE8_TEST_HARNESS
    const char* scenarioSave = saveArg;
#elif !defined(FE8_VITA)
    (void)scenarioOut;
#endif

#ifdef FE8_VITA
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(VITA_DATA_DIR, 0777);
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
    Port_Log("clocks: arm=%d bus=%d gpu=%d xbar=%d MHz", scePowerGetArmClockFrequency(),
             scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency());
    SDL_SetHint(SDL_HINT_VITA_TOUCH_MOUSE_DEVICE, "0");
    const std::string prefPath = VITA_DATA_DIR "/";
    snprintf(sRegionSuffix, sizeof(sRegionSuffix), "_%s", FE8_ROM_REGION_LOWER);
#ifdef FE8_GAME_CERULEAN
    sRomCachePath = prefPath + "CeruleanCrescent.gba";
#else
    sRomCachePath = prefPath + "fe8" + sRegionSuffix + ".gba";
#endif
#ifdef FE8_VITA_TEST
    if (!scenarioPath && VitaPathExists(VITA_TEST_DIR "/scenario.json")) {
        scenarioPath = VITA_TEST_DIR "/scenario.json";
        scenarioOut = VITA_TEST_DIR "/run";
        sceIoMkdir(scenarioOut, 0777);
        if (sRomArgPath.empty())
            sRomArgPath = sRomCachePath;
    }
#endif
#else
#if defined(_WIN32) && defined(FE8_GAME_CERULEAN)
    char* pref = SDL_GetPrefPath(nullptr, PORT_CC_DATA_DIR);
    if (!pref) {
        Port_Log("Cannot open Cerulean Crescent data directory: %s", SDL_GetError());
        return false;
    }
#else
    char* pref = SDL_GetPrefPath("fire-emblem-ss-recomp", "fe8");
#endif
    const std::string prefPath = pref ? pref : "";
    SDL_free(pref);
    // Each region keeps its own save and ROM copy: all builds share this
    // folder. The US build keeps the original names.
    const char* suffix = strcmp(Port_RomRegionName(), "US") == 0 ? "" : Port_RomRegionName();
    snprintf(sRegionSuffix, sizeof(sRegionSuffix), "%s%s", suffix[0] ? "_" : "", suffix);
    for (char* c = sRegionSuffix; *c; c++)
        *c = (char)SDL_tolower((unsigned char)*c);
    sRomCachePath = prefPath + "rom" + sRegionSuffix + ".gba";
#endif
    sSavePath = prefPath + "fe8" + sRegionSuffix + ".sav";
#if !defined(FE8_VITA) || defined(FE8_VITA_TEST)
    if (saveArg && !scenarioPath)
        sSavePath = saveArg;
#else
    if (saveArg)
        sSavePath = saveArg;
#endif
    sDataDir = prefPath;
#ifdef FE8_TEST_HARNESS
    // Scenario runs keep settings.ini and save states in the run directory so
    // they never read or change the player's own files.
    if (scenarioPath)
        sDataDir = std::string(scenarioOut) + "/";
    sHarness = scenarioPath != nullptr;
#endif
    sConfigPath = sDataDir + "settings.ini";
    PortConfig_Defaults(&sConfig);
    if (!PortConfig_Load(&sConfig, sConfigPath.c_str()))
        PortConfig_Save(&sConfig, sConfigPath.c_str()); // first run: write the defaults
    Port_Log("settings: %s", sConfigPath.c_str());

#ifdef FE8_VITA
    const int windowW = kVitaWidth, windowH = kVitaHeight;
    const bool resizable = false;
    const bool useIntermediate = true;
#else
    const int startW =
        PortConfig_WideWidth(sConfig.widescreen == PORT_WIDE_AUTO ? PORT_WIDE_OFF : sConfig.widescreen, 1.5f);
    const int windowW = startW * sConfig.windowScale, windowH = GBA_SCREEN_HEIGHT * sConfig.windowScale;
    const bool resizable = true;
    const bool useIntermediate = false;
#endif
    try {
        sdl2w::Window::init();
        sStore = std::make_unique<sdl2w::Store>();
        sWindow = std::make_unique<sdl2w::Window>(
            *sStore, sdl2w::Window2Params{ .mode = sdl2w::DrawMode::GPU,
                                           .title = PORT_WINDOW_TITLE,
                                           .w = windowW,
                                           .h = windowH,
                                           .x = SDL_WINDOWPOS_CENTERED,
                                           .y = SDL_WINDOWPOS_CENTERED,
#ifdef FE8_VITA
                                           .renderW = kVitaWidth,
                                           .renderH = kVitaHeight,
#else
                                           .renderW = GBA_SCREEN_WIDTH,
                                           .renderH = GBA_SCREEN_HEIGHT,
#endif
                                           .resizable = resizable,
                                           .controllerAsKeys = false,
                                           .windowSizedIntermediate = true,
                                           .useIntermediate = useIntermediate });
    } catch (const std::exception& e) {
        Port_Log("sdl2w: init failed: %s", e.what());
        return false;
    }
    sInitialized = true;
    sSdlWindow = sWindow->getSdlWindow();
    sRenderer = sWindow->getDraw().getSdlRenderer();
    if (!sSdlWindow || !sRenderer) {
        Port_Log("sdl2w: no window or renderer");
        return false;
    }
#ifdef FE8_VITA
    SDL_RendererInfo rendererInfo{};
    if (SDL_GetRendererInfo(sRenderer, &rendererInfo) == 0)
        Port_Log("renderer: %s", rendererInfo.name);
#else
    if (sConfig.fullscreen)
        SetFullscreen(true);
#endif
    sWindow->getEvents().setEventHandler([](SDL_Event e) { HandleEvent(e); });
    Gpu_SnapshotSetEnabled(true);
#ifdef FE8_TEST_HARNESS
    const auto testFlag = [](const char* name) {
        const char* value = SDL_getenv(name);
        return value && *value && strcmp(value, "0") != 0;
    };
    sGpuBreak = sHarness && testFlag("FE8_GPU_BREAK");
    sGpuOracle = sHarness && (sGpuBreak || testFlag("FE8_GPU_ORACLE"));
#endif
    OpenFirstGamepad();
    if (sConfig.volume > 0)
        OpenAudio();
    ApplyVideoConfig();
    sTouchVisible = sConfig.touchControls == PORT_TOUCH_ON;
    InitMenu();
#ifdef FE8_VITA_TEST
    VitaLogStress();
#endif
    sSyncLog = SDL_getenv("FE8_SYNC_LOG") != nullptr;
    sNextFrameNs = NowNs();
    sSyncLogNs = sNextFrameNs;
#ifdef FE8_TEST_HARNESS
    if (scenarioPath) {
#ifdef FE8_VITA_TEST
        const char* pace = SDL_getenv("FE8_PACE_SCENARIO"); // real-time scenario (audio checks)
        sPaceScenario = (pace && *pace && strcmp(pace, "0") != 0) ||
                        VitaPathExists(VITA_TEST_DIR "/realtime.txt");
        virtuappu_vita_paced = sPaceScenario;
        sRealSaves = sPaceScenario && VitaPathExists(VITA_TEST_DIR "/realsaves.txt");
        if (sPaceScenario)
            sSyncLog = false; // The frame samples own the audio underrun counters.
        if (Harness_Open(cfg->argc > 0 ? cfg->argv[0] : "fe8_vita",
                         scenarioPath, scenarioOut, scenarioSave) != 0)
#else
        if (Harness_Open(cfg->argv[0], scenarioPath, scenarioOut, scenarioSave) != 0)
#endif
            return false;
        // Scenario runs skip the host's frame pacing.
        SDL_RenderSetVSync(sRenderer, 0);
        Port_Log("harness: %s -> %s", scenarioPath, scenarioOut);
        const char* selfTest = SDL_getenv("FE8_INPUT_SELFTEST");
        if (selfTest && *selfTest && strcmp(selfTest, "0") != 0) {
            const char* problem = InputSelfTest();
            Port_Log("input selftest: %s", problem ? problem : "PASS");
            if (problem) {
                Harness_Fail(5, "input selftest: %s", problem);
                return false;
            }
            // Its synthetic events went through the live handlers: drop the
            // requests and toggles they left so the scenario starts clean.
            sMenuRequested = false;
            sPendingState = 0;
            sFastForwardHeld = sFastForwardOn = sFastForwardAxisHeld = false;
            sPrevMenuCombo = sPrevSaveCombo = sPrevLoadCombo = false;
        }
        ParseWindowActions(SDL_getenv("FE8_TEST_WINDOW"));
#ifndef FE8_VITA_TEST
        const char* pace = SDL_getenv("FE8_PACE_SCENARIO"); // real-time scenario (audio checks)
        sPaceScenario = pace && *pace && strcmp(pace, "0") != 0;
#endif
    }
#endif
    return true;
}

void Port_HostRunLoop(void)
{
    sWindow->setInitTimeMax(0);
    sWindow->startRenderLoop([] { return true; }, [] {}, [] { return LoopStep(); });
}

void Port_HostShutdown(void)
{
    CloseAudio();
#ifdef FE8_TEST_HARNESS
    if (Harness_Active())
        Harness_Close();
#endif
#ifdef FE8_VITA
    VitaSaveShutdown();
#endif
    if (sMenuReady) {
        PortMenu_Shutdown();
        sMenuReady = false;
    }
    if (sTopBevelTex) {
        SDL_DestroyTexture(sTopBevelTex);
        sTopBevelTex = nullptr;
    }
    if (sBotBevelTex) {
        SDL_DestroyTexture(sBotBevelTex);
        sBotBevelTex = nullptr;
    }
    for (SDL_Texture*& t : sThumbs) {
        if (t)
            SDL_DestroyTexture(t);
        t = nullptr;
    }
    if (sSyncLog || sAudioDryTotal || sAudioDroppedTotal)
        Port_Log("audio: ran dry %u times, dropped %u blocks, max queue %d frames", sAudioDryTotal,
                 sAudioDroppedTotal, sAudioMaxQueued);
    if (sPad) {
#ifndef FE8_VITA
        SDL_GameControllerRumble(sPad, 0, 0, 0);
#endif
        SDL_GameControllerClose(sPad);
        sPad = nullptr;
    }
    if (Gpu_SnapshotEnabled()) {
        const GpuStats* g = Gpu_Stats();
        Port_Log("gpu renderer: %llu of %llu frames drawn by the GPU (%.2f %%), %d bands max, %llu multi-band frames, "
                 "oracle %llu frames, %llu mismatches; BG caches: %llu layer checks, %llu unchanged (%.2f %%), "
                 "%llu of %llu tiles converted again (%.3f %%), %llu texture uploads",
                 (unsigned long long)g->gpuFrames, (unsigned long long)g->frames,
                 g->frames ? 100.0 * (double)g->gpuFrames / (double)g->frames : 0.0, g->maxBands,
                 (unsigned long long)g->multiBandFrames, (unsigned long long)g->oracleFrames,
                 (unsigned long long)g->oracleMismatches, (unsigned long long)g->bgLayerChecks,
                 (unsigned long long)g->bgLayerHits,
                 g->bgLayerChecks ? 100.0 * (double)g->bgLayerHits / (double)g->bgLayerChecks : 0.0,
                 (unsigned long long)g->bgCellsConverted, (unsigned long long)g->bgCells,
                 g->bgCells ? 100.0 * (double)g->bgCellsConverted / (double)g->bgCells : 0.0,
                 (unsigned long long)g->bgUploads);
    }
    gpu::Shutdown();
    for (SDL_Texture** t : { &sMask, &sEffectTarget }) {
        if (*t)
            SDL_DestroyTexture(*t);
        *t = nullptr;
    }
    sWindow.reset();
    sStore.reset();
    if (sInitialized)
        sdl2w::Window::unInit();
    sInitialized = false;
}

// Compares the GPU target (readback) with the software frame; fails the
// scenario on a difference and writes both images and the diff.
#ifdef FE8_TEST_HARNESS
static void GpuOracleCompare(const uint32_t* abgr, const uint32_t* gpuPixels, int width, const GpuPlan& plan,
                             int origin, const uint32_t* overlay)
{
    std::vector<uint32_t> diffPixels((size_t)width * GPU_LINES);
    GpuDiff diff;
    static uint8_t blend[GPU_PICTURE_WIDTH * GPU_LINES];
    Gpu_BlendMask(Gpu_Snapshot(), &plan, blend);
    // CPU overlay pixels are opaque and drawn last: they stay exact.
    for (int y = 0; overlay && y < GPU_LINES; y++)
        for (int x = 0; x < GPU_PICTURE_WIDTH; x++)
            if (overlay[y * width + origin + x] >> 24)
                blend[y * GPU_PICTURE_WIDTH + x] = 0;
    Gpu_CompareFramesMasked(abgr, gpuPixels, width, GPU_LINES, plan.tolerance, origin, blend, diffPixels.data(), &diff);
    Gpu_StatsOracle(diff.pixelsOff != 0);
    if (!diff.pixelsOff)
        return;
    char name[64];
    const unsigned long long frame = (unsigned long long)Port_FrameCount();
    snprintf(name, sizeof(name), "oracle-%llu-software", frame);
    Harness_WriteImage(name, abgr, width, GPU_LINES);
    snprintf(name, sizeof(name), "oracle-%llu-gpu", frame);
    Harness_WriteImage(name, gpuPixels, width, GPU_LINES);
    snprintf(name, sizeof(name), "oracle-%llu-diff", frame);
    Harness_WriteImage(name, diffPixels.data(), width, GPU_LINES);
    Harness_Fail(3, "gpu oracle: frame %llu differs in %llu pixels (max delta %d, first at %d,%d)", frame,
                 (unsigned long long)diff.pixelsOff, diff.maxDelta, diff.firstX, diff.firstY);
}
#endif

bool Port_HostNeedsSoftwareFrame(void)
{
#ifdef FE8_TEST_HARNESS
    // dump_screen reads the composited GPU frame. Only dump_ppm and the
    // explicit oracle request the software picture.
    return Harness_Active() && (sGpuOracle || Harness_RawCapturePending());
#else
    return false;
#endif
}

bool Port_HostPresent(const uint32_t* abgr, int width, int height)
{
#ifdef FE8_VITA_TEST
    const uint64_t gpuBegin = sPaceScenario ? NowNs() : 0;
#endif
    const PortWideLayout layout = Port_WideLastLayout();
    const int origin = width == GBA_SCREEN_WIDTH ? 0 : layout.nativeOrigin;
    const uint32_t* overlay = Port_WideOverlay();
    const bool invalidLayout = origin < 0 || origin + GBA_SCREEN_WIDTH > width ||
                               (width != GBA_SCREEN_WIDTH && !overlay);
    static GpuPlan plan;
    const bool planned = Gpu_PlanFrame(Gpu_Snapshot(), invalidLayout, &plan);
#ifdef FE8_TEST_HARNESS
    const bool corrupt = sGpuBreak;
#else
    const bool corrupt = false;
    (void)abgr;
    (void)height;
#endif
    const bool drawn = planned && gpu::Draw(sRenderer, width, origin, *Gpu_Snapshot(), plan, corrupt, overlay);
#ifdef FE8_VITA_TEST
    if (sPaceScenario) {
        sPerfFrameGpu = NowNs() - gpuBegin;
        sPerfFrameBands = plan.bandCount;
        if (plan.bandCount) {
            const uint8_t* io = plan.band[0].regs.io;
            sPerfDispcnt = io[0] | (io[1] << 8);
            sPerfBldcnt = io[0x50] | (io[0x51] << 8);
            sPerfAlpha = io[0x52] | (io[0x53] << 8);
        }
    }
#endif
    const int reason = !planned ? plan.reason : drawn ? GPU_FB_NONE : gpu::DrawFallbackReason();
    Gpu_StatsFrame(&plan, drawn, reason);
    if (!drawn) {
        Port_Log("sdl2w GPU frame failed (%s): %s", Gpu_FallbackName(reason),
                 planned ? SDL_GetError() : "invalid frame inputs");
#ifdef FE8_TEST_HARNESS
        if (Harness_Active())
            Harness_Fail(3, "GPU frame failed (%s)", Gpu_FallbackName(reason));
#endif
        return false;
    }
#ifdef FE8_VITA
    sVitaFrame = abgr;
    sVitaFrameWidth = width;
    sVitaFrameOrigin = origin;
#endif
#ifdef FE8_TEST_HARNESS
    if (Harness_Active()) {
        const bool capture = Harness_CapturePending();
        const bool screenCapture = Harness_ScreenCapturePending();
        if (capture)
            Harness_GpuCheckpoint(true, "none", Port_HostNeedsSoftwareFrame());
        std::vector<uint32_t> gpuPixels;
        if (sGpuOracle || screenCapture) {
#ifdef FE8_VITA_TEST
            const bool read = ReadVitaTexture(gpu::PendingTarget(), width, height, &gpuPixels);
#else
            int gw = 0;
            const bool read = gpu::ReadBack(sRenderer, &gpuPixels, &gw) && gw == width;
#endif
            if (!read) {
                Harness_Fail(3, "cannot read the GPU target back: %s", SDL_GetError());
                return false;
            }
            if (sGpuOracle) {
                GpuOracleCompare(abgr, gpuPixels.data(), width, plan, origin, overlay);
                if (Harness_Status())
                    return false;
            }
        }
        // Raw dumps pin the software PPU. Screen dumps also save the unscaled GPU frame.
        if (!Harness_Present(abgr, screenCapture ? gpuPixels.data() : nullptr, width, height))
            return false;
        ++sPresented;
        // Scenario runs keep the picture width fixed, unless a test resizes the window.
        if (sConfig.widescreen == PORT_WIDE_AUTO && SDL_getenv("FE8_TEST_WINDOW"))
            Port_WideSetWidth(WantedFrameWidth());
        const bool menuOpen = PortMenu_IsOpen();
        if ((Port_FrameCount() % 4) != 0 && !capture && !menuOpen && !sHarnessBatch
#ifdef FE8_VITA_TEST
            && !sPaceScenario
#endif
        )
            return !Harness_Status(); // not presented: the GPU picture stays unpublished
        gpu::Publish();
        sFrameW = width;
        sLastLayout = layout;
        sBlendActive = false;
        sPrevValid = false;
        sFrameShownNs = NowNs();
        if (menuOpen) {
            // The scenario drives the menu with virtual gamepad keys while the
            // game keeps stepping (input held back), so draw it every frame.
            DrawScene(1.0f);
            PortMenu_SetTestKeys(Harness_Keys());
            PortMenu_Render();
            sSceneDrawn = true;
            if (!PortMenu_IsOpen())
                FinishMenuSession();
        }
        if (screenCapture) {
            // Read back here, while the capture requests that wanted this
            // frame are still the active ones (the game step's boundary may
            // start the next request before the loop draws).
            if (!sSceneDrawn) {
                DrawScene(1.0f);
                sSceneDrawn = true;
            }
            std::vector<uint32_t> pixels;
            int w = 0, h = 0;
            if (!ReadRendererOutput(&pixels, &w, &h)) {
                Harness_Fail(5, "presented screen capture failed: %s", SDL_GetError());
                return false;
            }
            Harness_CaptureScreen(pixels.data(), w, h);
        }
        return !Harness_Status();
    }
#endif
    // Hold the previous published GPU frame across the 1-3 GBA-era blank frames
    // when opening or closing the unit stat screen (StatScreen_BlackenScreen /
    // StatScreen_OnClose) so there is no black flash or black-with-bevel frame.
    static bool sStatWasActive = false;
    static int sStatCloseHold = 0;
    const bool statActive = Port_StatScreenActive() != 0;
    const uint16_t dispcnt = plan.bandCount
        ? (uint16_t)(plan.band[0].regs.io[0] | (plan.band[0].regs.io[1] << 8))
        : 0;
    const bool displayBlank = (dispcnt & 0x0080u) != 0 || (dispcnt & 0x1F00u) == 0;
    if (statActive) {
        sStatCloseHold = 0;
    } else if (sStatWasActive) {
        sStatCloseHold = 6;
    }
    sStatWasActive = statActive;
    if (sStatCloseHold > 0) {
        if (displayBlank)
            --sStatCloseHold;
        else
            sStatCloseHold = 0;
    }
    const bool holdStatBlank = sPresented > 0 && displayBlank && (statActive || sStatCloseHold > 0);
    if (!holdStatBlank) {
        gpu::Publish();
        // Only mix frames on screens clearly faster than the GBA.
        sBlendActive = sConfig.frameBlend && !sSyncDivisor && !FastForwarding() && sRefreshNs > 0 &&
                       sRefreshNs < kGbaFrameNs * 9 / 10 && VsyncWorks();
        const bool sameLayout = layout.panelWidth == sLastLayout.panelWidth && layout.mode == sLastLayout.mode &&
                                layout.resetSerial == sLastLayout.resetSerial && layout.overlay == sLastLayout.overlay;
        sPrevValid = sBlendActive && sameLayout && width == sFrameW && gpu::Previous();
        sFrameW = width;
        sLastLayout = layout;
    } else {
        sPrevValid = false;
    }
    // "auto" widescreen follows the window (the next frame uses it).
    if (sConfig.widescreen == PORT_WIDE_AUTO)
        Port_WideSetWidth(WantedFrameWidth());
    sFrameShownNs = NowNs();
    ++sPresented;
    return true;
}

#ifdef FE8_TEST_HARNESS
// A front-screen contact at (nx, ny), fractions of the output, down then up.
// Returns what the touch pad read from it while it was down.
static uint16_t InjectFinger(float nx, float ny)
{
    SDL_Event e = {};
    e.type = SDL_FINGERDOWN;
    e.tfinger.type = SDL_FINGERDOWN;
    e.tfinger.x = nx;
    e.tfinger.y = ny;
    HandleEvent(e);
    const uint16_t keys = TouchKeys();
    e.type = SDL_FINGERUP;
    e.tfinger.type = SDL_FINGERUP;
    HandleEvent(e);
    return keys;
}

void Port_HostInjectTap(int x, int y, bool touch, bool pad)
{
    const SDL_FRect dst = GameRect();
    const float px = dst.x + (x + sLastLayout.nativeOrigin + 0.5f) * dst.w / sFrameW;
    const float py = dst.y + (y + 0.5f) * dst.h / GBA_SCREEN_HEIGHT;
    int w, h;
    OutputSize(&w, &h);
    if (touch) {
        // First contact with the Automatic pad still hidden, on a spot where
        // one of its buttons will appear.
        const int controls = sConfig.touchControls;
        const bool visible = sTouchVisible;
        sConfig.touchControls = PORT_TOUCH_AUTO;
        sTouchVisible = false;
        bool overButton = false;
        for (int i = 0; i < PORT_TOUCH_BUTTON_COUNT; i++) {
            const int input = sConfig.touch[i].input;
            if (input >= 0 && input < PORT_INPUT_GBA_COUNT && TouchHit(i, px, py))
                overButton = true;
        }
        const uint16_t keys = InjectFinger(px / w, py / h);
        sConfig.touchControls = controls;
        sTouchVisible = visible;
        if (!overButton)
            Harness_Fail(5, "touch tap (%d,%d) is not over a touch-pad button", x, y);
        else if ((keys != 0) == (Port_PointerTakesTaps() != 0))
            Harness_Fail(5, "touch tap (%d,%d): touch-pad keys 0x%03x", x, y, keys);
        return;
    }
#ifdef __vita__
    (void)pad; // no mouse
    InjectFinger(px / w, py / h);
#else
    int ww = 0, wh = 0;
    SDL_GetWindowSize(sSdlWindow, &ww, &wh);
    SDL_Event e = {};
    e.type = SDL_MOUSEBUTTONDOWN;
    e.button.type = SDL_MOUSEBUTTONDOWN;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.x = (int)(px * ww / w);
    e.button.y = (int)(py * wh / h);
    // `pad`: the click lands on a button of the shown touch pad.
    const bool visible = sTouchVisible;
    if (pad) {
        sTouchVisible = true;
        if (!OverTouchPad(px, py))
            Harness_Fail(5, "pad tap (%d,%d) is not over a touch-pad button", x, y);
    }
    HandleEvent(e);
    sTouchVisible = visible;
#endif
}
#endif

uint16_t Port_HostPollKeys(void)
{
#ifdef FE8_TEST_HARNESS
    // Scenario input is frame-counted, so batched frames read it too.
    if (sSkipFrame && !Harness_Active())
        return 0;
    if (Harness_Active()) {
        const uint16_t rawKeys = Harness_Keys();
        const uint16_t keys = rawKeys & PORT_KEY_MASK;
        if (PortMenu_IsOpen())
            return 0; // the game stays paused while the scenario drives the menu
        bool held = false;
        const PortBinding* ff = &sConfig.bindings[PORT_INPUT_FAST_FORWARD];
        UpdateFastForwardAxis(ff->axis != SDL_GAMEPAD_AXIS_INVALID, HarnessFastForwardAxisDown(rawKeys), &held);
        sFastForwardHeld = held;
        if (UpdateControllerHotkeys(keys, true))
            sInputLatch = true;
        if (sInputLatch) {
            if (keys != 0)
                return 0;
            sInputLatch = false;
        }
        return keys;
    }
#else
    if (sSkipFrame)
        return 0;
#endif
    return PollRealKeys();
}

void Port_HostQueueAudio(const int16_t* samples, int frames)
{
    // Scenarios keep advancing the engine to drive menu input. The live menu
    // pauses the engine, so keep the ring silent in either case.
    if (!sAudioOn || frames <= 0 || sMenuSession)
        return;
    // Limit the queued latency in fast-forward (or if the device falls behind):
    // the extra sound is dropped instead of building up a delay.
    const int maxQueued = sAudioRate * kAudioQueueLimitMs / 1000;
    const int queuedBefore = AudioQueuedFrames();
    if (queuedBefore > sAudioMaxQueued)
        sAudioMaxQueued = queuedBefore;
    if (queuedBefore > maxQueued) {
        sAudioDropped++;
        return;
    }
    // Linear resampling from 48 kHz: `step` input frames per output frame; a
    // ratio above 1 plays the sound faster (drift correction while locked).
    const double step = (double)PORT_AUDIO_RATE / sAudioRate * sAudioRatio;
    const float gain = sConfig.volume / 100.0f;
    SDL_LockMutex(sAudioLock);
    double pos = sResamplePos;
    int count = sRingCount;
    int write = (sRingRead + sRingCount) % kRingFrames;
    while (pos < frames && count < kRingFrames) {
        const int i = (int)pos;
        const float frac = (float)(pos - i);
        for (int c = 0; c < 2; c++) {
            const float a = i == 0 ? sResamplePrev[c] : samples[(i - 1) * 2 + c];
            const float b = samples[i * 2 + c];
            const float v = (a + (b - a) * frac) * gain;
            sRing[write * 2 + c] = (int16_t)std::clamp(v, -32768.0f, 32767.0f);
        }
        write = (write + 1) % kRingFrames;
        count++;
        pos += step;
    }
    sRingCount = count;
    SDL_UnlockMutex(sAudioLock);
    sResamplePos = pos - frames;
    if (sResamplePos < 0)
        sResamplePos = 0;
    sResamplePrev[0] = samples[(frames - 1) * 2];
    sResamplePrev[1] = samples[(frames - 1) * 2 + 1];

    bool correctDrift = sSyncDivisor != 0;
#ifdef FE8_VITA
    // The Vita audio device uses its own clock even at the original GBA
    // frame rate. Use the same bounded queue correction in real-time play.
    correctDrift = !sHarness || sPaceScenario;
#endif
    if (correctDrift && !FastForwarding()) {
        const double queued = AudioQueuedFrames() * (double)PORT_AUDIO_RATE / sAudioRate;
        sAudioQueued += (queued - sAudioQueued) * 0.05;
        SetAudioRatio(PortPacing_AudioRatio(sSyncSpeed, sAudioQueued, AudioTarget()));
    }
}

bool Port_HostSkippingFrame(void)
{
    return sSkipFrame;
}

void Port_HostWaitFrame(void)
{
    // Pacing belongs to the frontend loop (PaceStep, called from LoopStep).
}

void Port_HostRumble(float low, float high, float pulse, int pulseMs)
{
#ifdef FE8_VITA
    (void)low;
    (void)high;
    (void)pulse;
    (void)pulseMs;
#else
    (void)pulse;
    (void)pulseMs; // no phone vibrator on the desktop
    static float sLow, sHigh;
    static int sRefresh;
    const float k = sConfig.rumbleStrength / 100.0f;

    if (sConfig.rumbleGamepad && sPad) {
        // Sent when it changes, and refreshed while it lasts.
        const bool changed = std::fabs(low - sLow) > 0.02f || std::fabs(high - sHigh) > 0.02f;
        const bool on = low > 0.0f || high > 0.0f;
        if (changed || (on && --sRefresh <= 0)) {
            SDL_GameControllerRumble(sPad, (Uint16)(std::min(low * k, 1.0f) * 0xFFFF),
                                     (Uint16)(std::min(high * k, 1.0f) * 0xFFFF), on ? 150 : 0);
            sLow = low;
            sHigh = high;
            sRefresh = 5;
        }
    } else if (sLow > 0.0f || sHigh > 0.0f) {
        if (sPad)
            SDL_GameControllerRumble(sPad, 0, 0, 0);
        sLow = sHigh = 0.0f;
    }
#endif
}

void Port_HostFrameBoundary(void)
{
#ifdef FE8_TEST_HARNESS
    if (Harness_Active())
        Harness_Boundary();
#endif
    RunPendingState();
    if (sMenuRequested) {
        sMenuRequested = false;
        if (sMenuReady && !PortMenu_IsOpen())
            BeginMenuSession();
    }
}

uint8_t* Port_HostLoadRom(size_t* size, const char* error)
{
#ifndef FE8_VITA
    std::string nextToExe;
    if (char* base = SDL_GetBasePath()) {
        std::string region = Port_RomRegionName();
        for (char& c : region)
            c = (char)SDL_tolower((unsigned char)c);
        nextToExe = std::string(base) + "fe8_" + region + ".gba";
        SDL_free(base);
    }
    auto toMalloc = [size](const std::vector<uint8_t>& data) -> uint8_t* {
        uint8_t* copy = (uint8_t*)malloc(data.size());
        if (!copy)
            return nullptr;
        memcpy(copy, data.data(), data.size());
        *size = data.size();
        return copy;
    };
#else
    const auto loadRom = [size](const std::string& path) -> uint8_t* {
        SceIoStat st{};
        if (sceIoGetstat(path.c_str(), &st) < 0 || st.st_size <= 0 || st.st_size > 32 * 1024 * 1024)
            return nullptr;
        const size_t len = (size_t)st.st_size;
        std::unique_ptr<uint8_t, decltype(&free)> bytes(static_cast<uint8_t*>(malloc(len)), free);
        if (!bytes)
            return nullptr;
        const SceUID fd = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
        if (fd < 0)
            return nullptr;
        size_t done = 0;
        while (done < len) {
            const int n = sceIoRead(fd, bytes.get() + done, len - done);
            if (n <= 0)
                break;
            done += (size_t)n;
        }
        sceIoClose(fd);
        if (done != len)
            return nullptr;
        *size = len;
        return bytes.release();
    };
#endif
    if (!error) {
        std::vector<std::string> candidates;
        if (!sRomArgPath.empty())
            candidates.push_back(sRomArgPath);
        if (!sHarness) // scenario runs never touch the player's files
            candidates.push_back(sRomCachePath);
#ifndef FE8_VITA
        if (!nextToExe.empty())
            candidates.push_back(nextToExe);
        for (const std::string& path : candidates) {
            std::vector<uint8_t> data = LoadWholeFile(path);
            if (data.empty())
                continue;
            Port_Log("ROM: %s", path.c_str());
            return toMalloc(data);
        }
#else
        for (const std::string& path : candidates) {
            if (uint8_t* data = loadRom(path)) {
                Port_Log("ROM: %s", path.c_str());
                return data;
            }
        }
#endif
        Port_Log("ROM missing: %s", sRomCachePath.c_str());
    }
#ifdef FE8_TEST_HARNESS
    // A scenario run has nobody to ask: a missing or rejected ROM fails it now.
    if (sHarness) {
        Port_Log("scenario: no usable ROM (%s)", error ? error : "not found");
        return nullptr;
    }
#endif
#ifdef FE8_VITA
    DrawRomScreen(error);
    for (;;) {
        SDL_Event e;
        if (!SDL_WaitEvent(&e) || e.type == SDL_QUIT ||
            (e.type == SDL_CONTROLLERBUTTONDOWN &&
             (e.cbutton.button == SDL_CONTROLLER_BUTTON_B || e.cbutton.button == SDL_CONTROLLER_BUTTON_START)) ||
            (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE))
            return nullptr;
    }
#else
    // Nothing found (or it was rejected): ask the player.
    for (;;) {
        bool browse = false;
        DrawRomScreen(error);
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT)
                return nullptr;
            if (e.type == SDL_CONTROLLERDEVICEADDED)
                OpenFirstGamepad();
            if (e.type == SDL_KEYDOWN) {
                if (e.key.keysym.sym == SDLK_RETURN || e.key.keysym.sym == SDLK_SPACE)
                    browse = true;
                else if (e.key.keysym.sym == SDLK_ESCAPE)
                    return nullptr;
            } else if (e.type == SDL_CONTROLLERBUTTONDOWN) {
                if (e.cbutton.button == sConfig.bindings[PORT_INPUT_A].button ||
                    e.cbutton.button == SDL_CONTROLLER_BUTTON_START)
                    browse = true;
                else if (e.cbutton.button == sConfig.bindings[PORT_INPUT_B].button)
                    return nullptr;
            } else if (e.type == SDL_MOUSEBUTTONUP || e.type == SDL_FINGERUP) {
                browse = true;
            }
        }
        if (browse) {
            const std::string picked = PickRomFile();
            if (!picked.empty()) {
                std::vector<uint8_t> data = LoadWholeFile(picked);
                if (!data.empty()) {
                    Port_Log("ROM picked: %s", picked.c_str());
                    return toMalloc(data);
                }
                error = "Can't read that file";
            } // cancelled: stay on this screen
        }
        SDL_Delay(16);
    }
#endif
}

void Port_HostRomAccepted(const uint8_t* rom, size_t size)
{
#ifdef FE8_TEST_HARNESS
    if (Harness_Active()) {
        Harness_RomAccepted();
        return; // scenario runs never touch the player's files
    }
#endif
#ifdef FE8_VITA
    (void)rom;
    (void)size;
#else
    // Keep a private copy so the player only picks the file once.
    const std::vector<uint8_t> existing = LoadWholeFile(sRomCachePath);
    const bool same = existing.size() == size && memcmp(existing.data(), rom, size) == 0;
    if (!same && !WriteFileSafely(sRomCachePath, rom, size))
        Port_Log("can't cache the ROM in %s", sRomCachePath.c_str());
#endif
}

#ifdef FE8_VITA
static bool VitaWriteFileNow(const char* path, const uint8_t* data, size_t size)
{
    char tmp[1040], staged[1040], bak[1040], dev[32];
    if (strlen(path) + sizeof(".tmp") > sizeof(tmp))
        return false;
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    snprintf(bak, sizeof(bak), "%s.bak", path);
    const char* colon = strchr(path, ':');
    if (colon && (size_t)(colon - path) + 2 <= sizeof(dev)) {
        memcpy(dev, path, (size_t)(colon - path) + 1);
        dev[colon - path + 1] = '\0';
    } else {
        snprintf(dev, sizeof(dev), "ux0:");
    }
    SceUID fd = sceIoOpen(tmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd < 0)
        return false;
    size_t done = 0;
    bool ok = true;
    while (ok && done < size) {
        const int n = sceIoWrite(fd, data + done, (SceSize)(size - done));
        if (n <= 0)
            ok = false;
        else
            done += (size_t)n;
    }
    // The file data must be on the card before it can replace the old save.
    if (ok && sceIoSyncByFd(fd, 0) < 0)
        ok = false;
    if (sceIoClose(fd) < 0)
        ok = false;
    if (!ok)
        return false;
    // Keep an earlier complete .tmp until the new file has been synced.
    snprintf(staged, sizeof(staged), "%s.tmp", path);
    SceIoStat primary{};
    const bool hadOld = sceIoGetstat(path, &primary) >= 0;
    const bool validOld = hadOld && (size_t)primary.st_size == size;
    if (!validOld && !VitaPathExists(bak) && VitaPathExists(staged)) {
        if (sceIoRename(staged, bak) < 0)
            return false;
    } else {
        sceIoRemove(staged);
    }
    if (sceIoRename(tmp, staged) < 0)
        return false;
    if (validOld) {
        sceIoRemove(bak);
        if (sceIoRename(path, bak) < 0)
            return false;
    } else if (hadOld && sceIoRemove(path) < 0) {
        return false;
    }
    if (sceIoRename(staged, path) < 0) {
        if (validOld)
            sceIoRename(bak, path);
        return false;
    }
    // Keep the backup until the replacement (the rename) is durable.
    if (sceIoSync(dev, 0) < 0)
        return false;
    sceIoRemove(bak);
    return true;
}

static void VitaSaveLock(int which) { if (sSaveLocks[which]) SDL_LockMutex(sSaveLocks[which]); }
static void VitaSaveUnlock(int which) { if (sSaveLocks[which]) SDL_UnlockMutex(sSaveLocks[which]); }
static void VitaSaveWake() { SDL_SemPost(sSaveWake); }
static void VitaSaveSleep(int ms) { SDL_Delay((Uint32)ms); }
static void VitaSaveLog(const char* message) { Port_Log("%s", message); }

static int VitaSaveThread(void*)
{
    while (SDL_SemWait(sSaveWake) == 0 && !SDL_AtomicGet(&sSaveStopping))
        SaveWriter_WorkerStep();
    return 0;
}

static void VitaSaveInit()
{
    sSaveLocks[SAVE_WRITER_QUEUE_LOCK] = SDL_CreateMutex();
    sSaveLocks[SAVE_WRITER_IO_LOCK] = SDL_CreateMutex();
    sSaveWake = SDL_CreateSemaphore(0);
    if (sSaveLocks[0] && sSaveLocks[1] && sSaveWake)
        sSaveThread = SDL_CreateThread(VitaSaveThread, "fe8_save", nullptr);
    const SaveWriterOps ops = { VitaWriteFileNow, VitaSaveLock, VitaSaveUnlock,
                                sSaveThread ? VitaSaveWake : nullptr, VitaSaveSleep, VitaSaveLog };
    SaveWriter_Init(&ops);
    sSaveWriterReady = true;
}

void Port_VitaWriteFileAsync(const char* path, const uint8_t* data, size_t size)
{
    if (!sSaveWriterReady)
        VitaSaveInit();
    SaveWriter_Request(path, data, size);
}

bool Port_VitaWriteFlush(void)
{
    return !sSaveWriterReady || SaveWriter_Flush();
}

static void VitaSaveShutdown()
{
    if (!sSaveWriterReady)
        return;
    if (!Port_VitaWriteFlush())
        Port_Log("shutdown: a save write is still not on the card");
    if (sSaveThread) {
        SDL_AtomicSet(&sSaveStopping, 1);
        SDL_SemPost(sSaveWake);
        SDL_WaitThread(sSaveThread, nullptr);
        sSaveThread = nullptr;
    }
    if (sSaveWake)
        SDL_DestroySemaphore(sSaveWake);
    for (SDL_mutex* lock : sSaveLocks)
        if (lock)
            SDL_DestroyMutex(lock);
    sSaveWriterReady = false;
}

#ifdef FE8_VITA_TEST
unsigned Port_VitaWriteCommitCount(void)
{
    return sSaveWriterReady ? SaveWriter_CommitCount() : 0;
}

bool Port_HostScenarioPaced(void) { return sPaceScenario; }
bool Port_HostScenarioRealSaves(void) { return sRealSaves; }

void Port_HostPerfSaveBaseline(void)
{
    if (!sPerfSaveBaselineSet) {
        sPerfSaveBaseline = Port_VitaWriteCommitCount();
        sPerfSaveBaselineSet = true;
    }
}

unsigned Port_HostPerfNoteSaveCompletions(void)
{
    sPerfRealSaves = Port_VitaWriteCommitCount() - sPerfSaveBaseline;
    return sPerfRealSaves;
}

uint64_t Port_HostPerfNowNs(void) { return sPaceScenario ? NowNs() : 0; }

void Port_HostPerfMark(int stage)
{
    if (!sPaceScenario)
        return;
    const uint64_t now = NowNs();
    sPerfFrameStages[stage] += now - (stage == PORT_PERF_START ? sPerfFrameBegin : sPerfStageBegin);
    sPerfStageBegin = now;
}

void Port_HostPerfAdd(int sub, uint64_t ns)
{
    if (sub == PORT_PERFSUB_PPU)
        sPerfFramePpu += ns;
}

void Port_HostPerfBoundary(uint64_t frame)
{
    sPerfBoundary = frame;
}

void Port_HostPerfWrite(void)
{
    FlushPerfWindow();
    if (!sPaceScenario)
        return;

    // Collect samples in memory. Card I/O starts after the timed frames.
    std::string report;
    char line[256];
    SceKernelFreeMemorySizeInfo memory{};
    memory.size = sizeof(memory);
    const int memoryStatus = sceKernelGetFreeMemorySize(&memory);
    if (memoryStatus >= 0)
        snprintf(line, sizeof(line), "perf free memory: user=%d cdram=%d phycont=%d\n",
                 memory.size_user, memory.size_cdram, memory.size_phycont);
    else
        snprintf(line, sizeof(line), "perf free memory: query failed 0x%x\n", (unsigned)memoryStatus);
    report += line;
    unsigned outputClips;
    float outputPeak;
    Port_ApuOutputStats(&outputClips, &outputPeak);
    snprintf(line, sizeof(line), "perf audio output: clipped_samples=%u peak=%.1f\n", outputClips, outputPeak);
    report += line;
    for (size_t i = 0; i < sPerfWindowCount; ++i) {
        const PerfWindow& w = sPerfWindows[i];
        const uint64_t frames = w.end - w.start;
        const double perFrame = 1e-6 / (double)frames;
        snprintf(line, sizeof(line),
                 "perf window: start=%llu end=%llu frames=%llu avg_frame_ms=%.2f worst_frame_ms=%.2f "
                 "slow_frames=%u dry=%u dropped=%u total_ms=%.3f\n",
                 (unsigned long long)w.start, (unsigned long long)w.end, (unsigned long long)frames,
                 w.ns * perFrame, w.worst * 1e-6, w.slow, w.dry, w.dropped, w.ns * 1e-6);
        report += line;
        snprintf(line, sizeof(line),
                 "perf stage totals: start=%llu game=%.3f render=%.3f ppu=%.3f apu=%.3f present=%.3f "
                 "input=%.3f wait=%.3f gpu=%.3f max_bands=%d\n",
                 (unsigned long long)w.start, w.stageNs[PORT_PERF_START] * 1e-6,
                 w.stageNs[PORT_PERF_RENDERED] * 1e-6, w.ppuNs * 1e-6,
                 w.stageNs[PORT_PERF_AUDIO] * 1e-6, w.stageNs[PORT_PERF_PRESENTED] * 1e-6,
                 w.stageNs[PORT_PERF_INPUT] * 1e-6, w.waitNs * 1e-6, w.gpuNs * 1e-6, w.maxBands);
        report += line;
        if (w.dry) {
            snprintf(line, sizeof(line), "perf dry counts: start=%llu counts=", (unsigned long long)w.start);
            report += line;
            for (size_t j = 0; j < frames; ++j) {
                if (j)
                    report += ',';
                report += std::to_string(w.dryCounts[j]);
            }
            report += '\n';
        }
    }
    for (size_t i = 0; i < sPerfSlowCount; ++i) {
        const PerfSlowFrame& slow = sPerfSlowFrames[i];
        snprintf(line, sizeof(line),
                 "perf slow frame: index=%llu delta_ms=%.2f game=%.2f render=%.2f apu=%.2f present=%.2f "
                 "input=%.2f wait=%.2f gpu=%.2f bands=%d dispcnt=%04x bldcnt=%04x alpha=%04x\n",
                 (unsigned long long)slow.frame, slow.ns * 1e-6,
                 slow.stageNs[PORT_PERF_START] * 1e-6, slow.stageNs[PORT_PERF_RENDERED] * 1e-6,
                 slow.stageNs[PORT_PERF_AUDIO] * 1e-6, slow.stageNs[PORT_PERF_PRESENTED] * 1e-6,
                 slow.stageNs[PORT_PERF_INPUT] * 1e-6, slow.waitNs * 1e-6, slow.gpuNs * 1e-6, slow.bands,
                 (unsigned)slow.dispcnt, (unsigned)slow.bldcnt, (unsigned)slow.alpha);
        report += line;
    }
    if (sPerfRealSaves) {
        snprintf(line, sizeof(line), "perf real saves: %u\n", sPerfRealSaves);
        report += line;
    }
    if (sPerfWindowsLost) {
        snprintf(line, sizeof(line), "perf windows lost: %u\n", sPerfWindowsLost);
        report += line;
    }
    if (sPerfSlowLost) {
        snprintf(line, sizeof(line), "perf slow frames lost: %u\n", sPerfSlowLost);
        report += line;
    }
    if (!report.empty())
        Port_VitaLogBlock(report.data(), report.size());
}

#endif
#endif

void Port_HostLoadSave(uint8_t* data, size_t size)
{
#ifdef FE8_TEST_HARNESS
    if (Harness_Active()) {
        Harness_LoadSave(data, size);
        return;
    }
#endif
#ifdef FE8_VITA
    std::vector<uint8_t> buf = LoadWholeFile(sSavePath);
    if (buf.size() != size) {
        for (const char* suffix : { ".tmp", ".bak" }) {
            const std::string altPath = sSavePath + suffix;
            std::vector<uint8_t> alt = LoadWholeFile(altPath);
            if (alt.size() != size)
                continue;
            buf = std::move(alt);
            sceIoRemove(sSavePath.c_str());
            if (sceIoRename(altPath.c_str(), sSavePath.c_str()) < 0)
                Port_Log("can't promote %s (using it for this run)", altPath.c_str());
            else
                Port_Log("save restored from %s", altPath.c_str());
            break;
        }
    }
#else
    // The primary is missing or short: a write that failed part way leaves
    // complete copies beside it (see WriteFileSafely). Prefer the newest: the
    // staged <path>.new, then <path>.tmp, then the previous <path>.bak.
    std::vector<uint8_t> buf = LoadWholeFile(sSavePath);
    if (buf.size() != size) {
        for (const char* suffix : { ".new", ".tmp", ".bak" }) {
            std::vector<uint8_t> alt = LoadWholeFile(sSavePath + suffix);
            if (alt.size() == size) {
                buf = std::move(alt);
                Port_Log("save restored from %s%s", sSavePath.c_str(), suffix);
                // Make the recovered copy the primary now. If that fails it
                // stays where it is, and the next write replaces it.
                if (suffix[1] != 'b') {
                    remove(sSavePath.c_str());
                    if (rename((sSavePath + suffix).c_str(), sSavePath.c_str()) != 0) {
                        Port_Log("can't promote %s%s", sSavePath.c_str(), suffix);
                        if (suffix[1] == 'n')
                            UnstageFile(sSavePath); // free <path>.new for the next write
                    }
                } else {
                    remove(sSavePath.c_str()); // short: not worth keeping as the .bak
                    WriteFileSafely(sSavePath, buf.data(), buf.size());
                }
                break;
            }
        }
    }
#endif
    if (buf.empty())
        return;
    memcpy(data, buf.data(), std::min(buf.size(), size));
    Port_Log("save loaded: %s", sSavePath.c_str());
}

void Port_HostWriteSave(const uint8_t* data, size_t size)
{
#ifdef FE8_TEST_HARNESS
    if (Harness_Active()) {
        Harness_WriteSave(data, size);
        return;
    }
#endif
#ifdef FE8_VITA
    Port_VitaWriteFileAsync(sSavePath.c_str(), data, size);
#else
    if (!WriteFileSafely(sSavePath, data, size))
        Port_Log("can't write %s", sSavePath.c_str());
#endif
}

} // extern "C"

int main(int argc, char** argv)
{
    int status = Port_Main(argc, argv);
#ifdef FE8_TEST_HARNESS
    if (Harness_Status())
        status = Harness_Status();
#endif
#ifdef FE8_VITA
    Port_VitaLogFlush();
#endif
    return status;
}
