// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — entry point (replaces asm/crt0.s).
#include "port.h"
#include "port_game.h"
#include "port_assets.h"
#include "section_bounds.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef __ANDROID__
#include <android/log.h>
#endif
#ifdef FE8_VITA
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/threadmgr.h>
#endif

static jmp_buf sExitJump;
static bool sQuit;
static bool sSramDirty;

void Port_RequestQuit(void)
{
    sQuit = true;
}

bool Port_QuitRequested(void)
{
    return sQuit;
}

_Noreturn void Port_ExitToMain(void)
{
    longjmp(sExitJump, 1);
}

void Port_SramWritten(void)
{
    sSramDirty = true;
}

void Port_FlushSave(void)
{
    if (!sSramDirty)
        return;
    Port_HostWriteSave(gPortSram, sizeof(gPortSram));
    sSramDirty = false;
}

int Port_NewGameChapter(void)
{
    const char* warp = getenv("FE8_WARP");
#if defined(FE8_VITA) && defined(FE8_VITA_TEST)
    if (warp == NULL) {
        static char buf[16];
        SceUID fd = sceIoOpen("ux0:data/super-sacred-stones/warp.txt", SCE_O_RDONLY, 0);
        if (fd >= 0) {
            int n = (int)sceIoRead(fd, buf, sizeof(buf) - 1);
            char more = 0;
            int extra = (int)sceIoRead(fd, &more, 1);
            sceIoClose(fd);
            if (n <= 0) {
                Port_Log("warp.txt: empty or unreadable");
            } else {
                buf[n] = 0;
                char* p = buf;
                while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
                    p++;
                char* end = p;
                while (*end >= '0' && *end <= '9')
                    end++;
                char* tail = end;
                while (*tail == ' ' || *tail == '\t' || *tail == '\r' || *tail == '\n')
                    tail++;
                if (end == p || *tail != 0) {
                    Port_Log("warp.txt: malformed chapter value");
                } else if (extra > 0) {
                    Port_Log("warp.txt: truncated; ignoring warp");
                } else if (extra < 0) {
                    Port_Log("warp.txt: read error; ignoring warp");
                } else {
                    *end = 0;
                    warp = p;
                }
            }
        }
    }
#endif
    return warp != NULL ? atoi(warp) : 0;
}

#ifdef FE8_VITA
#define VITA_LOG_MAX_BYTES (128u * 1024u)
// Appends bytes to the region log, rotating it to .old when it would pass
// VITA_LOG_MAX_BYTES. VitaLogEmit owns the file: it checks every write result,
// finishes partial writes and keeps whatever did not reach the card for the
// next attempt.
enum { VITA_LOG_QUEUE_BYTES = 32 * 1024 };
static SceUID sLogFileMutex = -1;
static char sLogRetry[2 * VITA_LOG_QUEUE_BYTES + 128]; /* unwritten data, oldest first */
static size_t sLogRetryLen;
static unsigned sLogWriteFailures; /* failed attempts, reported by the next success */
static unsigned sLogDropped;      /* bytes that did not fit the retry buffer */

