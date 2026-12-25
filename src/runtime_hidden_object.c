/* Season event diagnostics: the hidden-object manager (golden Wumpa / Spooky ghosts) in the log.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * COctaneHiddenObjectGameplayManager (USA 1.21; the EU build's functions are 16 bytes earlier, its vtable is at the
 * same place; the data segment is at file offset - 0xafc30 in eboot.bin, not the code's + 0x122f0):
 *   vtable slot 0x259dd98 -> 0xfb5950  per-frame update (rdi = manager)
 *   vtable slot 0x259dda0 -> 0xfb5f50  level load: setMode(0xfb7710) with the config's mode (scripts/patches.py
 *                                      theme/ patch: a constant), then hides objects in crates (0xfb78c0) and, when
 *                                      crates were found and the mode's data says crates glow, registers 0xfb74d0
 *                                      on the race countdown; 0xfb74d0 -> 0xfb7580 sends CHiddenObjectCrateStartGlow
 *                                      to every crate of the list.
 *   manager +0x20 mode, +0x28 handle of the mode's CHiddenObjectGameplayModeData (its +0x68: _cratesShouldGlow),
 *   +0x38 crate list (count at +0xc), +0x70 crates found, +0x71 crates glowing, +0x72 registered to the countdown.
 * Each change is printed once ("Hidden object: ..."), so a race in golden mode shows where the glow stops.
 * Off with BB_HIDDEN_OBJECT_TRACE=0.
 *
 * Nina's Nightmare: with golden Wumpa on, the level load draws for it ([0x2acde48] +0xd04, the session's rate, against
 * the mode's odds) and only a race that does NOT get it has that track's ghosts (0xfb630c, "T504_October_Spooky"). The
 * game's odds gave golden Wumpa to one race in seven; the port's (scripts/golden_odds.py) give it to three in four and to
 * the session's first, so its challenge "break crates with a ghost" had none in most races. There the rate is 0 for the
 * draw: always the ghosts. */
#include "runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

typedef void (ABI *ManagerFn)(void *manager);
static ManagerFn original_update, original_load;
static unsigned char *game_image;
static int last_mode = -1, last_count = -1, last_flags = -1, last_glow = -1;

static int write_pointer(void *slot, void *value) {
#ifdef _WIN32
    DWORD old, ignored;
    if (!VirtualProtect(slot, sizeof value, PAGE_READWRITE, &old)) return 0;
    memcpy(slot, &value, sizeof value);
    return VirtualProtect(slot, sizeof value, old, &ignored) != 0;
#else
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    void *first = (void *)((uintptr_t)slot & ~(uintptr_t)(page - 1));
    const size_t span = (size_t)((unsigned char *)slot + sizeof value - (unsigned char *)first);
    /* Left writable: the page (data, past the code's end at 0x233c078) may hold variables the game writes. */
    if (mprotect(first, span, PROT_READ | PROT_WRITE)) return 0;
    memcpy(slot, &value, sizeof value);
    return 1;
#endif
}

static void *read_pointer(const unsigned char *at) {
    void *value;
    memcpy(&value, at, sizeof value);
    return value;
}

/* The mode's data behind the handle at +0x28, when it is resolved (no call into the game from here). */
static unsigned char *mode_data(unsigned char *manager, unsigned *handle_flags) {
    unsigned char *handle = read_pointer(manager + 0x28);
    *handle_flags = 0;
    if (!handle || (uintptr_t)handle < 0x10000) return NULL;
    memcpy(handle_flags, handle, 4);
    if (*handle_flags & 0x30000000) return NULL;
    unsigned char *data = read_pointer(handle + 0x28);
    return data && (uintptr_t)data >= 0x10000 ? data : NULL;
}

