// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — the per-frame "hardware" timeline.
//
// On the GBA the main loop ends every frame with a Halt; the VBlank IRQ wakes
// it up. Here the Halt calls Port_RunFrame(), which plays out one frame of
// hardware events in order:
//
//   1. VBlank: VBlank-timed DMA + the game's VBlank IRQ handler (it uploads
//      OAM, scroll registers, palettes... for the next displayed frame).
//   2. Visible scanlines 0..159 rendered by the software PPU. Before each
//      line, the previous line's HBlank events run (HBlank DMA, HBlank IRQ)
//      plus the VCount-match IRQ, so raster effects work.
//   3. Sound: play the frame's audio (DirectSound FIFOs + PSG).
//   4. Present the frame, read input, wait for the next tick.
//
// With the widescreen option the frame is wider than 240 px (widescreen.c).
#include "port.h"
#include "port_game.h"
#if defined(__vita__) && defined(FE8_VITA_TEST)
#include "port_harness.h"
#endif

#include "../gpu/gpu.h"
#include "../ppu/include/cpu/mode1.h"
#include "../ppu/include/virtuappu.h"

enum {
    DSTAT_IN_VBLANK = 1 << 0,
    DSTAT_IN_HBLANK = 1 << 1,
    DSTAT_VCOUNT_MATCH = 1 << 2,
    DSTAT_IRQ_VBLANK = 1 << 3,
    DSTAT_IRQ_HBLANK = 1 << 4,
    DSTAT_IRQ_VCOUNT = 1 << 5,

    IRQ_VBLANK = 1 << 0,
    IRQ_HBLANK = 1 << 1,
    IRQ_VCOUNT = 1 << 2,
};


static uint64_t sFrameCount;
static bool sInFrame;

#ifdef FE8_HOST_SDL2W
// Debug check: Port_GameStep allows one Port_RunFrame entry per step, counted on
// entry so that steps ending in a reset or quit jump are covered too.
static uint32_t sStepEntries;

void Port_StepBegin(void)
{
    sStepEntries = 0;
}
#endif

uint64_t Port_FrameCount(void)
{
    return sFrameCount;
}

// ---- pointer taps (include/port/platform.h) ----------------------------------
enum {
    PORT_TAP_LIFETIME_FRAMES = 8,
    // A screen is listening if it polled within this many frames.
    PORT_TAP_LISTEN_FRAMES = 2,
};
static struct {
    int x, y;
    const void* owner; // the listening screen, or NULL for the stat screen
    uint64_t frame;
    bool pending;
} sTap;
static const void* sListener;
static uint64_t sListenFrame;

static bool Listening(void)
{
    return sListener && Port_FrameCount() - sListenFrame <= PORT_TAP_LISTEN_FRAMES;
}

void Port_PointerQueueTap(int x, int y)
{
    const void* owner = NULL;

    if (!Port_StatScreenTapReady()) {
        if (!Listening())
            return;
        owner = sListener;
    }
    sTap.x = x;
    sTap.y = y;
    sTap.owner = owner;
    sTap.frame = Port_FrameCount();
    sTap.pending = true;
}

int Port_PointerTakesTaps(void)
{
    return Port_StatScreenTakesTaps() || Listening();
}

static int PeekFor(const void* owner, int* x, int* y)
{
    if (sTap.pending && Port_FrameCount() - sTap.frame > PORT_TAP_LIFETIME_FRAMES)
        sTap.pending = false;
    if (!sTap.pending || sTap.owner != owner)
        return 0;
    *x = sTap.x;
    *y = sTap.y;
    return 1;
}

int Port_PointerPeekTap(int* x, int* y)
{
    return PeekFor(NULL, x, y);
}

int Port_PointerTakeTap(const void* owner, int* x, int* y)
{
    sListener = owner;
    sListenFrame = Port_FrameCount();
    if (!PeekFor(owner, x, y))
        return 0;
    sTap.pending = false;
    return 1;
}

void Port_PointerClearTap(void)
{
    sTap.pending = false;
}

static bool IrqEnabled(uint16_t irqBit, uint16_t dispstatBit)
{
    if (!(Port_IoRead16(IO_IME) & 1))
        return false;
    if (!(Port_IoRead16(IO_IE) & irqBit))
        return false;
    return (Port_IoRead16(IO_DISPSTAT) & dispstatBit) != 0;
}

static void RaiseIrq(int slot)
{
    if (gIRQHandlers[slot] != NULL)
        gIRQHandlers[slot]();
}

