/* Private rooms: the start of a race does not wait for ever for somebody who does not finish loading.
 *
 * The host's game gives the start. CWorldRaceNetSynchronizerComponent keeps a state for each player (+0x28, eight of them:
 * 0 nobody, 1 loading, 2 ready), and sends the start once none is loading. A player who left is taken out of the wait by the
 * game (0xf3a7e0, every frame); one still in the room whose game never gets there (closed while loading, a lost message)
 * stayed in it, and the others sat on the grid until the host left (2026-12-26: 124 and 188 s).
 * So, on the host only: with its own track loaded, 45 s more (Crossworld 60 s: it loads more), and whoever is still loading
 * is counted as nobody, as if they had left; the game sends the start itself. Their names go to the log.
 * Public and Ranked rooms have their own way (runtime_public_itemless.c, 35 s).
 *
 * The same code in the USA and European 1.21 games, there or 0x10 lower; the data at the same addresses.
 * BB_GRID_LIMIT=0 leaves this out, BB_GRID_LIMIT=<seconds> is another limit.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "runtime.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UPDATE 0xf3a80b                     /* the component's update, where it reads the states */
#define COMPONENT_OF 0x3dbf90
#define D_SESSION 0x2acc7b0                 /* the network game, 0 offline */
#define D_SESSION_INFO 0x2a30500            /* -> +0x28 -> +0xc: 1 on the host */
#define D_TABLE 0x2a92880                   /* the online level's object: a handle in a table */
#define D_HANDLE 0x2a92888
#define D_NO_HANDLE 0x2a922d0
#define D_HAS_TABLE 0x2a92868
#define D_SYNCHRONIZER 0x2ae3328            /* the component's type */
#define D_PLAYERS 0x2ad1160
#define STATES 0x28
#define STARTED 0x48
#define ON_THE_GRID 0x68                    /* this PC's players are ready: the track loaded, the introduction over */
#define SECONDS 45
#define SECONDS_CROSSWORLD 60

typedef void *(ABI *component_fn)(void *object, void *type, int);
static component_fn component_of;
static unsigned char *game;
static int limit_asked;                     /* BB_GRID_LIMIT, 0: the usual ones */
static uint64_t waiting_since;
static int told_names;

static void *pointer(const void *p, size_t at) {
    void *v = 0;
    if (p) memcpy(&v, (const unsigned char *)p + at, sizeof v);
    return v;
}

static unsigned char *synchronizer(void) {
    if (!game[D_HAS_TABLE]) return 0;
    const unsigned char *table = pointer(game, D_TABLE), *keys = pointer(table, 0x28);
    uint16_t handle, none;
    memcpy(&handle, game + D_HANDLE, 2);
    memcpy(&none, game + D_NO_HANDLE, 2);
    if (!keys || handle == none || !(handle & 0x8000)) return 0;
    const unsigned at = handle & 0x7fff;
    uint32_t count;
    memcpy(&count, keys + 0xc, 4);
    const uint16_t *key = pointer(keys, 0x20);
    void **objects = pointer(table, 0x20);
    if (at >= count || !key || !objects || key[at] != handle || !objects[at]) return 0;
    return component_of(objects[at], pointer(game, D_SYNCHRONIZER), 0);
}

/* The name of the player with that index in the room, "?" if the list has none */
static const char *name_of(int index) {
    const unsigned char *list = pointer(pointer(game, D_PLAYERS), 0x10);
    void **players = pointer(list, 0x20);
    int32_t count = 0;
    if (list) memcpy(&count, list + 0xc, 4);
    for (int i = 0; players && i < count && i < 16; ++i) {
        int32_t is = -1;
        if (players[i]) memcpy(&is, (unsigned char *)players[i] + 0xc8, 4);
        const char *name = is == index ? pointer(players[i], 0x68) : 0;
        if (name && *name) return name;
    }
    return "?";
}

static void list_loading(const unsigned char *states, char *out, size_t size) {
    size_t used = 0;
    out[0] = 0;
    for (int i = 0; i < 8; ++i) {
        int32_t state;
        memcpy(&state, states + 4 * i, 4);
        if (state != 1 || used >= size) continue;
        const int n = snprintf(out + used, size - used, "%s%.23s", used ? ", " : "", name_of(i));
        if (n > 0) used += (size_t)n;
    }
}

/* The game's thread, every frame */
void runtime_grid_limit_tick(void) {
    unsigned char *wait = component_of && pointer(game, D_SESSION) ? synchronizer() : 0;
    const unsigned char *info = wait ? pointer(pointer(game, D_SESSION_INFO), 0x28) : 0;
    const int host = info && info[0xc];
    runtime_grid_count(wait && !wait[STARTED] ? wait + STATES : 0, host, wait && wait[ON_THE_GRID]);
    if (!host || !runtime_online_mode_in_private()) wait = 0;
    char names[8 * 26];
    if (wait && wait[ON_THE_GRID] && !wait[STARTED]) list_loading(wait + STATES, names, sizeof names);
    else names[0] = 0;
    if (!names[0]) {
        waiting_since = 0;
        return;
    }
    const uint64_t now = runtime_wait_clock() / 1000000ull;
    if (!waiting_since) waiting_since = now ? now : 1, told_names = 0;
    const unsigned seconds = limit_asked ? (unsigned)limit_asked : runtime_crossworld_mode_enabled() ? SECONDS_CROSSWORLD : SECONDS;
    const uint64_t waited = now - waiting_since;
    if (waited >= 10000 && !told_names) {
        told_names = 1;
        printf("Private grid: waiting for %s to load (at most %u s)\n", names, seconds);
    }
    if (waited < seconds * 1000ull) return;
    printf("Private grid: %u s waiting, the race starts without %s\n", seconds, names);
    fflush(stdout);
    for (int i = 0; i < 8; ++i) {
        int32_t state;
        memcpy(&state, wait + STATES + 4 * i, 4);
        if (state == 1) memset(wait + STATES + 4 * i, 0, 4);
    }
    waiting_since = 0;
}

int runtime_grid_limit_start(unsigned char *image, size_t size) {
    /* cmp byte [rbx+0x48], 0; jne; cmp dword [rbx+0x28], 1; je; cmp dword [rbx+0x2c], 1; je */
    static const unsigned char READS[24] = {0x80, 0x7b, 0x48, 0x00, 0x75, 0x58, 0x83, 0x7b, 0x28, 0x01, 0x0f, 0x84,
                                            0x3f, 0x01, 0x00, 0x00, 0x83, 0x7b, 0x2c, 0x01, 0x0f, 0x84, 0x7e, 0x01};
    const char *want = getenv("BB_GRID_LIMIT");
    if (want && !strcmp(want, "0")) return 0;
    const int seconds = want ? atoi(want) : 0;
    limit_asked = seconds >= 5 && seconds <= 600 ? seconds : 0;
    if (size < 0x2ae3330 || (memcmp(image + UPDATE, READS, sizeof READS) && memcmp(image + UPDATE - 0x10, READS, sizeof READS))) {
        printf("Private grid: 0x%x is not the expected code: the start waits as in the game\n", UPDATE);
        return 0;
    }
    game = image;
    unsigned char *code = image + COMPONENT_OF;
    memcpy(&component_of, &code, sizeof component_of);
    puts("Private grid: ready");
    return 1;
}
