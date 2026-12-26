/* The game's "classic music" option where there is no classic song.
 *
 * The option is the game variable IsLegacyMusicMode. A song's file has several stereo pairs, the last one the classic
 * soundtrack's: with the option on the track's music script asks for its songs with a mix (CMusicMix, how loud each pair is)
 * that leaves only that one. It is silent in the Grand Prix's tracks (t5xx), whose scripts do not look at the option, and in
 * the players' own (t9xx: Wumpa Ravine, Neo Cortex City), whose scripts do, being made from others': those are told "no"
 * (0xbdc3d0, a game variable as yes or no). The option itself stays as the player left it.
 * A Crossworld race has the script of its own track and asks for the others' songs itself: each with its own mix.
 *
 * The same functions in the USA and European 1.21 games, there or 0x10 lower.
 * Tests: BB_CLASSIC_MUSIC=1 turns the option on, BB_OWN_SONGS=0 leaves this out.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "runtime.h"
#include "runtime_replay_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#define READ 0xbdc3d0
#define SET 0xbee410
#define SET_READS 0xbee472                  /* in the setter, after its call: what it is now */
#define BY_NAME 0xbdc320                    /* the handle of "file.object" */
#define STRING 0x1574080
#define STRING_RELEASE 0x1518e30
#define D_STRINGS 0x2af2600

typedef int (ABI *read_fn)(void *variable);
typedef void (ABI *set_fn)(void *variable, int is);
typedef void (ABI *by_name_fn)(void **handle, char **name);
typedef char *(ABI *string_fn)(void *pool, const char *text);
typedef void (ABI *release_fn)(void *pool, void *string);
static read_fn game_read;
static set_fn game_set;
static by_name_fn game_by_name;
static string_fn game_string;
static release_fn game_string_release;
static const char *setter_reads;
static int left_out, lab_on, told;

/* An object of the game's data: its handle, asked for by name once and kept */
struct named { const char *name; void *handle; int state; };        /* 0 not asked for, 1 being asked for, 2 there */
static struct named option = {"GameVariables.IsLegacyMusicMode", 0, 0}, mix = {"GlobalSoundData.LegacyMusicMode_Activated_mix", 0, 0};
static void *object(struct named *n) {
    int none = 0;
    if (__atomic_load_n(&n->state, __ATOMIC_ACQUIRE) == 2) return rr_handle_object(&n->handle);
    void *strings = rr_ptr(D_STRINGS);
    if (!strings || !__atomic_compare_exchange_n(&n->state, &none, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 0;
    char *name = game_string(strings, n->name);
    game_by_name(&n->handle, &name);
    if (name) game_string_release(strings, name - 0x10);
    __atomic_store_n(&n->state, 2, __ATOMIC_RELEASE);
    return rr_handle_object(&n->handle);
}

/* Every read of every variable comes by here, from any thread: found once, it stays where it is */
static int is_option(void *variable) {
    static void *found;
    void *it = __atomic_load_n(&found, __ATOMIC_ACQUIRE);
    if (!it && (it = object(&option))) __atomic_store_n(&found, it, __ATOMIC_RELEASE);
    return it && variable == it;
}

/* "t506_luminous": the Grand Prix's tracks and the players' own have no classic song */
static int has_classic(const char *track) { return !((track[0] | 0x20) == 't' && (track[1] == '5' || track[1] == '9') && track[2] >= '0' && track[2] <= '9'); }

/* What a script is told with the option on */
static int classic_here(void) {
    const char *level = rr_current_level(), *name = level ? strrchr(level, '/') : 0;
    return !level || has_classic(name ? name + 1 : level);
}

/* A Crossworld race asks for that track's song with these settings (a CGameSoundMusicSettings, copied from the last ones).
 * +0x38 is how loud its pairs are, 0 what the mix at +0x40 says and 1 what happens in the race, the usual one. */
void runtime_own_songs_mix(char *settings, const char *track) {
    void *variable = game_read && !left_out ? object(&option) : 0;
    if (!variable || !object(&mix)) return;
    const int classic = (game_read(variable) & 0xff) && has_classic(track);
    if (!classic && RR_AT(settings, 0x40, void *) != mix.handle) return;
    RR_AT(settings, 0x38, int32_t) = !classic;
    RR_AT(settings, 0x40, void *) = classic ? mix.handle : 0;
    printf("Classic music: %s in %s\n", classic ? "on" : "off", track);
}

static int ABI read_variable(void *variable) {
    const char *from = __builtin_return_address(0);
    int is = game_read(variable) & 0xff;
    if (from == setter_reads || !is_option(variable)) return is;
    if (lab_on && !is) game_set(variable, 1), is = game_read(variable) & 0xff;      /* the saved game puts its own back */
    const int was = is;
    if (is && !left_out) is = classic_here();
    if (lab_on || (was && !is && !told++)) {
        const char *level = rr_current_level();
        printf("Classic music: asked in %s: %s%s\n", level ? level : "no level", is ? "on" : "off", was && !is ? ", it has no classic song" : "");
        fflush(stdout);
    }
    return is;
}

/* the function at USA `usa` (EU 1.21: there or 0x10 lower) */
static int find(size_t usa, void *to) {
    for (size_t shift = 0; shift <= 0x10; shift += 0x10) {
        void *at = rr_game(usa - shift);
        if (memcmp(at, "\x55\x48\x89\xe5", 4)) continue;
        memcpy(to, &at, sizeof at);
        return 1;
    }
    printf("Classic music: 0x%zx is not the expected code: left out\n", usa);
    return 0;
}

int runtime_own_songs_start(unsigned char *image, size_t size) {
    /* push rbp; mov rbp, rsp; push r14; push rbx; sub rsp, 0x40; mov r14, [rip + ...] */
    static const unsigned char FIRST[14] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x83, 0xec, 0x40, 0x4c, 0x8b, 0x35};
    (void)image;
    const char *want = getenv("BB_OWN_SONGS"), *lab = getenv("BB_CLASSIC_MUSIC");
    left_out = want && !strcmp(want, "0");
    lab_on = lab && !strcmp(lab, "1");
    if ((left_out && !lab_on) || size < 0x2bee66d) return 0;
    if (!find(SET, &game_set) || !find(BY_NAME, &game_by_name) || !find(STRING, &game_string) || !find(STRING_RELEASE, &game_string_release)) return 0;
    for (size_t shift = 0; shift <= 0x10; shift += 0x10) {
        const unsigned char *at = rr_game(READ - shift);
        void *cont;
        if (memcmp(at, FIRST, sizeof FIRST)) continue;
#ifdef _WIN32
        unsigned char *run = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
#else
        unsigned char *run = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (run == MAP_FAILED) run = NULL;
#endif
        if (!run || !rr_hook_bytes(READ - shift, FIRST, (void (*)(void))read_variable, &cont)) break;
        memcpy(run, FIRST, 6);              /* the bytes under the jump, whole instructions, and on */
        memcpy(run + 6, "\xff\x25\0\0\0\0", 6);
        memcpy(run + 12, &cont, sizeof cont);
        memcpy(&game_read, &run, sizeof run);
        setter_reads = (const char *)rr_game(SET_READS - shift);
#ifdef _WIN32
        FlushInstructionCache(GetCurrentProcess(), NULL, 0);
#endif
        puts("Classic music: ready");
        return 1;
    }
    printf("Classic music: 0x%x is not the expected code: left out\n", READ);
    return 0;
}
