// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — native PlayStation Vita frontend.
//
// Video: one aligned USER_CDRAM_RW framebuffer presented through SceDisplay.
// The GBA frame (240x160, or wider with the widescreen option) is scaled 3x
// and centered on the 960x544 display.
// Input: SceCtrl digital buttons and left analogue stick.
// Audio: SceAudio BGM output port at 48 kHz stereo.
// Storage: ux0:data/super-sacred-stones/ holds region-matched ROM, save and log.
#include "port.h"
#include "port_assets.h"
#include "font8x8.h"

#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>

#include <stdio.h>
#include <stdlib.h>

#define VITA_SCREEN_W 960
#define VITA_SCREEN_H 544
#define VITA_FB_PITCH_MAX 1024
#define VITA_DATA_DIR "ux0:data/super-sacred-stones"
#define VITA_AUDIO_GRAIN 512

static uint32_t* sFb;
static unsigned sFbPitch;
static SceUID sFbBlock = -1;
static int sAudioPort = -1;
static int16_t sAudioBuf[VITA_AUDIO_GRAIN * 2];
static int sAudioFrames;
static char sRegion[4];
static char sRomPath[128];
static char sSavePath[128];
static bool sDisplayActive;
static uint16_t sLastKeys;
static uint64_t sHostFrames;
static bool sPresentLogged;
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
#endif

static void MakeRegionLower(const char* name, char out[4])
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

static void DrawText(int x, int y, int scale, uint32_t color, const char* text)
{
    for (; *text; text++, x += 6 * scale) {
        const unsigned char ch = (unsigned char)*text;
        if (ch < PORT_FONT_FIRST || ch > PORT_FONT_LAST)
            continue;
        const uint8_t* glyph = &kPortFont8x8[(ch - PORT_FONT_FIRST) * 8];
        for (int row = 0; row < 8; row++) {
            for (int col = 0; col < 8; col++) {
                if ((glyph[row] & (1u << col)) == 0)
                    continue;
                for (int dy = 0; dy < scale; dy++) {
                    int py = y + row * scale + dy;
                    if (py < 0 || py >= VITA_SCREEN_H)
                        continue;
                    for (int dx = 0; dx < scale; dx++) {
                        int px = x + col * scale + dx;
                        if (px >= 0 && px < VITA_SCREEN_W)
                            sFb[py * sFbPitch + px] = color;
                    }
                }
            }
        }
    }
}

static int SetDisplayBuf(void)
{
    SceDisplayFrameBuf params;
    memset(&params, 0, sizeof(params));
    params.size = sizeof(params);
    params.base = sFb;
    params.pitch = sFbPitch;
    params.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    params.width = VITA_SCREEN_W;
    params.height = VITA_SCREEN_H;
    int rc = sceDisplaySetFrameBuf(&params, SCE_DISPLAY_SETBUF_NEXTFRAME);
    if (rc == 0)
        sDisplayActive = true;
    return rc;
}

static void ShowErrorScreen(const char* line1, const char* line2)
{
    if (!sFb)
        return;
    const uint32_t bg = 0xFF101020u;
    for (int y = 0; y < VITA_SCREEN_H; y++)
        for (int x = 0; x < VITA_SCREEN_W; x++)
            sFb[y * sFbPitch + x] = bg;
    DrawText(48, 220, 3, 0xFFFFFFFFu, line1 ? line1 : "Fire Emblem: The Sacred Stones");
    if (line2)
        DrawText(48, 270, 2, 0xFFFF9090u, line2);
    int rc = SetDisplayBuf();
    sceClibPrintf("FE8_VITA_DISPLAY result=0x%08x\n", (unsigned)rc);
    for (int i = 0; i < 180; i++) {
        SceCtrlData ctrl;
        if (sceCtrlPeekBufferPositive(0, &ctrl, 1) > 0 && (ctrl.buttons & SCE_CTRL_START))
            break;
        sceDisplayWaitVblankStart();
    }
}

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

static void ReleaseAudio(void)
{
    if (sAudioPort >= 0) {
        sceAudioOutReleasePort(sAudioPort);
        sAudioPort = -1;
    }
    sAudioFrames = 0;
}

