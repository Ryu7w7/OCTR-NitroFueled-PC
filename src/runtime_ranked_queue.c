/* Ranked search in the background (27/11: Ranked searches in the background; meanwhile the player
 * plays anything but public matchmaking: private rooms, time trial, races with bots). The Online menu's button
 * (OCTR_RANKED_QUEUE_BUTTON, scripts/online_mode.py) and the Ranked mode chosen after it put the player in the
 * server's queue (ryunet-server-eos ranked_queue.go, /ryunet/ranked-queue): a thread of its own asks every few
 * seconds, the overlay shows "BUSCANDO PARTIDA RANKED · 5/6" on top (bbport_overlay.cpp RankedQueueBanner), and
 * when the mode's players (in rooms, searching or waiting here) reach its minimum the server says "go" with the
 * fullest room (or a searching player). After a 5 s countdown on the banner the game starts the Ranked search for
 * that room by itself, from whatever the player is doing (runtime_public_itemless_ranked_direct: the match manager's
 * own matchmaking; 28/11: the room loads directly, not a script through the menus; an
 * invitation to the room's host is refused for public rooms).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "runtime.h"
#include "runtime_http.h"
#include "runtime_np_online.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void runtime_public_itemless_ranked_go(int mode, uint64_t room);   /* runtime_public_itemless.c */
void runtime_public_itemless_ranked_direct(int mode, uint64_t room);   /* runtime_public_itemless.c */
int runtime_public_match_active(void);
int runtime_ranked_selected(void);

enum { QUEUE_OFF, QUEUE_WAITING, QUEUE_GO };
static int queue_state, queue_mode, queue_count, queue_needed, queue_thread_running, queue_joined;
static uint64_t queue_room, queue_go_ms, queue_started_ms;
static char queue_host[17];   /* the room's host (go), joined as an accepted invitation */
#define QUEUE_COUNTDOWN_MS 5000u   /* 01/12, the user: 5 s instead of 10 */
#define QUEUE_JOIN_COUNTDOWN_MS 3000u   /* Discord's Join: the player has just asked for that room */
static unsigned queue_countdown_ms = QUEUE_COUNTDOWN_MS;
static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;
static int queue_generation;   /* a leave or a new join: an older thread's answers are dropped */

static uint64_t queue_clock_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static int field(const char *body, const char *key) {
    const char *p = strstr(body, key);
    return p ? atoi(p + strlen(key)) : -1;
}

static void *queue_worker(void *arg) {
    const int generation = (int)(intptr_t)arg;
    int first = 1, failures = 0;
    for (;;) {
        pthread_mutex_lock(&queue_lock);
        const int stop = generation != queue_generation || queue_state != QUEUE_WAITING;
        const int mode = queue_mode;
        pthread_mutex_unlock(&queue_lock);
        if (stop) break;
        char target[160], body[256] = "";
        const char *me = runtime_np_get_online_name();
        /* ?name=: the server's signedOwner checks the signature against it (without it: "bad_request", 27/11) */
        snprintf(target, sizeof target, "/ryunet/ranked-queue?action=%s&mode=%d&name=%s", first ? "join" : "poll", mode,
                 me ? me : "");
        const int status = runtime_ryunet_request("GET", target, body, sizeof body);
        pthread_mutex_lock(&queue_lock);
        if (generation != queue_generation) { pthread_mutex_unlock(&queue_lock); break; }
        if (status == 200 && !strncmp(body, "ok\n", 3)) {
            failures = 0;
            first = !!strstr(body, "state=none");   /* the server forgot us (a restart): join again */
            queue_joined = 1;
            const int count = field(body, "count="), needed = field(body, "needed=");
            if (count >= 0) queue_count = count;
            if (needed > 0) queue_needed = needed;
            if (strstr(body, "state=go")) {
                const char *room = strstr(body, "room=");
                queue_room = room ? strtoull(room + 5, NULL, 10) : 0;
                queue_host[0] = 0;
                const char *host = strstr(body, "host=");
                if (host) {
                    size_t n = 0;
                    host += 5;
                    while (n < sizeof queue_host - 1 && host[n] && host[n] != '\n' && host[n] != '\r') {
                        queue_host[n] = host[n];
                        ++n;
                    }
                    queue_host[n] = 0;
                }
                queue_state = QUEUE_GO;
                queue_countdown_ms = QUEUE_COUNTDOWN_MS;
                queue_go_ms = queue_clock_ms();
                printf("Ranked queue: the server says go (%d/%d, room %llu)\n", queue_count, queue_needed,
                       (unsigned long long)queue_room);
            }
        } else if (status == 200 && !strncmp(body, "no\n", 3)) {
            printf("Ranked queue: refused (%s)\n", strstr(body, "banned") ? "banned from Ranked" :
                   strstr(body, "no_account") ? "no Discord or Steam account linked" : "bad request");
            queue_state = QUEUE_OFF;
        } else if (++failures == 5) {
            printf("Ranked queue: the server does not answer (HTTP %d); still trying\n", status);
        }
        pthread_mutex_unlock(&queue_lock);
        for (int i = 0; i < 40; ++i) {   /* 4 s, a leave stops it sooner */
            struct timespec pause = {0, 100 * 1000 * 1000};
            nanosleep(&pause, NULL);
            pthread_mutex_lock(&queue_lock);
            const int gone = generation != queue_generation || queue_state != QUEUE_WAITING;
            pthread_mutex_unlock(&queue_lock);
            if (gone) break;
        }
    }
    pthread_mutex_lock(&queue_lock);
    if (generation == queue_generation) queue_thread_running = 0;
    pthread_mutex_unlock(&queue_lock);
    return NULL;
}

