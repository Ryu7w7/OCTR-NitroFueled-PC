/* The Leaderboards screen's two buttons (src/runtime_ttrun.c): asked once, shown only for a record with its run,
 * watched from one file, kept as the ghost of its track and taken out again.
 * cc -std=gnu11 -O2 -Wall -Wextra -Isrc tests/test_ttrun_view.c -lpthread -o out/test-ttrun-view
 * out/test-ttrun-view <empty folder> */
#include "../src/runtime_ttrun.c"
#include <assert.h>

static char folder[700];
static int asked, downloaded, plays, replaying, can_start = 1, answer = 200;
int runtime_replay_playing(void) { return replaying; }
static unsigned long long with_run = 77;
static struct rr_header run;

void rr_race_dir(char *out, size_t size) { snprintf(out, size, "%s/RaceReplay", folder); }
const char *runtime_np_get_online_name(void) { return "Me"; }
int runtime_replay_list(RrListEntry *out, int max) { (void)out; (void)max; return 0; }
int runtime_replay_can_start_from_leaderboards(void) { return can_start; }
const char *runtime_replay_blocked_reason(void) { return "a private room"; }
int runtime_replay_play_file(const char *name) { assert(!strcmp(name, "T_leaderboard.crr")); plays++; return 1; }
int runtime_ryunet_transfer(const char *method, const char *target, const void *body, size_t body_size, char **reply, size_t *size, size_t max) {
    (void)body; (void)body_size;
    unsigned long long pid = 0;
    float seconds = 0;
    assert(!strcmp(method, "GET") && sscanf(target, "/ryunet/ttrun?pid=%llu&time=%f", &pid, &seconds) == 2);
    const int check = strstr(target, "&check=1") != NULL;
    __atomic_fetch_add(check ? &asked : &downloaded, 1, __ATOMIC_SEQ_CST);
    *reply = NULL, *size = 0;
    if (answer != 200 || pid != with_run) return answer != 200 ? answer : 404;
    const size_t n = check ? 2 : sizeof run + 100;
    assert(n <= max);
    *reply = calloc(1, n);
    if (!check) memcpy(*reply, &run, sizeof run);
    *size = n;
    return 200;
}

static void setenv_files(const char *files) {
#ifdef _WIN32
    _putenv_s("BB_CONTENT_FILES", files);
#else
    setenv("BB_CONTENT_FILES", files, 1);
#endif
}

static void settle(void) {
    for (int i = 0; i < 400; i++) {
        struct timespec t = {0, 5000000};
        nanosleep(&t, NULL);
        pthread_mutex_lock(&lock);
        const int c = cached(focus.pid, focus.seconds), busy = downloading || (c >= 0 && !cache[c].state && answer);
        pthread_mutex_unlock(&lock);
        if (!busy) return;
    }
    assert(!"still waiting");
}

