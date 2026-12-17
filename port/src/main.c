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
// Appends `len` bytes (plus a newline when `newline`) to the region log,
// rotating it to .old when it would pass VITA_LOG_MAX_BYTES.
static SceUID sLogFileMutex = -1;
static void VitaLogWriteLocked(const char* data, size_t len, bool newline);

static void VitaLogWrite(const char* data, size_t len, bool newline)
{
    if (sLogFileMutex < 0)
        sLogFileMutex = sceKernelCreateMutex("fe8_log_file", 0, 0, NULL);
    if (sLogFileMutex >= 0)
        sceKernelLockMutex(sLogFileMutex, 1, NULL);
    VitaLogWriteLocked(data, len, newline);
    if (sLogFileMutex >= 0)
        sceKernelUnlockMutex(sLogFileMutex, 1);
}

static void VitaLogWriteLocked(const char* data, size_t len, bool newline)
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
    if (sLogBytes + len + (newline ? 1 : 0) > VITA_LOG_MAX_BYTES) {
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
    if (fd >= 0) {
        sceIoWrite(fd, data, (SceSize)len);
        if (newline)
            sceIoWrite(fd, "\n", 1);
        sceIoClose(fd);
        sLogBytes += (unsigned)len + (newline ? 1u : 0u);
    }
}

// Log lines are queued and written by a low-priority thread: opening,
// appending to and closing a file on the memory card takes ~45 ms, which is
// three frames of stall (and an audio underrun) for every line the game logs.
enum { VITA_LOG_QUEUE_BYTES = 32 * 1024 };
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

static void VitaLogDrainLocked(void)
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
    if (len) {
        batch[len] = '\0';
        sceClibPrintf("%s", batch);
        VitaLogWrite(batch, len, false);
    }
}

static void VitaLogDrain(void)
{
    sceKernelLockMutex(sLogDrainMutex, 1, NULL);
    VitaLogDrainLocked();
    sceKernelUnlockMutex(sLogDrainMutex, 1);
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

void Port_VitaLogFlush(void)
{
    if (sLogThreadState == 1)
        VitaLogDrain();
}

static void Port_VitaLog(const char* line)
{
    if (sLogThreadState == 0)
        sLogThreadState = VitaLogStart() ? 1 : -1;
    if (sLogThreadState < 0) {
        sceClibPrintf("%s\n", line);
        VitaLogWrite(line, strlen(line), true);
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
        VitaLogWrite(text, len, false);
        return;
    }
    sceKernelLockMutex(sLogDrainMutex, 1, NULL);
    VitaLogDrainLocked();
    VitaLogWrite(text, len, false);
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

int Port_Main(int argc, char** argv)
{
    PortHostConfig cfg = { argc, argv };
    const size_t dataSize = (size_t)(__stop_fe8_data - __start_fe8_data);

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

    sInitialData = malloc(dataSize ? dataSize : 1);
    if (!sInitialData)
        Port_Fatal("out of memory");
    Port_RawCopy(sInitialData, __start_fe8_data, dataSize);

    // Erased flash reads as 0xFF; the host overwrites it with the save file.
    memset(gPortSram, 0xFF, sizeof(gPortSram));
    Port_HostLoadSave(gPortSram, sizeof(gPortSram));

    if (setjmp(sExitJump) == 0) {
        // src/crt0.s: `bl AgbMain; b crt0` — and SoftReset starts over too.
        setjmp(sResetJump);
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
        while (!sQuit)
            AgbMain();
    }

    Port_FlushSave();
    Port_HostShutdown();
    return 0;
}
