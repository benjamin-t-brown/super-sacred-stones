#include "probe.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>

#define SCREEN_WIDTH 960
#define SCREEN_HEIGHT 544
#define RESULT_PATH "ux0:data/fe8_vita_probe_result.txt"

static uint32_t framebuffer[SCREEN_WIDTH * SCREEN_HEIGHT] __attribute__((aligned(64)));

static const uint8_t glyph_p[7] = {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10};
static const uint8_t glyph_a[7] = {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
static const uint8_t glyph_s[7] = {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E};
static const uint8_t glyph_f[7] = {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10};
static const uint8_t glyph_i[7] = {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x1F};
static const uint8_t glyph_l[7] = {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F};

static void draw_glyph(const uint8_t rows[7], int x, int y, int scale, uint32_t color)
{
    for (int row = 0; row < 7; row++) {
        for (int col = 0; col < 5; col++) {
            if ((rows[row] & (uint8_t)(1u << (4 - col))) == 0)
                continue;
            for (int dy = 0; dy < scale; dy++) {
                int py = y + row * scale + dy;
                if (py < 0 || py >= SCREEN_HEIGHT)
                    continue;
                for (int dx = 0; dx < scale; dx++) {
                    int px = x + col * scale + dx;
                    if (px < 0 || px >= SCREEN_WIDTH)
                        continue;
                    framebuffer[py * SCREEN_WIDTH + px] = color;
                }
            }
        }
    }
}

static void draw_result_screen(bool pass)
{
    int scale = 24;
    int glyph_w = 5 * scale;
    int gap = scale;
    const uint8_t *glyphs[4];

    if (pass) {
        glyphs[0] = glyph_p;
        glyphs[1] = glyph_a;
        glyphs[2] = glyph_s;
        glyphs[3] = glyph_s;
    } else {
        glyphs[0] = glyph_f;
        glyphs[1] = glyph_a;
        glyphs[2] = glyph_i;
        glyphs[3] = glyph_l;
    }

    uint32_t bg = pass ? 0x0000C000u : 0x000000D0u; /* green / red in A8B8G8R8 */
    uint32_t fg = pass ? 0x00000000u : 0x00FFFFFFu;
    for (int i = 0; i < SCREEN_WIDTH * SCREEN_HEIGHT; i++)
        framebuffer[i] = bg;

    int text_w = 4 * glyph_w + 3 * gap;
    int x = (SCREEN_WIDTH - text_w) / 2;
    int y = (SCREEN_HEIGHT - 7 * scale) / 2;
    for (int i = 0; i < 4; i++)
        draw_glyph(glyphs[i], x + i * (glyph_w + gap), y, scale, fg);
}

static void present_result(void)
{
    SceDisplayFrameBuf params;
    memset(&params, 0, sizeof(params));
    params.size = sizeof(params);
    params.base = framebuffer;
    params.pitch = SCREEN_WIDTH;
    params.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    params.width = SCREEN_WIDTH;
    params.height = SCREEN_HEIGHT;
    sceDisplaySetFrameBuf(&params, SCE_DISPLAY_SETBUF_NEXTFRAME);

    /* Stay visible until START is pressed or ~30 seconds elapse. */
    for (int frame = 0; frame < 30 * 60; frame++) {
        SceCtrlData ctrl;
        if (sceCtrlPeekBufferPositive(0, &ctrl, 1) > 0 &&
            (ctrl.buttons & SCE_CTRL_START) != 0) {
            break;
        }
        sceDisplayWaitVblankStart();
    }
}

static bool check_region(unsigned char *storage,
                         unsigned char *storage_end,
                         unsigned char *alias,
                         uint32_t *const *ptr_init,
                         uint32_t *(*code_ref)(void),
                         uint32_t alias_offset,
                         uint32_t region_size,
                         int expected_alignment,
                         uint32_t first_magic,
                         uint32_t second_magic)
{
    /* Executable-code references: symbols used directly and via a call. */
    uintptr_t code_direct = (uintptr_t)alias;
    uintptr_t code_call = (uintptr_t)code_ref();
    uintptr_t init_ptr = (uintptr_t)*ptr_init;
    uintptr_t base = (uintptr_t)storage;
    uintptr_t end = (uintptr_t)storage_end;
    uintptr_t alias_addr = (uintptr_t)alias;

    bool offset_ok = alias_addr - base == alias_offset &&
                     end - base == region_size &&
                     alias_addr >= base && alias_addr + sizeof(uint32_t) <= end;
    bool align_ok = (base % (uintptr_t)expected_alignment) == 0;
    bool code_ok = code_direct == alias_addr && code_call == alias_addr;
    bool init_ok = init_ptr == alias_addr;

    /* Backing-storage write/read through both the base offset and the alias. */
    volatile uint32_t *alias_word = (volatile uint32_t *)alias;
    volatile uint32_t *base_word = (volatile uint32_t *)(storage + alias_offset);
    volatile uint32_t *init_word = (volatile uint32_t *)init_ptr;

    *alias_word = first_magic;
    bool w1 = *base_word == first_magic && *init_word == first_magic &&
              *(volatile uint32_t *)code_ref() == first_magic;

    *base_word = second_magic;
    bool w2 = *alias_word == second_magic;

    *init_word = first_magic ^ 0xFFFFFFFFu;
    bool w3 = *alias_word == (first_magic ^ 0xFFFFFFFFu);

    bool runtime_ok = w1 && w2 && w3;

    return offset_ok && align_ok && code_ok && init_ok && runtime_ok;
}

static void write_result_file(const char *report)
{
    char log[640];
    int len = snprintf(log, sizeof(log),
                       "FE8_VITA_ALIAS_PROBE\n%s", report);
    if (len <= 0)
        return;
    if ((size_t)len >= sizeof(log))
        len = (int)sizeof(log) - 1;

    SceUID fd = sceIoOpen(RESULT_PATH,
                          SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd >= 0) {
        sceIoWrite(fd, log, (SceSize)len);
        sceIoClose(fd);
    }
    sceClibPrintf("%s", log);
}

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    bool ewram_ok = check_region(probe_ewram_storage,
                                 probe_ewram_storage_end,
                                 probe_ewram_alias,
                                 &probe_ewram_ptr_init,
                                 probe_ewram_code_ref,
                                 PROBE_EWRAM_ALIAS_OFFSET,
                                 PROBE_EWRAM_SIZE,
                                 4096,
                                 0xA5A51234u,
                                 0x5A5A4321u);
    bool iwram_ok = check_region(probe_iwram_storage,
                                 probe_iwram_storage_end,
                                 probe_iwram_alias,
                                 &probe_iwram_ptr_init,
                                 probe_iwram_code_ref,
                                 PROBE_IWRAM_ALIAS_OFFSET,
                                 PROBE_IWRAM_SIZE,
                                 256,
                                 0x13572468u,
                                 0x24681357u);

    bool regions_distinct =
        (uintptr_t)probe_ewram_storage != (uintptr_t)probe_iwram_storage &&
        ((uintptr_t)probe_ewram_storage + PROBE_EWRAM_SIZE <=
             (uintptr_t)probe_iwram_storage ||
         (uintptr_t)probe_iwram_storage + PROBE_IWRAM_SIZE <=
             (uintptr_t)probe_ewram_storage);

    bool pass = ewram_ok && iwram_ok && regions_distinct;

    char report[576];
    snprintf(report, sizeof(report),
             "ewram: base=0x%08lx alias=0x%08lx init=0x%08lx code=0x%08lx offset=0x%lx\n"
             "iwram: base=0x%08lx alias=0x%08lx init=0x%08lx code=0x%08lx offset=0x%lx\n"
             "regions_distinct=%s\n",
             (unsigned long)(uintptr_t)probe_ewram_storage,
             (unsigned long)(uintptr_t)probe_ewram_alias,
             (unsigned long)(uintptr_t)probe_ewram_ptr_init,
             (unsigned long)(uintptr_t)probe_ewram_code_ref(),
             (unsigned long)((uintptr_t)probe_ewram_alias -
                             (uintptr_t)probe_ewram_storage),
             (unsigned long)(uintptr_t)probe_iwram_storage,
             (unsigned long)(uintptr_t)probe_iwram_alias,
             (unsigned long)(uintptr_t)probe_iwram_ptr_init,
             (unsigned long)(uintptr_t)probe_iwram_code_ref(),
             (unsigned long)((uintptr_t)probe_iwram_alias -
                             (uintptr_t)probe_iwram_storage),
             regions_distinct ? "ok" : "BAD");

    char line[768];
    snprintf(line, sizeof(line),
             "FE8_VITA_ALIAS_PROBE: %s\n%s", pass ? "PASS" : "FAIL", report);
    write_result_file(line);

    draw_result_screen(pass);
    present_result();
    return pass ? 0 : 1;
}
