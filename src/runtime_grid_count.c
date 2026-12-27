/* "Waiting for players... 4/8": how many are ready while a room's race loads and its introduction plays.
 *
 * A player's game says it is ready to the host only (CRaceNetSynchronizePlayerReadyMessage, 0x1211280 makes one, +0x20 the
 * player's number), so only the host knows who is missing. The host passes it on, in every online room (private, public, Ranked), once a second while
 * somebody is still loading: the same message, sent as the start is (0xa90530, to everybody). The other games take it as they
 * are, older versions too: 0xf38a40 marks that player as ready in their own copy of the states, and only the host's game does
 * anything with them. A host with an older version tells nothing, and then nothing is shown (heard()).
 *
 * Shown in the game's own line on the grid ("Waiting for other players": CGuiBehaviorInfoMessage, +0x10 its text, 0x999d30 its
 * every frame, 0x2abe0a0 which line it is), with the count after it. The game has that line only for who skips the introduction
 * with the button: with its option that skips it by itself, or an introduction seen to its end, the grid had nothing (2026-12-26).
 * So after a second on the grid the line is asked for here: its small screen, "InfoMessage", opened as an introduction opens it
 * (0x9fcb30), and that text in it (0x99a300). The game closes it when the race starts.
 * That start is heard here too (0xf38b90, the host's message, which every player gets): the game marks a race as started in the
 * host's object only, and a guest had the line on its screen all the race (v0.9.13-test10). The race's clock says so as well.
 * BB_GRID_COUNT=0 leaves all this out.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "runtime.h"
#include "runtime_replay_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define READY_HEARD 0xf38a40
#define START_HEARD 0xf38b90
#define LINE_FRAME 0x999d30
#define LINE_OPEN 0x9fcb30
#define LINE_SHOW 0x99a300
#define LINE_CLOSE 0xf38eb0
#define WAITING 5                   /* the line */
#define D_LINE 0x2abe0a0            /* 0 none, 1 loading, 2 press to skip, 3 and 5 waiting for the others, 4 paused */
#define D_MEMORY 0x2af1fa8
#define D_MEMORY_KIND 0x2bee50c

typedef void ABI frame_fn(void *self, void *event);
typedef void ABI message_fn(void *message);
typedef void *ABI make_fn(void *memory);
typedef void ABI send_fn(void *message, int kind, int channel, int sure, int a, uint64_t b);
typedef void ABI text_fn(void *piece, const char *text);
typedef void ABI open_fn(int controller, void *const button[2], void *scene);
typedef void ABI show_fn(void *self, void *placeable, int line, int controller);
typedef void ABI close_fn(void);
static struct {
    frame_fn *line_frame;
    open_fn *line_open;
    show_fn *line_show;
    close_fn *line_close;
    message_fn *ready_heard, *start_heard, *release;
    make_fn *make_ready, *memories;
    send_fn *send;
    text_fn *set_text;
} game;
static int installed;
static int started;                                             /* the start was heard */
static uint64_t heard_at, told_at, waiting_at;      /* ms */
static int shown_ready, shown_total;                            /* 0: nothing to show */
static uint64_t line_at, grid_since, asked_at, left_at;         /* ms: the line's last frame; on the grid; the line asked for; the wait over */

static uint64_t now_ms(void) { return runtime_wait_clock() / 1000000ull; }

/* Where the game makes a message (0xf3a080): the first memory of that kind of the ones in use */
static void *message_memory(void) {
    char *manager = rr_ptr(D_MEMORY);
    if (!manager) return 0;
    if (!RR_AT(manager, 0x6c, uint8_t)) return RR_AT(manager, 0x18, void *);
    char *in_use = game.memories(manager), *list = in_use ? RR_AT(in_use, 0x10, char *) : 0;
    char **sets = list ? RR_AT(list, 0x20, char **) : 0;
    const int kinds[2] = {*rr_game(D_MEMORY_KIND) ? 0x3f : 0, 6};
    for (int k = 0; sets && k < 2; ++k)
        for (int i = RR_AT(in_use, 0x18, int32_t); i >= 0; --i) {
            char *of = sets[i] ? RR_AT(sets[i], 0x18, char *) : 0;
            void **memory = of && kinds[k] < RR_AT(of, 0xc, int32_t) ? RR_AT(of, 0x20, void **) : 0;
            if (memory && memory[kinds[k]]) return memory[kinds[k]];
        }
    return 0;
}

