/* runtime_grid_count.c on a made-up game image: when the grid's line is asked for, what it says, and that it goes away. */
#define _GNU_SOURCE
#include "runtime.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static uint64_t clock_ns = 5000000000ull;
#define runtime_wait_clock() clock_ns
#include "../src/runtime_grid_count.c"

static unsigned char *image;
unsigned char *rr_game(size_t at) { return image + at; }
void *rr_ptr(size_t at) { void *p; memcpy(&p, image + at, sizeof p); return p; }
int rr_hook_bytes(size_t at, const unsigned char *expected, void (*stub)(void), void **cont) {
    (void)at, (void)expected, (void)stub;
    *cont = image;
    return 1;
}
void *rr_original(const unsigned char *first, void *cont) { (void)first; return cont; }
static float clock_seconds;
float rr_race_clock(void) { return clock_seconds; }

/* The game's side: its small screen with the line */
static int open, opens, shows, closes, sent;
static unsigned char screen[0x60], piece[0x40], placeable[8], memories[0x70], message[0x28];
static char text[200];
static void set_line(int line) { memcpy(image + D_LINE, &line, 4); }
static void ABI set_text(void *of, const char *to) {
    assert(of == piece);
    snprintf(text, sizeof text, "%s", to);
    RR_AT(piece, 0x30, const char *) = text;
}
static void ABI line_open(int controller, void *const button[2], void *scene) {
    assert(controller == -1 && !button[0] && !button[1] && !scene);
    ++opens;
    if (!open) open = 1, set_line(0), set_text(piece, "");
}
static void ABI line_show(void *self, void *of, int line, int controller) {
    assert(self == screen && of == placeable && controller == 0xff);
    ++shows, set_line(line), set_text(piece, line == WAITING ? "Waiting for other players" : "");
}
static void ABI line_close(void) { ++closes, open = 0; }
static void ABI game_frame(void *self, void *of) { assert(self == screen && of == placeable); }
static void ABI heard_native(void *of) { (void)of; }
static void ABI start_native(void *of) { (void)of, open = 0, set_line(0); }                 /* the game's own closing */
static void *ABI make_message(void *memory) { assert(memory == memories + 1); return message; }
static void ABI send_message(void *of, int kind, int channel, int sure, int a, uint64_t b) {
    assert(of == message && kind == 5 && channel == 3 && sure == 1 && a == 1 && !b);
    ++sent;
}
static void ABI release_message(void *of) { (void)of; }

static void frames(int tenths, const int32_t *states, int host, int here) {
    for (int i = 0; i < tenths; ++i) {
        clock_ns += 100000000ull;
        runtime_grid_count((const unsigned char *)states, host, here);
        if (open) line_frame(screen, placeable);
    }
}
static void put(size_t at, const char *bytes, size_t n, size_t from) {
    memcpy(image + at, "\x55\x48\x89\xe5", 4);
    memcpy(image + at + from, bytes, n);
}
/* The code looked for, `lower` in the European game where it is not at the same place */
static void code(size_t lower) {
    put(0x1211280, "\x53\x50\x48\x89\xfb\x48\x8d\x3d", 8, 4), put(0xa90530, "\x4c\x89\x4d\xc8\x4c\x89\x45\xd0", 8, 0x11);
    put(0x149d0a0, "\x41\x57", 2, 4), put(0x149d260, "\x55", 1, 0), put(0x268ef0, "\x55", 1, 0);
    put(LINE_OPEN, "\x41\x57\x41\x56\x41\x55\x41\x54\x53\x48\x83\xec\x48\x4c\x8b\x2d", 16, 4);
    put(LINE_SHOW, "\x41\x57\x41\x56\x41\x55\x41\x54\x53\x48\x81\xec\x98\0\0\0", 16, 4);
    put(LINE_CLOSE - lower, "\x41\x56\x53\x48\x8b\x05", 6, 4);
    put(READY_HEARD - lower, "\x41\x56\x53\x8a", 4, 4), put(START_HEARD - lower, "\x53\x50\xe8", 3, 4);
    put(LINE_FRAME, "\x41\x57\x41\x56\x53\x48\x83\xec\x18\x48\x8b\x1d", 12, 4);
}

