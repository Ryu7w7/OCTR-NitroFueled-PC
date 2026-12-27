/* The Time Trial runs offered to the server (src/runtime_ttrun.c): each of the player's best ones asked about once, the
 * ones refused by a server that keeps the first places only asked about again, nobody else's run offered as theirs.
 * cc -std=gnu11 -O2 -Wall -Wextra -Isrc tests/test_ttrun_offer.c -lpthread -o out/test-ttrun-offer
 * out/test-ttrun-offer <empty folder> */
#define WANT_WAIT_S 0
#define BACKFILL_WAIT_S 0
#include "../src/runtime_ttrun.c"
#include <assert.h>

static char folder[700];
static RrListEntry files[12];
static int file_count, wants, posts, late;
static char posted[8][16];                      /* the times posted */
static const char *answers[8];                  /* by the time's tens: what the server says when asked */

void rr_race_dir(char *out, size_t size) { snprintf(out, size, "%s", folder); }
const char *runtime_np_get_online_name(void) { return "Me"; }
int runtime_replay_playing(void) { return 0; }
int runtime_replay_list(RrListEntry *out, int max) {
    assert(file_count <= max);
    memcpy(out, files, sizeof *files * (size_t)file_count);
    return file_count;
}
int runtime_replay_can_start_from_leaderboards(void) { return 0; }
const char *runtime_replay_blocked_reason(void) { return NULL; }
int runtime_replay_play_file(const char *name) { (void)name; return 0; }

int runtime_ryunet_transfer(const char *method, const char *target, const void *body, size_t body_size, char **reply, size_t *size, size_t max) {
    float seconds = 0;
    const char *say = "ok\n";
    int status = 200;
    if (!strcmp(method, "GET")) {
        assert(sscanf(target, "/ryunet/ttrun?name=Me&time=%f&want=1", &seconds) == 1);
        wants++;
        say = answers[(int)seconds / 10];
        if (late && late--) say = "no record with this time\n";
        if (!say) return *reply = NULL, *size = 0, 0;                       /* not reached */
        if (strcmp(say, "yes\n")) status = 409;
    } else {
        struct rr_header h;
        assert(!strcmp(method, "POST") && !strcmp(target, "/ryunet/ttrun?name=Me") && body_size > sizeof h);
        memcpy(&h, body, sizeof h);
        snprintf(posted[posts++], sizeof posted[0], "%.1f", h.racer[0].finish_time);
    }
    *size = strlen(say);
    assert(*size < max);
    *reply = strdup(say);
    return status;
}

static void file(const char *name, const char *level, const char *player, float seconds) {
    assert(file_count < 12);
    struct rr_header h = {.mode = 2};
    memcpy(h.magic, RR_MAGIC, 8);
    snprintf(h.level, sizeof h.level, "%s", level);
    snprintf(h.player, sizeof h.player, "%s", player);
    h.racer[0].kind = RR_LOCAL, h.racer[0].finished = 1, h.racer[0].finish_time = seconds;
    char path[900];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(&h, sizeof h, 1, f) == 1 && fwrite("frames", 6, 1, f) == 1 && !fclose(f));
    snprintf(files[file_count].file, sizeof files[0].file, "%s", name);
    files[file_count++].mode = 2;
}

static void backfill(int want, int post) {
    wants = posts = 0;
    backfill_thread(NULL);
    if (wants != want || posts != post) fprintf(stderr, "asked %d (not %d), sent %d (not %d)\n", wants, want, posts, post);
    assert(wants == want && posts == post);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    snprintf(folder, sizeof folder, "%s", argv[1]);
#ifdef _WIN32
    _putenv("BB_ONLINE_SERVER=test");
#else
    setenv("BB_ONLINE_SERVER", "test", 1);
#endif
    file("K00001.crr", "cove", "Me", 31.0f);
    file("K00002.crr", "cove", "Me", 30.0f);            /* the best of that track */
    file("I_rival.crr", "cove", "Rival", 25.0f);        /* faster, somebody else's */
    file("T_leaderboard.crr", "cove", "Me", 24.0f);     /* faster, downloaded */
    file("K00003.crr", "tubes", "Me", 41.0f);
    file("I_mine.crr", "tubes", "me", 40.0f);           /* the player's own, from another PC */
    file("K00004.crr", "park", "Me", 50.0f);

    /* a server that keeps the first places only (all of them up to v0.9.12): one question a start, nothing given up */
    answers[3] = answers[4] = answers[5] = "not in the top places\n";
    backfill(1, 0);
    backfill(1, 0);
    /* not reached: the same */
    answers[3] = NULL;
    backfill(1, 0);
    /* with room for everybody's: each best one once, and only the player's own */
    answers[3] = "yes\n", answers[4] = "have it\n", answers[5] = "no record with this time\n";
    file("K00000.crr", "park", "Me", 61.0f);            /* slower than one that is no record: it may be the record's */
    answers[6] = "yes\n";
    backfill(4, 2);
    assert(!strcmp(posted[0], "30.0") && !strcmp(posted[1], "61.0"));
    backfill(0, 0);                                     /* (not one after another of the slower ones) */
    /* a better one later is asked about on its own */
    file("K00005.crr", "park", "Me", 32.0f);
    backfill(1, 1);
    assert(!strcmp(posted[0], "32.0"));
    backfill(0, 0);

    /* just finished: asked again while the record is on its way, not once the server has it */
    struct saved *s = calloc(1, sizeof *s);
    snprintf(s->path, sizeof s->path, "%s/K00005.crr", folder);
    s->seconds = 32.0f;
    wants = posts = 0, late = 3;
    saved_thread(s);
    assert(wants == 4 && posts == 1);
    s = calloc(1, sizeof *s);
    s->seconds = 40.0f;
    wants = posts = 0;
    saved_thread(s);
    assert(wants == 1 && !posts);

    assert(runtime_ttrun_is_others("T_x.crr", "Me", "Me") && runtime_ttrun_is_others("I_x.crr", "Rival", "Me"));
    assert(!runtime_ttrun_is_others("I_x.crr", "me", "Me") && !runtime_ttrun_is_others("K00001.crr", "Before", "Me"));
    puts("Time Trial runs offered: ok");
    return 0;
}