/* 0 no buttons, 1 both, 2 both with the ghost kept; cross / triangle: the message one of them shows */
static int prompt(const char *cross, const char *triangle) {
    const char *c = "", *t = "";
    unsigned turn;
    if (!runtime_ttrun_legend(&c, &t, &turn)) return 0;
    if (cross) assert(!strcmp(c, cross));
    else if (!triangle) assert(!strcmp(c, "WATCH REPLAY"));
    if (triangle) assert(!strcmp(t, triangle));
    return !strcmp(t, "REMOVE GHOST") ? 2 : 1;
}
static void no_message(void) { status.until = 0; }
static int there(const char *file) {
    char path[900];
    struct stat st;
    snprintf(path, sizeof path, "%s/RaceReplay/%s", folder, file);
    return !stat(path, &st);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    snprintf(folder, sizeof folder, "%s", argv[1]);
#ifdef _WIN32
    _putenv("BB_ONLINE_SERVER=test");
#else
    setenv("BB_ONLINE_SERVER", "test", 1);
#endif
    memcpy(run.magic, RR_MAGIC, 8);
    run.mode = 2;
    snprintf(run.level, sizeof run.level, "T901_Custom/Map");
    run.racer[0].kind = RR_LOCAL, run.racer[0].finished = 1, run.racer[0].finish_time = 96.508f;
    char path[900], name[40];

    /* nothing focused, a board of points, a record without a run: no buttons and Cross stays the game's */
    assert(!prompt(NULL, NULL) && !runtime_ttrun_watch() && !runtime_ttrun_keep());
    runtime_ttrun_focus(77, "Ryu", 0.0f);
    assert(!prompt(NULL, NULL) && !asked);
    runtime_ttrun_focus(5, "Nobody", 97.88f);
    settle();
    assert(asked == 1 && !prompt(NULL, NULL) && !runtime_ttrun_watch() && !downloaded);

    /* the record with a run: asked once however often it gets the focus */
    for (int i = 0; i < 5; i++) runtime_ttrun_focus(77, "Ryu|7w7", 96.508f), settle();
    assert(asked == 2 && prompt(NULL, NULL) == 1);

    /* each focus is another turn of the bar, and leaving the row takes the buttons out */
    const char *cross, *triangle;
    unsigned first, second;
    runtime_ttrun_legend(&cross, &triangle, &first);
    runtime_ttrun_focus(0, NULL, 0.0f);
    assert(!prompt(NULL, NULL) && !runtime_ttrun_watch() && !runtime_ttrun_keep());
    runtime_ttrun_focus(77, "Ryu|7w7", 96.508f);
    runtime_ttrun_legend(&cross, &triangle, &second);
    assert(prompt(NULL, NULL) == 1 && first != second && asked == 2);

    /* watch */
    assert(runtime_ttrun_watch());
    settle();
    assert(downloaded == 1 && plays == 1 && there("T_leaderboard.crr") && prompt("LOADING...", "SAVE GHOST") == 1);
    /* it starts by itself: until then Cross does nothing more, and no message says otherwise */
    for (int i = 0; i < 2; i++) {
        assert(runtime_ttrun_watch());
        settle();
        assert(downloaded == 1 && plays == 1 && prompt("LOADING...", "SAVE GHOST") == 1);
        replaying = 1, play_asked = 0.0;        /* then with the game loading it */
    }
    replaying = 0;                              /* back from the replay */
    assert(prompt(NULL, NULL) == 1);
    can_start = 0;
    assert(runtime_ttrun_watch());
    settle();
    prompt("LEAVE THE ROOM TO WATCH IT", "SAVE GHOST");
    runtime_ttrun_focus(5, "Nobody", 97.88f);   /* the message stays with its record */
    assert(!prompt(NULL, NULL));
    runtime_ttrun_focus(77, "Ryu|7w7", 96.508f);
    prompt("LEAVE THE ROOM TO WATCH IT", NULL);
    no_message();
    assert(plays == 1);
    /* the screen left while it downloads: not played */
    can_start = 1;
    const struct ask left = {.pid = 78, .seconds = 96.508f, .what = WATCH, .name = "Ryu"};
    watch_run(&left, "run", 3);
    no_message();
    assert(plays == 1);

    /* keep: the track's ghost, read back by level whatever its case, then taken out */
    assert(!runtime_ttrun_ghost("t901_custom/map", path, sizeof path, name, sizeof name));
    assert(runtime_ttrun_keep());
    settle();
    prompt("WATCH REPLAY", "GHOST SAVED");
    no_message();
    assert(prompt(NULL, NULL) == 2 && there("ghosts/t901_custom_map.crr") && there("ghosts/ghosts.txt"));
    kept_count = kept_read = 0;                 /* the next start of the game */
    assert(prompt(NULL, NULL) == 2);
    assert(runtime_ttrun_ghost("t901_custom/map", path, sizeof path, name, sizeof name) && !strcmp(name, "Ryu 7w7"));
    assert(!runtime_ttrun_ghost("t501_other", path, sizeof path, name, sizeof name));

    /* another record of that track takes its place */
    with_run = 88, run.racer[0].finish_time = 97.88f;
    runtime_ttrun_focus(88, "venvs", 97.88f);
    settle();
    assert(prompt(NULL, NULL) == 1 && runtime_ttrun_keep());
    settle();
    no_message();
    assert(kept_count == 1 && prompt(NULL, NULL) == 2);
    runtime_ttrun_focus(77, "Ryu", 96.508f);
    assert(prompt(NULL, NULL) == 1);                  /* still has its run (asked before), no longer the ghost */
    runtime_ttrun_focus(88, "venvs", 97.88f);
    const int before = downloaded;
    assert(runtime_ttrun_keep());
    prompt("WATCH REPLAY", "GHOST REMOVED");
    no_message();
    assert(downloaded == before && prompt(NULL, NULL) == 1 && !there("ghosts/t901_custom_map.crr"));
    assert(!runtime_ttrun_ghost("t901_custom/map", path, sizeof path, name, sizeof name));

    /* the server gone, or a damaged run: a message, nothing written over */
    answer = 0;
    assert(runtime_ttrun_keep());
    settle();
    prompt("WATCH REPLAY", "THE SERVER DID NOT ANSWER");
    no_message();
    answer = 200, run.racer[0].finished = 0;
    assert(runtime_ttrun_keep());
    settle();
    prompt("WATCH REPLAY", "THE SERVER DID NOT ANSWER");
    no_message();
    assert(!kept_count && !there("ghosts/t901_custom_map.crr"));

    /* the screen closed: the buttons go, and Cross is the game's again */
    runtime_ttrun_focus(0, NULL, 0.0f);
    assert(!prompt(NULL, NULL) && !runtime_ttrun_watch() && !runtime_ttrun_keep());
    assert(runtime_ttrun_is_download("T_leaderboard.crr") && !runtime_ttrun_is_download("K00012.crr"));
    /* a ghost kept before its track's level was renamed: its file and its line follow the name this launch has */
    char old[900], line[300] = "";
    snprintf(old, sizeof old, "%s/RaceReplay/ghosts/t929_neo_bowser_city.crr", folder);
    FILE *f = fopen(old, "wb");
    assert(f && fputs("run", f) >= 0 && !fclose(f));
    snprintf(old, sizeof old, "%s/RaceReplay/ghosts/ghosts.txt", folder);
    f = fopen(old, "wb");
    assert(f && fputs("t929_neo_bowser_city|77|96.5080|Ryu\n", f) >= 0 && !fclose(f));
    kept_count = kept_read = 0;
    setenv_files("archives/t929_neo_bowser_city.pak=/x");
    assert(runtime_ttrun_ghost("t929_neo_bowser_city", path, sizeof path, name, sizeof name));
    kept_count = kept_read = 0;
    setenv_files("archives/t929_neo_cortex_city.pak=/x|archives/b.bk2=/y");
    assert(runtime_ttrun_ghost("t929_neo_cortex_city", path, sizeof path, name, sizeof name) && !strcmp(name, "Ryu"));
    assert(there("ghosts/t929_neo_cortex_city.crr") && !there("ghosts/t929_neo_bowser_city.crr"));
    f = fopen(old, "rb");
    assert(f && fgets(line, sizeof line, f) && !fclose(f) && !strncmp(line, "t929_neo_cortex_city|77|", 24));
    char level[64] = "octane/t929_neo_bowser_city/t929_neo_bowser_city";
    assert(rr_level_now(level) && !strcmp(level, "octane/t929_neo_cortex_city/t929_neo_cortex_city") && !rr_level_now(level));
    puts("ttrun view: ok");
    return 0;
}
