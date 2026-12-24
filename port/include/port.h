// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — internal interface of the port layer (host side).
//
// Port code is normal hosted C: it may use libc. It must NOT include game
// headers (they redefine NULL and the base types for -nostdinc builds); the
// few game symbols the port needs are declared in port_game.h.
#ifndef PORT_H
#define PORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PLATFORM_PC 1
#include "../../include/port/platform.h"
#include "../../include/port/widescreen.h"

#define GBA_SCREEN_WIDTH 240
#define GBA_SCREEN_HEIGHT 160
// Widest frame the port renders (widescreen option, 2:1).
#define PORT_MAX_SCREEN_WIDTH 320

// ---- I/O register helpers (gPortIo is the 0x04000000 region) -------------
static inline uint16_t Port_IoRead16(uint32_t off)
{
    uint16_t v;
    memcpy(&v, &gPortIo[off], sizeof(v));
    return v;
}

static inline void Port_IoWrite16(uint32_t off, uint16_t v)
{
    memcpy(&gPortIo[off], &v, sizeof(v));
}

enum {
    IO_DISPCNT = 0x000,
    IO_DISPSTAT = 0x004,
    IO_VCOUNT = 0x006,
    IO_KEYINPUT = 0x130,
    IO_IE = 0x200,
    IO_IF = 0x202,
    IO_IME = 0x208,
};

// GBA KEYINPUT bit layout.
enum {
    PORT_KEY_A = 1 << 0,
    PORT_KEY_B = 1 << 1,
    PORT_KEY_SELECT = 1 << 2,
    PORT_KEY_START = 1 << 3,
    PORT_KEY_RIGHT = 1 << 4,
    PORT_KEY_LEFT = 1 << 5,
    PORT_KEY_UP = 1 << 6,
    PORT_KEY_DOWN = 1 << 7,
    PORT_KEY_R = 1 << 8,
    PORT_KEY_L = 1 << 9,
    PORT_KEY_MASK = 0x3FF,
};


// ---- port subsystems ------------------------------------------------------
// Maps the GBA memory regions at their addresses (port/src/gba_mem.c).
bool Port_MapGbaMemory(void);
void Port_ProtectRom(bool readOnly);
void Port_MemReset(void);

// The game's SoftReset: back to the top of the main loop (port/src/main.c).
_Noreturn void Port_SoftReset(void);
void Port_RawCopy(void* dst, const void* src, size_t size);
void Port_RawZero(void* dst, size_t size);

void Port_DmaReset(void);
void Port_DmaOnHBlank(void); // run HBlank-timed channels (one scanline)
void Port_DmaOnVBlank(void); // run VBlank-timed channels

// Sound: plays one frame of DirectSound + PSG output (port/src/apu.c).
#define PORT_AUDIO_RATE 48000
void Port_ApuReset(void);
void Port_ApuRunFrame(void);
#if defined(__vita__) && defined(FE8_VITA_TEST)
void Port_ApuOutputStats(unsigned *clips, float *peak);
#endif

void Port_PpuInit(void);
// ABGR8888, width x 160, pitch = width. 240 = the GBA screen.
const uint32_t* Port_PpuRenderFrame(int width, int omitOrigin);

// Widescreen (port/src/widescreen.c). The width is a setting: 240 (off) or a
// wider even number up to PORT_MAX_SCREEN_WIDTH. On the battle map the game
// side hands the port the whole map (include/port/widescreen.h); other frames
// (menus, battle scenes, cutscenes) are drawn at 240 px, centered.
void Port_WideSetWidth(int width);
void Port_WideSetUnitPanel(bool enabled);
enum PortPanelMode {
    PORT_PANEL_NONE,
    PORT_PANEL_TERRAIN,
    PORT_PANEL_UNIT,
    PORT_PANEL_FORECAST,
};
typedef struct PortWideLayout {
    int panelWidth;
    enum PortPanelMode mode;
    int nativeOrigin;
    unsigned resetSerial;
    bool overlay; // map battle overlay drawn into the frame
    bool plain;   // the GBA picture sits unchanged at nativeOrigin (the sides, if any, are host pillars)
} PortWideLayout;
PortWideLayout Port_WideLastLayout(void);
void Port_WideResetLayout(void);
// Renders this frame's picture; *width is its width (Port_WideWidth()).
const uint32_t* Port_WideRenderFrame(int* width, bool reference);
#ifdef FE8_HOST_SDL2W
bool Port_HostNeedsSoftwareFrame(void);
bool Port_HostSkippingFrame(void);
int Port_CountDeadBlueUnits(void);
int Port_SkipCanStart(void);
int Port_SkipStillActive(int mode, int deadBlueBaseline);
#endif
// What the CPU composed around and over the GBA picture this frame, as a frame-wide
// x 160 ABGR image with alpha 0 where the GPU picture shows through: the 240 picture
// columns hold only what the CPU drew over them (threat arrows, danger badges, map
// battle stats), the columns outside them (widescreen extra columns, unit panel,
// pillars, portraits) are opaque. NULL when there is nothing (a native-width frame
// with no CPU drawing) or no picture was captured. Only built while the GPU
// renderer is on; it is drawn last, over the GPU picture.
const uint32_t* Port_WideOverlay(void);
void Port_WideSkipFrame(void);

