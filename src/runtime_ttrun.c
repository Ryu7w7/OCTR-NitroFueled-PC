/* Time Trial runs of the leaderboards (OCTR v0.8.4): the RyuNET server keeps the run of each record in a
 * board's top places (its tt_runs.go), and the Leaderboards screen can watch one or keep it to race against
 * (the second part of this file).
 *
 * A Time Trial personal best is saved as a replay as soon as it is finished (runtime_replay.c, K<number>.crr).
 * The server is asked first whether it wants a run of that time (GET /ryunet/ttrun?name=&time=&want=1: the
 * player has a record with that time and its run is not there), and only then gets the file (POST, signed): a
 * run that is no record costs no upload. The record goes to the server on its own when the race ends, so a run
 * it does not know the record of yet is asked about again a few times.
 *
 * The records set before: a minute after the game starts (online is up by then), the player's fastest finished
 * Time Trial of each track in RaceReplay goes the same way. RaceReplay/ttrun-offered.txt says which not to ask about
 * again: those the server has, those slower than them, and those it knows no record of (a record only gets faster, so
 * such a run never becomes one). When the server could not be reached, or keeps the first places' runs only (as every
 * one did up to v0.9.12, whose list was ttrun-sent.txt), the rest waits for the next start. */
#include "runtime_replay.h"
#include "runtime_replay_internal.h"
#include "runtime_replay_list.h"
#include "runtime_http.h"
#include "runtime_np_online.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#define WANT_TRIES 6
#ifndef WANT_WAIT_S
#define WANT_WAIT_S 10
#define BACKFILL_WAIT_S 60
#endif
#define RUN_MAX (4u << 20)
#define BACKFILL_MAX 64
#define BACKFILL_ROUNDS 3

static void sleep_s(int s) {
#ifdef _WIN32
    Sleep((DWORD)s * 1000);
#else
    sleep((unsigned)s);
#endif
}

/* The local racer's finish time of a finished Time Trial replay, 0 when it is not one. */
static float run_time(const struct rr_header *h) {
    if (memcmp(h->magic, RR_MAGIC, 8) || h->mode != 2) return 0.0f;
    for (int k = 0; k < RR_RACERS; k++)
        if (h->racer[k].kind == RR_LOCAL && h->racer[k].finished && h->racer[k].finish_time > 0.0f) return h->racer[k].finish_time;
    return 0.0f;
}

static char *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *data = n > 0 && (unsigned long)n <= RUN_MAX ? malloc((size_t)n) : NULL;
    if (data && fread(data, 1, (size_t)n, f) != (size_t)n) free(data), data = NULL;
    fclose(f);
    *size = data ? (size_t)n : 0;
    return data;
}

/* The server's answer for one run: 200 kept, 409 no record with that time (yet), HAVE_IT, FIRST_PLACES (only those
 * are kept, and this is not one), 0 not reached, else another status. */
enum { HAVE_IT = 1, FIRST_PLACES };
static int why_not(int status, const char *reply) {
    if (status != 409 || !reply) return status;
    return !strncmp(reply, "have it", 7) ? HAVE_IT : strstr(reply, "top places") ? FIRST_PLACES : 409;
}

static int offer(const char *me, const char *path, float seconds) {
    char target[128];
    snprintf(target, sizeof target, "/ryunet/ttrun?name=%s&time=%.4f&want=1", me, seconds);
    char *reply = NULL;
    size_t size = 0;
    int status = runtime_ryunet_transfer("GET", target, NULL, 0, &reply, &size, 64);
    status = why_not(status, reply);
    free(reply);
    if (status != 200) return status;
    char *data = read_file(path, &size);
    if (!data) return -1;
    snprintf(target, sizeof target, "/ryunet/ttrun?name=%s", me);
    status = runtime_ryunet_transfer("POST", target, data, size, &reply, &size, 256);
    status = why_not(status, reply);
    free(reply);
    free(data);
    return status;
}

static const char *my_name(void) {
    const char *me = runtime_np_get_online_name();
    return getenv("BB_ONLINE_SERVER") && me && *me && strlen(me) < 40 ? me : NULL;
}

struct saved {
    char path[800];
    float seconds;
};