static void pass_on(const int32_t *states) {
    void *memory = message_memory();
    for (int i = 0; memory && i < 8; ++i) {
        if (states[i] != 2) continue;
        char *message = game.make_ready(memory);
        if (!message) return;
        RR_AT(message, 0x20, int32_t) = i;
        game.send(message, 5, 3, 1, 1, 0);
        game.release(message);
    }
}

static void ABI ready_heard(void *message) {
    __atomic_store_n(&heard_at, now_ms(), __ATOMIC_RELAXED);
    game.ready_heard(message);
}

/* The game takes its line away with it */
static void ABI start_heard(void *message) {
    __atomic_store_n(&started, 1, __ATOMIC_RELAXED);
    game.start_heard(message);
}

/* The line for a player on the grid while the others are not there; closed once the wait is over if the game has not (asked for as
 * the race started) */
static void own_line(int waiting, uint64_t now) {
    static void *const no_button[2];
    const int there = now - line_at < 200;
    if (waiting) {
        if (!grid_since) grid_since = now;
        if (there || now - grid_since < 1000 || now - asked_at < 1000) return;
        if (!asked_at) puts("Grid: the game's line, asked for"), fflush(stdout);
        asked_at = now;
        game.line_open(-1, no_button, 0);
        return;
    }
    if (grid_since) grid_since = 0, left_at = now;
    if (!asked_at || now - left_at < 1000) return;
    if (there) game.line_close();
    if (there || now - left_at > 5000) asked_at = 0;
}

/* The game's thread, every frame (runtime_grid_limit.c): the states of the race that has not started, 0 when there is none
 * (a guest's are there all the race); `here`: this player is on the grid, its introduction over */
void runtime_grid_count(const unsigned char *of, int host, int here) {
    int32_t states[8];
    int ready = 0, total = 0;
    const uint64_t now = now_ms();
    if (!here) __atomic_store_n(&started, 0, __ATOMIC_RELAXED);     /* another race, not on its grid yet */
    if (of && here && (__atomic_load_n(&started, __ATOMIC_RELAXED) || rr_race_clock() > 0)) of = 0;
    if (of) memcpy(states, of, sizeof states);
    for (int i = 0; of && i < 8; ++i) ready += states[i] == 2, total += states[i] == 1 || states[i] == 2;
    if (!installed) return;
    own_line(here && total > 1, now);
    /* a guest: the host tells it every second, until the race starts */
    if (total < 2 || (!host && now - __atomic_load_n(&heard_at, __ATOMIC_RELAXED) > 2500)) ready = total = 0;
    if (ready == total) waiting_at = 0;
    else if (!waiting_at) {
        waiting_at = now;
        printf("Grid: %d of %d players ready\n", ready, total);
        fflush(stdout);
    }
    if (host && ready && ready < total && now - told_at >= 1000) told_at = now, pass_on(states);
    shown_ready = ready, shown_total = total;
}

