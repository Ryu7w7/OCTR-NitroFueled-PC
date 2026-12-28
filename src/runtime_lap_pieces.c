/* Pieces of a track that are there on some laps only: a fountain that is frozen on the first lap, runs on the second and has
 * its coloured lights from the third on (Tacho, for the track "Baku").
 *
 * The level has them all at once. Each is a model with an animation (igAnimatedTransformSource) whose period, the seconds at
 * +0x40, says which it is: 911.1 for the player's first lap and the time before the race, 911.2 for the second one, 911.3
 * from the third on. The matrix of the ones that are not there is made small; with a new lap one goes and the other comes.
 *
 * The game asks for the matrices (getMatrix: the animation, the matrix, the time) from several threads. Its calls are at the
 * same place in the USA and European 1.21 games; the function is 0x10 lower in the European one.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "runtime.h"
#include "runtime_replay_internal.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define GET_MATRIX 0x13edf30
#define PERIOD 911.0f
#define SECONDS 0.9f                        /* one goes, the other comes */
#define SMALLEST 0.001f

typedef void (ABI *matrix_fn)(void *animation, float *matrix, uint32_t time);
static matrix_fn game_matrix;
static _Atomic float there[4] = {0, 1, 0, 0};       /* the pieces of each lap: 0 gone, 1 whole */
static int installed;

static void ABI piece_matrix(void *animation, float *matrix, uint32_t time) {
    game_matrix(animation, matrix, time);
    const float period = RR_AT(animation, 0x40, float);
    if (!(period > PERIOD && period < PERIOD + 1.0f)) return;
    const int lap = (int)((period - PERIOD) * 10.0f + 0.5f);
    if (lap < 1 || lap > 3) return;
    float size = atomic_load_explicit(&there[lap], memory_order_relaxed);
    if (size < SMALLEST) size = SMALLEST;
    for (int row = 0; row < 3; row++)
        for (int k = 0; k < 3; k++) matrix[row * 4 + k] *= size;
}

/* The game's thread, every frame */
void runtime_lap_pieces_tick(void) {
    static uint32_t world;
    static uint64_t last;
    if (!installed) return;
    void *kart = rr_kart_of(0, 0), *racer = kart ? rr_racer_of(kart) : 0;
    const int on = racer ? RR_AT(racer, 0x4c, int32_t) : 0, lap = on >= 3 ? 3 : on == 2 ? 2 : 1;
    const uint64_t now = runtime_wait_clock() / 1000000ull;     /* ms */
    float step = (float)(now - last) / 1000.0f / SECONDS;
    if (world != rr_world_id() || step > 1.0f) step = 1.0f;     /* another level: as it is at once */
    world = rr_world_id();
    last = now;
    for (int i = 1; i <= 3; i++) {
        const float size = atomic_load_explicit(&there[i], memory_order_relaxed) + (i == lap ? step : -step);
        atomic_store_explicit(&there[i], size < 0.0f ? 0.0f : size > 1.0f ? 1.0f : size, memory_order_relaxed);
    }
}

void runtime_lap_pieces_install(void) {
    static const unsigned char first[17] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x58};
    static const size_t calls[] = {0x345210, 0x3498de, 0x349b0e, 0x34cc9d, 0x34d7d9};
    const int all = (int)(sizeof calls / sizeof *calls);
    unsigned char *function = 0;
    for (size_t shift = 0; !function && shift <= 0x10; shift += 0x10)
        if (!memcmp(rr_game(GET_MATRIX - shift), first, sizeof first)) function = rr_game(GET_MATRIX - shift);
    int done = 0;
    if (function) {
        memcpy(&game_matrix, &function, sizeof function);
        for (int i = 0; i < all; i++) done += rr_redirect_call(rr_game(calls[i]), function, (void (*)(void))piece_matrix);
    }
    installed = done > 0;
    if (done == all) puts("Tracks: the pieces of a lap are ready");
    else printf("Tracks: the pieces of a lap: %d of %d calls found\n", done, all);
}
