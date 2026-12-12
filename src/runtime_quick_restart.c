/* Tacho: a Time Trial starts again with one button (the touchpad's click: Select / Back, Tab on the keyboard), without the
 * pause menu. It is the game's own restart: restartLevel_VSC (USA 1.21 0x1046880, EU 1.21 0x1046870, no arguments).
 * Only while the race runs (after the green light, before the finish), so a finished run's record is always kept.
 * Elsewhere the function is not there and nothing happens.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "runtime_replay_internal.h"
#include <stdio.h>
#include <string.h>

int bbgpu_overlay_captures_input(void);

enum { F_RESTART_LEVEL = 0x1046880, TOUCHPAD = 0x100000, TIME_TRIAL = 2 };
typedef void ABI restart_level_fn(void);

/* Each frame of a race, on the game's thread (runtime_replay.c). running: it counts the time. 1 when it starts again. */
int runtime_quick_restart(int running) {
    /* its start; `mov rbx, [rip + d]` reads the same global in both editions, so d is 0x10 more in the EU one */
    static const unsigned char CODE[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x83, 0xec, 0x18, 0x48, 0x8b, 0x1d, 0x08, 0x08, 0x7c, 0x01};
    static const unsigned char CODE_EU[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x83, 0xec, 0x18, 0x48, 0x8b, 0x1d, 0x18, 0x08, 0x7c, 0x01};
    static uint32_t before = TOUCHPAD;              /* held since before the race: let go first */
    static int asked;
    const uint32_t buttons = bbgpu_overlay_captures_input() ? TOUCHPAD : runtime_pad_host_buttons();
    const int pressed = (buttons & ~before & TOUCHPAD) != 0;
    before = buttons;
    if (!running) asked = 0;
    char *game = rr_ptr(RR_D_GAME);
    if (!pressed || !running || asked || !game || RR_AT(game, 0xd4c, int32_t) != TIME_TRIAL) return 0;
    unsigned char *restart = rr_game(F_RESTART_LEVEL);
    if (memcmp(restart, CODE, sizeof CODE)) {
        restart = rr_game(F_RESTART_LEVEL - 0x10);
        if (memcmp(restart, CODE_EU, sizeof CODE_EU)) return 0;
    }
    asked = 1;
    puts("Time Trial: started again with the touchpad's button");
    fflush(stdout);
    ((restart_level_fn *)restart)();
    return 1;
}
