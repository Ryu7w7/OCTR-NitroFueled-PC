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

/* The Grand Prix items of the season this player has not won on the server (BB_GP_LOCKED, from run.py: the server's
 * /ryunet/theme "gp_items" less "gp_won"): the save's item list, which is what the game reads (0xfa4610), goes on
 * without them. The ones the server gives come with the merge below. */
static uint16_t gp_locked[64];
static int gp_locked_count, gp_checked;
static void **save_owner;                       /* the game object whose +0xdb8 is the save's item list */

/* The ids left: the locked ones out (the game compares the low 14 bits); how many are left. */
int runtime_save_items_drop(uint16_t *ids, int count, const uint16_t *locked, int locked_count) {
    int kept = 0;
    for (int i = 0; i < count; ++i) {
        int out = 0;
        for (int k = 0; k < locked_count && !out; ++k) out = (ids[i] & 0x3fff) == (locked[k] & 0x3fff);
        if (!out) ids[kept++] = ids[i];
    }
    return kept;
}

/* Every frame (runtime_replay_tick): the first time the save's list has items, the locked ones go. */
void runtime_save_inventory_tick(void) {
    if (!gp_locked_count || !save_owner) return;
    unsigned char *game = (unsigned char *)*save_owner;
    unsigned char *list = game ? *(unsigned char **)(game + 0xdb8) : NULL;
    if (!list) return;
    int count;
    memcpy(&count, list + 0xc, sizeof count);
    if (count <= 0) { gp_checked = 0; return; }   /* (another save loaded: looked at again) */
    if (gp_checked) return;
    gp_checked = 1;
    uint16_t *ids = *(uint16_t **)(list + 0x20);
    if (!ids || count > 4096) return;
    const int kept = runtime_save_items_drop(ids, count, gp_locked, gp_locked_count);
    if (kept == count) return;
    memcpy(list + 0xc, &kept, sizeof kept);
    printf("Save inventory: %d Grand Prix items of this save not won on the server taken out\n", count - kept);
    fflush(stdout);
}

/* BB_GP_LOCKED and the game object the ownership test reads: "mov rcx,[rip+d]; mov rdx,[rcx+0xdb8]; movsxd rcx,[rdx+0xc]"
 * (0xfa4691 USA, 0x10 lower in the European game). */
static void gp_lock_start(unsigned char *image, size_t size) {
    const char *list = getenv("BB_GP_LOCKED");
    for (const char *p = list; p && *p && gp_locked_count < (int)(sizeof gp_locked / sizeof *gp_locked);) {
        char *end;
        const unsigned long id = strtoul(p, &end, 10);
        if (end == p) break;
        if (id > 0 && id < 0x4000) gp_locked[gp_locked_count++] = (uint16_t)id;
        p = *end == ',' ? end + 1 : end;
    }
    if (!gp_locked_count) return;
    static const unsigned char tail[] = {0x48,0x8b,0x91,0xb8,0x0d,0x00,0x00,0x48,0x63,0x4a,0x0c};
    static const size_t places[] = {0xfa4691, 0xfa4681};
    for (size_t i = 0; i < sizeof places / sizeof *places && !save_owner; ++i) {
        const unsigned char *at = image + places[i];
        if (places[i] + 7 + sizeof tail > size || at[0] != 0x48 || at[1] != 0x8b || at[2] != 0x0d ||
            memcmp(at + 7, tail, sizeof tail)) continue;
        int32_t disp;
        memcpy(&disp, at + 3, sizeof disp);
        const size_t global = places[i] + 7 + (size_t)(int64_t)disp;
        if (global + 8 <= size) save_owner = (void **)(image + global);
    }
    if (!save_owner) {
        gp_locked_count = 0;
        puts("Save inventory: the ownership test is not where expected; the save's Grand Prix items are not checked");
        return;
    }
    printf("Save inventory: %d Grand Prix items not won on the server will be taken out of the save\n", gp_locked_count);
}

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
    gp_lock_start(image, size);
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