static void ABI line_frame(void *self, void *placeable) {
    static void *piece_was;
    static char base[160], ours[176];
    game.line_frame(self, placeable);
    line_at = now_ms();
    const int was = RR_AT(rr_game(D_LINE), 0, int32_t);
    if (grid_since && !__atomic_load_n(&started, __ATOMIC_RELAXED) && line_at - grid_since >= 1000 && was != WAITING && was != 4)
        game.line_show(self, placeable, WAITING, 0xff);
    void *piece = RR_AT(self, 0x10, void *);
    const char *text = piece ? RR_AT(piece, 0x30, const char *) : 0;
    if (!text || strlen(text) >= sizeof base) return;
    if (piece != piece_was || strcmp(text, ours)) piece_was = piece, ours[0] = 0, snprintf(base, sizeof base, "%s", text);
    const int line = RR_AT(rr_game(D_LINE), 0, int32_t);
    if (shown_total && base[0] && (line == 3 || line == WAITING)) {
        char now[sizeof ours];
        snprintf(now, sizeof now, "%s %d/%d", base, shown_ready, shown_total);
        if (!strcmp(now, ours)) return;
        if (!ours[0]) printf("Grid: the game's line says \"%s\"\n", now), fflush(stdout);
        memcpy(ours, now, sizeof ours);
        game.set_text(piece, ours);
    } else if (ours[0]) {
        ours[0] = 0;
        game.set_text(piece, base);
    }
}

/* USA address, there or 0x10 lower; `n` bytes of it at +`from` */
static int find(size_t usa, size_t from, const char *bytes, size_t n, void *to) {
    for (size_t shift = 0; shift <= 0x10; shift += 0x10) {
        unsigned char *at = rr_game(usa - shift);
        if (memcmp(at, "\x55\x48\x89\xe5", 4) || memcmp(at + from, bytes, n)) continue;
        memcpy(to, &at, sizeof at);
        return 1;
    }
    printf("Grid: 0x%zx is not the expected code: no count of the players ready\n", usa);
    return 0;
}

static int hook(size_t usa, const unsigned char *first, size_t n, void (*mine)(void), void *native) {
    for (size_t shift = 0; shift <= 0x10; shift += 0x10) {
        void *cont;
        if (memcmp(rr_game(usa - shift), first, n) || !rr_hook_bytes(usa - shift, first, mine, &cont)) continue;
        void *run = rr_original(first, cont);
        memcpy(native, &run, sizeof run);
        return run != NULL;
    }
    printf("Grid: 0x%zx is not the expected code: no count of the players ready\n", usa);
    return 0;
}

/* After runtime_replay_start (its helpers) */
int runtime_grid_count_start(size_t size) {
    static const unsigned char HEARD[8] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x8a};
    static const unsigned char START[7] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0xe8};
    static const unsigned char FRAME[17] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x83, 0xec, 0x18, 0x48, 0x8b, 0x1d};
    const char *want = getenv("BB_GRID_COUNT");
    if ((want && !strcmp(want, "0")) || size < 0x2bee50d) return 0;
    if (!find(0x1211280, 4, "\x53\x50\x48\x89\xfb\x48\x8d\x3d", 8, &game.make_ready) ||
        !find(0xa90530, 0x11, "\x4c\x89\x4d\xc8\x4c\x89\x45\xd0", 8, &game.send) || !find(0x149d0a0, 4, "\x41\x57", 2, &game.memories) ||
        !find(0x149d260, 0, "\x55", 1, &game.release) || !find(0x268ef0, 0, "\x55", 1, &game.set_text) ||
        !find(LINE_OPEN, 4, "\x41\x57\x41\x56\x41\x55\x41\x54\x53\x48\x83\xec\x48\x4c\x8b\x2d", 16, &game.line_open) ||
        !find(LINE_SHOW, 4, "\x41\x57\x41\x56\x41\x55\x41\x54\x53\x48\x81\xec\x98\0\0\0", 16, &game.line_show) ||
        !find(LINE_CLOSE, 4, "\x41\x56\x53\x48\x8b\x05", 6, &game.line_close) ||
        !hook(READY_HEARD, HEARD, sizeof HEARD, (void (*)(void))ready_heard, &game.ready_heard) ||
        !hook(START_HEARD, START, sizeof START, (void (*)(void))start_heard, &game.start_heard) ||
        !hook(LINE_FRAME, FRAME, 16, (void (*)(void))line_frame, &game.line_frame)) return 0;
    installed = 1;
    puts("Grid: the players ready are counted");
    return 1;
}
