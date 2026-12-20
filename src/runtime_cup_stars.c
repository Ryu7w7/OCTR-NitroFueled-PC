/* Cup stars for the port's extra AI difficulties (Very Hard, Extreme, Nightmare).
 *
 * The Arcade cup list shows one star per difficulty a cup was won on. The game keeps them as three
 * bits per cup (Easy, Medium, Hard) in COctaneGameManager +0xcf0 (bit 47 + cup * 3 + difficulty),
 * written by 0x119dab0 when the player wins the cup's last race, and its save copies that block whole:
 * there is no room for more difficulties. The extra difficulties (runtime_race_options.c) race as the
 * game's Hard, so the game records them as Hard.
 *
 * This file keeps the best extra difficulty won per cup in the save folder (savedata0/ctr_cup_stars.bin):
 * runtime_race_options.c calls runtime_cup_stars_won() when the game asks the difficulty to record a cup
 * win (its call at 0x119e065, after all of the game's own checks: offline Arcade cup, last race, first
 * place, no cheats). scripts/cup_stars.py adds three hidden stars to each cup in the list (marked by pivot
 * z 2001..2003), and the cup list item's event handler (wrapped here, vtable slot 0x27744a8, over online
 * mode's wrapper when that is installed) shows those up to the best one won, as the game's own stars are
 * cumulative. Stars not won stay hidden.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

enum { CUPS = 16, LEVELS = 3 };
static const char FILE_NAME[] = "ctr_cup_stars.bin";
static const char MAGIC[8] = {'C','T','R','C','U','P','S','1'};
static const char *const level_names[LEVELS] = {"Very Hard", "Extreme", "Nightmare"};

static unsigned char *game;            /* the image; 0 until installed */
static const void *record_site;         /* return address of the game's difficulty call that records a cup */
static unsigned char best[CUPS];        /* per cup: 0, or the best extra difficulty won (1..3) */
static int loaded;                      /* the file was read, or the save folder has none yet */
static int unsaved;                     /* a win not written yet: no save folder yet, or the write failed */
typedef void (ABI *ResolveHandle)(void **);
static ResolveHandle resolve_handle;

static void *ptr_at(const void *p, size_t offset) {
    void *v;
    memcpy(&v, (const unsigned char *)p + offset, sizeof v);
    return v;
}
static int int_at(const void *p, size_t offset) {
    int v;
    memcpy(&v, (const unsigned char *)p + offset, sizeof v);
    return v;
}

/* The file, merged with this session's wins (a win before the save folder existed). Read once the
 * save folder is there. */
static void load(void) {
    char path[900];
    if (!runtime_savedata_file("savedata0", FILE_NAME, path, sizeof path)) return;
    loaded = 1;
    FILE *f = fopen(path, "rb");
    unsigned char data[8 + 4 + CUPS];
    const size_t got = f ? fread(data, 1, sizeof data, f) : 0;
    if (f) fclose(f);
    uint32_t count = 0;
    if (got >= 12 && !memcmp(data, MAGIC, sizeof MAGIC)) memcpy(&count, data + 8, 4);
    if (count > CUPS || got < 12 + count) count = 0;
    int won = 0;
    for (uint32_t i = 0; i < CUPS; ++i) {
        const unsigned char level = i < count && data[12 + i] <= LEVELS ? data[12 + i] : 0;
        if (level > best[i]) best[i] = level;
        won += best[i] != 0;
    }
    printf("Cup stars: %d cup(s) with extra difficulty stars\n", won);
    fflush(stdout);
}