static void ReleaseFrameBuffer(void)
{
    if (sFbBlock < 0)
        return;
    if (sDisplayActive) {
        int rc = sceDisplaySetFrameBuf(NULL, SCE_DISPLAY_SETBUF_IMMEDIATE);
        if (rc < 0) {
            Port_Log("sceDisplaySetFrameBuf(NULL) failed: 0x%08x; keeping framebuffer",
                (unsigned)rc);
            return;
        }
        sDisplayActive = false;
    }
    int rc = sceKernelFreeMemBlock(sFbBlock);
    if (rc < 0) {
        Port_Log("sceKernelFreeMemBlock failed: 0x%08x", (unsigned)rc);
        return;
    }
    sFbBlock = -1;
    sFb = NULL;
}

bool Port_HostInit(const PortHostConfig* cfg)
{
    (void)cfg;
    MakeRegionLower(Port_RomRegionName(), sRegion);
    snprintf(sRomPath, sizeof(sRomPath), VITA_DATA_DIR "/fe8_%s.gba", sRegion);
    snprintf(sSavePath, sizeof(sSavePath), VITA_DATA_DIR "/fe8_%s.sav", sRegion);
    sceIoMkdir(VITA_DATA_DIR, 0777);

    int rc = sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    if (rc < 0)
        Port_Log("sceCtrlSetSamplingMode failed: 0x%08x", (unsigned)rc);

    const size_t fbSize = (size_t)VITA_FB_PITCH_MAX * VITA_SCREEN_H * sizeof(uint32_t);
    const size_t fbAligned = (fbSize + 0x3FFFFu) & ~(size_t)0x3FFFFu;
    sFbBlock = sceKernelAllocMemBlock("fe8_framebuffer",
        SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, (SceSize)fbAligned, NULL);
    if (sFbBlock < 0) {
        Port_Log("sceKernelAllocMemBlock failed: 0x%08x", (unsigned)sFbBlock);
        sFbBlock = -1;
        return false;
    }
    void* base = NULL;
    rc = sceKernelGetMemBlockBase(sFbBlock, &base);
    if (rc < 0 || !base) {
        Port_Log("sceKernelGetMemBlockBase failed: 0x%08x", (unsigned)rc);
        goto fail;
    }
    sFb = (uint32_t*)base;
    if (((uintptr_t)sFb & 63u) != 0)
        Port_Log("framebuffer base %p is not 64-byte aligned", base);

    // The SDK sample uses a 1024-pixel pitch at 960x544; the section-relative
    // probe used 960. Try 960 first and fall back to 1024, checking every
    // display API result.
    sFbPitch = VITA_SCREEN_W;
    rc = SetDisplayBuf();
    Port_Log("sceDisplaySetFrameBuf(pitch=%u) result=0x%08x fb=%p",
        (unsigned)sFbPitch, (unsigned)rc, (void*)sFb);
    if (rc < 0) {
        sFbPitch = VITA_FB_PITCH_MAX;
        rc = SetDisplayBuf();
        Port_Log("sceDisplaySetFrameBuf(pitch=%u) result=0x%08x fb=%p",
            (unsigned)sFbPitch, (unsigned)rc, (void*)sFb);
        if (rc < 0)
            goto fail;
    }

    const uint32_t black = 0xFF000000u;
    for (int y = 0; y < VITA_SCREEN_H; y++)
        for (int x = 0; x < VITA_SCREEN_W; x++)
            sFb[y * sFbPitch + x] = black;

    sAudioPort = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM,
        VITA_AUDIO_GRAIN, PORT_AUDIO_RATE, SCE_AUDIO_OUT_MODE_STEREO);
    if (sAudioPort < 0)
        Port_Log("sceAudioOutOpenPort failed: 0x%08x (continuing muted)", (unsigned)sAudioPort);
    else
        Port_Log("audio port %d opened at %d Hz", sAudioPort, PORT_AUDIO_RATE);

#ifdef FE8_VITA_TEST
    LoadInputScript();
#endif
    Port_Log("host init: region=%s rom=%s save=%s", sRegion, sRomPath, sSavePath);
    return true;

fail:
    ReleaseAudio();
    ReleaseFrameBuffer();
    return false;
}

void Port_HostLog(const char* text)
{
    Port_Log("%s", text);
}

