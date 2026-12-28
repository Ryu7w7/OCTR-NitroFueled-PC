/* The game's memory pools, larger than the console's.
 *
 * The game takes one block of direct memory at start (the "System Pool", 0x14fff30: 3892 MiB, 3996 in PS4 Pro mode)
 * and cuts fixed pools out of it (memoryconfiguration.igz): 940 MiB for a level, 26 for each racer's data, 18 for
 * each kart's... A pool with no room left stops the game (0xa95710: "OOM [1]{pool,name}->bytes", a write to 0x13).
 *
 * A level loads into "GlobalChunk", a pool inside the level's one (0xae6d20). Its size is the track's _levelPoolSize
 * (CZoneInfo +0x30, read by 0xad3de0, a virtual function of the level): 920 MiB on every track. Twilight Tour, the
 * largest, fills it: "OOM [1]{76,GlobalChunk}->262144" right after it loads (2026-12-09, Windows and Linux, with the
 * port's content; production had the same stop before, 0xa95757). So by default the block, the level's pool and
 * GlobalChunk grow 512 MiB (runtime_memory_extra). BB_MEMORY_EXTRA_MB=1 grows every pool in GROWN as well (2048 MiB,
 * for tests), BB_MEMORY_EXTRA_MB=0 keeps the console's sizes.
 *
 * "String" holds the texts of everything loaded (names of objects, files, models), each once: 25000 KiB. The seven tracks
 * of a Crossworld race fill most of it, and some texts stay after each race: the sixth or seventh race in a row stopped
 * with "OOM [1]{3,String}" (2026-12-26). It is larger here: 128 MiB, which the block has room for, and
 * with the tracks' memory 128 more, which the block grows by (under 1 MiB stays after each race: more than 200 of them).
 * BB_TEXT_POOL_MB: another size (tests), 0 keeps the console's.
 *
 * "MP_TEMPORARY" is for what is needed for a moment: a save being written, a track's files being read. 34 MiB, and a large
 * save (3 MB) written while a track loaded found no room: "OOM [1]{11,MP_TEMPORARY}->4808980" in the fifth Time Trial in a
 * row (2026-12-26; a PC loads a track in a second and does both at once). It is 98 MiB here, which the block grows by.
 * USA and EU 1.21: 0xa952c0 and 0xad3de0 are the same, the block's function is 0x10 lower in EU.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "runtime.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#define KIB(n) ((uint64_t)(n) << 10)
#define MIB(n) ((uint64_t)(n) << 20)
#define OPEN_POOL 0xa952c0
#define LEVEL_SIZE 0xad3de0
#define LEVEL_POOL MIB(940)
#define TEXT_POOL_HERE 128 /* MiB */
#define TEMPORARY_POOL MIB(34)

/* With BB_MEMORY_EXTRA_MB=1: size in memoryconfiguration.igz -> size here. With the level's 596 MiB their sum (the
 * racers' pools 8 times) grows 1343 MiB, the rest of the 2048 is for what is in no pool. */
static const struct { uint64_t from, to; } GROWN[] = {
    {KIB(30000), KIB(64000)}, /* what a level makes while running (the level's own pool: level_extra) */
    {MIB(310), MIB(448)}, {MIB(137), MIB(256)},        /* always loaded, menus */
    {KIB(16784), MIB(32)},
    {MIB(26), MIB(48)}, {KIB(400), KIB(1024)}, {MIB(18), MIB(36)}, {KIB(256), KIB(1024)}, /* each racer, each kart */
    {KIB(5312), MIB(12)}, {MIB(5), MIB(12)}, {TEMPORARY_POOL, TEMPORARY_POOL + RUNTIME_MEMORY_TEMPORARY},
};

typedef void (ABI *OpenPool)(uint64_t bytes, void *pool);
static OpenPool native_open_pool;

static uint64_t level_extra; /* added to the level's pool and to GlobalChunk */
static int all_pools;

/* A pool's name, as the game's "OOM" message has it */
static int named(const void *pool, const char *name) {
    const char *it = *(const char *const *)((const char *)pool + 0x88);
    return it && !strcmp(it, name);
}

