/* runtime_hidden_object.c: Nina's Nightmare always gets its ghosts with golden Wumpa on; every other track keeps the
 * draw. A stand-in of the game's level load (0xfb5f50: threshold, draw, then T504's ghosts).
 * gcc -std=gnu11 -DHIDDEN_OBJECT_TEST -Isrc tests/test_hidden_object.c src/runtime_hidden_object.c -o /tmp/t && /tmp/t
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "runtime.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned char image[0x2ae0000], race[0x1000], session[0x200];
static int mode_asked = 2;
static float drawn;                                     /* the draw of this load, 0..1 */
static char level[64];
static int has(const char *part) {
    for (const char *p = level; *p; ++p) if (!strncmp(p, part, strlen(part))) return 1;
    return 0;
}
static ABI void game_update(void *manager) { (void)manager; }
static ABI void game_load(void *manager) {
    int mode = mode_asked;
    float rate;
    memcpy(&rate, race + 0xd04, 4);
    if (mode == 2 && (0.f > rate || drawn > rate)) mode = has("t504_october_spooky") || has("T504_October_Spooky") ? 1 : 2;
    memcpy((unsigned char *)manager + 0x20, &mode, 4);
}
static ABI void (*load_now)(void *);
static int go(const char *name, float rate, float draw) {
    unsigned char manager[0x80] = {0};
    int mode;
    float after;
    snprintf(level, sizeof level, "%s", name);
    drawn = draw;
    memcpy(race + 0xd04, &rate, 4);
    load_now(manager);
    memcpy(&after, race + 0xd04, 4);
    assert(after == rate);                              /* the session's rate is left as it was */
    memcpy(&mode, manager + 0x20, 4);
    return mode;
}
int main(void) {
    void *p = (void *)level;
    memcpy(session + 0xc0, &p, 8);
    p = race, memcpy(image + 0x2acde48, &p, 8);
    p = session, memcpy(image + 0x2ab3cd8, &p, 8);
    assert(runtime_hidden_object_trace_start(image, sizeof image) == 1);
    extern void hidden_object_test(void *update, void *load, unsigned char *image);
    hidden_object_test((void *)game_update, (void *)game_load, image);
    extern ABI void hidden_object_test_load(void *);
    load_now = hidden_object_test_load;
    assert(go("octane/t504_october_spooky/t504_october_spooky", 1.f, .1f) == 1);
    assert(go("octane/T504_October_Spooky", .75f, .1f) == 1);
    assert(go("octane/T504_October_Spooky", .75f, .9f) == 1);
    assert(go("octane/t111_crash_cove/t111_crash_cove", .75f, .1f) == 2);
    mode_asked = 1;
    assert(go("octane/T504_October_Spooky", .75f, .1f) == 1);
    mode_asked = 0;
    assert(go("octane/T504_October_Spooky", .75f, .1f) == 0);
    memset(image + 0x2acde48, 0, 8);                    /* no race manager yet: nothing is touched */
    mode_asked = 2;
    assert(go("octane/T504_October_Spooky", .75f, .9f) == 1);
    puts("PASS Nina's Nightmare ghosts");
    return 0;
}
