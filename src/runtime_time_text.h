/* A race time as the game writes it now: "M:SS:mmm", or "M:SS:CC" when its own formatter was left as it was
 * (runtime_time_digits.c). For the texts the port writes itself: replay and spectator laps and results, and the
 * online results it corrects. Cut, not rounded, with the game's own arithmetic, so both write the same digits.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef RUNTIME_TIME_TEXT_H
#define RUNTIME_TIME_TEXT_H
#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif
extern int runtime_time_thousandths;    /* 1: the game writes thousandths (runtime_time_digits.c) */
#ifdef __cplusplus
}
#endif

static inline void race_time_text(char *out, size_t size, float seconds) {
    /* (under 100 minutes, so the text always fits 16 bytes) */
    const unsigned whole = seconds > 0.0f ? (seconds < 5999.0f ? (unsigned)seconds : 5999u) : 0u;
    const float rest = seconds > 0.0f && seconds < 5999.0f ? seconds - (float)whole : 0.0f;
    const float scaled = rest * (runtime_time_thousandths ? 1000.0f : 100.0f);
    unsigned part = scaled > 0.0f ? (unsigned)scaled : 0u;
    if (part > 999u) part = 999u;
    if (runtime_time_thousandths) snprintf(out, size, "%u:%02u:%03u", whole / 60u, whole % 60u, part);
    else snprintf(out, size, "%u:%02u:%02u", whole / 60u, whole % 60u, part % 100u);
}

static inline const char *race_time_none(void) { return runtime_time_thousandths ? "--:--:---" : "--:--:--"; }
#endif
