/* Tacho: a free camera to watch races with, in a replay, a friend's live race (the same player, runtime_replay_play.c)
 * and Elimination mode once the local player is out (runtime_elimination.c).
 *
 * The game's own debug camera (CDebugCamera, ToggleFreecam) needs the debug menus; this one uses the race camera: the
 * three modes watch with the kart camera, whose update (0xc890c0, hooked in runtime_elimination.c) ends with its place at
 * +0x100 (x, y, z; z up) and its angles at +0x10c (roll; pitch, positive down; yaw = atan2 of the direction it looks
 * in). While the free camera is on, ours go there; off, the game's next update has the racer's view again.
 *
 * R3 on / off. Left stick moves, right stick looks, R2 / L2 up / down, Cross faster, Circle slower, L3 goes along with
 * the racer watched. It moves in real time, so it also works with the replay paused, slow or fast.
 *
 * Takes for a track's intro fly-over (tools/flyby_take.py makes its cameras from them): with the free camera on, the
 * touchpad's click (Select / Back, Tab on the keyboard) starts and stops a take. Each one is a text file beside the
 * saves, flyby_<level>_<date>.txt: a line per camera update, "t x y z roll pitch yaw" (seconds from the take's start;
 * the camera's place and angles as the game has them at +0x100 / +0x10c).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "runtime_replay_internal.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

int runtime_elimination_watching(void);
int runtime_replay_hud_off(void);
int bbgpu_overlay_captures_input(void);
void *runtime_replay_kart_camera(void);
void *runtime_replay_watched_kart(void);
const char *runtime_file_progress_dir(void);
__attribute__((weak)) void bbgpu_notify(const char *, const char *, const char *, int, const void *, uint64_t);

enum { L3 = 0x2, R3 = 0x4, L2 = 0x100, R2 = 0x200, CIRCLE = 0x2000, CROSS = 0x4000, TOUCHPAD = 0x100000 };
#define SPEED 2200.0f               /* units a second (a kart without boosts: 2400) */

static struct { int on, follow, seeded; float at[3], speed[3], turn[2], yaw, pitch, kart[3]; } F;
static int shown_on, shown_follow, watching;    /* for the overlay */
static double changed;

static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec * 1e-9;
}

static void told(void) {
    __atomic_store_n(&shown_on, F.on, __ATOMIC_RELAXED);
    __atomic_store_n(&shown_follow, F.follow, __ATOMIC_RELAXED);
    changed = seconds();
}

int runtime_free_camera_on(void) { return __atomic_load_n(&shown_on, __ATOMIC_RELAXED); }

/* ---- takes ---- */
static FILE *take;
static double take_start;
static int take_lines;
static char take_name[96];
static float take_seconds_shown;    /* for the overlay */

/* 1 while a take is recorded, and its seconds so far (any thread) */
int runtime_free_camera_recording(float *seconds_so_far) {
    if (!take) return 0;
    if (seconds_so_far) __atomic_load(&take_seconds_shown, seconds_so_far, __ATOMIC_RELAXED);
    return 1;
}

static void take_notice(const char *what, const char *detail) {
    printf("Free camera: %s %s\n", what, detail);
    fflush(stdout);
    if (bbgpu_notify) bbgpu_notify("Flyby", what, detail, 7, NULL, 0);
}

static void take_stop(void) {
    if (!take) return;
    fclose(take);
    take = NULL;
    char detail[160];
    snprintf(detail, sizeof detail, "%s (%.1f s, %d)", take_name, (double)take_seconds_shown, take_lines);
    take_notice("take saved", detail);
}