// Movement-selection overlay. The buffer covers the map viewport only.
void Port_ThreatSetEnabled(bool enabled);
void Port_ThreatPrepare(void);
void Port_ThreatDraw(uint32_t* frame, int width, int origin, bool reference);

// Map battle readout (map_battle_stats.c). The card is the docked sidebar's
// live matchup; the draw is the box on the GBA screen at column `origin`.
void Port_MapBattleSetEnabled(int enabled);
struct PortS2Forecast;
bool Port_MapBattleCard(struct PortS2Forecast* card, unsigned char* windowColor);
bool Port_MapBattleDraw(uint32_t* frame, int pitch, int origin);
unsigned char Port_StatScreenActive(void);
void Port_DangerZoneToggle(void);
void Port_UnitPanelDrawHorizontalBar(uint32_t* px, int width, int height, int windowColor, bool isTop);
int Port_WideSideLevel(void);
int Port_WideSideColor(void);
unsigned char Port_StatScreenActive(void);

// One GBA frame: VBlank IRQ, scanline render with HBlank/VCount IRQs,
// present, input, pacing. Called from the game's Halt/VBlankIntrWait.
void Port_RunFrame(void);
void Port_StepBegin(void); // sdl2w: start of a Port_GameStep (one-frame debug check)
uint64_t Port_FrameCount(void);
// Scenario "tap" step: a click at GBA pixel (x, y). The sdl2w host feeds a
// synthetic mouse (Vita or `touch`: finger) event through its real pointer
// path; `touch` also checks the finger against the hidden Automatic touch pad,
// and `pad` clicks the mouse with the touch pad shown under it.
void Port_HostInjectTap(int x, int y, bool touch, bool pad);

// ---- host (frontend) interface: host_sdl.c / host_headless.c ---------------
typedef struct PortHostConfig {
    int argc;
    char** argv;
} PortHostConfig;

int Port_Main(int argc, char** argv);
// sdl2w host only: runs the game until one frame was produced (false = quit).
bool Port_GameStep(void);
// sdl2w host only: Port_Main hands the loop to the host, which calls Port_GameStep.
void Port_HostRunLoop(void);

