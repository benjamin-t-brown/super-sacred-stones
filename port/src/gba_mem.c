// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — the GBA memory map, at its hardware addresses.
//
// Every region is a host mapping at the address it has on the GBA, and the
// game image is loaded below 4 GiB too (see docs/PORT.md). The gPort* region
// symbols are absolute symbols at those addresses
// (port/data/hardware_symbols.txt).
#include "port.h"

// The cartridge window must hold expanded 32 MiB ROM hacks (0x08000000-0x09FFFFFF)
// on both fixed-address desktop builds and translated Vita builds.
_Static_assert(sizeof(gPortRom) == 32u * 1024u * 1024u, "gPortRom must be 32 MiB");

#ifdef FE8_VITA
/* Vita uses ordinary virtual memory: each GBA region has aligned backing
 * storage in its own ELF section (gen/abs_symbols.S) and the game symbols are
 * linker-relative aliases into it. */
#elif defined(_WIN32)
#include <windows.h>
#else
#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#endif

#ifndef FE8_VITA
typedef struct Region {
    const char* name;
    uintptr_t address;
    size_t size;
} Region;

// Sizes are rounded up to the host page size. IWRAM gets room past its end:
// the BIOS words at its top are read as 32-bit values next to the edge.
static const Region sRegions[] = {
    { "EWRAM", 0x02000000, 256 * 0x400 },
    { "IWRAM", 0x03000000, 64 * 0x400 },
    { "I/O", 0x04000000, 0x400 },
    { "palette", 0x05000000, 0x400 },
    { "VRAM", 0x06000000, 96 * 0x400 },
    { "OAM", 0x07000000, 0x400 },
    { "ROM", 0x08000000, 32 * 0x400 * 0x400 },
    { "SRAM", 0x0E000000, 64 * 0x400 },
};
#endif

void* gPortSoundInfoPtr;
unsigned short gPortIntrCheck;
void* gPortIntrVector;

#ifdef FE8_VITA
bool Port_MapGbaMemory(void)
{
    Port_Log("GBA regions: EWRAM=%p IWRAM=%p IO=%p PAL=%p VRAM=%p OAM=%p ROM=%p SRAM=%p",
        (void*)gPortEwram, (void*)gPortIwram, (void*)gPortIo, (void*)gPortPalram,
        (void*)gPortVram, (void*)gPortOam, (void*)gPortRom, (void*)gPortSram);
    return true;
}

// The ROM region is ordinary writable Vita memory; there is no hardware
// protection to apply.
void Port_ProtectRom(bool readOnly)
{
    (void)readOnly;
}

void* Port_GbaTranslate(uint32_t addr)
{
    if (addr >= 0x02000000 && addr < 0x02000000 + sizeof(gPortEwram))
        return gPortEwram + (addr - 0x02000000);
    if (addr >= 0x03000000 && addr < 0x03000000 + sizeof(gPortIwram))
        return gPortIwram + (addr - 0x03000000);
    if (addr >= 0x04000000 && addr < 0x04000000 + sizeof(gPortIo))
        return gPortIo + (addr - 0x04000000);
    if (addr >= 0x05000000 && addr < 0x05000000 + sizeof(gPortPalram))
        return gPortPalram + (addr - 0x05000000);
    if (addr >= 0x06000000 && addr < 0x06000000 + sizeof(gPortVram))
        return gPortVram + (addr - 0x06000000);
    if (addr >= 0x07000000 && addr < 0x07000000 + sizeof(gPortOam))
        return gPortOam + (addr - 0x07000000);
    if (addr >= 0x08000000 && addr < 0x08000000 + sizeof(gPortRom))
        return gPortRom + (addr - 0x08000000);
    if (addr >= 0x0E000000 && addr < 0x0E000000 + sizeof(gPortSram))
        return gPortSram + (addr - 0x0E000000);
    return (void*)(uintptr_t)addr;
}

void* Port_GbaToNative(unsigned int addr)
{
    return Port_GbaTranslate(addr);
}