static void *queue_leave_worker(void *arg) {
    char target[160], body[64] = "";
    const char *me = runtime_np_get_online_name();
    snprintf(target, sizeof target, "/ryunet/ranked-queue?action=leave&mode=%d&name=%s", (int)(intptr_t)arg, me ? me : "");
    runtime_ryunet_request("GET", target, body, sizeof body);
    return NULL;
}

static void detached(void *(*fn)(void *), void *arg) {
    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_create(&thread, &attr, fn, arg);
    pthread_attr_destroy(&attr);
}

/* On when the server says so (01/12: its live setting RYUNET_RANKED_QUEUE, asked with action=status once a
 * minute, so it is turned on and off there without a new client; a server without it answers bad_request: off).
 * BB_RANKED_QUEUE=1 / =0 forces it either way. The overlay hides its Ranked page when it is off. */
static int queue_server_on;
static void *queue_status_worker(void *arg) {
    (void)arg;
    for (;;) {
        char body[128] = "";
        const int status = runtime_ryunet_request("GET", "/ryunet/ranked-queue?action=status", body, sizeof body);
        /* only an answer changes it: a failed request (the test server's link drops now and then, 02/12) keeps the
         * last one; a server without the endpoint answers bad_request: off */
        const int answered = status >= 200 && status < 500;
        const int on = answered ? status == 200 && !strncmp(body, "ok\n", 3) && strstr(body, "enabled=1") != NULL
                                : __atomic_load_n(&queue_server_on, __ATOMIC_SEQ_CST);
        if (on != __atomic_exchange_n(&queue_server_on, on, __ATOMIC_SEQ_CST))
            printf("Ranked queue: the server has the background search %s\n", on ? "on" : "off");
        struct timespec wait = { status == 200 ? 60 : 15, 0 };
        nanosleep(&wait, NULL);
    }
    return NULL;
}
int runtime_ranked_queue_available(void) {
    static int forced = -2, asking;
    if (forced == -2) {
        const char *env = getenv("BB_RANKED_QUEUE");
        forced = env && env[0] == '1' ? 1 : env && env[0] == '0' ? 0 : -1;
    }
    if (forced >= 0) return forced;
    if (!__atomic_exchange_n(&asking, 1, __ATOMIC_SEQ_CST)) detached(queue_status_worker, NULL);
    return __atomic_load_n(&queue_server_on, __ATOMIC_SEQ_CST);
}