int main(void) {
    const size_t size = 0x2bee600;
    const int32_t alone[8] = {0, 2}, waiting[8] = {1, 2}, loading[8] = {1, 1}, all[8] = {2, 2};
    image = calloc(1, size);
    assert(image && !runtime_grid_count_start(size));               /* another game: left out, and nothing is done */
    frames(50, waiting, 1, 1);
    code(0x10);
    assert(runtime_grid_count_start(size));
    memset(image + LINE_CLOSE - 0x10, 0, 16), memset(image + READY_HEARD - 0x10, 0, 16), memset(image + START_HEARD - 0x10, 0, 16);
    installed = 0;
    code(0);
    assert(runtime_grid_count_start(size));

    game.line_frame = game_frame, game.line_open = line_open, game.line_show = line_show, game.line_close = line_close;
    game.set_text = set_text, game.ready_heard = heard_native, game.make_ready = make_message, game.send = send_message;
    game.release = release_message, game.start_heard = start_native;
    void *of = memories, *memory = memories + 1;
    memcpy(image + D_MEMORY, &of, sizeof of), memcpy(memories + 0x18, &memory, sizeof memory);
    of = piece, memcpy(screen + 0x10, &of, sizeof of);

    /* the host, its introduction skipped by the game itself: nothing on the screen until the line is asked for */
    frames(30, loading, 1, 0);
    assert(!opens && !sent);
    frames(9, waiting, 1, 1);
    assert(!opens);
    frames(40, waiting, 1, 1);
    assert(opens == 1 && shows == 1 && !strcmp(text, "Waiting for other players 1/2") && sent >= 4);
    set_line(4), set_text(piece, "Paused");                         /* the pause's line stays */
    frames(10, waiting, 1, 1);
    assert(shows == 1 && !strcmp(text, "Paused"));
    set_line(0), set_text(piece, "");
    frames(1, waiting, 1, 1);
    assert(shows == 2 && !strcmp(text, "Waiting for other players 1/2"));
    sent = 0;
    frames(3, all, 1, 1);
    assert(!strcmp(text, "Waiting for other players 2/2") && !sent);
    open = 0, set_line(0);                                          /* the start: the game takes its line away */
    frames(100, 0, 1, 1);
    assert(opens == 1 && !closes);

    /* asked for just as the race starts: closed here */
    frames(12, waiting, 1, 1);
    assert(opens == 2 && open);
    frames(9, 0, 1, 1);
    assert(!closes && !strcmp(text, "Waiting for other players"));
    frames(60, 0, 1, 1);
    assert(closes == 1 && !open && opens == 2);

    /* a guest whose host tells nothing (an older version): the line, no count; then the count */
    sent = 0;
    frames(20, waiting, 0, 1);
    assert(opens == 3 && !strcmp(text, "Waiting for other players"));
    ready_heard(message);
    frames(1, waiting, 0, 1);
    assert(!strcmp(text, "Waiting for other players 1/2"));
    frames(30, waiting, 0, 1);
    assert(!strcmp(text, "Waiting for other players") && sent == 0);

    /* the start on a guest: its states stay, only the host's message tells; nothing is asked for again */
    start_heard(message);
    frames(100, all, 0, 1);
    assert(!open && opens == 3 && closes == 1);
    frames(5, loading, 0, 0);                                       /* the next race: the introduction, the grid */
    frames(11, waiting, 0, 1);
    assert(opens == 4 && open);
    opens = 0, open = 0;                                            /* asked for, and still not there when the start comes */
    start_heard(message);
    frames(3, waiting, 0, 1);
    open = 1, set_line(0), set_text(piece, "");
    const int shown = shows;
    frames(5, waiting, 0, 1);
    assert(open && shows == shown && !text[0]);
    frames(20, waiting, 0, 1);
    assert(!open && closes == 2 && !opens);
    /* the message missed: the race's clock */
    frames(5, loading, 0, 0);
    frames(20, waiting, 0, 1);
    assert(open && opens == 1);
    clock_seconds = 0.5f;
    frames(20, waiting, 0, 1);
    assert(!open && closes == 3);
    clock_seconds = 0;
    frames(100, 0, 0, 0);

    /* still in the introduction, skipped with the button: the game's own line, never touched but for the count */
    open = 1, set_line(3), set_text(piece, "Waiting for other players to skip");
    opens = shows = closes = 0;
    frames(30, waiting, 1, 0);
    assert(!strcmp(text, "Waiting for other players to skip 1/2") && !opens && !shows);
    set_line(5), set_text(piece, "Waiting for other players");
    frames(30, waiting, 1, 1);
    assert(!strcmp(text, "Waiting for other players 1/2") && !opens && !shows);
    frames(30, 0, 1, 1);
    assert(!closes);                                                /* the game's to close */
    open = 0, set_line(0);

    frames(50, alone, 1, 1);                                        /* nobody to wait for */
    assert(!opens);
    puts("grid count: ok");
    free(image);
    return 0;
}
