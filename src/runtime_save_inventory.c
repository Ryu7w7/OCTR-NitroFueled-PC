/* A player who keeps their save's Pit Stop items (BB_ONLINE_INVENTORY=save, the launcher's Online tab) also gets the
 * Grand Prix items they win: the server sends those, and the game adds them to its save's items instead of putting
 * the server's list in their place.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

static int save_inventory_merged;

int runtime_save_inventory_merge(void) { return save_inventory_merged; }

static int writable(void *address, size_t length) {
#ifdef _WIN32
    DWORD old;
    return VirtualProtect(address, length, PAGE_EXECUTE_READWRITE, &old) != 0;
#else
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    void *start = (void *)((uintptr_t)address & ~(uintptr_t)(page - 1));
    return !mprotect(start, (unsigned char *)address + length - (unsigned char *)start, PROT_READ | PROT_WRITE | PROT_EXEC);
#endif
}

/* 0xf9e97c (EU 0xf9e96c), in the handler of a new server inventory: the game empties its save's item list
 * (+0xdb8 of the game object, the u16 ids the "owned" test 0xfa4610 also reads) and puts every server item in it,
 * after telling the menus which ones are new (0x99d710, against a copy of the old list). Merged instead:
 *   - the list is not emptied (the 7-byte store at +0x10 becomes no-ops);
 *   - an item the old list has is not added again: the scan's "found" branch (+0x68) goes to a new tail in the
 *     alignment padding (+0x79): next server item, or the end of the loop (0xf9ea2e). */
int runtime_save_inventory_start(unsigned char *image, size_t size) {
    const char *mode = getenv("BB_ONLINE_INVENTORY");
    if (!mode || strcmp(mode, "save")) return 0;
    static const unsigned char code[] = {
        0x48,0x89,0xda,0x48,0x8b,0x82,0xb8,0x0d,0x00,0x00,0x83,0x78,0x0c,0x00,0x74,0x07,
        0xc7,0x40,0x0c,0x00,0x00,0x00,0x00,                         /* +0x10 mov dword [rax+0xc],0 */
        0x49,0x63,0x44,0x24,0x0c,0x48,0x8b,0x7d,0xc8,0x48,0x85,0xc0,0x0f,0x84,0x89,0x00,0x00,0x00,
        0x4d,0x8b,0x64,0x24,0x20,0x4d,0x8d,0x2c,0xc4,0x66,0x90,0x49,0x8b,0x04,0x24,0x48,0x8b,0x40,0x10,
        0x44,0x0f,0xb7,0x70,0x0c,0x48,0x63,0x47,0x0c,0x41,0x81,0xe6,0xff,0x3f,0x00,0x00,0x48,0x85,0xc0,
        0x0f,0x84,0x9d,0x01,0x00,0x00,0x48,0x8b,0x4f,0x20,0x48,0x01,0xc0,0x0f,0x1f,0x84,0x00,0x00,0x00,
        0x00,0x00,0x66,0x44,0x39,0x31,
        0x74,0x1a,                                                  /* +0x68 je 0xf9ea00 (found: add it again) */
        0x48,0x83,0xc1,0x02,0x48,0x83,0xc0,0xfe,0x75,0xf0,0xe9,0x79,0x01,0x00,0x00,
        0x66,0x66,0x2e,0x0f,0x1f,0x84,0x00,0x00,0x00,0x00,0x00};    /* +0x79 padding before 0xf9ea00 */
    _Static_assert(sizeof code == 0x84, "the patched block");
    static const size_t places[] = {0xf9e97c, 0xf9e96c};   /* USA (CUSA13795) 1.21, EU (CUSA14876) 1.21 */
    unsigned char *at = NULL;
    for (size_t i = 0; i < sizeof places / sizeof *places && !at; ++i)
        if (size >= places[i] + sizeof code && !memcmp(image + places[i], code, sizeof code)) at = image + places[i];
    if (!at || !writable(at, sizeof code)) {
        puts("Save inventory: unexpected code at 0xf9e97c (USA) and 0xf9e96c (EU); the save's items only, no Grand Prix items");
        return 1;
    }
    static const unsigned char tail[] = {
        0x49,0x83,0xc4,0x08,   /* add r12,8          next server item */
        0x4d,0x39,0xec,        /* cmp r12,r13 */
        0x75,0xb2,             /* jne +0x34 (0xf9e9b0, the loop) */
        0xeb,0x2e};            /* jmp 0xf9ea2e (after the loop) */
    _Static_assert(sizeof tail == 0x0b, "the padding's size");
    memset(at + 0x10, 0x90, 7);
    at[0x69] = 0x0f;           /* je +0x79 */
    memcpy(at + 0x79, tail, sizeof tail);
    save_inventory_merged = 1;
    printf("Save inventory: installed at image+%#lx (the server's Grand Prix items are added to the save's items)\n",
           (unsigned long)(at - image));
    return 0;
}