/* The Ranked mode chosen after the Online menu's background button (0 Normal, 1 Itemless). */
void runtime_ranked_queue_join(int mode) {
    if (!runtime_ranked_queue_available()) return;
    pthread_mutex_lock(&queue_lock);
    ++queue_generation;
    queue_state = QUEUE_WAITING;
    queue_mode = mode & 1;
    queue_count = 1;
    queue_needed = 0;
    queue_room = 0;
    queue_joined = 0;
    queue_started_ms = queue_clock_ms();
    queue_thread_running = 1;
    const int generation = queue_generation;
    pthread_mutex_unlock(&queue_lock);
    printf("Ranked queue: searching Ranked %s in the background\n", mode ? "Itemless" : "Normal");
    detached(queue_worker, (void *)(intptr_t)generation);
}

/* Discord's Join (runtime_public_itemless.c discord_join_tick): the match is ready at once, in the room asked for
 * (0: any of that mode). The banner, its countdown, the entry and the menu's Cancel are the background search's; a
 * background search under way gives way to it (its thread ends with the new generation). */
void runtime_ranked_queue_discord(int mode, uint64_t room) {
    pthread_mutex_lock(&queue_lock);
    ++queue_generation;
    queue_mode = mode & 1;
    queue_count = queue_needed = 0;
    queue_room = room;
    queue_host[0] = 0;
    queue_countdown_ms = QUEUE_JOIN_COUNTDOWN_MS;
    queue_started_ms = queue_go_ms = queue_clock_ms();
    queue_state = QUEUE_GO;
    pthread_mutex_unlock(&queue_lock);
}

void runtime_ranked_queue_leave(const char *why) {
    pthread_mutex_lock(&queue_lock);
    const int was = queue_state, mode = queue_mode;
    ++queue_generation;
    queue_state = QUEUE_OFF;
    pthread_mutex_unlock(&queue_lock);
    if (was == QUEUE_OFF) return;
    printf("Ranked queue: left (%s)\n", why ? why : "?");
    detached(queue_leave_worker, (void *)(intptr_t)mode);
}

/* 0 off, 1 waiting, 2 the match is ready. */
int runtime_ranked_queue_state(void) { return __atomic_load_n(&queue_state, __ATOMIC_SEQ_CST); }

/* Every frame on the game's thread (runtime_public_itemless_poll_ranked_request). */
void runtime_ranked_queue_tick(void) {
    static int steered, steered_generation;
    pthread_mutex_lock(&queue_lock);
    const int state = queue_state, mode = queue_mode, generation = queue_generation;
    const unsigned countdown = queue_countdown_ms;
    const uint64_t room = queue_room, go = queue_go_ms;
    pthread_mutex_unlock(&queue_lock);
    /* A Ranked search of the player's own started (Online > Ranked > Go to lobby, or the room it was sent to): out
     * of the queue, waiting or ready, so it is not counted twice. */
    if (state != QUEUE_OFF && runtime_public_match_active() && runtime_ranked_selected()) {
        runtime_ranked_queue_leave("the Ranked search started");
        steered = 0;
        return;
    }
    if (state != QUEUE_GO) { steered = 0; return; }
    if (generation != steered_generation) { steered = 0; steered_generation = generation; }   /* another go */
    if (!steered && queue_clock_ms() - go >= countdown) {
        steered = 1;
        char host[sizeof queue_host];
        pthread_mutex_lock(&queue_lock);
        memcpy(host, queue_host, sizeof host);
        pthread_mutex_unlock(&queue_lock);
        printf("Ranked queue: going into room %llu (host %s)" "\n", (unsigned long long)room, host[0] ? host : "-");
        runtime_public_itemless_ranked_direct(mode, room);
    }
    if (queue_clock_ms() - go > 120000) runtime_ranked_queue_leave("the match was not joined within 2 minutes");
}

/* The overlay's banner texts, in the game's language (runtime_text, the lang folder JSON), as its notices are: 0 when
 * there is nothing to show. The overlay adds the pulsing dots. */
