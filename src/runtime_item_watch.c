#define _GNU_SOURCE
/* The items of an online race as this game sees them (runtime_item_watch.h). The recorder feeds it (runtime_replay.c). */
#include "runtime_item_watch.h"
#include "runtime_replay.h"
#include "runtime_http.h"
#include "runtime_np_online.h"
#include "runtime.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int strong(int type) { return type == ITEM_WATCH_MASK || type == 5 || type == 7; }
static uint8_t place_bit(int place) { return place >= 1 && place <= 8 ? (uint8_t)(1u << (place - 1)) : 0; }

void item_watch_use(struct item_watch *w, int racer, int type, int place, float at) {
    if (racer < 0 || racer >= ITEM_WATCH_RACERS || type < 0 || type >= ITEM_WATCH_TYPES) return;
    struct item_watch_racer *r = &w->racer[racer];
    if (r->uses < ITEM_WATCH_USES) r->at[r->uses] = at, r->type[r->uses] = (int8_t)type;
    if (r->uses < UINT16_MAX) r->uses++, r->by_type[type]++;
    r->held |= place_bit(place);
    if (strong(type)) {
        if (r->strong_count < ITEM_WATCH_STRONG) {
            r->strong[r->strong_count].type = (int8_t)type;
            r->strong[r->strong_count].held = r->held;
            r->strong[r->strong_count++].at = at;
        }
        if (r->held && !(r->held & ~7u)) w->urgent = 1;
    }
    if (at < 1.5f) w->urgent = 1;
    r->held = 0;
}

void item_watch_frame(struct item_watch *w, int racer, int mask_on, int place, float at, float dt) {
    if (racer < 0 || racer >= ITEM_WATCH_RACERS || !(dt > 0.0f)) return;
    struct item_watch_racer *r = &w->racer[racer];
    r->watched += dt;
    r->held |= place_bit(place);
    if (!mask_on) {
        r->mask_run = 0.0f;
        return;
    }
    if (!r->mask_seen) r->mask_seen = 1, r->mask_first = at;
    r->mask_total += dt;
    r->mask_run += dt;
    if (r->mask_run > r->mask_longest) r->mask_longest = r->mask_run;
    if (r->mask_run > 20.0f && r->mask_run - dt <= 20.0f) w->urgent = 1;
}

int item_watch_burst(const struct item_watch_racer *r, float window, int picks) {
    float at[ITEM_WATCH_USES], last[2] = {-1000.0f, -1000.0f};
    int n = 0, best = 0;
    const int uses = r->uses < ITEM_WATCH_USES ? r->uses : ITEM_WATCH_USES;
    for (int i = 0, from = 0; i < uses; i++) {
        const int type = r->type[i];
        if (picks && type <= 1) {               /* 0 bomb, 1 missile: they come in threes too */
            const int same = r->at[i] - last[type] < 12.0f;
            last[type] = r->at[i];
            if (same) continue;
        }
        at[n++] = r->at[i];
        while (at[n - 1] - at[from] > window) from++;
        if (n - from > best) best = n - from;
    }
    return best;
}

/* A nickname as the server registers them: anything else is not reported */
static int nickname(const char *s) {
    size_t n = 0;
    for (; s[n]; n++)
        if (!isalnum((unsigned char)s[n]) && s[n] != '_' && s[n] != '-') return 0;
    return n >= 3 && n <= 16;
}

/* ---- offline-only options of the game: they stay off in online races ---- */
#define CODES_AT(object, offset, type) (*(type *)((char *)(object) + (offset)))
enum { CODES_GAME = 0x2acde48, CODES_SIZE = 0xa8 };
static struct {
    unsigned char *image;
    const unsigned char *function;
    unsigned char copy[CODES_SIZE];
    int racing, cleared, changed;
    unsigned frames;
} codes;

static int codes_state(void) { return (codes.cleared > 1) | codes.changed << 1; }

void item_watch_codes_start(unsigned char *image, size_t size) {
    /* push rbp ... mov ebx, esi; mov r14, rdi; call; mov r15d, [rax + 0x144]; mov rdi, r14; mov esi, ebx; call */
    static const unsigned char HEAD[15] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x89, 0xf3, 0x49, 0x89, 0xfe};
    static const unsigned char STATE[7] = {0x44, 0x8b, 0xb8, 0x44, 0x01, 0x00, 0x00};
    static const unsigned char LOCAL_ONLY[7] = {0x41, 0x83, 0xff, 0x08, 0x0f, 0x94, 0xc0};     /* cmp r15d, 8; sete al */
    static const size_t SITES[2] = {0xfcdf10, 0xfcdf00};       /* USA and EU 1.21 */
    memset(&codes, 0, sizeof codes);
    if (size < 0x2bee66d) return;
    codes.image = image;
    for (int i = 0; i < 2 && !codes.function; i++) {
        const unsigned char *at = image + SITES[i];
        if (!memcmp(at, HEAD, sizeof HEAD) && !memcmp(at + 0x14, STATE, sizeof STATE)) codes.function = at;
    }
    if (!codes.function) return;
    memcpy(codes.copy, codes.function, sizeof codes.copy);
    codes.changed = memcmp(codes.copy + 0x4d, LOCAL_ONLY, sizeof LOCAL_ONLY) != 0;
}