unsigned int Port_NativeToGba(const void* ptr)
{
    uintptr_t p = (uintptr_t)ptr;
    uintptr_t base;
    base = (uintptr_t)gPortEwram;
    if (p >= base && p < base + sizeof(gPortEwram)) return (unsigned int)(0x02000000u + (p - base));
    base = (uintptr_t)gPortIwram;
    if (p >= base && p < base + sizeof(gPortIwram)) return (unsigned int)(0x03000000u + (p - base));
    base = (uintptr_t)gPortIo;
    if (p >= base && p < base + sizeof(gPortIo)) return (unsigned int)(0x04000000u + (p - base));
    base = (uintptr_t)gPortPalram;
    if (p >= base && p < base + sizeof(gPortPalram)) return (unsigned int)(0x05000000u + (p - base));
    base = (uintptr_t)gPortVram;
    if (p >= base && p < base + sizeof(gPortVram)) return (unsigned int)(0x06000000u + (p - base));
    base = (uintptr_t)gPortOam;
    if (p >= base && p < base + sizeof(gPortOam)) return (unsigned int)(0x07000000u + (p - base));
    base = (uintptr_t)gPortRom;
    if (p >= base && p < base + sizeof(gPortRom)) return (unsigned int)(0x08000000u + (p - base));
    base = (uintptr_t)gPortSram;
    if (p >= base && p < base + sizeof(gPortSram)) return (unsigned int)(0x0E000000u + (p - base));
    return (unsigned int)p;
}
#elif defined(_WIN32)
static size_t PageRound(size_t size)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const size_t page = si.dwPageSize;
    return (size + page - 1) / page * page;
}

bool Port_MapGbaMemory(void)
{
    static bool sMapped;

    if (sMapped)
        return true;
    for (size_t i = 0; i < sizeof(sRegions) / sizeof(sRegions[0]); i++) {
        const Region* r = &sRegions[i];
        void* want = (void*)r->address;
        void* got = VirtualAlloc(want, PageRound(r->size), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (got != want) {
            if (got == NULL) {
                Port_Log("cannot map the GBA %s at %p (Windows error %lu)", r->name, want,
                    (unsigned long)GetLastError());
            } else {
                Port_Log("cannot map the GBA %s at %p (address taken)", r->name, want);
                VirtualFree(got, 0, MEM_RELEASE);
            }
            while (i > 0) {
                i--;
                VirtualFree((void*)sRegions[i].address, 0, MEM_RELEASE);
            }
            return false;
        }
    }
    sMapped = true;
    return true;
}

// The ROM region is read-only once the player's ROM is in it.
void Port_ProtectRom(bool readOnly)
{
    DWORD oldProtect;
    if (!VirtualProtect(gPortRom, sizeof(gPortRom), readOnly ? PAGE_READONLY : PAGE_READWRITE, &oldProtect))
        Port_Log("cannot change GBA ROM protection (Windows error %lu)", (unsigned long)GetLastError());
}
#else
static size_t PageRound(size_t size)
{
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    return (size + page - 1) / page * page;
}

bool Port_MapGbaMemory(void)
{
    static bool sMapped;

    if (sMapped)
        return true;
    for (size_t i = 0; i < sizeof(sRegions) / sizeof(sRegions[0]); i++) {
        const Region* r = &sRegions[i];
        void* want = (void*)r->address;
        void* got = mmap(want, PageRound(r->size), PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (got != want) {
            Port_Log("cannot map the GBA %s at %p (%s)", r->name, want,
                got == MAP_FAILED ? strerror(errno) : "address taken");
            if (got != MAP_FAILED)
                munmap(got, PageRound(r->size));
            return false;
        }
    }
    sMapped = true;
    return true;
}

// The ROM region is read-only once the player's ROM is in it.
void Port_ProtectRom(bool readOnly)
{
    mprotect(gPortRom, sizeof(gPortRom), readOnly ? PROT_READ : PROT_READ | PROT_WRITE);
}
#endif

void Port_MemReset(void)
{
    memset(gPortEwram, 0, sizeof(gPortEwram));
    memset(gPortIwram, 0, sizeof(gPortIwram));
    memset(gPortIo, 0, sizeof(gPortIo));
    memset(gPortPalram, 0, sizeof(gPortPalram));
    memset(gPortVram, 0, sizeof(gPortVram));
    memset(gPortOam, 0, sizeof(gPortOam));
    gPortSoundInfoPtr = NULL;
    gPortIntrCheck = 0;
    gPortIntrVector = NULL;
    // Unpressed keys read as 1 (active-low KEYINPUT).
    Port_IoWrite16(0x130, 0x03FF);
}