static void report(unsigned char *manager, const char *when) {
    int mode;
    memcpy(&mode, manager + 0x20, 4);
    unsigned char *list = read_pointer(manager + 0x38);
    int count = -1;
    if (list && (uintptr_t)list >= 0x10000) memcpy(&count, list + 0xc, 4);
    const int flags = manager[0x70] | manager[0x71] << 1 | manager[0x72] << 2;
    unsigned handle_flags;
    unsigned char *data = mode_data(manager, &handle_flags);
    const int glow = data ? data[0x68] : -1;
    if (mode == last_mode && count == last_count && flags == last_flags && glow == last_glow && strcmp(when, "load"))
        return;
    last_mode = mode, last_count = count, last_flags = flags, last_glow = glow;
    printf("Hidden object: %s mode=%d crates=%d found=%d glowing=%d countdown=%d data=%p glow=%d handle=%#x\n",
           when, mode, count, flags & 1, flags >> 1 & 1, flags >> 2 & 1, (void *)data, glow, handle_flags);
}

static ABI void traced_update(void *manager) {
    original_update(manager);
    report(manager, "update");
}

/* Whether the level being loaded (the session state [0x2ab3cd8] +0xc0: its name) is Nina's Nightmare. */
static int ghost_track(const unsigned char *session) {
    static const char name[] = "T504_October_Spooky";
    const char *level = session ? read_pointer(session + 0xc0) : NULL;
    if (!level || (uintptr_t)level < 0x10000) return 0;
    for (; *level; ++level)
        if (!strncasecmp(level, name, sizeof name - 1)) return 1;
    return 0;
}

static ABI void traced_load(void *manager) {
    unsigned char *race = game_image ? read_pointer(game_image + 0x2acde48) : NULL;
    float rate = 0.f;
    const float none = 0.f;
    const int ghosts = race && ghost_track(read_pointer(game_image + 0x2ab3cd8));
    if (ghosts) {
        memcpy(&rate, race + 0xd04, 4);
        memcpy(race + 0xd04, &none, 4);
    }
    original_load(manager);
    if (ghosts) {
        memcpy(race + 0xd04, &rate, 4);
        int mode;
        memcpy(&mode, (unsigned char *)manager + 0x20, 4);
        printf("Hidden object: Nina's Nightmare, %s\n", mode == 1 ? "its ghosts" : "no event");
    }
    report(manager, "load");
}

int runtime_hidden_object_trace_start(unsigned char *image, size_t size) {
    const char *setting = getenv("BB_HIDDEN_OBJECT_TRACE");
    if (setting && !strcmp(setting, "0")) return 1;
    /* The vtable slots at 0x259dd98/a0 hold 0xfb5950/0xfb5f50 (USA) or 0xfb5940/0xfb5f40 (EU). */
    static const struct { size_t slot, update, load; const char *region; } builds[] = {
        {0x259dd98, 0xfb5950, 0xfb5f50, "USA"},
        {0x259dd98, 0xfb5940, 0xfb5f40, "EU"},
    };
    for (size_t i = 0; i < sizeof builds / sizeof *builds; ++i) {
        if (size < builds[i].slot + 16) continue;
        unsigned char *slot = image + builds[i].slot;
        if (read_pointer(slot) != image + builds[i].update || read_pointer(slot + 8) != image + builds[i].load) continue;
        original_update = (ManagerFn)(image + builds[i].update);
        original_load = (ManagerFn)(image + builds[i].load);
        game_image = image;
        if (!write_pointer(slot, (void *)traced_update) || !write_pointer(slot + 8, (void *)traced_load)) {
            puts("Hidden object: trace not installed (vtable not writable)");
            return 1;
        }
        printf("Hidden object: trace installed (%s)\n", builds[i].region);
        return 1;
    }
    puts("Hidden object: trace not installed (unexpected vtable)");
    return 1;
}

#ifdef HIDDEN_OBJECT_TEST
void hidden_object_test(void *update, void *load, unsigned char *image);
void hidden_object_test_load(void *manager) __attribute__((sysv_abi));
void hidden_object_test(void *update, void *load, unsigned char *image) {
    original_update = (ManagerFn)update, original_load = (ManagerFn)load, game_image = image;
}
void hidden_object_test_load(void *manager) { traced_load(manager); }
#endif