static void *saved_thread(void *arg) {
    struct saved *s = arg;
    const char *me = my_name();
    for (int tries = 0; me && tries < WANT_TRIES; tries++) {
        if (tries) sleep_s(WANT_WAIT_S);
        const int status = offer(me, s->path, s->seconds);
        if (status == 200) printf("Time Trial run: kept by the server for the leaderboard (%.3f s)\n", s->seconds);
        if (status != 409 && status != FIRST_PLACES && status != 0) break;     /* (its record may still be on its way) */
    }
    fflush(stdout);
    free(s);
    return NULL;
}

/* A Time Trial personal best was saved at path (runtime_replay.c). */
void runtime_ttrun_saved(const char *path) {
    struct rr_header h;
    FILE *f = fopen(path, "rb");
    const int ok = f && fread(&h, 1, sizeof h, f) == sizeof h;
    if (f) fclose(f);
    struct saved *s = ok && run_time(&h) > 0.0f && my_name() ? calloc(1, sizeof *s) : NULL;
    if (!s) return;
    snprintf(s->path, sizeof s->path, "%s", path);
    s->seconds = run_time(&h);
    pthread_t thread;
    if (pthread_create(&thread, NULL, saved_thread, s)) free(s);
    else pthread_detach(thread);
}

/* What was offered before (ttrun-offered.txt): "<file>" for a run the server knows no record of, "@<level>|<seconds>"
 * for a track whose record's run it has: only a faster one is offered then. */
struct offered { char path[800], *text; };

static void offered_add(struct offered *o, const char *line) {
    const size_t n = strlen(o->text), more = strlen(line);
    char *text = realloc(o->text, n + more + 2);
    if (text) o->text = text, sprintf(text + n, "%s\n", line);
    FILE *w = fopen(o->path, "ab");
    if (w) fprintf(w, "%s\n", line), fclose(w);
}

static int offered_file(const struct offered *o, const char *file) {
    char key[80];
    snprintf(key, sizeof key, "\n%s\n", file);
    return strstr(o->text, key) != NULL;
}

/* the time of the run the server has of a level, 0 none */
static float offered_time(const struct offered *o, const char *level) {
    char key[80];
    float best = 0.0f;
    const int n = snprintf(key, sizeof key, "\n@%s|", level);
    for (const char *at = o->text; (at = strstr(at, key)); at += n) {
        const float t = strtof(at + n, NULL);
        if (t > 0.0f && (best <= 0.0f || t < best)) best = t;
    }
    return best;
}

struct best { char level[64], file[64]; float seconds; };

/* Of each track, the player's fastest run not offered yet; how many tracks. */
static int backfill_best(const struct offered *o, const char *me, const char *dir, struct best *best, RrListEntry *entries) {
    int count = 0;
    const int n = runtime_replay_list(entries, RR_LIST_MAX);
    for (int i = 0; i < n; i++) {
        if (entries[i].mode != 2 || runtime_ttrun_is_download(entries[i].file) || offered_file(o, entries[i].file)) continue;
        char path[800];
        snprintf(path, sizeof path, "%s/%s", dir, entries[i].file);
        struct rr_header h;
        FILE *r = fopen(path, "rb");
        const int ok = r && fread(&h, 1, sizeof h, r) == sizeof h;
        if (r) fclose(r);
        const float seconds = ok ? run_time(&h) : 0.0f;
        if (seconds <= 0.0f || runtime_ttrun_is_others(entries[i].file, h.player, me)) continue;
        h.level[sizeof h.level - 1] = 0;
        rr_level_now(h.level);
        const float there = offered_time(o, h.level);
        if (there > 0.0f && seconds >= there - 0.0001f) continue;
        int j = 0;
        while (j < count && strcmp(best[j].level, h.level)) j++;
        if (j == count) {
            if (count == BACKFILL_MAX) continue;
            count++;
        } else if (best[j].seconds <= seconds) {
            continue;
        }
        snprintf(best[j].level, sizeof best[j].level, "%s", h.level);
        snprintf(best[j].file, sizeof best[j].file, "%s", entries[i].file);
        best[j].seconds = seconds;
    }
    return count;
}