// One open/append/close of `data`; returns how many bytes reached the file.
static size_t VitaLogWriteChunk(const char* data, size_t len)
{
    static bool sDirReady;
    static bool sSizeKnown;
    static unsigned sLogBytes;
    if (!sDirReady) {
        sceIoMkdir("ux0:data/super-sacred-stones", 0777);
        sDirReady = true;
    }
    const char* region = Port_RomRegionName();
    char path[96];
    char lower[4] = { 0, 0, 0, 0 };
    if (region) {
        for (int i = 0; i < 3 && region[i]; i++) {
            char c = region[i];
            lower[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
        }
    }
    snprintf(path, sizeof(path), "ux0:data/super-sacred-stones/fe8_%s.log", lower[0] ? lower : "vita");
    if (!sSizeKnown) {
        SceIoStat st;
        memset(&st, 0, sizeof(st));
        if (sceIoGetstat(path, &st) >= 0 && st.st_size > 0) {
            if ((unsigned long long)st.st_size > VITA_LOG_MAX_BYTES)
                sLogBytes = VITA_LOG_MAX_BYTES;
            else
                sLogBytes = (unsigned)st.st_size;
        }
        sSizeKnown = true;
    }
    bool truncate = false;
    if (sLogBytes + len > VITA_LOG_MAX_BYTES) {
        char oldPath[112];
        snprintf(oldPath, sizeof(oldPath), "%s.old", path);
        sceIoRemove(oldPath);
        if (sceIoRename(path, oldPath) >= 0)
            sLogBytes = 0;
        else {
            truncate = true;
            sLogBytes = 0;
        }
    }
    SceUID fd = sceIoOpen(path,
        truncate ? (SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC)
                 : (SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND), 0666);
    if (fd < 0)
        return 0;
    size_t done = 0;
    while (done < len) {
        const int n = sceIoWrite(fd, data + done, (SceSize)(len - done));
        if (n <= 0)
            break;
        done += (size_t)n;
    }
    if (sceIoClose(fd) < 0)
        done = 0; /* unknown state: keep it all for a retry (may repeat) */
    sLogBytes += (unsigned)done;
    return done;
}

// Appends to the retained data. Bytes already accepted are never evicted: when
// the buffer is full the newest bytes are dropped and counted, and the count
// is written into the log (and makes the next flush report failure).
static void VitaLogKeep(const char* data, size_t len)
{
    const size_t room = sizeof(sLogRetry) - sLogRetryLen;
    const size_t take = len < room ? len : room;
    memcpy(sLogRetry + sLogRetryLen, data, take);
    sLogRetryLen += take;
    sLogDropped += (unsigned)(len - take);
}

// Writes the retained data, then `data`. Returns false when anything is still
// unwritten (it is kept and retried by the next call) or was lost since the
// last call.
static bool VitaLogEmit(const char* data, size_t len)
{
    if (sLogFileMutex < 0)
        sLogFileMutex = sceKernelCreateMutex("fe8_log_file", 0, 0, NULL);
    if (sLogFileMutex >= 0)
        sceKernelLockMutex(sLogFileMutex, 1, NULL);
    const bool lossSeen = sLogDropped != 0;
    bool ok = true;
    if (sLogRetryLen) {
        const size_t n = VitaLogWriteChunk(sLogRetry, sLogRetryLen);
        if (n < sLogRetryLen) {
            memmove(sLogRetry, sLogRetry + n, sLogRetryLen - n);
            sLogRetryLen -= n;
            ok = false;
        } else {
            sLogRetryLen = 0;
        }
    }
    if (ok && (sLogWriteFailures || sLogDropped)) {
        char note[96];
        const int m = snprintf(note, sizeof(note), "log: %u write failures, %u bytes lost\n", sLogWriteFailures,
                               sLogDropped);
        const size_t n = VitaLogWriteChunk(note, (size_t)m);
        if (n > 0) {
            // Whatever part of the notice did not land is retried ahead of the data.
            sLogWriteFailures = 0;
            sLogDropped = 0;
            if (n < (size_t)m) {
                VitaLogKeep(note + n, (size_t)m - n);
                ok = false;
            }
        } else {
            ok = false;
        }
    }
    if (ok && len) {
        const size_t n = VitaLogWriteChunk(data, len);
        if (n < len) {
            VitaLogKeep(data + n, len - n);
            ok = false;
        }
    } else if (len) {
        VitaLogKeep(data, len);
    }
    if (!ok)
        sLogWriteFailures++;
    if (sLogFileMutex >= 0)
        sceKernelUnlockMutex(sLogFileMutex, 1);
    return ok && !lossSeen;
}

// Log lines are queued and written by a low-priority thread: opening,
// appending to and closing a file on the memory card takes ~45 ms, which is
// three frames of stall (and an audio underrun) for every line the game logs.
static char sLogQueue[VITA_LOG_QUEUE_BYTES];
static unsigned sLogQueued;
static unsigned sLogLost;
static SceUID sLogQueueMutex = -1;
static SceUID sLogWake = -1;
static int sLogThreadState; /* 0 = not started, 1 = running, -1 = synchronous */

// Writes whatever is queued. Exactly one drainer at a time owns the batch
// buffer and the file: the log thread and every flusher serialise on
// sLogDrainMutex, so a flusher that gets the mutex after the thread finished
// its batch sees everything queued before the flush already written (or
// drains the rest itself).
static SceUID sLogDrainMutex = -1;

static bool VitaLogDrainLocked(void)
{
    static char batch[VITA_LOG_QUEUE_BYTES + 65];
    unsigned len;

    sceKernelLockMutex(sLogQueueMutex, 1, NULL);
    len = sLogQueued;
    memcpy(batch, sLogQueue, len);
    sLogQueued = 0;
    if (sLogLost) {
        len += (unsigned)snprintf(batch + len, 64, "log: %u lines dropped\n", sLogLost);
        sLogLost = 0;
    }
    sceKernelUnlockMutex(sLogQueueMutex, 1);
    batch[len] = '\0';
    if (len)
        sceClibPrintf("%s", batch);
    // Also retries data a previous failed write kept, even when nothing is new.
    return VitaLogEmit(batch, len);
}

static bool VitaLogDrain(void)
{
    sceKernelLockMutex(sLogDrainMutex, 1, NULL);
    const bool ok = VitaLogDrainLocked();
    sceKernelUnlockMutex(sLogDrainMutex, 1);
    return ok;
}

static int VitaLogThread(SceSize args, void* argp)
{
    (void)args;
    (void)argp;
    for (;;) {
        if (sceKernelWaitSema(sLogWake, 1, NULL) < 0)
            break;
        VitaLogDrain();
    }
    return 0;
}

static bool VitaLogStart(void)
{
    sLogQueueMutex = sceKernelCreateMutex("fe8_log_queue", 0, 0, NULL);
    sLogDrainMutex = sceKernelCreateMutex("fe8_log_drain", 0, 0, NULL);
    sLogWake = sceKernelCreateSema("fe8_log_wake", 0, 0, 1, NULL);
    if (sLogQueueMutex < 0 || sLogDrainMutex < 0 || sLogWake < 0)
        return false;
    const SceUID thread = sceKernelCreateThread("fe8_log", VitaLogThread, 191, 32 * 1024, 0, 0, NULL);
    return thread >= 0 && sceKernelStartThread(thread, 0, NULL) >= 0;
}

// Returns false when log data is still not on the card (it stays retained).
bool Port_VitaLogFlush(void)
{
    if (sLogThreadState == 1)
        return VitaLogDrain();
    return VitaLogEmit(NULL, 0);
}

static void Port_VitaLog(const char* line)
{
    if (sLogThreadState == 0)
        sLogThreadState = VitaLogStart() ? 1 : -1;
    if (sLogThreadState < 0) {
        char text[1100];
        const int n = snprintf(text, sizeof(text), "%s\n", line);
        sceClibPrintf("%s", text);
        VitaLogEmit(text, (size_t)(n < (int)sizeof(text) ? n : (int)sizeof(text) - 1));
        return;
    }
    const unsigned len = (unsigned)strlen(line);
    sceKernelLockMutex(sLogQueueMutex, 1, NULL);
    if (sLogQueued + len + 1 <= VITA_LOG_QUEUE_BYTES) {
        memcpy(sLogQueue + sLogQueued, line, len);
        sLogQueue[sLogQueued + len] = '\n';
        sLogQueued += len + 1;
    } else {
        sLogLost++;
    }
    sceKernelUnlockMutex(sLogQueueMutex, 1);
    sceKernelSignalSema(sLogWake, 1);
}

#ifdef FE8_VITA_TEST
// One write for a block of text that already ends in newlines (the hardware
// perf windows: a log line per window would stall the frames being timed).
void Port_VitaLogBlock(const char* text, size_t len)
{
    if (sLogThreadState != 1) {
        VitaLogEmit(text, len);
        return;
    }
    sceKernelLockMutex(sLogDrainMutex, 1, NULL);
    VitaLogDrainLocked();
    VitaLogEmit(text, len);
    sceKernelUnlockMutex(sLogDrainMutex, 1);
}
#endif
#endif

void Port_Log(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
#ifdef __ANDROID__
    __android_log_vprint(ANDROID_LOG_INFO, "fe8", fmt, ap);
#elif defined(FE8_VITA)
    char line[1024];
    vsnprintf(line, sizeof(line), fmt, ap);
    Port_VitaLog(line);
#else
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
#endif
    va_end(ap);
}

_Noreturn void Port_Fatal(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
#ifdef __ANDROID__
    __android_log_vprint(ANDROID_LOG_FATAL, "fe8", fmt, ap);
#elif defined(FE8_VITA)
    char line[1024];
    vsnprintf(line, sizeof(line), fmt, ap);
    Port_VitaLog("FATAL: ");
    Port_VitaLog(line);
    Port_VitaLogFlush();
#else
    fputs("FATAL: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
#endif
    va_end(ap);
    abort();
}

// The game's globals as they are at startup, restored on soft reset.
static unsigned char* sInitialData;

static jmp_buf sResetJump;

// Copies across a whole section, so across globals: AddressSanitizer would
// see each of these as an overflow of the first one.
__attribute__((no_sanitize("address"))) void Port_RawCopy(void* dst, const void* src, size_t size)
{
    unsigned char* d = dst;
    const unsigned char* s = src;
    while (size--)
        *d++ = *s++;
}

__attribute__((no_sanitize("address"))) void Port_RawZero(void* dst, size_t size)
{
    unsigned char* d = dst;
    while (size--)
        *d++ = 0;
}

_Noreturn void Port_SoftReset(void)
{
    longjmp(sResetJump, 1);
}

// What the hardware does on power-up and on SoftReset.
static void ResetGameState(void)
{
    const size_t dataSize = (size_t)(__stop_fe8_data - __start_fe8_data);

    Port_FlushSave();
    Port_RawCopy(__start_fe8_data, sInitialData, dataSize);
    Port_RawZero(__start_fe8_bss, (size_t)(__stop_fe8_bss - __start_fe8_bss));
    Port_RawZero(__start_ewram_data, (size_t)(__stop_ewram_data - __start_ewram_data));
    Port_RawZero(__start_iwram_data, (size_t)(__stop_iwram_data - __start_iwram_data));
    Port_MemReset();
    Port_DmaReset();
    Port_ApuReset();
    Port_WideResetLayout();
    Port_PpuInit();
}

#ifdef FE8_HOST_SDL2W
// Frame budget of one step: an update routine that produces no frame just runs
// again, but not forever.
enum { GAME_STEP_MAX_ITERATIONS = 64 };

static bool sNeedInit = true;

// Runs the game until exactly one frame has been produced (one Port_RunFrame).
// Returns false once the game has quit. The reset and quit setjmp points live
// here: a SoftReset jumps back to this function and the next call re-runs
// AgbInit; quit ends the loop.
bool Port_GameStep(void)
{
    if (sQuit)
        return false;
    Port_StepBegin();
    if (setjmp(sExitJump) != 0) {
        sQuit = true;
        return false;
    }
    if (setjmp(sResetJump) != 0) {
        sNeedInit = true;
        return true;
    }
    const uint64_t first = Port_FrameCount();
    if (sNeedInit) {
        sNeedInit = false;
        if (Port_FrameCount() != 0)
            Port_Log("Port_GameStep: soft reset, re-running AgbInit");
        ResetGameState();
        AgbInit();
        if (Port_FrameCount() != first)
            return true;
    }
    for (int i = 0; i < GAME_STEP_MAX_ITERATIONS; i++) {
        AgbStep();
        const uint64_t frames = Port_FrameCount() - first;
        if (frames != 0) {
            if (frames > 1)
                Port_Log("Port_GameStep: %llu frames in one step", (unsigned long long)frames);
            return true;
        }
    }
    return true; // no frame this time (the host keeps its previous picture)
}
#endif

int Port_Main(int argc, char** argv)
{
    PortHostConfig cfg = { argc, argv };
    if (!Port_MapGbaMemory())
        return 1;
    if (!Port_HostInit(&cfg)) {
        Port_HostShutdown();
        return 1;
    }

    // Game data comes from the player's ROM (nothing is embedded in the build).
    {
        const char* error = NULL;
        for (;;) {
            size_t size = 0;
            uint8_t* rom = Port_HostLoadRom(&size, error);
            if (!rom) {
                Port_HostShutdown();
                return 1;
            }
            PortRomStatus status = Port_LoadRom(rom, size);
            if (status == PORT_ROM_OK)
                Port_HostRomAccepted(rom, size);
            free(rom);
            if (status == PORT_ROM_OK)
                break;
            error = Port_RomStatusText(status);
            Port_Log("ROM rejected: %s", error);
        }
    }

    const size_t dataSize = (size_t)(__stop_fe8_data - __start_fe8_data);
    sInitialData = malloc(dataSize ? dataSize : 1);
    if (!sInitialData)
        Port_Fatal("out of memory");
    Port_RawCopy(sInitialData, __start_fe8_data, dataSize);

    // Erased flash reads as 0xFF; the host overwrites it with the save file.
    memset(gPortSram, 0xFF, sizeof(gPortSram));
    Port_HostLoadSave(gPortSram, sizeof(gPortSram));

#ifdef FE8_HOST_SDL2W
    // The host owns the loop and calls Port_GameStep once per frame.
    Port_HostRunLoop();
#else
    if (setjmp(sExitJump) == 0) {
        // src/crt0.s: `bl AgbMain; b crt0` — and SoftReset starts over too.
        setjmp(sResetJump);
        ResetGameState();
        while (!sQuit)
            AgbMain();
    }
#endif

    Port_FlushSave();
    Port_HostShutdown();
    return 0;
}