static void take_begin(void) {
    const char *level = rr_current_level(), *base = level ? strrchr(level, '/') : 0;
    base = base ? base + 1 : level ? level : "track";
    char clean[48];
    size_t n = 0;
    for (; *base && n + 1 < sizeof clean; base++)
        clean[n++] = (*base >= 'a' && *base <= 'z') || (*base >= 'A' && *base <= 'Z') || (*base >= '0' && *base <= '9') || *base == '_' ? *base : '_';
    clean[n] = 0;
    const time_t now = time(NULL);
    struct tm tm;
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    snprintf(take_name, sizeof take_name, "flyby_%s_%04d%02d%02d-%02d%02d%02d.txt", clean, tm.tm_year + 1900, tm.tm_mon + 1,
             tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    char path[900];
    snprintf(path, sizeof path, "%s/%s", runtime_file_progress_dir(), take_name);
    if (!(take = fopen(path, "w"))) {
        take_notice("could not write", path);
        return;
    }
    fprintf(take, "# OCTR flyby take: level %s\n# t x y z roll pitch yaw\n", level ? level : "?");
    take_start = seconds(), take_lines = 0;
    float zero = 0.0f;  /* the generic forms: GCC takes no float in the _n ones */
    __atomic_store(&take_seconds_shown, &zero, __ATOMIC_RELAXED);
    printf("Free camera: recording %s\n", path);
    take_notice("recording", take_name);
}

/* The overlay's legend (any thread): 1 its buttons, for a few seconds after a change, so the picture stays clean. (R3 is in
 * the replay's own list and in the spectator's.) */
int runtime_free_camera_legend(int *follow) {
    if (!__atomic_load_n(&watching, __ATOMIC_RELAXED)) return 0;
    if (follow) *follow = __atomic_load_n(&shown_follow, __ATOMIC_RELAXED);
    return runtime_free_camera_on() && seconds() - changed < 9.0 && !runtime_replay_hud_off();
}

/* A stick's axis, -1..1, without its centre and finer near it */
static float axis(uint32_t v) {
    float x = ((float)(v & 0xff) - 128.0f) / 127.0f;
    const float a = fabsf(x);
    if (a < 0.12f) return 0.0f;
    const float k = (a - 0.12f) / 0.88f;
    return (x < 0 ? -1.0f : 1.0f) * k * (0.35f + 0.65f * k);
}

/* A stick pressed on its own (let go without the other one: both together are the port's menu) */
static int tapped(uint32_t buttons, uint32_t before, uint32_t which, int *spoiled) {
    if (buttons & (L3 | R3) & ~which) *spoiled = 1;
    if (buttons & which) return 0;
    const int tap = (before & which) && !*spoiled;
    if (!(buttons & (L3 | R3))) *spoiled = 0;
    return tap;
}

/* After each update of a kart camera, on the game's thread (runtime_elimination.c camera_after) */
void runtime_free_camera(unsigned char *camera) {
    const int on = runtime_replay_playing() || runtime_elimination_watching();
    if (on != watching) {
        __atomic_store_n(&watching, on, __ATOMIC_RELAXED);
        memset(&F, 0, sizeof F);
        take_stop();
        told();
    }
    if (!on || camera != runtime_replay_kart_camera()) return;
    float *at = (float *)(camera + 0x100), *angles = (float *)(camera + 0x10c);
    static double last;
    static uint32_t before;
    static int spoiled[2];
    const double now = seconds();
    const float dt = now - last < 0.1 ? (float)(now - last) : 0.0f;
    last = now;
    const int menu = bbgpu_overlay_captures_input();
    const uint32_t buttons = menu ? 0 : runtime_pad_host_buttons();
    const uint32_t left = menu ? 0x8080 : runtime_pad_host_left_stick(), right = menu ? 0x8080 : runtime_pad_host_right_stick();
    if (menu) spoiled[0] = spoiled[1] = 1;
    const int toggle = tapped(buttons, before, R3, &spoiled[0]), follow = tapped(buttons, before, L3, &spoiled[1]);
    const int record = (buttons & ~before & TOUCHPAD) != 0;
    before = buttons;
    if (toggle) {
        const int was = F.on;
        take_stop();
        memset(&F, 0, sizeof F);
        F.on = !was;
        memcpy(F.at, at, sizeof F.at);              /* from the view on screen */
        F.pitch = angles[1], F.yaw = angles[2];
        told();
        printf("Free camera: %s\n", F.on ? "on" : "off");
        fflush(stdout);
    }
    if (!F.on) return;
    if (follow) {
        F.follow = !F.follow, F.seeded = 0;
        const float away = hypotf(hypotf(F.at[0] - at[0], F.at[1] - at[1]), F.at[2] - at[2]);
        if (F.follow && away > 2500.0f) {           /* too far to see the racer: from its own view */
            memcpy(F.at, at, sizeof F.at);
            F.pitch = angles[1], F.yaw = angles[2];
        }
        told();
    }
    const float smooth = 1.0f - expf(-dt / 0.09f);
    const float turn[2] = {-axis(right) * 2.4f, axis(right >> 8) * 1.7f};
    for (int k = 0; k < 2; k++) F.turn[k] += (turn[k] - F.turn[k]) * smooth;
    F.yaw = remainderf(F.yaw + F.turn[0] * dt, 6.2831853f);
    F.pitch = fmaxf(-1.5f, fminf(1.5f, F.pitch + F.turn[1] * dt));
    const float rate = SPEED * (buttons & CROSS ? 4.0f : buttons & CIRCLE ? 0.25f : 1.0f);
    const float ahead = -axis(left >> 8) * rate, side = axis(left) * rate;
    const float c = cosf(F.yaw), s = sinf(F.yaw), level = cosf(F.pitch);
    const float want[3] = {c * level * ahead + s * side, s * level * ahead - c * side,
                           -sinf(F.pitch) * ahead + (!!(buttons & R2) - !!(buttons & L2)) * rate * 0.6f};
    for (int k = 0; k < 3; k++) {
        F.speed[k] += (want[k] - F.speed[k]) * smooth;
        F.at[k] += F.speed[k] * dt;
    }
    void *kart = F.follow ? runtime_replay_watched_kart() : 0;
    if (kart) {                                     /* along with the racer, the next one too when it changes */
        for (int k = 0; k < 3; k++) {
            const float place = RR_AT(kart, 0x20 + 4 * k, float);
            if (F.seeded) F.at[k] += place - F.kart[k];
            F.kart[k] = place;
        }
        F.seeded = 1;
    }
    memcpy(at, F.at, sizeof F.at);
    angles[0] = 0.0f, angles[1] = F.pitch, angles[2] = F.yaw;
    if (record) {
        if (take) take_stop();
        else take_begin();
    }
    if (take) {
        const double t = now - take_start;
        fprintf(take, "%.4f %.3f %.3f %.3f %.5f %.5f %.5f\n", t, at[0], at[1], at[2], angles[0], angles[1], angles[2]);
        take_lines++;
        float shown = (float)t;
        __atomic_store(&take_seconds_shown, &shown, __ATOMIC_RELAXED);
    }
}
