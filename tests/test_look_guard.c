/* runtime_look_guard.c: a peer's wheels, paint or sticker past the end of this game's lists become the first ones.
 * gcc -std=gnu11 -Isrc tests/test_look_guard.c src/runtime_look_guard.c -o /tmp/t && /tmp/t
 * SPDX-License-Identifier: GPL-2.0-or-later */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
int runtime_known_look(const unsigned char *system, unsigned char *message);
static unsigned char sys_data[0x200], looks[0x40], paints[0x30], stickers[0x30], wheels[0x30], message[0xc0];
static void put(unsigned char *at, int32_t v) { memcpy(at, &v, 4); }
static void link_to(unsigned char *at, const void *p) { memcpy(at, &p, sizeof p); }
static int32_t get(size_t at) { int32_t v; memcpy(&v, message + at, 4); return v; }
static int look(int w, int p, int d, int s) {
    put(message + 0x74, w), put(message + 0x78, p), put(message + 0x7c, d), put(message + 0x80, s);
    return runtime_known_look(sys_data, message);
}
int main(void) {
    link_to(sys_data + 0x110, looks);
    link_to(looks + 0x10, paints), link_to(looks + 0x20, stickers), link_to(looks + 0x28, wheels);
    put(paints + 0xc, 165), put(stickers + 0xc, 250), put(wheels + 0xc, 111);   /* the game's own lists */
    put(message + 0xb0, 5);
    assert(look(122, 176, -1, 0) == 2);                  /* past the end of the lists */
    assert(get(0x74) == 0 && get(0x78) == 0 && get(0x7c) == -1 && get(0x80) == 0 && get(0xb0) == 5);
    assert(look(110, 164, 3, 249) == 0);                 /* the last ones there are */
    assert(get(0x74) == 110 && get(0x78) == 164 && get(0x7c) == 3 && get(0x80) == 249);
    assert(look(111, 165, 0, 250) == 3 && !get(0x74) && !get(0x78) && !get(0x80));
    assert(look(-1, -1, -1, -1) == 0 && get(0x74) == -1);  /* the game's own check */
    put(wheels + 0xc, 137), put(paints + 0xc, 186);      /* with the content: nothing changes */
    assert(look(122, 176, -1, 0) == 0 && get(0x74) == 122 && get(0x78) == 176);
    link_to(looks + 0x28, NULL);
    assert(look(500, 1, 0, 0) == 0);                     /* a list that is not there yet */
    link_to(sys_data + 0x110, NULL);
    assert(look(500, 500, 0, 500) == 0 && runtime_known_look(NULL, message) == 0);
    puts("test_look_guard: ok");
    return 0;
}