static void ABI open_pool(uint64_t bytes, void *pool) {
    const uint64_t asked = bytes;
    if (asked == LEVEL_POOL) bytes += level_extra + RUNTIME_MEMORY_CROSSWORLD; /* beside GlobalChunk, not in it */
    else if (asked == TEMPORARY_POOL && !all_pools && named(pool, "MP_TEMPORARY")) {
        bytes += RUNTIME_MEMORY_TEMPORARY;
        printf("Memory: %u MiB for the game's temporary memory, not 34\n", (unsigned)(bytes >> 20));
    } else if (all_pools)
        for (size_t i = 0; i < sizeof GROWN / sizeof *GROWN; ++i)
            if (asked == GROWN[i].from) bytes = GROWN[i].to;
    native_open_pool(bytes, pool);
#ifdef _WIN32
    /* Pool object: +0x20 its memory, +0x28 its size. A normal level never gets past the first part of its pool */
    const uint64_t *at = pool, usual = LEVEL_POOL + RUNTIME_MEMORY_LEVEL_EXTRA;
    if (asked == LEVEL_POOL && RUNTIME_MEMORY_TRACKS && at[5] == bytes && bytes > usual)
        runtime_memory_lazy_only((uintptr_t)(at[4] + usual), bytes - usual);
#endif
}

typedef uint64_t (ABI *LevelSize)(void *level);
static LevelSize native_level_size;

static uint64_t ABI level_size(void *level) {
    return native_level_size(level) + level_extra;
}

static int writable(void *address, size_t length) {
#ifdef _WIN32
    DWORD old;
    return VirtualProtect(address, length, PAGE_EXECUTE_READWRITE, &old) != 0;
#else
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    void *start = (void *)((uintptr_t)address & ~(uintptr_t)(page - 1));
    return !mprotect(start, (size_t)((unsigned char *)address + length - (unsigned char *)start),
                     PROT_READ | PROT_WRITE | PROT_EXEC);
#endif
}

static void jump(unsigned char *at, const void *target) {
    memcpy(at, "\xff\x25\0\0\0\0", 6);
    memcpy(at + 6, &target, 8);
}

/* The game makes "String" itself, before it reads memoryconfiguration.igz, with a size that is in its code (0x1bbbb1b):
 * mov ecx,25000 KiB; lea rsi,[r14+0x28]; mov edx,3 (the pool's number) */
static void larger_texts(unsigned char *image, size_t size) {
    static const unsigned char code[] = {0xb9,0x00,0xa0,0x86,0x01,0x49,0x8d,0x76,0x28,0xba,0x03,0x00,0x00,0x00};
    const char *asked = getenv("BB_TEXT_POOL_MB");
    const uint32_t here = asked && *asked ? (uint32_t)strtoul(asked, NULL, 10) & 1023 : TEXT_POOL_HERE + (uint32_t)(RUNTIME_MEMORY_TEXTS >> 20), bytes = here << 20;
    if (here <= 24) return;
    unsigned char *found = NULL;
    for (size_t at = 0x1b00000; at + sizeof code <= size && at < 0x1d00000; ++at)
        if (image[at] == code[0] && !memcmp(image + at, code, sizeof code)) {
            if (found) return;
            found = image + at;
        }
    if (!found || !writable(found, sizeof code)) {
        puts("Memory: the game's texts keep the console's size");
        return;
    }
    memcpy(found + 1, &bytes, sizeof bytes);
    printf("Memory: %u MiB for the game's texts, not 24\n", (unsigned)here);
}