static void SetVCount(int line)
{
    uint16_t dispstat = Port_IoRead16(IO_DISPSTAT);
    const int lyc = dispstat >> 8;

    Port_IoWrite16(IO_VCOUNT, (uint16_t)line);
    dispstat &= ~(DSTAT_IN_VBLANK | DSTAT_VCOUNT_MATCH);
    if (line >= GBA_SCREEN_HEIGHT && line < 227)
        dispstat |= DSTAT_IN_VBLANK;
    if (line == lyc)
        dispstat |= DSTAT_VCOUNT_MATCH;
    Port_IoWrite16(IO_DISPSTAT, dispstat);

    if (line == lyc && IrqEnabled(IRQ_VCOUNT, DSTAT_IRQ_VCOUNT))
        RaiseIrq(INTR_SLOT_VCOUNT);
}

// Busy-wait loops poll VCOUNT outside of Port_RunFrame. Let the virtual beam
// move through the lines (without IRQs or DMA: this only unblocks the loop).
unsigned short Port_PollVCount(void)
{
    uint16_t line = Port_IoRead16(IO_VCOUNT);

    if (!sInFrame) {
        line = (uint16_t)((line + 1) % 228);
        Port_IoWrite16(IO_VCOUNT, line);
    }
    return line;
}

static void HBlank(int line)
{
    if (line < GBA_SCREEN_HEIGHT)
        Port_DmaOnHBlank();
    if (IrqEnabled(IRQ_HBLANK, DSTAT_IRQ_HBLANK))
        RaiseIrq(INTR_SLOT_HBLANK);
}

// Called by the PPU before it snapshots the I/O registers for `line`.
static void PreLine(int line)
{
    if (line > 0)
        HBlank(line - 1);
    SetVCount(line);
    // The GPU renderer's per-line display registers (bands).
    if (Gpu_SnapshotEnabled())
        Gpu_SnapshotLine(line, gPortIo, gPortPalram);
}

void Port_PpuInit(void)
{
    static PPUMemory sPpu;
    VirtuaPPUMode1GbaMemory mem = {
        .io_mem = gPortIo,
        .vram = gPortVram,
        .bg_palette = (uint16_t*)gPortPalram,
        .obj_palette = (uint16_t*)(gPortPalram + 0x200),
        .oam_mem = (uint16_t*)gPortOam,
    };

    virtuappu_mode1_bind_gba_memory(&mem);
    sPpu.frame_width = GBA_SCREEN_WIDTH;
    sPpu.frame_pitch = GBA_SCREEN_WIDTH;
    sPpu.mode = 1;
    virtuappu_mode1_set_frame_geometry(&sPpu);
    virtuappu_mode1_pre_line_callback = PreLine;
}

const uint32_t* Port_PpuRenderFrame(int width, int omitOrigin)
{
    static PPUMemory sPpu;
    const uint16_t dispcnt = Port_IoRead16(IO_DISPCNT);
    const int gbaMode = dispcnt & 7;

    sPpu.frame_width = (uint16_t)width;
    sPpu.frame_pitch = (uint16_t)width;
    switch (gbaMode) {
    case 0:
        sPpu.mode = 1;
        break;
    case 1:
    case 2:
        sPpu.mode = 2;
        break;
    default: {
        static int sWarned;
        if (!sWarned) {
            Port_Log("PPU: display mode %d not supported yet", gbaMode);
            sWarned = 1;
        }
        sPpu.mode = 1;
        break;
    }
    }

#if defined(__vita__) && defined(FE8_VITA_TEST)
    const uint64_t perfStart = Port_HostPerfNowNs();
#endif
    if (omitOrigin < 0)
        virtuappu_mode1_render_frame(&sPpu);
    else
        virtuappu_mode1_render_frame_sides(&sPpu, omitOrigin);
#if defined(__vita__) && defined(FE8_VITA_TEST)
    Port_HostPerfAdd(PORT_PERFSUB_PPU, Port_HostPerfNowNs() - perfStart);
#endif
    return virtuappu_frame_buffer;
}

static void UpdateKeys(void)
{
    uint16_t pressed = Port_HostPollKeys() & PORT_KEY_MASK;
    // KEYINPUT is active-low.
    Port_IoWrite16(IO_KEYINPUT, (uint16_t)(~pressed & PORT_KEY_MASK));
}

