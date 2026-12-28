/* runtime_grid_limit.c on a made-up game image: who is taken out of the wait for the start, when, and by whom. */
#define _GNU_SOURCE
#include "runtime.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static uint64_t clock_ns = 5000000000ull;
#define runtime_wait_clock() clock_ns
static int in_private = 1;
int runtime_online_mode_in_private(void) { return in_private; }
static int counted, on_the_grid;                                    /* the states given to the count, or none; its own player ready */
void runtime_grid_count(const unsigned char *states, int host, int here) { (void)host, counted = states != 0, on_the_grid = here; }
#include "../src/runtime_grid_limit.c"

static unsigned char wait_object[0x100], object_there[8];
static void *ABI found(void *object, void *type, int n) {
    (void)n;
    return object == object_there && type == (void *)0x1234 ? wait_object : 0;
}
static void put(unsigned char *at, const void *p) { memcpy(at, &p, sizeof p); }
static void set_states(const int32_t s[8]) { memcpy(wait_object + STATES, s, 32); }
static int state(int i) { int32_t v; memcpy(&v, wait_object + STATES + 4 * i, 4); return v; }
static void run(int seconds) {
    for (int i = 0; i < seconds * 10; ++i) clock_ns += 100000000ull, runtime_grid_limit_tick();
}

int main(void) {
    const size_t size = 0x2ae4000;
    unsigned char *image = calloc(1, size);
    static const unsigned char code[] = {0x80, 0x7b, 0x48, 0x00, 0x75, 0x58, 0x83, 0x7b, 0x28, 0x01, 0x0f, 0x84,
                                         0x3f, 0x01, 0x00, 0x00, 0x83, 0x7b, 0x2c, 0x01, 0x0f, 0x84, 0x7e, 0x01};
    assert(image && !runtime_grid_limit_start(image, size));        /* another game: left out, and the tick does nothing */
    runtime_grid_limit_tick();
    memcpy(image + UPDATE - 0x10, code, sizeof code);               /* the European game */
    assert(runtime_grid_limit_start(image, size));
    memset(image + UPDATE - 0x10, 0, sizeof code);
    memcpy(image + UPDATE, code, sizeof code);
    assert(runtime_grid_limit_start(image, size));
    component_of = found;

    static unsigned char table[0x30], keys[0x28], info[0x30], host[0x10], manager[0x18], list[0x28], ann[0xd0], ben[0xd0];
    static uint16_t key[2] = {0, 0x8001};
    static void *objects[2] = {0, object_there}, *players[2] = {ann, ben};
    const uint16_t handle = 0x8001;
    const int32_t two = 2, ann_is = 3, ben_is = 5;
    image[D_HAS_TABLE] = 1;
    put(image + D_SESSION, image);
    put(image + D_SESSION_INFO, info), put(info + 0x28, host), host[0xc] = 1;
    put(image + D_TABLE, table), put(table + 0x20, objects), put(table + 0x28, keys);
    memcpy(keys + 0xc, &two, 4), put(keys + 0x20, key);
    memcpy(image + D_HANDLE, &handle, 2);
    put(image + D_SYNCHRONIZER, (void *)0x1234);
    put(image + D_PLAYERS, manager), put(manager + 0x10, list);
    memcpy(list + 0xc, &two, 4), put(list + 0x20, players);
    memcpy(ann + 0xc8, &ann_is, 4), put(ann + 0x68, "Ann");
    memcpy(ben + 0xc8, &ben_is, 4), put(ben + 0x68, "Ben");
    char names[8 * 26];

    const int32_t one_missing[8] = {2, 2, 0, 1, 0, 2, 0, 0}, two_missing[8] = {2, 2, 0, 1, 0, 1, 0, 0};
    set_states(two_missing);
    list_loading(wait_object + STATES, names, sizeof names);
    assert(!strcmp(names, "Ann, Ben"));

    run(100);                                                       /* the host itself still loading: no limit yet */
    assert(state(3) == 1 && state(5) == 1 && counted && !on_the_grid);
    wait_object[ON_THE_GRID] = 1;
    run(44);
    assert(state(3) == 1 && state(5) == 1 && on_the_grid);
    run(2);
    assert(state(3) == 0 && state(5) == 0 && state(0) == 2 && state(1) == 2);
    char late[64];
    assert(runtime_grid_late(late, sizeof late) && !strcmp(late, "Ann,Ben"));
    run(20), assert(runtime_grid_late(late, sizeof late));          /* all the race */
    wait_object[ON_THE_GRID] = 0, run(1), assert(!runtime_grid_late(late, sizeof late)), wait_object[ON_THE_GRID] = 1;
    late_add("A&b"), late_add(""), late_add("12345678901234567"), assert(!runtime_grid_late(late, sizeof late));

    set_states(one_missing);                                        /* everybody loaded in time: nothing is touched */
    run(30);
    wait_object[STATES + 4 * 3] = 2;
    run(60);
    assert(state(3) == 2);
    set_states(one_missing);                                        /* and the next wait counts from its own start */
    run(44);
    assert(state(3) == 1);
    assert(counted);
    wait_object[STARTED] = 1;                                       /* the race is on: a late one is not our business */
    run(60);
    assert(!counted);
    assert(state(3) == 1);
    wait_object[STARTED] = 0;

    run(44);                                                        /* a public or Ranked room: the same 45 s */
    in_private = 0, waiting_since = 0;
    run(44);
    assert(state(3) == 1);
    run(2);
    assert(state(3) == 0 && state(0) == 2 && state(1) == 2 && state(5) == 2);

    set_states(one_missing);
    host[0xc] = 0, run(100), assert(state(3) == 1);                 /* a guest never decides */
    host[0xc] = 1, in_private = 1, put(image + D_SESSION, 0), run(100), assert(state(3) == 1);
    put(image + D_SESSION, image), image[D_NO_HANDLE] = 1, image[D_NO_HANDLE + 1] = 0x80, run(100), assert(state(3) == 1);
    puts("grid limit: ok");
    free(image);
    return 0;
}