/* Before the game's modules start: the first of them takes the block. */
void runtime_memory_pools_start(unsigned char *image, size_t size, int pro) {
    static const unsigned char prologue[14] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x50};
    /* at +0x20 of the block's function: cmp qword [rip+d],0 (its size, when already chosen); at +0x3d: mov ecx,3892 MiB */
    static const unsigned char sized[] = {0xb9,0x00,0x00,0x40,0xf3,0x85,0xc0,0x48,0x8d,0x91,0x00,0x00,0x80,0x06};
    const uint64_t extra = runtime_memory_extra();
    if (!extra) return;
    unsigned char *block = NULL;
    for (size_t at = 0x14fff20; at <= 0x14fff30 && size > 0x1500000; at += 0x10)
        if (!memcmp(image + at + 0x3d, sized, sizeof sized) && !memcmp(image + at + 0x20, "\x48\x83\x3d", 3)) block = image + at;
    /* 0xad3de0: push rbp; mov rbp,rsp; mov rcx,[rdi+0x30]; mov rax,[rip+d]; mov rsi,[rcx+0x10]; mov rdi,rax; call */
    static const unsigned char level_code[] = {0x55,0x48,0x89,0xe5,0x48,0x8b,0x4f,0x30,0x48,0x8b,0x05};
    static const unsigned char level_next[] = {0x48,0x8b,0x71,0x10,0x48,0x89,0xc7,0xe8};
    if (!block || memcmp(image + OPEN_POOL, prologue, sizeof prologue) || size <= LEVEL_SIZE + 64 ||
        memcmp(image + LEVEL_SIZE, level_code, sizeof level_code) || memcmp(image + LEVEL_SIZE + 15, level_next, sizeof level_next)) {
        puts("Memory: not this game's code; the pools keep the console's sizes");
        return;
    }
    int32_t displacement;
    memcpy(&displacement, block + 0x23, sizeof displacement);
    unsigned char *chosen = block + 0x28 + displacement;
    if (chosen < image || chosen + 8 > image + size) return;
#ifdef _WIN32
    unsigned char *stub = VirtualAlloc(NULL, 96, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
#else
    unsigned char *stub = mmap(NULL, 96, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stub == MAP_FAILED) stub = NULL;
#endif
    if (!stub || !writable(image + OPEN_POOL, sizeof prologue) || !writable(image + LEVEL_SIZE, 15)) return;
    all_pools = extra >= RUNTIME_MEMORY_ALL_EXTRA && !RUNTIME_MEMORY_TRACKS;
    level_extra = all_pools ? MIB(1536) - LEVEL_POOL : extra - RUNTIME_MEMORY_CROSSWORLD - RUNTIME_MEMORY_TEXTS - RUNTIME_MEMORY_TEMPORARY;
    /* push rbp; mov rbp,rsp; mov rcx,[rdi+0x30] are copied; mov rax,[rip+d] becomes mov rax,imm64; mov rax,[rax] */
    int32_t data;
    memcpy(&data, image + LEVEL_SIZE + 11, sizeof data);
    const uint64_t global = (uint64_t)(uintptr_t)(image + LEVEL_SIZE + 15) + (uint64_t)(int64_t)data;
    unsigned char *level_stub = stub + 32;
    memcpy(level_stub, image + LEVEL_SIZE, 8);
    memcpy(level_stub + 8, "\x48\xb8", 2);
    memcpy(level_stub + 10, &global, 8);
    memcpy(level_stub + 18, "\x48\x8b\x00", 3);
    jump(level_stub + 21, image + LEVEL_SIZE + 15);
    native_level_size = (LevelSize)level_stub;
    jump(image + LEVEL_SIZE, (void *)level_size);
    memcpy(stub, image + OPEN_POOL, sizeof prologue);
    jump(stub + sizeof prologue, image + OPEN_POOL + sizeof prologue);
    native_open_pool = (OpenPool)stub;
    jump(image + OPEN_POOL, (void *)open_pool);
    larger_texts(image, size);
#ifdef _WIN32
    FlushInstructionCache(GetCurrentProcess(), NULL, 0);
#endif
    const uint64_t bytes = (pro ? MIB(3996) : MIB(3892)) + extra;
    memcpy(chosen, &bytes, sizeof bytes);
    printf("Memory: %u MiB more for the game (a level has %u MiB, not %u)\n", (unsigned)(extra >> 20),
           (unsigned)((LEVEL_POOL + level_extra) >> 20), 940u);
}