void Port_RunFrame(void)
{
    const uint32_t* frame;
    int width;

    if (sInFrame) {
        // A VBlank/HBlank handler waiting for VBlank would recurse forever.
        Port_Log("Port_RunFrame re-entered; ignoring");
        return;
    }
    sInFrame = true;
#ifdef FE8_HOST_SDL2W
    if (++sStepEntries > 1)
        Port_Log("Port_RunFrame ran %u times in one Port_GameStep", (unsigned)sStepEntries);
#endif
#if defined(__vita__) && defined(FE8_VITA_TEST)
    Port_HostPerfMark(PORT_PERF_START);
#endif

    // 1. VBlank (line 160).
    HBlank(GBA_SCREEN_HEIGHT - 1);
    SetVCount(GBA_SCREEN_HEIGHT);
    Port_DmaOnVBlank();
    if (IrqEnabled(IRQ_VBLANK, DSTAT_IRQ_VBLANK))
        RaiseIrq(INTR_SLOT_VBLANK);
    for (int line = GBA_SCREEN_HEIGHT + 1; line < 228; line++) {
        HBlank(line - 1);
        SetVCount(line);
    }

#ifdef FE8_HOST_SDL2W
    if (Port_HostSkippingFrame()) {
        // Fast enemy-phase skip: replay scanline IRQs/DMA without rendering
        // pixels, GPU snapshot, or audio so an enemy turn finishes in <0.5s.
        for (int line = 0; line < GBA_SCREEN_HEIGHT; line++) {
            if (line > 0)
                HBlank(line - 1);
            SetVCount(line);
        }
        Port_WideSkipFrame();
        UpdateKeys();
        Port_FlushSave();
        sFrameCount++;
        sInFrame = false;
        if (Port_QuitRequested())
            Port_ExitToMain();
        return;
    }
#endif

    // 2. Draw the frame. PreLine() replays scanline 0..159 events. The
    // software PPU supplies side columns and any requested reference. Record the GPU's
    // per-line registers in PreLine() and its video memory after the frame.
    if (Gpu_SnapshotEnabled())
        Gpu_SnapshotBegin(gPortIo);
#if defined(__vita__) && defined(FE8_VITA_TEST) && !defined(FE8_HOST_SDL2W)
    if (Harness_Active() && !Harness_CapturePending() && !Port_HostScenarioPaced()) {
        // Hardware scenarios run unpaced: keep scanline timing/IRQs but skip
        // the expensive pixel render on frames the scenario does not capture.
        for (int line = 0; line < GBA_SCREEN_HEIGHT; line++)
            PreLine(line);
        Port_WideSkipFrame();
        frame = virtuappu_frame_buffer;
        width = GBA_SCREEN_WIDTH;
    } else
#endif
    {
        bool reference = true;
#ifdef FE8_HOST_SDL2W
        reference = Port_HostNeedsSoftwareFrame();
#endif
        frame = Port_WideRenderFrame(&width, reference);
    }
    if (Gpu_SnapshotEnabled()) {
        // The PPU returns before the scanline loop on forced blank, so PreLine()
        // never ran: record the (constant) registers for every line without
        // replaying the scanline callbacks.
        if (Gpu_Snapshot()->linesSeen == 0)
            for (int line = 0; line < GBA_SCREEN_HEIGHT; line++)
                Gpu_SnapshotLine(line, gPortIo, gPortPalram);
        Gpu_SnapshotEnd(gPortVram, gPortPalram, gPortOam);
    }

#if defined(__vita__) && defined(FE8_VITA_TEST)
    Port_HostPerfMark(PORT_PERF_RENDERED);
#endif

    // 3. Sound.
    Port_ApuRunFrame();
#if defined(__vita__) && defined(FE8_VITA_TEST)
    Port_HostPerfMark(PORT_PERF_AUDIO);
#endif

    // 4. Rumble, then present + input + pacing.
    Port_RumbleFrame();
    if (!Port_HostPresent(frame, width, GBA_SCREEN_HEIGHT))
        Port_RequestQuit();
#if defined(__vita__) && defined(FE8_VITA_TEST)
    Port_HostPerfMark(PORT_PERF_PRESENTED);
#endif
    UpdateKeys();
    Port_FlushSave();
#if defined(__vita__) && defined(FE8_VITA_TEST)
    Port_HostPerfMark(PORT_PERF_INPUT);
#endif
    Port_HostWaitFrame();

    sFrameCount++;
    sInFrame = false;

    if (Port_QuitRequested())
        Port_ExitToMain();
}