void Port_HostShutdown(void)
{
    ReleaseAudio();
    ReleaseFrameBuffer();
}

static void AudioDrain(void)
{
    if (sAudioPort < 0 || sAudioFrames < VITA_AUDIO_GRAIN)
        return;
    int rc = sceAudioOutOutput(sAudioPort, sAudioBuf);
    if (rc < 0) {
        static bool warned;
        if (!warned) {
            Port_Log("sceAudioOutOutput failed: 0x%08x", (unsigned)rc);
            warned = true;
        }
    }
    // Each call writes a full grain; QueueAudio drains as soon as it fills.
    sAudioFrames = 0;
}

void Port_HostQueueAudio(const int16_t* samples, int frames)
{
    if (sAudioPort < 0)
        return;
#ifdef FE8_VITA_TEST
    for (int i = 0; i < frames * 2; i++) {
        int v = samples[i];
        unsigned mag = (unsigned)(v < 0 ? -v : v);
        if (mag > sAudioPeak)
            sAudioPeak = mag;
        sAudioAbsSum += mag;
    }
    sAudioSampleCount += (unsigned long long)frames * 2;
#endif
    while (frames > 0) {
        int room = VITA_AUDIO_GRAIN - sAudioFrames;
        int take = frames < room ? frames : room;
        memcpy(sAudioBuf + sAudioFrames * 2, samples, (size_t)take * 2 * sizeof(int16_t));
        sAudioFrames += take;
        samples += take * 2;
        frames -= take;
        AudioDrain();
    }
}

