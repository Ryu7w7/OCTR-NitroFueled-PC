/* Tacho: options of the Game menu that the game's own save has no field for (the Pack's 11, 12 and 13 use the last
 * free ones of COctaneGlobalOptionsData). The menu's load / save hooks (Pack RaceLeaders_hud.xml, tools/
 * build_opcion14.py) keep each one in a byte of the .bss tail (TACHO_OPTIONS, image 0x2beeff8 + n, after the radio mod's state); this file keeps
 * them between games (tacho_options.txt beside the saves) and applies them:
 *   +1..+3 (options 15-18) Crash Nitro Kart Restored (calum): track order, race music, Velo laugh, + CNK menu music, read by the launcher at the next start (scripts/tacho_cnk.py).
 *   +4 the Sound page's "Menu music" (0 Remake, 1 CTR original, 2 Nitro Kart; runtime_menu_music.c).
 *   +0 (option 14) "Far camera": every race starts with the distant camera (the switch button still works): the
 *      camera's preset test `cmp dword [r15 + 0x250], 0` at 0xc8910a compares with 1 instead (byte 0xc89111; the idea
 *      of Rockmizx's "Far Camera Default" mod).
 * A thread looks at the bytes every 200 ms. Both 1.21 editions: the bytes and the camera's test are at the same addresses
 * (the European game's load / save hooks come from patches_eu/RaceLeaders_hud.xml).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "runtime_replay_internal.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#endif

enum { TACHO_OPTIONS = 0x2beeff8, FAR_CAMERA_SITE = 0xc89111 };
#define OPTIONS 8
static const char *const names[OPTIONS] = {"far_camera", "cnk_track_order", "cnk_race_sounds", "cnk_velo_laugh", "menu_music", "online_menu_classic", "loadouts", 0};  /* 5: Graphics page row (gpu/shim/bbport_graphics_tab.cpp), read by scripts/online_mode.py */

static void options_path(char *out, size_t size) {
    snprintf(out, size, "%s/tacho_options.txt", runtime_file_progress_dir());
}

static void load(unsigned char *bytes) {
    char path[800], line[96];
    options_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char key[64];
        int value;
        if (sscanf(line, "%63[^=]=%d", key, &value) != 2) continue;
        for (int i = 0; i < OPTIONS; i++)
            if (names[i] && !strcmp(key, names[i])) bytes[i] = i == 4 ? (unsigned char)(value >= 0 && value <= 2 ? value : 0) : value ? 1 : 0;
    }
    fclose(f);
}

static void save(const unsigned char *bytes) {
    char path[800];
    options_path(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (int i = 0; i < OPTIONS; i++)
        if (names[i]) fprintf(f, "%s=%d\n", names[i], i == 4 ? bytes[i] : bytes[i] ? 1 : 0);
    fclose(f);
}

static void write_byte(unsigned char *at, unsigned char value) {
    if (*at == value) return;
#ifdef _WIN32
    DWORD old;
    if (!VirtualProtect(at, 1, PAGE_EXECUTE_READWRITE, &old)) return;
    *at = value;
    VirtualProtect(at, 1, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 1);
#else
    *at = value;
#endif
}

static void apply(const unsigned char *bytes) {
    unsigned char *camera = rr_game(FAR_CAMERA_SITE);
    if (camera[-7] == 0x41 && camera[-6] == 0x83 && camera[-5] == 0xbf) write_byte(camera, bytes[0] ? 1 : 0);
}

static void *watch(void *unused) {
    (void)unused;
    unsigned char *live = rr_game(TACHO_OPTIONS);
    unsigned char seen[OPTIONS] = {0, 1, 1, 1, 0, 1, 1};   /* CNK's parts, the game's own online menus and the loadouts, until the player changes one */
    load(seen);
    memcpy(live, seen, OPTIONS);
    apply(seen);
    printf("Tacho options: far camera %d\n", seen[0]);
    fflush(stdout);
    for (;;) {
        usleep(200000);
        runtime_loadouts_keep();
        if (!memcmp(live, seen, OPTIONS)) continue;
        memcpy(seen, live, OPTIONS);
        for (int i = 0; i < OPTIONS; i++) seen[i] = i == 4 ? (seen[i] <= 2 ? seen[i] : 0) : seen[i] ? 1 : 0;
        apply(seen);
        save(seen);
        printf("Tacho options: far camera %d (saved)\n", seen[0]);
        fflush(stdout);
    }
    return NULL;
}

void runtime_tacho_options_start(int eu) {
    (void)eu;
    pthread_t thread;
    if (!pthread_create(&thread, NULL, watch, NULL)) pthread_detach(thread);
}