const char *runtime_text(const char *english);
int runtime_ranked_queue_banner(int *state, int *mode, int *count, int *needed, int *seconds);
int runtime_ranked_queue_banner_text(char *title, size_t title_size, char *detail, size_t detail_size) {
    int state = 0, mode = 0, count = 0, needed = 0, seconds = 0;
    if (!runtime_ranked_queue_banner(&state, &mode, &count, &needed, &seconds)) return 0;
    const char *kind = runtime_text(mode ? "Itemless" : "Normal");
    if (state == QUEUE_GO) {
        snprintf(title, title_size, "%s", runtime_text("RANKED MATCH READY!"));
        const int left = (int)(__atomic_load_n(&queue_countdown_ms, __ATOMIC_RELAXED) / 1000) - seconds;
        if (left > 0) snprintf(detail, detail_size, runtime_text("Entering the room in %d s"), left);
        else snprintf(detail, detail_size, "%s", runtime_text("Entering the Ranked room..."));
    } else {
        snprintf(title, title_size, "%s", runtime_text("SEARCHING FOR A RANKED MATCH"));
        if (needed > 0)
            snprintf(detail, detail_size, "%s %d/%d  \xC2\xB7  %s", runtime_text("Waiting for players"), count, needed, kind);
        else
            snprintf(detail, detail_size, "%s", kind);
    }
    return state;
}

/* For the overlay: 0 nothing to show; else state (1 waiting, 2 ready), mode, count, needed and the seconds
 * since the search began (waiting) or since it was ready. */
int runtime_ranked_queue_banner(int *state, int *mode, int *count, int *needed, int *seconds) {
    pthread_mutex_lock(&queue_lock);
    const int s = queue_state;
    if (state) *state = s;
    if (mode) *mode = queue_mode;
    if (count) *count = queue_count;
    if (needed) *needed = queue_needed;
    if (seconds) *seconds = (int)((queue_clock_ms() - (s == QUEUE_GO ? queue_go_ms : queue_started_ms)) / 1000);
    pthread_mutex_unlock(&queue_lock);
    return s != QUEUE_OFF;
}

/* "Reserved..." rows in a Ranked room (02/12, the user: the room's players did not know that others wait in the
 * background, while its empty rows said "Waiting on player..."). While the game asks (runtime_online_mode.c, every
 * frame in a Ranked room still filling), a thread asks the server every 4 s how many players of each mode wait in
 * the background (/ryunet/ranked-queue?action=waiting, counts only); that many empty rows read "Reserved...".
 * It stops 10 s after the game last asked. */
static int reserved_running, reserved_counts[2];
static uint64_t reserved_asked_ms;
static void *reserved_worker(void *arg) {
    (void)arg;
    for (;;) {
        if (queue_clock_ms() - __atomic_load_n(&reserved_asked_ms, __ATOMIC_SEQ_CST) > 10000) {
            __atomic_store_n(&reserved_counts[0], 0, __ATOMIC_SEQ_CST);
            __atomic_store_n(&reserved_counts[1], 0, __ATOMIC_SEQ_CST);
            __atomic_store_n(&reserved_running, 0, __ATOMIC_SEQ_CST);
            return NULL;
        }
        char body[128] = "";
        const int status = runtime_ryunet_request("GET", "/ryunet/ranked-queue?action=waiting", body, sizeof body);
        const int ok = status == 200 && !strncmp(body, "ok\n", 3);
        /* a failed request keeps the counts (the rows went "Reserved..." -> "Waiting on player..." and back, 02/12);
         * three in a row (12 s) clear them */
        static int failures;
        if (!ok && ++failures < 3) {
            struct timespec retry = { 4, 0 };
            nanosleep(&retry, NULL);
            continue;
        }
        if (ok) failures = 0;
        for (int mode = 0; mode < 2; ++mode) {
            const int n = ok ? field(body, mode ? "waiting1=" : "waiting0=") : 0;
            const int before = __atomic_exchange_n(&reserved_counts[mode], n > 0 ? n : 0, __ATOMIC_SEQ_CST);
            if (before != (n > 0 ? n : 0))
                printf("Ranked queue: %d player(s) of the %s mode wait in the background (rows \"Reserved...\")\n",
                       n > 0 ? n : 0, mode ? "Itemless" : "Normal");
        }
        struct timespec wait = { 4, 0 };
        nanosleep(&wait, NULL);
    }
}
int runtime_ranked_queue_reserved(int mode) {
    if (mode < 0 || mode > 1) return 0;
    __atomic_store_n(&reserved_asked_ms, queue_clock_ms(), __ATOMIC_SEQ_CST);
    if (!__atomic_exchange_n(&reserved_running, 1, __ATOMIC_SEQ_CST)) detached(reserved_worker, NULL);
    return __atomic_load_n(&reserved_counts[mode], __ATOMIC_SEQ_CST);
}