/* One rename replaces the whole file, written through (as runtime_savedata.c's saves). */
static int save(void) {
    char path[900], temp[920];
    if (!runtime_savedata_file("savedata0", FILE_NAME, path, sizeof path)) return 0;
    unsigned char data[8 + 4 + CUPS];
    const uint32_t count = CUPS;
    memcpy(data, MAGIC, sizeof MAGIC);
    memcpy(data + 8, &count, 4);
    memcpy(data + 12, best, CUPS);
    snprintf(temp, sizeof temp, "%s.tmp", path);
    FILE *f = fopen(temp, "wb");
    if (!f) return 0;
    const int whole = fwrite(data, 1, sizeof data, f) == sizeof data && !fflush(f);
    if (fclose(f) || !whole) { remove(temp); return 0; }
#ifdef _WIN32
    if (!MoveFileExA(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { remove(temp); return 0; }
#else
    if (rename(temp, path)) { remove(temp); return 0; }
#endif
    return 1;
}

/* Read the file once the save folder is there, and write a win not written yet (tried again on
 * every cup list event and win until it is). */
static void keep(void) {
    static int reported;
    if (!loaded) load();
    if (!unsaved || !loaded) return;
    unsaved = !save();
    if (unsaved && !reported) {
        reported = 1;
        puts("Cup stars: the win could not be written yet; trying again");
        fflush(stdout);
    }
}

/* The object behind an object handle field, resolved in place as the game does (as runtime_online_mode.c's
 * handle_object): +0x28 the object; flag 0x10000000 not resolved yet; flag 0x20000000 it points on
 * through the object's +0x10. */
static unsigned char *handle_object(void **slot) {
    for (int depth = 0; depth < 16 && (uintptr_t)*slot >= 0x10000; ++depth) {
        unsigned flags = (unsigned)int_at(*slot, 0);
        if (flags & 0x10000000) {
            if (!resolve_handle) return NULL;
            resolve_handle(slot);
            if ((uintptr_t)*slot < 0x10000) return NULL;
            flags = (unsigned)int_at(*slot, 0);
        }
        unsigned char *object = ptr_at(*slot, 0x28);
        if (!(flags & 0x20000000) || !object) return object;
        slot = (void **)(object + 0x10);
    }
    return NULL;
}

/* The cup's index in the Arcade list as the game counts it (0xfde110, 0x119de37): the position of the
 * cup's data among CSystemData +0x188's cups, Gem cups (+0x38) left out; -1 when not found. */
static int cup_index(void **field) {
    unsigned char *cup = handle_object(field);
    unsigned char *system = game ? *(unsigned char **)(game + 0x2ad9c38) : NULL;
    if (!cup || !system) return -1;
    unsigned char *list = ptr_at(system, 0x188);
    if (!list) return -1;
    const int count = int_at(list, 0x0c);
    unsigned char **cups = ptr_at(list, 0x20);
    if (count <= 0 || count > 64 || !cups) return -1;
    for (int i = 0, index = 0; i < count; ++i) {
        if (!cups[i] || cups[i][0x38]) continue;
        if (cups[i] == cup) return index;
        ++index;
    }
    return -1;
}

const void *runtime_cup_stars_record_site(void) { return record_site; }

void runtime_cup_stars_won(int level) {
    if (!game || level < 1 || level > LEVELS) return;
    unsigned char *manager = *(unsigned char **)(game + 0x2acde48);
    const int cup = manager ? cup_index((void **)(manager + 0xd88)) : -1;
    /* the game records cups 0..10 (cup * 3 <= 30) */
    if (cup < 0 || cup > 10) {
        printf("Cup stars: %s win not recorded (cup not found)\n", level_names[level - 1]);
        fflush(stdout);
        return;
    }
    keep();
    if (best[cup] >= level) return;
    best[cup] = (unsigned char)level;
    unsaved = 1;
    keep();
    printf("Cup stars: cup %d won on %s\n", cup, level_names[level - 1]);
    fflush(stdout);
}

/* After the game's own handler of a cup list item (CGuiBehaviorOctaneCupSelectItem, 0x127c6b0): the
 * item's stars group (+0x10) holds scripts/cup_stars.py's stars; show the ones won (+0xb0, the cup). */
static void show(unsigned char *item) {
    if (!game || !item) return;
    unsigned char *group = ptr_at(item, 0x10);
    unsigned char *children = group ? ptr_at(group, 0x48) : NULL;
    if (!children) return;
    const int count = int_at(children, 0x0c);
    unsigned char **kids = ptr_at(children, 0x20);
    if (count <= 0 || count > 64 || !kids) return;
    int level = -1;
    for (int i = 0; i < count; ++i) {
        unsigned char *star = kids[i];
        float mark;
        if (!star) continue;
        memcpy(&mark, star + 0x74, sizeof mark);
        if (!(mark > 2000.5f && mark < 2003.5f)) continue;
        if (level < 0) {
            keep();
            const int cup = cup_index((void **)(item + 0xb0));
            level = cup >= 0 && cup < CUPS ? best[cup] : 0;
        }
        const int shown = (int)(mark - 2000.0f + 0.5f) <= level;
        unsigned flags;
        memcpy(&flags, star + 0x0c, sizeof flags);
        const unsigned want = shown ? flags & ~0x400u : flags | 0x400u;
        if (want == flags) continue;
        flags = want | 0x1000u;        /* hidden (0x400), changed (0x1000): as the game's setHidden */
        memcpy(star + 0x0c, &flags, sizeof flags);
    }
}

/* The cup list item's event handler (CGuiBehaviorOctaneCupSelectItem's vtable slot 0x27744a8): the one
 * there before (the game's 0x127c6b0, or runtime_online_mode.c's around it), then the stars. */
typedef void (ABI *ItemEvent)(unsigned char *, void *, void *);
static ItemEvent previous_item;
static void ABI item_event(unsigned char *self, void *event, void *owner) {
    previous_item(self, event, owner);
    if (!runtime_online_mode_private_cup()) show(self);
}

static int hook_items(unsigned char *image, size_t size, size_t shift) {
    unsigned char *slot = image + 0x27744a8;
    if (size < 0x27744b0) return 0;
    uintptr_t handler;
    memcpy(&handler, slot, sizeof handler);
    const uintptr_t native = (uintptr_t)(image + 0x127c6b0 - shift);
    /* online mode's wrapper lives in the runtime, outside the image */
    const int wrapped = handler && (handler < (uintptr_t)image || handler >= (uintptr_t)(image + size));
    if (handler != native && !wrapped) return 0;
#ifdef _WIN32
    DWORD old;
    if (!VirtualProtect(slot, sizeof handler, PAGE_EXECUTE_READWRITE, &old)) return 0;
#else
    const uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
    void *start = (void *)((uintptr_t)slot & ~(page - 1));
    if (mprotect(start, (size_t)(slot + sizeof handler - (unsigned char *)start), PROT_READ | PROT_WRITE | PROT_EXEC))
        return 0;
#endif
    previous_item = (ItemEvent)handler;
    const ItemEvent replacement = item_event;
    memcpy(slot, &replacement, sizeof replacement);
    return 1;
}

/* The game's call that reads the difficulty to record a cup win (0x119e05e, USA 1.21; EU 0x10 lower):
 *   mov rdi, [rip -> difficulty manager 0x2ab7ee0]; call 0xc0a3b0; cmp eax, 3 */
void runtime_cup_stars_start(unsigned char *image, size_t size) {
    if (size < 0x2ad9c40) return;     /* the globals read here (CSystemData 0x2ad9c38) */
    for (size_t shift = 0; shift <= 0x10; shift += 0x10) {
        const size_t at = 0x119e05e - shift;
        if (size < at + 15) continue;
        const unsigned char *code = image + at;
        int32_t operand, call;
        memcpy(&operand, code + 3, 4);
        memcpy(&call, code + 8, 4);
        if (memcmp(code, "\x48\x8b\x3d", 3) || code[7] != 0xe8 || memcmp(code + 12, "\x83\xf8\x03", 3) ||
            (int64_t)at + 7 + operand != 0x2ab7ee0 || (int64_t)at + 12 + call != 0xc0a3b0) continue;
        record_site = code + 12;
        game = image;
        resolve_handle = (ResolveHandle)(image + 0x149fca0 - shift);
        if (!hook_items(image, size, shift)) {
            puts("Cup stars: the cup list item handler not recognized; wins are kept, no stars shown");
            return;
        }
        puts("Cup stars: ready");
        return;
    }
    puts("Cup stars: the game's cup record not recognized; no stars for Very Hard, Extreme and Nightmare");
}