bool Port_HostInit(const PortHostConfig* cfg);
void Port_HostShutdown(void);
// Present a finished frame. Returns false if the user asked to quit.
bool Port_HostPresent(const uint32_t* abgr, int width, int height);
// Pressed keys, as PORT_KEY_* bits (1 = pressed).
uint16_t Port_HostPollKeys(void);
// One frame of sound: interleaved stereo, PORT_AUDIO_RATE Hz.
void Port_HostQueueAudio(const int16_t* samples, int frames);
// Block until the next 1/59.73 s tick (no-op when running unthrottled).
void Port_HostWaitFrame(void);
#if defined(__vita__) && defined(FE8_VITA_TEST)
// True when a hardware scenario is paced in real time (test/realtime.txt).
bool Port_HostScenarioPaced(void);
// True when a paced scenario must write its SRAM for real, through the
// background save writer, instead of keeping it in memory (test/realsaves.txt).
bool Port_HostScenarioRealSaves(void);
// Save writes that completed (reached the card) since Port_HostPerfSaveBaseline;
// the count is reported with the perf block ("perf real saves"). Call once,
// at the end of the timed range.
unsigned Port_HostPerfNoteSaveCompletions(void);
// Start counting save completions here (the start of the graded frame range).
void Port_HostPerfSaveBaseline(void);
// Close the current frame-time window (called at trace boundaries).
void Port_HostPerfBoundary(uint64_t frame);
// Write all closed windows (and per-stage timings) to the log in one block.
void Port_HostPerfWrite(void);
// Append a block of text to the Vita log with a single write.
void Port_VitaLogBlock(const char* text, size_t len);
// Per-stage frame timing marks (port/src/frame.c): start of the frame,
// PPU render done, APU done, present done, input/save done.
enum { PORT_PERF_START, PORT_PERF_RENDERED, PORT_PERF_AUDIO, PORT_PERF_PRESENTED, PORT_PERF_INPUT };
void Port_HostPerfMark(int stage);
// Sub-stage of the PPU render: virtuappu_mode1_render_frame only.
enum { PORT_PERFSUB_PPU };
uint64_t Port_HostPerfNowNs(void);
void Port_HostPerfAdd(int sub, uint64_t ns);
#endif
// Rumble for this frame (port/src/rumble.c). low/high: strength 0..1 of the
// low / high frequency motors of a gamepad, sent every frame. pulse > 0: a
// vibration of that strength and length starts now (for vibrators that only
// take one-shot pulses, like a phone's).
void Port_HostRumble(float low, float high, float pulse, int pulseMs);
// Once per frame, before presenting: works out the rumble from the hits the
// game reported (Port_RumbleHit, platform.h) and calls Port_HostRumble.
void Port_RumbleFrame(void);
// After a save state was loaded: stop the rumble.
void Port_RumbleReset(void);
// The player's ROM. Returns a malloc'd copy of the whole file, or NULL if
// the user gave up (the game then quits). `error` is set on a retry after
// a ROM was rejected, so the host can tell the user why.
uint8_t* Port_HostLoadRom(size_t* size, const char* error);
// Remember a validated ROM for next time (copy it into the app's storage).
void Port_HostRomAccepted(const uint8_t* rom, size_t size);
// Persistent save data (the 64 KiB SRAM/Flash image).
void Port_HostLoadSave(uint8_t* data, size_t size);
void Port_HostWriteSave(const uint8_t* data, size_t size);
// Writes the save through the host if the game changed it.
void Port_FlushSave(void);

// Raises the "quit" request; the frame loop longjmps back to main.
void Port_RequestQuit(void);
bool Port_QuitRequested(void);

// ---- save states (port/src/savestate.c) -------------------------------------
// Port variables that are part of the machine state live in the same section
// as the game's globals (IWRAM_DATA), so a save state copies them together.
#ifdef _WIN32
#define PORT_STATE __attribute__((section(".fe8st$m")))
#else
#define PORT_STATE __attribute__((section("fe8_state")))
#endif

typedef enum PortStateResult {
    PORT_STATE_OK,
    PORT_STATE_BAD_FILE,    // not a save state, or truncated
    PORT_STATE_OTHER_BUILD, // made by another version / region of the port
} PortStateResult;

// Called by the main loop once per frame, at the only point where the game's
// C stack is always the same: the end of an iteration of AgbMain's loop. Save
// states can only be taken or restored from here.
void Port_HostFrameBoundary(void);
// Size of a save state image (constant for a given build).
size_t Port_StateSize(void);
// Writes the machine state into `buf` (Port_StateSize() bytes). Only from
// Port_HostFrameBoundary().
void Port_StateSave(uint8_t* buf);
// Restores a state written by Port_StateSave, possibly in another run of the
// same build (native pointers are relocated). Only from Port_HostFrameBoundary().
PortStateResult Port_StateLoad(const uint8_t* buf, size_t size);
const char* Port_StateResultText(PortStateResult result);

void Port_Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
#ifdef FE8_VITA
// Write the queued log lines now (the Vita logs from a background thread).
bool Port_VitaLogFlush(void);
// Save-file writes run on a worker thread: these queue a copy of a file and
// wait for the queue to reach the memory card (quit, suspend).
void Port_VitaWriteFileAsync(const char* path, const uint8_t* data, size_t size);
bool Port_VitaWriteFlush(void);
#ifdef FE8_VITA_TEST
// Writes that have really reached the memory card so far (test builds only).
unsigned Port_VitaWriteCommitCount(void);
#endif
#endif
_Noreturn void Port_Fatal(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

#endif // PORT_H