void item_watch_codes_tick(int online_race) {
    if (!codes.image) return;
    if (!online_race) {
        codes.racing = 0;
        return;
    }
    if (!codes.racing) codes.racing = 1, codes.cleared = 0, codes.frames = 0;
    void *game = CODES_AT(codes.image, CODES_GAME, void *);
    void *set = game ? CODES_AT(game, 0xda8, void *) : 0;
    volatile uint32_t *bits = set && CODES_AT(set, 0xc, int32_t) == 1 ? CODES_AT(set, 0x20, uint32_t *) : 0;
    if (bits && *bits) {
        *bits = 0;
        /* the first time they may be left on from offline play */
        if (codes.cleared < 1000 && (codes.frames || !codes.cleared)) codes.cleared++;
    } else if (!codes.cleared) codes.cleared = 1;
    if (codes.function && codes.frames++ % 120 == 0 && memcmp(codes.copy, codes.function, sizeof codes.copy)) codes.changed = 1;
    else if (!codes.function) codes.frames++;
}

size_t item_watch_json(char *out, size_t size, const struct item_watch *w, const struct rr_header *header, int private_room) {
    size_t used = 0;
    int others = 0, written = 0;
#define PUT(...) do { if (used < size) used += (size_t)snprintf(out + used, size - used, __VA_ARGS__); } while (0)
    char track[sizeof header->level];
    size_t t = 0;
    for (; t + 1 < sizeof track && header->level[t]; t++)
        track[t] = (char)(isalnum((unsigned char)header->level[t]) ? tolower((unsigned char)header->level[t]) : '_');
    track[t] = 0;
    PUT("{\"v\":1,\"private\":%s,\"mode\":%d,\"laps\":%d,\"track\":\"%s\",\"codes\":%d,\"racers\":[",
        private_room ? "true" : "false", header->mode, header->laps, track, codes_state());
    for (int i = 0; i < ITEM_WATCH_RACERS; i++) {
        const struct rr_racer *who = &header->racer[i];
        const struct item_watch_racer *r = &w->racer[i];
        char name[sizeof who->name + 1];
        snprintf(name, sizeof name, "%.*s", (int)sizeof who->name, who->name);
        if ((who->kind != RR_LOCAL && who->kind != RR_REMOTE) || !nickname(name)) continue;
        others += who->kind == RR_REMOTE;
        PUT("%s{\"name\":\"%s\",\"self\":%s,\"pos\":%d,\"secs\":%.1f,\"first\":%.1f,\"burst\":%d,\"picks\":%d,\"items\":[",
            written++ ? "," : "", name, who->kind == RR_LOCAL ? "true" : "false", who->finished, (double)r->watched,
            r->uses ? (double)r->at[0] : -1.0, item_watch_burst(r, 10.0f, 0), item_watch_burst(r, 10.0f, 1));
        for (int k = 0; k < ITEM_WATCH_TYPES; k++) PUT("%s%d", k ? "," : "", r->by_type[k]);
        PUT("],\"mask\":{\"total\":%.1f,\"longest\":%.1f,\"first\":%.1f},\"strong\":[", (double)r->mask_total,
            (double)r->mask_longest, r->mask_seen ? (double)r->mask_first : -1.0);
        for (int k = 0; k < r->strong_count; k++)
            PUT("%s[%d,%d,%d]", k ? "," : "", r->strong[k].type, r->strong[k].held, (int)r->strong[k].at);
        PUT("]}");
    }
    PUT("]}");
#undef PUT
    return others && used < size ? used : 0;
}

struct item_watch_letter { size_t size; char body[8192]; };

static void *sender(void *arg) {
    struct item_watch_letter *letter = arg;
    const char *me = runtime_np_get_online_name();
    if (me && nickname(me)) {
        char target[96], *reply = NULL;
        size_t size = 0;
        snprintf(target, sizeof target, "/ryunet/race-items?name=%s", me);
        runtime_ryunet_transfer("POST", target, letter->body, letter->size, &reply, &size, 1024);
        free(reply);
    }
    free(letter);
    return NULL;
}

static void post(const struct item_watch *w, const struct rr_header *header) {
    struct item_watch_letter *letter = malloc(sizeof *letter);
    if (!letter) return;
    letter->size = item_watch_json(letter->body, sizeof letter->body, w, header, runtime_online_mode_in_private());
    if (!letter->size) {
        free(letter);
        return;
    }
    const char *log = getenv("BB_ITEM_WATCH_LOG");
    if (log && *log == '1') {
        printf("Items seen: %s\n", letter->body);
        fflush(stdout);
    }
    pthread_t thread;
    if (pthread_create(&thread, NULL, sender, letter) == 0) pthread_detach(thread);
    else free(letter);
}

void item_watch_tick(struct item_watch *w, const struct rr_header *header) {
    if (codes_state() && !w->sent) w->urgent = 1;
    if (!w->urgent || w->sent >= ITEM_WATCH_EARLY_SENDS || header->no_crates || header->go_time < 0.0f ||
        (w->sent && header->duration - w->sent_at < 10.0f)) return;
    w->urgent = 0;
    w->sent++;
    w->sent_at = header->duration;
    post(w, header);
}

void item_watch_end(const struct item_watch *w, const struct rr_header *header) {
    if (header->no_crates || header->go_time < 0.0f || header->duration - header->go_time < 20.0f) return;
    post(w, header);
}