static void *backfill_thread(void *unused) {
    (void)unused;
    sleep_s(BACKFILL_WAIT_S);
    const char *me = my_name();
    if (!me) return NULL;
    char dir[700];
    struct offered o;
    rr_race_dir(dir, sizeof dir);
    snprintf(o.path, sizeof o.path, "%s/ttrun-offered.txt", dir);
    size_t before_size = 0;
    char *before = read_file(o.path, &before_size);
    o.text = calloc(1, before_size + 2);
    struct best *best = calloc(BACKFILL_MAX, sizeof *best);
    RrListEntry *entries = calloc(RR_LIST_MAX, sizeof *entries);
    int offered = 0, kept = 0, on = o.text && best && entries;
    if (o.text) {
        o.text[0] = '\n';
        if (before) memcpy(o.text + 1, before, before_size);
    }
    free(before);
    /* (more than once: the fastest here may be no record, done offline, and the record's run be the next one) */
    for (int round = 0; on && round < BACKFILL_ROUNDS; round++) {
        const int count = backfill_best(&o, me, dir, best, entries);
        for (int j = 0; on && j < count; j++) {
            char path[800], line[96];
            snprintf(path, sizeof path, "%s/%s", dir, best[j].file);
            const int status = offer(me, path, best[j].seconds);
            on = status == 200 || status == 409 || status == HAVE_IT;       /* else not reached, or without room for everybody's: next time */
            if (!on) break;
            offered++, kept += status == 200;
            snprintf(line, sizeof line, "@%s|%.4f", best[j].level, best[j].seconds);
            offered_add(&o, status == 409 ? best[j].file : line);
        }
        if (!count) break;
    }
    if (offered) printf("Time Trial runs: %d of this PC's best runs offered, %d kept for the leaderboards\n", offered, kept);
    fflush(stdout);
    free(entries);
    free(best);
    free(o.text);
    return NULL;
}

/* At startup (runtime_replay.c): the Time Trials recorded before. */
void runtime_ttrun_backfill(void) {
    static int started;
    if (started++) return;
    pthread_t thread;
    if (!pthread_create(&thread, NULL, backfill_thread, NULL)) pthread_detach(thread);
}

/* ---- the Leaderboards screen ----
 * gpu/shim/bbport_graphics_tab.cpp tells which row has the focus and which buttons it gets; the server is asked once
 * whether it keeps that record's run, and only then the game's own button bar gets two more (runtime_online_mode.c,
 * leaderboards_legend): Cross plays the run like any replay (one file, T_leaderboard.crr, the last one watched),
 * Triangle keeps it as the ghost to race against on its track (RaceReplay/ghosts, one per track; again on the same row
 * takes it out). The ghost kept is one more row of that track's "Ghost player" list in Time Trial, and races when it
 * is picked there, as the game's own do (runtime_replay_play.c). */
#define WATCHED "T_leaderboard.crr"
#define SAME_TIME 0.0015f

/* A run downloaded from the leaderboards: somebody else's, so never this player's best nor offered as theirs. */
int runtime_ttrun_is_download(const char *file) { return file && !strncmp(file, "T_", 2); }

/* Somebody else's run: downloaded, or imported (I_..., runtime_replay_import) with another player's name in it. One of
 * those faster than the player's own best must not pass for it. */
