/* Race times with thousandths: "1:25:093" instead of "1:25:09" (09/12: two players showed the same time on
 * the results).
 *
 * The game formats every race time (race HUD, results, Time Trial, leaderboards) with one function, at the
 * same address in the USA and European 1.21 games: 0xe63d30, float seconds -> "M:SS:CC". It takes the
 * hundredths as (seconds - floor) * 100.0 and prints them with %02d (three sites: under ten minutes, over ten
 * minutes in online games, and negative gaps with -100.0). Here the three multiplications are pointed at a
 * 1000.0 (-1000.0) of the game's own read-only constants, next to the 100.0 they used, and the three formats
 * print %03d. The game's data differs between the editions (EU 0x40 lower), so every address is read from
 * the instructions themselves. The caps ("9:59:99", "99:59:99") are kept. BB_TIME_MS=0 keeps the hundredths.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "runtime.h"
#include "runtime_time_text.h"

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

int runtime_time_thousandths;

#define FORMAT_TIME 0xe63d30
#define SEARCH_SPAN 0x40000    /* how far from the 100.0 a 1000.0 is looked for */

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

/* the target of the rip-relative instruction at image+at, length bytes long (its disp32 last) */
static size_t target(const unsigned char *image, size_t at, size_t length) {
    int32_t disp;
    memcpy(&disp, image + at + length - 4, 4);
    return (size_t)((int64_t)at + (int64_t)length + disp);
}

static float float_at(const unsigned char *image, size_t at) {
    float v;
    memcpy(&v, image + at, 4);
    return v;
}

/* the 4-byte aligned float equal to value nearest to image+from (0 when none) */
static size_t nearest(const unsigned char *image, size_t size, size_t from, float value) {
    for (size_t d = 0; d < SEARCH_SPAN; d += 4) {
        if (from >= d && float_at(image, from - d) == value) return from - d;
        if (from + d + 4 <= size && float_at(image, from + d) == value) return from + d;
    }
    return 0;
}

static const struct { size_t at; int negative; } MULS[] = {{0xe63dbd, 0}, {0xe63e4e, 1}, {0xe63ef2, 0}};
static const struct { size_t at; const char *text; } FORMATS[] = {
    {0xe63dc8, "%01d:%02d:%02d"}, {0xe63e58, "-%01d:%02d:%02d"}, {0xe63edb, "%02d:%02d:%02d"}};

void runtime_time_digits_start(unsigned char *image, size_t size) {
    /* push rbp; mov rbp,rsp; push r15; push r14; push r13; push r12; push rbx; sub rsp,0x48 */
    static const unsigned char prologue[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,
                                             0x48,0x83,0xec,0x48};
    static const unsigned char mulss[] = {0xc5,0xfa,0x59,0x05};   /* vmulss xmm0,xmm0,[rip+disp32] */
    static const unsigned char lea_rsi[] = {0x48,0x8d,0x35};       /* lea rsi,[rip+disp32] */
    const char *off = getenv("BB_TIME_MS");
    if (off && off[0] == '0') {
        puts("Race times: hundredths (BB_TIME_MS=0)");
        return;
    }
    if (size < 0x2000000 || memcmp(image + FORMAT_TIME, prologue, sizeof prologue)) {
        puts("Race times: unexpected time formatter (not USA/EU 1.21?); hundredths kept");
        return;
    }
    size_t constant[3], format[3];
    for (int i = 0; i < 3; i++) {
        const float hundred = MULS[i].negative ? -100.0f : 100.0f;
        if (memcmp(image + MULS[i].at, mulss, sizeof mulss)) goto unexpected;
        size_t was = target(image, MULS[i].at, 8);
        if (was + 4 > size || float_at(image, was) != hundred) goto unexpected;
        constant[i] = nearest(image, size, was, hundred * 10.0f);
        if (!constant[i]) goto unexpected;
        if (memcmp(image + FORMATS[i].at, lea_rsi, sizeof lea_rsi)) goto unexpected;
        format[i] = target(image, FORMATS[i].at, 7);
        if (format[i] + 16 > size || strcmp((const char *)image + format[i], FORMATS[i].text)) goto unexpected;
    }
    for (int i = 0; i < 3; i++) {
        unsigned char *last = image + format[i] + strlen(FORMATS[i].text) - 2;   /* the '2' of the last %02d */
        int64_t disp = (int64_t)constant[i] - (int64_t)(MULS[i].at + 8);
        int32_t d32 = (int32_t)disp;
        if (disp != d32 || !writable(image + MULS[i].at + 4, 4) || !writable(last, 1)) {
            puts("Race times: could not patch the time formatter; hundredths kept");
            return;
        }
        memcpy(image + MULS[i].at + 4, &d32, 4);
        *last = '3';
    }
    runtime_time_thousandths = 1;
    printf("Race times: thousandths (M:SS:mmm; 1000.0 at 0x%zx, -1000.0 at 0x%zx)\n", constant[0], constant[1]);
    return;
unexpected:
    puts("Race times: unexpected time formatter (another patch?); hundredths kept");
}
