/* Tacho: Customisation Loadouts (calum, built in: scripts/tacho_cnk.py) writes its slots when the game next saves: a
 * game closed before that lost them. Here ctr_loadouts.bin is written as soon as they change.
 * Both 1.21 editions (the European one: its patch ported by tools/port_patch_eu.py, the same places). The mod's code is moved to free memory; its state: 0x2beec00 the slots
 * (12816 bytes, the file as it is), 0x2beec08 flags (1 read from the save, 2 changed).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "runtime_replay_internal.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/uio.h>
#include <unistd.h>
#endif

enum { STATE = 0x2beec00, CODE = 0x232c191, FILE_SIZE = 0x3210 };

static int safe_read(const void *at, void *out, size_t size) {
#ifdef _WIN32
    SIZE_T got = 0;
    return at && ReadProcessMemory(GetCurrentProcess(), at, out, size, &got) && got == size;
#else
    struct iovec local = {out, size}, remote = {(void *)at, size};
    return at && process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)size;
#endif
}

/* the mod's code is in this launch (it can be turned off in Options > Game) */
static int present(void) {
    static const unsigned char code[7] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x41, 0x54};
    return !memcmp(rr_game(CODE), code, sizeof code);
}

/* every 200 ms, from runtime_tacho_options.c's thread */
void runtime_loadouts_keep(void) {
    static unsigned char last[FILE_SIZE];
    static int written;
    unsigned char now[FILE_SIZE];
    if (!present()) return;
    const uint32_t flags = *(volatile uint32_t *)rr_game(STATE + 8);
    if ((flags & 3) != 3) return;      /* nothing new, or the saved slots were not read yet */
    if (!safe_read(*(void **)rr_game(STATE), now, sizeof now)) return;
    const uint32_t head[2] = {1, 50};
    memcpy(now, "CTRLOAD1", 8);
    memcpy(now + 8, head, sizeof head);
    if (written && !memcmp(now, last, sizeof now)) return;
    char path[900], temp[920];
    if (!runtime_savedata_file("savedata0", "ctr_loadouts.bin", path, sizeof path)) return;
    snprintf(temp, sizeof temp, "%s.tmp", path);
    FILE *f = fopen(temp, "wb");
    if (!f) return;
    const int whole = fwrite(now, 1, sizeof now, f) == sizeof now;
    if (fclose(f) || !whole) { remove(temp); return; }
#ifdef _WIN32
    if (!MoveFileExA(temp, path, MOVEFILE_REPLACE_EXISTING)) { remove(temp); return; }
#else
    if (rename(temp, path)) { remove(temp); return; }
#endif
    memcpy(last, now, sizeof now);
    written = 1;
    printf("Loadouts: saved\n");
    fflush(stdout);
}

void runtime_loadouts_install(int eu) { (void)eu; }