int runtime_ttrun_is_others(const char *file, const char *player, const char *me) {
    if (runtime_ttrun_is_download(file)) return 1;
    return file && !strncmp(file, "I_", 2) && (!player || !me || strncasecmp(player, me, sizeof ((struct rr_header *)0)->player - 1));
}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static double now_s(void) {
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

static int same_time(float a, float b) { return a - b < SAME_TIME && b - a < SAME_TIME; }

/* The kept ghosts: RaceReplay/ghosts/<level>.crr and ghosts.txt, "level|player id|seconds|name" a line. */
#define KEPT_MAX 128
static struct kept { char level[64]; unsigned long long pid; float seconds; char name[40]; } kept[KEPT_MAX];
static int kept_count, kept_read;

static void ghost_path(char *out, size_t size, const char *level) {
    char dir[700], safe[64];
    size_t n = 0;
    for (const char *c = level; *c && n + 1 < sizeof safe; c++) safe[n++] = isalnum((unsigned char)*c) ? (char)tolower((unsigned char)*c) : '_';
    safe[n] = 0;
    rr_race_dir(dir, sizeof dir);
    snprintf(out, size, "%s/ghosts/%s.crr", dir, safe);
}

static void kept_list_path(char *out, size_t size) {
    char dir[700];
    rr_race_dir(dir, sizeof dir);
    snprintf(out, size, "%s/ghosts/ghosts.txt", dir);
}

static void write_kept(void);
/* (with the lock) */
static void read_kept(void) {
    if (kept_read) return;
    kept_read = 1;
    int moved = 0;
    char path[800], line[256];
    kept_list_path(path, sizeof path);
    FILE *f = fopen(path, "rb");
    while (f && kept_count < KEPT_MAX && fgets(line, sizeof line, f)) {
        struct kept k = {0};
        line[strcspn(line, "\r\n")] = 0;
        if (sscanf(line, "%63[^|]|%llu|%f|%39[^\n]", k.level, &k.pid, &k.seconds, k.name) < 3) continue;
        ghost_path(path, sizeof path, k.level);
        struct stat st;
        if (stat(path, &st)) continue;
        if (rr_level_now(k.level)) {                /* its track has another name now: the ghost's file follows it */
            char to[800];
            ghost_path(to, sizeof to, k.level);
            if (rename(path, to)) continue;         /* (there is one with the new name already) */
            moved = 1;
        }
        kept[kept_count++] = k;
    }
    if (f) fclose(f);
    if (moved) write_kept();
}

static void write_kept(void) {
    char path[800];
    kept_list_path(path, sizeof path);
    FILE *f = fopen(path, "wb");
    for (int i = 0; f && i < kept_count; i++)
        fprintf(f, "%s|%llu|%.4f|%s\n", kept[i].level, kept[i].pid, kept[i].seconds, kept[i].name);
    if (f) fclose(f);
}

static int kept_at(unsigned long long pid, float seconds) {
    read_kept();
    for (int i = 0; i < kept_count; i++)
        if (kept[i].pid == pid && same_time(kept[i].seconds, seconds)) return i;
    return -1;
}

static void forget(int i) {
    char path[800];
    ghost_path(path, sizeof path, kept[i].level);
    remove(path);
    kept[i] = kept[--kept_count];
    write_kept();
}

/* The ghost kept for a level: its file and whose it is. 0 when there is none. */
int runtime_ttrun_ghost(const char *level, char *path, size_t size, char *name, size_t name_size) {
    if (!level || !*level) return 0;
    int found = 0;
    pthread_mutex_lock(&lock);
    read_kept();
    for (int i = 0; i < kept_count && !found; i++)
        if (!strcasecmp(kept[i].level, level)) {
            ghost_path(path, size, level);
            snprintf(name, name_size, "%s", kept[i].name);
            found = 1;
        }
    pthread_mutex_unlock(&lock);
    return found;
}

static struct {
    unsigned long long pid;     /* the focused record, 0 none */
    char name[40];
    float seconds;
    unsigned turn;              /* another one each time a row gets or loses the focus */
} focus;

#define CACHE 64
static struct {
    unsigned long long pid;
    float seconds;
    int state;                  /* 0 asking or not reached, 1 has a run, 2 has none */
    double at;
} cache[CACHE];
static int cache_next, downloading;
static double play_asked;       /* when a replay was last asked for (the game takes it up in its next frame) */
/* The message that takes a button's place in the bar for a moment, on the record it is about. */
static struct {
    char text[64];
    double until;
    int what;                   /* WATCH or KEEP: whose button */
    unsigned long long pid;
    float seconds;
} status;

static int cached(unsigned long long pid, float seconds) {
    for (int i = 0; i < CACHE; i++)
        if (pid && cache[i].pid == pid && same_time(cache[i].seconds, seconds) && now_s() - cache[i].at < (cache[i].state ? 120.0 : 10.0)) return i;
    return -1;
}

/* A replay is on its way: the kart and the map take some seconds, with the Leaderboards still on screen. (with the lock) */
static int coming(void) { return now_s() - play_asked < 2.0 || runtime_replay_playing(); }

enum { ASK, WATCH, KEEP };
struct ask {
    unsigned long long pid;
    float seconds;
    int what;
    char name[40];
};

/* (English texts: the bar shows them in the game's language, scripts/lang) */
static void set_status(const struct ask *a, const char *text, double seconds) {
    pthread_mutex_lock(&lock);
    snprintf(status.text, sizeof status.text, "%s", text);
    status.until = now_s() + seconds;
    status.what = a->what, status.pid = a->pid, status.seconds = a->seconds;
    pthread_mutex_unlock(&lock);
}

static int write_file(const char *path, const char *data, size_t size) {
    char part[820];
    snprintf(part, sizeof part, "%s.part", path);
    FILE *f = fopen(part, "wb");
    int ok = f && fwrite(data, 1, size, f) == size;
    if (f && fclose(f)) ok = 0;
    if (ok) {
        remove(path);
        ok = !rename(part, path);
    }
    if (!ok) remove(part);
    return ok;
}

static void make_dir(const char *path) {
#ifdef _WIN32
    _mkdir(path);
#else
    mkdir(path, 0755);
#endif
}

static void keep_run(const struct ask *a, const char *data, size_t size, const struct rr_header *h) {
    char dir[700], path[800];
    rr_race_dir(dir, sizeof dir);
    make_dir(dir);
    snprintf(path, sizeof path, "%s/ghosts", dir);
    make_dir(path);
    ghost_path(path, sizeof path, h->level);
    pthread_mutex_lock(&lock);
    read_kept();
    const int ok = write_file(path, data, size);
    if (ok) {
        int i = 0;
        while (i < kept_count && strcasecmp(kept[i].level, h->level)) i++;
        if (i == KEPT_MAX) i = 0;
        else if (i == kept_count) kept_count++;
        snprintf(kept[i].level, sizeof kept[i].level, "%s", h->level);
        snprintf(kept[i].name, sizeof kept[i].name, "%s", a->name);
        kept[i].pid = a->pid, kept[i].seconds = a->seconds;
        write_kept();
    }
    pthread_mutex_unlock(&lock);
    printf("Time Trial run: %s's run of %.3f s %s as the ghost of %s\n", a->name, a->seconds, ok ? "kept" : "could not be kept", h->level);
    set_status(a, ok ? "GHOST SAVED" : "IT COULD NOT BE SAVED", 2.5);
}

static void watch_run(const struct ask *a, const char *data, size_t size) {
    char dir[700], path[800];
    rr_race_dir(dir, sizeof dir);
    make_dir(dir);
    snprintf(path, sizeof path, "%s/%s", dir, WATCHED);
    pthread_mutex_lock(&lock);
    const int still = focus.pid == a->pid && same_time(focus.seconds, a->seconds);
    pthread_mutex_unlock(&lock);
    if (!still) {
        printf("Time Trial run: another row, or the screen left, before %s's run came: not played\n", a->name);
        set_status(a, "", 0.0);
    } else if (!write_file(path, data, size)) {
        printf("Time Trial run: could not write %s\n", path);
        set_status(a, "IT COULD NOT BE SAVED", 4.0);
    } else if (!runtime_replay_can_start_from_leaderboards() || !runtime_replay_play_file(WATCHED)) {
        const char *why = runtime_replay_blocked_reason();
        printf("Time Trial run: a replay cannot start now (%s)\n", why ? why : "busy");
        set_status(a, "LEAVE THE ROOM TO WATCH IT", 4.0);
    } else {
        printf("Time Trial run: playing %s's run of %.3f s\n", a->name, a->seconds);
        pthread_mutex_lock(&lock);
        play_asked = now_s();
        pthread_mutex_unlock(&lock);
        set_status(a, "", 0.0);
    }
}

static void *ask_thread(void *arg) {
    struct ask *a = arg;
    char target[128];
    snprintf(target, sizeof target, "/ryunet/ttrun?pid=%llu&time=%.4f%s", a->pid, a->seconds, a->what == ASK ? "&check=1" : "");
    char *reply = NULL;
    size_t size = 0;
    const int http = runtime_ryunet_transfer("GET", target, NULL, 0, &reply, &size, a->what == ASK ? 64 : RUN_MAX);
    if (a->what == ASK) {
        pthread_mutex_lock(&lock);
        for (int i = 0; i < CACHE; i++)
            if (cache[i].pid == a->pid && cache[i].seconds == a->seconds) cache[i].state = http == 200 ? 1 : http == 404 ? 2 : 0, cache[i].at = now_s();
        pthread_mutex_unlock(&lock);
    } else {
        struct rr_header h;
        const int ok = http == 200 && reply && size > sizeof h && (memcpy(&h, reply, sizeof h), run_time(&h) > 0.0f);
        if (ok) h.level[sizeof h.level - 1] = 0, rr_level_now(h.level);
        if (!ok || !h.level[0]) {
            printf("Time Trial run: %s's run of %.3f s could not be downloaded (HTTP %d)\n", a->name, a->seconds, http);
            set_status(a, http == 404 ? "NO REPLAY FOR THIS TIME" : "THE SERVER DID NOT ANSWER", 4.0);
        } else if (a->what == KEEP) {
            keep_run(a, reply, size, &h);
        } else {
            watch_run(a, reply, size);
        }
        pthread_mutex_lock(&lock);
        downloading = 0;
        pthread_mutex_unlock(&lock);
    }
    fflush(stdout);
    free(reply);
    free(a);
    return NULL;
}

static int start_ask(unsigned long long pid, const char *name, float seconds, int what) {
    struct ask *a = calloc(1, sizeof *a);
    if (!a) return 0;
    a->pid = pid, a->seconds = seconds, a->what = what;
    snprintf(a->name, sizeof a->name, "%s", name);
    for (char *c = a->name; *c; c++)
        if (*c == '|' || (unsigned char)*c < ' ') *c = ' ';
    pthread_t thread;
    if (pthread_create(&thread, NULL, ask_thread, a)) {
        free(a);
        return 0;
    }
    pthread_detach(thread);
    return 1;
}

/* A Time Trial row of the Leaderboards has the focus (pid 0: none has it any more, or the screen closed). */
void runtime_ttrun_focus(unsigned long long pid, const char *name, float seconds) {
    if (!getenv("BB_ONLINE_SERVER")) return;
    int ask = 0;
    pthread_mutex_lock(&lock);
    if (!(seconds > 0.0f)) pid = 0;
    focus.pid = pid, focus.seconds = seconds;
    focus.turn++;
    snprintf(focus.name, sizeof focus.name, "%s", name ? name : "");
    if (pid && cached(pid, seconds) < 0) {
        cache[cache_next].pid = pid, cache[cache_next].seconds = seconds, cache[cache_next].state = 0, cache[cache_next].at = now_s();
        cache_next = (cache_next + 1) % CACHE;
        ask = 1;
    }
    pthread_mutex_unlock(&lock);
    if (ask) start_ask(pid, name ? name : "", seconds, ASK);
}

/* 1 when the focused row's run is on the server (the buttons are on screen). */
static int ready(void) {
    const int i = cached(focus.pid, focus.seconds);
    return i >= 0 && cache[i].state == 1;
}

static int press(int what) {
    pthread_mutex_lock(&lock);
    const int ours = ready(), go = ours && !downloading && !coming();
    const int have = go && what == KEEP ? kept_at(focus.pid, focus.seconds) : -1;
    const struct ask a = {.pid = focus.pid, .seconds = focus.seconds, .what = what};
    char name[40];
    snprintf(name, sizeof name, "%s", focus.name);
    if (have >= 0) forget(have);
    else if (go) downloading = 1;
    pthread_mutex_unlock(&lock);
    if (have >= 0) {
        printf("Time Trial run: the kept ghost of %.3f s taken out\n", a.seconds);
        set_status(&a, "GHOST REMOVED", 1.5);
    } else if (go) {
        set_status(&a, "DOWNLOADING...", 30.0);
        if (!start_ask(a.pid, name, a.seconds, what)) {
            pthread_mutex_lock(&lock);
            downloading = 0;
            pthread_mutex_unlock(&lock);
            set_status(&a, "", 0.0);
        }
    }
    return ours;
}

/* Cross on the focused row: 1 when it is for its run (the game's own action is skipped). */
int runtime_ttrun_watch(void) { return press(WATCH); }
/* Triangle on the focused row: its run kept as the track's ghost, or taken out when it is that one. */
int runtime_ttrun_keep(void) { return press(KEEP); }

/* What the Leaderboards' button bar says for Cross and Triangle: 0 nothing of ours. turn changes with the focus. */
int runtime_ttrun_legend(const char **cross, const char **triangle, unsigned *turn) {
    static char message[64];    /* (the game's thread only) */
    pthread_mutex_lock(&lock);
    const int on = ready();
    *turn = focus.turn;
    if (on) {
        *cross = "WATCH REPLAY";
        *triangle = kept_at(focus.pid, focus.seconds) >= 0 ? "REMOVE GHOST" : "SAVE GHOST";
        if (status.until > now_s() && status.pid == focus.pid && same_time(status.seconds, focus.seconds)) {
            snprintf(message, sizeof message, "%s", status.text);
            *(status.what == KEEP ? triangle : cross) = message;
        }
        if (coming()) *cross = "LOADING...";
    }
    pthread_mutex_unlock(&lock);
    return on;
}