#ifdef FE8_VITA_TEST
static void DumpFrame(const uint32_t* abgr, int width, int height)
{
    if (!sInputScript || sDumpCount >= 96)
        return;
    char path[128];
    snprintf(path, sizeof(path), VITA_DATA_DIR "/frame_%s_%03d.ppm", sRegion, sDumpCount);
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

bool Port_HostPresent(const uint32_t* abgr, int width, int height)
{
    if (!sFb || !abgr || width <= 0)
        return true;
#ifdef FE8_VITA_TEST
    if (sInputScript && (sHostFrames == 0 || (sHostFrames % 600) == 0 || sHostFrames == 2400 || sHostFrames == 3000 ||
            (sSnapSet && sHostFrames >= sSnapStart && sHostFrames <= sSnapEnd &&
                ((sHostFrames - sSnapStart) % sSnapStep) == 0))) {
        DumpFrame(abgr, width, height);
    }
#endif
    int dw = width * 3;
    int dh = height * 3;
    if (dw > VITA_SCREEN_W || dh > VITA_SCREEN_H) {
        Port_Log("frame %dx%d does not fit 3x in %dx%d", width, height, VITA_SCREEN_W, VITA_SCREEN_H);
        return true;
    }
    int x0 = (VITA_SCREEN_W - dw) / 2;
    int y0 = (VITA_SCREEN_H - dh) / 2;
    for (int sy = 0; sy < height; sy++) {
        const uint32_t* src = abgr + sy * width;
        for (int dy = 0; dy < 3; dy++) {
            uint32_t* row = sFb + (y0 + sy * 3 + dy) * sFbPitch + x0;
            for (int sx = 0; sx < width; sx++) {
                uint32_t c = src[sx];
                row[sx * 3] = c;
                row[sx * 3 + 1] = c;
                row[sx * 3 + 2] = c;
            }
        }
    }
    int rc = SetDisplayBuf();
    if (rc < 0) {
        if (!sPresentLogged) {
            Port_Log("sceDisplaySetFrameBuf failed: 0x%08x", (unsigned)rc);
            sPresentLogged = true;
        }
    } else if (!sPresentLogged) {
        sPresentLogged = true;
        Port_Log("display present OK at %u pitch (frame %dx%d)", sFbPitch, width, height);
    }
    return true;
}

uint16_t Port_HostPollKeys(void)
{
    SceCtrlData pad;
    memset(&pad, 0, sizeof(pad));
    uint16_t keys = 0;
    if (sceCtrlPeekBufferPositive(0, &pad, 1) > 0) {
        const unsigned b = pad.buttons;
        if (b & SCE_CTRL_CROSS) keys |= PORT_KEY_A;
        if (b & SCE_CTRL_CIRCLE) keys |= PORT_KEY_B;
        if (b & SCE_CTRL_SELECT) keys |= PORT_KEY_SELECT;
        if (b & SCE_CTRL_START) keys |= PORT_KEY_START;
        if (b & SCE_CTRL_RIGHT) keys |= PORT_KEY_RIGHT;
        if (b & SCE_CTRL_LEFT) keys |= PORT_KEY_LEFT;
        if (b & SCE_CTRL_UP) keys |= PORT_KEY_UP;
        if (b & SCE_CTRL_DOWN) keys |= PORT_KEY_DOWN;
        if (b & SCE_CTRL_RTRIGGER) keys |= PORT_KEY_R;
        if (b & SCE_CTRL_LTRIGGER) keys |= PORT_KEY_L;
        // Analog stick as an alternative d-pad.
        if (pad.lx > 160) keys |= PORT_KEY_RIGHT;
        if (pad.lx < 96) keys |= PORT_KEY_LEFT;
        if (pad.ly > 160) keys |= PORT_KEY_DOWN;
        if (pad.ly < 96) keys |= PORT_KEY_UP;
    }
#ifdef FE8_VITA_TEST
    keys |= ScriptedKeys(sHostFrames);
#endif
    if (keys != sLastKeys) {
        sLastKeys = keys;
        Port_Log("input keys=0x%03x", (unsigned)keys);
    }
    return keys;
}

void Port_HostWaitFrame(void)
{
    int rc = sceDisplayWaitVblankStart();
    if (rc < 0)
        Port_Log("sceDisplayWaitVblankStart failed: 0x%08x", (unsigned)rc);
    sHostFrames++;
    if (sHostFrames == 1 || (sHostFrames % 600) == 0) {
        Port_Log("host frames=%llu", (unsigned long long)sHostFrames);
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

void Port_HostRumble(float low, float high, float pulse, int pulseMs)
{
    (void)low; (void)high; (void)pulse; (void)pulseMs;
}

void Port_HostFrameBoundary(void)
{
}

static uint8_t* ReadWholeFile(const char* path, size_t* size)
{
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
    size_t len = (size_t)st.st_size;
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
}

uint8_t* Port_HostLoadRom(size_t* size, const char* error)
{
    if (error) {
        ShowErrorScreen("ROM rejected", error);
        return NULL;
    }
    uint8_t* data = ReadWholeFile(sRomPath, size);
    if (!data) {
        ShowErrorScreen("Fire Emblem: The Sacred Stones ROM missing", sRomPath);
        return NULL;
    }
    return data;
}

void Port_HostRomAccepted(const uint8_t* rom, size_t size)
{
    (void)rom;
    (void)size;
}

static size_t ReadSaveFile(const char* path, uint8_t* data, size_t size)
{
    SceIoStat st;
    memset(&st, 0, sizeof(st));
    if (sceIoGetstat(path, &st) < 0)
        return 0;
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0)
        return 0;
    size_t got = 0;
    while (got < size) {
        SceSSize n = sceIoRead(fd, data + got, (SceSize)(size - got));
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    sceIoClose(fd);
    return got;
}

void Port_HostLoadSave(uint8_t* data, size_t size)
{
    size_t got = ReadSaveFile(sSavePath, data, size);
    if (got > 0)
        Port_Log("save loaded: %s (%u bytes)", sSavePath, (unsigned)got);
    else
        Port_Log("no save yet: %s", sSavePath);
}

void Port_HostWriteSave(const uint8_t* data, size_t size)
{
    SceUID fd = sceIoOpen(sSavePath, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd < 0) {
        Port_Log("cannot write %s: 0x%08x", sSavePath, (unsigned)fd);
        return;
    }
    size_t put = 0;
    while (put < size) {
        SceSSize n = sceIoWrite(fd, data + put, (SceSize)(size - put));
        if (n <= 0) {
            Port_Log("save write failed at %u: %d", (unsigned)put, (int)n);
            break;
        }
        put += (size_t)n;
    }
    sceIoClose(fd);
    Port_Log("save written: %s (%u bytes)", sSavePath, (unsigned)put);
}

int main(int argc, char** argv)
{
    return Port_Main(argc, argv);
}
