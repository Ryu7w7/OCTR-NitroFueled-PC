/* Ranked result reporting (src/runtime_ranked.c): the sender's posts and the
 * lobby-card suffix it leaves. The sender runs inline here (deterministic),
 * with the retry sleep flattened to zero so the pending scenario is instant. */
#define RANKED_RETRY_MS 0
#define SACREDFIRE_RELEASE "v9.9.9"
#include "../src/runtime_ranked.c"
#include <assert.h>

static void tier_cache_reset(uint64_t room, int mode) {
    memset(tier_members, 0, sizeof tier_members);
    tier_member_count = 0;
    tier_room = room;
    tier_mode = mode;
    tier_changed_ms = tier_fetched_ms = 0;
    tier_dirty = 0;
    ++tier_generation;
}

void runtime_hof_season_changed(int season) { (void)season; }
/* the rules notice's fetch (runtime_ranked_rules): offline here, rules_parse is fed directly */
int runtime_net_is_online(void) { return 0; }
int runtime_ryunet_request(const char *method, const char *target, char *body, size_t body_size) {
    (void)method; (void)target; (void)body; (void)body_size;
    return 0;
}

static char sent_target[256], sent_body[1024];
static int sent;
static int transfer_status = 200;
static const char *post_replies[RANKED_RETRIES];
static int start_new_race_at;
static char transfer_reply[16384] = "{\"status\":\"resolved\",\"race\":7,\"delta\":45,\"mmr\":1045,\"placements\":4,\"tier\":\"Golden Wumpa\"}";
static int tier_fetch_enabled, tier_revision, tier_gets, tier_legacy;
static const char *status_reply = "{\"season\":2,\"enabled\":false,\"retry_after\":895}";
static int status_http = 200, status_gets;
static int session_room = 42;
static int session_mode = 0;
static const char *local_name = "LocalHost";

int runtime_ranked_active(void) { return 1; }
int runtime_ranked_session(uint64_t *room, int *mode) {
    if (room) *room = (uint64_t)session_room;
    if (mode) *mode = session_mode;
    return session_room != 0;
}
int runtime_public_itemless_selected(void) { return session_mode; }
const char *runtime_np_get_online_name(void) { return local_name; }
const char *rr_current_level(void) { return "Electron Avenue"; }

int runtime_online_mode_ranked_order(struct runtime_ranked_racer *out, int max) {
    (void)max;
    memset(out, 0, 3 * sizeof *out);
    snprintf(out[0].name, sizeof out[0].name, "HostRacer");
    out[0].finished = 1;
    out[0].self = 1; /* the local player: its laps go out as "self" */
    out[0].time = 900, out[0].laps = 3, out[0].stamps[0] = 300, out[0].stamps[1] = 600, out[0].stamps[2] = 900;
    snprintf(out[1].name, sizeof out[1].name, "SecondRacer");
    out[1].dc = 1;
    out[1].finished = 0; /* DNF: the report's dnf list */
    snprintf(out[2].name, sizeof out[2].name, "ThirdRacer");
    out[2].finished = 1;
    out[2].time = 1200;
    return 3;
}

int runtime_ryunet_transfer(const char *method, const char *target, const void *data, size_t size,
                            char **reply, size_t *reply_size, size_t max_reply) {
    (void)size; (void)max_reply;
    if (!strcmp(method, "GET")) {
        /* signed with the player's nickname when the game has one (the server answers the account too) */
        if (!strcmp(target, "/ryunet/ranked-status") || !strncmp(target, "/ryunet/ranked-status?name=", 27)) {
            ++status_gets;
            *reply = strdup(status_reply);
            *reply_size = strlen(*reply);
            return status_http;
        }
        assert(tier_fetch_enabled);
        if (strstr(target, "/ryunet/ranked-profile?name=HostRacer&mode=all")) {
            const char *body = "{\"normal\":{\"ranked\":true,\"placements\":3,\"rank\":42},"
                               "\"itemless\":{\"ranked\":true,\"placements\":0,\"rank\":7}}";
            *reply = strdup(body);
            assert(*reply);
            *reply_size = strlen(*reply);
            return 200;
        }
        assert(strstr(target, "/ryunet/ranked-tiers?names=HostRacer&mode="));
        const int updated = __atomic_load_n(&tier_revision, __ATOMIC_RELAXED);
        const int legacy = __atomic_load_n(&tier_legacy, __ATOMIC_RELAXED);
        const int itemless = strstr(target, "&mode=1") != NULL;
        const char *body = legacy
            ? (itemless ? "{\"tiers\":{\"hostracer\":\"Master Driver\"},\"mmr\":{\"hostracer\":3000}}"
                        : "{\"tiers\":{\"hostracer\":\"Golden Wumpa\"},\"mmr\":{\"hostracer\":1045}}")
            : updated
            ? "{\"tiers0\":{\"hostracer\":\"Ancient Spirit\"},\"mmr0\":{\"hostracer\":3100},\"tiers1\":{\"hostracer\":\"Sacred Fire\"},\"mmr1\":{\"hostracer\":1600}}"
            : "{\"tiers0\":{\"hostracer\":\"Golden Wumpa\"},\"mmr0\":{\"hostracer\":1045},\"tiers1\":{\"hostracer\":\"Master Driver\"},\"mmr1\":{\"hostracer\":3000}}";
        *reply = strdup(body);
        assert(*reply);
        *reply_size = strlen(*reply);
        __atomic_add_fetch(&tier_gets, 1, __ATOMIC_RELAXED);
        return 200;
    }
    assert(!strcmp(method, "POST"));
    assert(max_reply == 16384);
    assert(size == strlen(data));
    if (sent && post_replies[0]) assert(!strcmp(sent_body, data));
    snprintf(sent_target, sizeof sent_target, "%s", target);
    snprintf(sent_body, sizeof sent_body, "%s", (const char *)data);
    const char *answer = sent < RANKED_RETRIES && post_replies[sent] ? post_replies[sent] : transfer_reply;
    ++sent;
    if (sent == start_new_race_at) runtime_ranked_race_begin();
    *reply = malloc(strlen(answer) + 1);
    assert(*reply);
    strcpy(*reply, answer);
    *reply_size = strlen(*reply);
    return transfer_status;
}

static void test_status_contract(void) {
    int season, enabled, retry;
    assert(ranked_status_reply("{\"season\":3,\"enabled\":false,\"retry_after\":895}", &season, &enabled, &retry));
    assert(season == 3 && !enabled && retry == 895);
    assert(ranked_status_reply("{ \"enabled\": true, \"retry_after\": 0, \"season\": 4 }", &season, &enabled, &retry));
    assert(season == 4 && enabled && !retry);
    const char *bad[] = {"{}", "{\"season\":1,\"enabled\":1,\"retry_after\":0}",
        "{\"season\":1,\"enabled\":truefalse,\"retry_after\":0}",
        "{\"season\":1,\"enabled\":true,\"retry_after\":-1}",
        "{\"season\":1,\"enabled\":true,\"retry_after\":0,\"enabled\":false}",
        "{\"season\":99999999999999999999,\"enabled\":true,\"retry_after\":0}"};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i)
        assert(!ranked_status_reply(bad[i], &season, &enabled, &retry));
    /* the account the server asks for (ranked_account.go): only "required and not linked" stops */
    assert(ranked_account_reply("{\"season\":1,\"enabled\":true,\"retry_after\":0}") == 1);
    assert(ranked_account_reply("{\"season\":1,\"enabled\":true,\"retry_after\":0,"
                                "\"account_required\":false,\"account_linked\":false}") == 1);
    assert(ranked_account_reply("{\"season\":1,\"enabled\":true,\"retry_after\":0,"
                                "\"account_required\":true,\"account_linked\":true}") == 1);
    assert(ranked_account_reply("{\"season\":1,\"enabled\":true,\"retry_after\":0,"
                                "\"account_required\":true,\"account_linked\":false}") == 0);
    assert(ranked_account_reply("{\"season\":1,\"enabled\":true,\"retry_after\":0,\"account_required\":true}") == 0);
    /* a ban from Ranked only (ranked_bans.go): the reason unescaped, accents and quotes too */
    {
        char reason[64];
        assert(status_text("{\"ranked_ban_reason\":\"hacer \\\"trampas\\\" \\u00e1 \\ud83d\\ude00 \\u003c\",\"x\":1}",
                           "ranked_ban_reason", reason, sizeof reason));
        assert(!strcmp(reason, "hacer \"trampas\" \xc3\xa1 \xf0\x9f\x98\x80 <"));
        assert(!status_text("{\"x\":1}", "ranked_ban_reason", reason, sizeof reason));
        assert(status_text("{\"r\":\"abcdefghij\"}", "r", reason, 5) && !strcmp(reason, "abcd"));
    }
    /* the rules notice (ranked_rules.go): kinds, texts, and "off" */
    {
        char body[256] = "ok\ntitle\tAVISO\nsubtitle\tRANKED\nrule\tno\tNo atajos\nrule\tok\tExcepcion: cesped\nrule\tbad\tOtra\n";
        rules_parse(body);
        char title[32], subtitle[32], texts[6][1280];
        int kinds[6];
        pthread_mutex_lock(&rules_lock);
        rules.next = UINT64_MAX;   /* no ask from the test */
        pthread_mutex_unlock(&rules_lock);
        assert(runtime_ranked_rules(title, sizeof title, subtitle, sizeof subtitle, kinds, texts, 6) == 3);
        assert(!strcmp(title, "AVISO") && !strcmp(subtitle, "RANKED") && kinds[0] == 0 && kinds[1] == 2 && kinds[2] == 1);
        assert(!strcmp(texts[1], "Excepcion: cesped"));
        char off[] = "off\n";
        rules_parse(off);
        assert(runtime_ranked_rules(NULL, 0, NULL, 0, NULL, NULL, 6) == 0);
        char junk[] = "<html>";
        rules_parse(junk);   /* not an answer: the last one stays */
        assert(runtime_ranked_rules(NULL, 0, NULL, 0, NULL, NULL, 6) == 0);
    }
    /* Normal tiers by their names since 2026-11-18, and by the older ones an older server says */
    assert(tier_index("Bronze", 0) == 1 && tier_index("Golden Wumpa", 0) == 3 && tier_index("Uka's Chosen", 0) == 6);
    assert(tier_index("Ancient Spirit", 0) == 7 && tier_index("Gold Mask", 0) == 3 && tier_index("Chaos Grand Prix", 0) == 7);
    assert(tier_index("Gold Mask", 1) == 0 && tier_index("Platinum Relic", 1) == 3 && tier_index("Bronze", 1) == 0);
    /* Itemless's top tier, Master Driver since 2026-11-19, and Oxide Overlord from an older server */
    assert(tier_index("Master Driver", 1) == 7 && tier_index("Oxide Overlord", 1) == 7);
    assert(tier_index("Master Driver", 0) == 0 && tier_index("Oxide Overlord", 0) == 0);
    status_state = 0;
    status_until = monotonic_ms() + 895000;
    assert(runtime_ranked_status(1) == 0 && !status_pending);
    status_until = 0;
    assert(runtime_ranked_status(0) == -1 && status_pending);
    status_pending = 0;
    status_state = 1;
    status_until = monotonic_ms() + 5000;
    assert(runtime_ranked_status(0) == 1);
    /* A fresh check refreshes in the background: the Ranked menu keeps the last answer,
     * so Go To Lobby stays usable while the request is in flight. */
    assert(runtime_ranked_status(1) == 1 && status_pending);
    status_pending = 0;
    status_until = monotonic_ms() - 1;   /* expired: the stale answer holds too */
    assert(runtime_ranked_status(0) == 1 && status_pending);
    status_pending = 0;
    status_until = 0;
}

static void test_status_refresh(void) {
    tier_member_count = 1;
    strcpy(tier_members[0].name, "HostRacer");
    tier_members[0].best_tier = 7;
    tier_members[0].mode_ready[0] = tier_members[0].mode_ready[1] = 1;
    status_season = 1;
    status_pending = 1;
    uint64_t before = monotonic_ms();
    ranked_status_fetch();
    assert(status_season == 2 && status_state == 0 && !status_pending);
    assert(status_until >= before + 895000 && tier_dirty);
    assert(tier_members[0].best_tier == -1 && !tier_members[0].mode_ready[0]);
    assert(!tier_members[0].mode_ready[1]);
    int calls = status_gets;
    assert(runtime_ranked_status(1) == 0);
    ranked_status_fetch();
    assert(status_gets == calls);
    status_until = 0;
    status_reply = "{\"season\":2,\"enabled\":true,\"retry_after\":0}";
    assert(runtime_ranked_status(0) == -1);
    ranked_status_fetch();
    assert(runtime_ranked_status(0) == 1);
    status_http = 503;
    assert(runtime_ranked_status(1) == 1 && status_pending); /* the good answer holds */
    ranked_status_fetch();
    assert(runtime_ranked_status(0) == 0);
    status_http = 200;
    status_pending = 0;
    status_until = 0;
    tier_cache_reset(0, 0);
}

static struct ranked_outbox *make_outbox(void) {
    struct ranked_outbox *out = calloc(1, sizeof *out);
    out->room = 42;
    out->generation = result_generation;
    out->mode = 0;
    out->count = 3;
    snprintf(out->track, sizeof out->track, "electron_avenue");
    runtime_online_mode_ranked_order(out->order, 8);
    /* Honest on-screen positions: two AIs finished between first and second. */
    out->order[0].pos = 1;
    out->order[1].pos = 4;
    out->order[2].pos = 3;
    return out;
}

static void reset(void) {
    runtime_ranked_race_begin();
    memset(post_replies, 0, sizeof post_replies);
    start_new_race_at = 0;
    sent = 0;
}

static void test_resolution(void) {
    reset();
    ranked_sender(make_outbox());
    assert(sent == 1);
    assert(!strcmp(sent_target, "/ryunet/ranked-result?name=LocalHost"));
    assert(strstr(sent_body, "\"room\":42"));
    assert(strstr(sent_body, "\"mode\":0"));
    assert(strstr(sent_body, "\"track\":\"electron_avenue\""));
    if (!strstr(sent_body, "\"order\":[{\"name\":\"HostRacer\",\"pos\":1,\"dnf\":false,\"time\":900,\"dc\":false},"))
        fprintf(stderr, "ACTUAL BODY: %s\n", sent_body);
    assert(strstr(sent_body, "{\"v\":2,"));
    assert(strstr(sent_body, "\"order\":[{\"name\":\"HostRacer\",\"pos\":1,\"dnf\":false,\"time\":900,\"dc\":false},"
                 "{\"name\":\"SecondRacer\",\"pos\":4,\"dnf\":true,\"time\":0,\"dc\":true},"
                 "{\"name\":\"ThirdRacer\",\"pos\":3,\"dnf\":false,\"time\":1200,\"dc\":false}]"));
    /* the local player's own result: its laps up to its finish stamp */
    assert(strstr(sent_body, "\"self\":{\"finished\":true,\"time\":900,\"laps\":[300,600,900]}}"));
    struct runtime_ranked_result result;
    assert(runtime_ranked_result_copy(&result) && result.delta == 45 && result.mmr == 1045);
}

static void test_guest_pending_then_delta(void) {
    reset();
    strcpy(transfer_reply, "{\"status\":\"pending\"}");
    ranked_sender(make_outbox());
    assert(sent == RANKED_RETRIES);   /* the whole budget goes on waiting for the host */
    struct runtime_ranked_result result;
    assert(!runtime_ranked_result_copy(&result)); /* waits for the host */
    strcpy(transfer_reply, "{\"status\":\"resolved\",\"race\":8,\"delta\":30,\"mmr\":1030,\"placements\":4,\"tier\":\"Golden Wumpa\"}");
    ranked_sender(make_outbox());
    assert(sent == RANKED_RETRIES + 1);
    assert(runtime_ranked_result_copy(&result) && result.delta == 30 && result.mmr == 1030);
}

static void test_migrated_pending_then_score(void) {
    int span = 0;
    for (int i = 1; i < RANKED_RETRIES; ++i)
        span += ranked_retry_delay_ms(i, 1, 0);
    assert(span > 12000 && RANKED_RETRIES == 8);
    assert(ranked_retry_delay_ms(1, 1, 0) == 300);
    assert(ranked_retry_delay_ms(1, 0, 0) == 3000);
    assert(ranked_retry_delay_ms(2, 1, 1) == 1000);

    reset();
    post_replies[0] = "{\"status\":\"pending\",\"finish_ticks\":\"v1;1=930;2=940\"}";
    post_replies[1] = "{\"status\":\"resolved\",\"mode\":0,\"delta\":-25,\"delta_applied\":-18,"
        "\"ranked\":false,\"placements\":3,\"finish_ticks\":\"v1;1=930;2=940\"}";
    ranked_sender(make_outbox());
    struct runtime_ranked_result r;
    assert(sent == 2 && runtime_ranked_result_copy(&r));
    assert(!r.ranked && r.delta == -18 && r.placements == 3 && r.finish_count == 2);
}

static void test_room_change_clears_the_card(void) {
    reset();
    ranked_sender(make_outbox());
    struct runtime_ranked_result result;
    assert(runtime_ranked_result_copy(&result));
    session_room = 43; /* the next room: the last room's delta has nowhere to show */
    assert(!runtime_ranked_result_copy(&result));
    session_room = 42;
}

static void test_gives_up_after_retries(void) {
    reset();
    transfer_status = 0; /* the server cannot be reached */
    strcpy(transfer_reply, "");
    ranked_sender(make_outbox());
    assert(sent == RANKED_RETRIES);
    struct runtime_ranked_result result;
    assert(!runtime_ranked_result_copy(&result));
    transfer_status = 200;
}

static void test_rejected_report_drops_out(void) {
    reset();
    strcpy(transfer_reply, "report does not match the room");
    transfer_status = 409;
    ranked_sender(make_outbox());
    assert(sent == 1); /* a refusal is an answer, not a reason to retry */
    struct runtime_ranked_result result;
    assert(!runtime_ranked_result_copy(&result));
    transfer_status = 200;
}

static void test_tier_batch_response(void) {
    char combined_tier[40];
    int combined_mmr = 0;
    const char *combined = "{\"tiers0\":{},\"tiers1\":{\"guest\":\"Sacred Fire\"},\"mmr0\":{},\"mmr1\":{\"guest\":1600}}";
    assert(!ranked_mode_field(combined, "tiers", 0, "guest", combined_tier, sizeof combined_tier, NULL));
    assert(ranked_mode_field(combined, "tiers", 1, "guest", combined_tier, sizeof combined_tier, NULL));
    assert(!strcmp(combined_tier, "Sacred Fire"));
    assert(!ranked_mode_field(combined, "mmr", 0, "guest", NULL, 0, &combined_mmr));
    assert(ranked_mode_field(combined, "mmr", 1, "guest", NULL, 0, &combined_mmr) && combined_mmr == 1600);
    char tier[40];
    const char *reply = "{\"mode\":0,\"tiers\":{\"hostracer\":\"Golden Wumpa\"},\"mmr\":{\"hostracer\":1045}}";
    assert(ranked_tier_reply(reply, "hostracer", tier, sizeof tier));
    assert(!strcmp(tier, "Golden Wumpa"));
    assert(!ranked_tier_reply(reply, "missing", tier, sizeof tier));
    assert(!ranked_tier_reply("{\"hostracer\":\"Golden Wumpa\"}", "hostracer", tier, sizeof tier));
    int mmr = 0;
    assert(ranked_mmr_reply(reply, "hostracer", &mmr) && mmr == 1045);
    assert(!ranked_mmr_reply(reply, "missing", &mmr));
}

static void test_tier_before_first_race(void) {
    session_room = 0;
    int mode = -1;
    assert(runtime_ranked_tier("HostRacer", &mode) == 0 && mode == 0);
    assert(runtime_ranked_badge("HostRacer", &mode) == -1 && mode == 0);
    session_room = 42;
    pthread_mutex_lock(&lock);
    tier_cache_reset(0, 0);
    pthread_mutex_unlock(&lock);
    assert(runtime_ranked_tier("HostRacer", &mode) == 0 && mode == 0);
    pthread_mutex_lock(&lock);
    tier_members[0].tier = 5;
    pthread_mutex_unlock(&lock);
    tier_members[0].mode = 0;
    tier_members[0].mmr = 2468;
    tier_members[0].best_tier = 6;
    tier_members[0].best_mode = 1;
    assert(runtime_ranked_tier("HostRacer", &mode) == 5 && mode == 0);
    assert(runtime_ranked_mmr("HostRacer") == 2468);
    assert(runtime_ranked_badge("HostRacer", &mode) == 6 && mode == 1);
    assert(!strcmp(runtime_ranked_tier_name(1, 5), "Ultimate Sacred Fire"));
}

static void test_best_badge(void) {
    int mode = -1;
    assert(runtime_ranked_badge("Waiting on Player...", &mode) == -1);
    assert(runtime_ranked_badge(NULL, &mode) == -1);
    assert(!ranked_best_mode(5, 2100, 4, 2300));
    assert(ranked_best_mode(4, 2300, 5, 2100));
    assert(!ranked_best_mode(5, 2300, 5, 2100));
    assert(ranked_best_mode(5, 2100, 5, 2300));
    assert(!ranked_best_mode(0, 0, 0, 0));
}

static void test_tier_worker_refresh(void) {
    local_name = "HostRacer";
    pthread_mutex_lock(&lock);
    tier_cache_reset(0, 0);
    pthread_mutex_unlock(&lock);
    int mode = -1;
    assert(runtime_ranked_badge("HostRacer", &mode) == -1);
    tier_fetch_enabled = 1;
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, ranked_tier_worker, NULL));
    for (int i = 0; i < 300; ++i) {
        if (runtime_ranked_badge("HostRacer", &mode) == 7 && mode == 1) break;
        nanosleep(&(struct timespec){0, 10000000}, NULL);
    }
    assert(runtime_ranked_badge("HostRacer", &mode) == 7 && mode == 1);
    int tier = -1, mmr = -1, placements = -1, position = -1;
    assert(runtime_ranked_profile("HostRacer", 0, &tier, &mmr, &placements, &position));
    assert(tier == 3 && mmr == 1045 && placements == 3 && position == 42);
    assert(runtime_ranked_profile("HostRacer", 1, &tier, &mmr, &placements, &position));
    assert(tier == 7 && mmr == 3000 && placements == 0 && position == 7);
    assert(runtime_ranked_tier("HostRacer", NULL) == 3);
    assert(runtime_ranked_mmr("HostRacer") == 1045);
    __atomic_store_n(&tier_revision, 1, __ATOMIC_RELAXED);
    for (int i = 0; i < 300; ++i) {
        if (runtime_ranked_badge("HostRacer", &mode) == 7 && mode == 0) break;
        nanosleep(&(struct timespec){0, 10000000}, NULL);
    }
    assert(runtime_ranked_badge("HostRacer", &mode) == 7 && mode == 0);
    session_room = 0;
    for (int i = 0; i < 300; ++i) {
        if (runtime_ranked_badge("HostRacer", &mode) == 7) break;
        nanosleep(&(struct timespec){0, 10000000}, NULL);
    }
    assert(runtime_ranked_badge("HostRacer", &mode) == 7);
    __atomic_store_n(&tier_legacy, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&tier_revision, 0, __ATOMIC_RELAXED);
    for (int i = 0; i < 300; ++i) {
        if (runtime_ranked_badge("HostRacer", &mode) == 7 && mode == 1) break;
        nanosleep(&(struct timespec){0, 10000000}, NULL);
    }
    assert(runtime_ranked_badge("HostRacer", &mode) == 7 && mode == 1);
    __atomic_store_n(&tier_legacy, 0, __ATOMIC_RELAXED);
    session_mode = 1;
    assert(runtime_ranked_badge("HostRacer", &mode) == 7);
    session_mode = 0;
    assert(runtime_ranked_badge("HostRacer", &mode) == 7);
    assert(__atomic_load_n(&tier_gets, __ATOMIC_RELAXED) >= 2);
    pthread_cancel(thread);
    pthread_join(thread, NULL);
}

static void test_result_snapshot(void) {
    reset();
    session_room = 42;
    session_mode = 0;
    runtime_ranked_race_begin();
    strcpy(transfer_reply, "{\"participants\":[{\"mmr\":9999,\"delta\":999}],\"status\":\"resolved\",\"delta\":-35,\"delta_applied\":-5,\"mmr_before\":5,\"mmr\":0,\"ranked\":true,\"ranked_before\":true,\"tier_before\":\"Bronze\",\"tier\":\"Bronze\",\"placements\":0}");
    struct ranked_outbox *box = make_outbox();
    box->generation = result_generation;
    ranked_sender(box);
    struct runtime_ranked_result result;
    assert(runtime_ranked_result_copy(&result));
    assert(result.delta == -5 && result.mmr == 0 && result.before == 5);
    box = make_outbox();
    box->generation = result_generation;
    runtime_ranked_race_begin();
    ranked_sender(box);
    assert(!runtime_ranked_result_copy(&result)); /* Late reply cannot overwrite next race. */
    strcpy(transfer_reply, "{\"participants\":[{\"mmr\":9999}],\"status\":\"resolved\",\"delta\":45,\"ranked\":false,\"ranked_before\":false,\"placements\":4}");
    box = make_outbox();
    box->generation = result_generation;
    ranked_sender(box);
    assert(runtime_ranked_result_copy(&result));
    assert(!result.ranked && result.placements == 4 && result.mmr == 0);
    assert(sent == 3); /* Placement responses are complete, not retried. */
    runtime_ranked_race_begin();
}

static void test_display_finishes(void) {
    struct runtime_ranked_result r={0};
    const char *wrong[]={"","v1;","v1;2=3;","v1;1=0","v1;0=1","v1;9=-1","v1;4=8;4=9",
        "v1;12=34x","v1;1=2147483648","v1;18446744073709551616=1",
        "v1;1=1;2=2;3=3;4=4;5=5;6=6;7=7;8=8;9=9"};
    for (size_t i=0;i<sizeof wrong/sizeof wrong[0];++i) {
        snprintf(transfer_reply,sizeof transfer_reply,"{\"finish_ticks\":\"%s\"}",wrong[i]);
        assert(!read_display_finishes(transfer_reply,&r) && !r.finish_count);
    }
    assert(read_display_finishes("{\"finish_ticks\":\"v1;1=1;2=2;3=3;4=4;5=5;6=6;7=7;8=8\"}",&r)==8);
    session_mode=0;
    session_room=42;
    const char *states[]={"pending","void","resolved"};
    for (int i=0;i<3;++i) {
        reset();
        snprintf(transfer_reply,sizeof transfer_reply,
            "{\"status\":\"%s\",\"finish_ticks\":\"v1;1844186030=1607113;1826982285=1734278\",\"delta\":15}",states[i]);
        ranked_sender(make_outbox());
        assert(runtime_ranked_result_copy(&r)==(i==2));
        assert(r.finish_count==2 && r.finishes[0].pid==1844186030 && r.finishes[1].ticks==1734278);
        assert(!strstr(sent_body,"1607113") && !strstr(sent_body,"1734278"));
        session_room=43;
        assert(!runtime_ranked_result_copy(&r) && !r.finish_count);
        session_room=42;
        session_mode=1;
        assert(!runtime_ranked_result_copy(&r) && !r.finish_count);
        session_mode=0;
        struct ranked_outbox *old=make_outbox();
        runtime_ranked_race_begin();
        ranked_sender(old);
        assert(!runtime_ranked_result_copy(&r) && !r.finish_count);
    }
}

static void test_late_finish_evidence(void) {
    const char *resolved = "{\"status\":\"resolved\",\"mode\":0,\"delta\":25,\"mmr\":1045,"
        "\"tier\":\"Golden Wumpa\",\"finish_pending\":true,\"finish_ticks\":\"v1;1=930;2=940\"}";
    const char *waiting = "{\"status\":\"pending\"}";
    const char *voided = "{\"status\":\"void\",\"finish_pending\":true}";
    struct runtime_ranked_result r;
    reset();
    post_replies[0] = resolved;
    post_replies[1] = waiting; /* stale score state cannot undo the resolved delta */
    post_replies[2] = "{\"status\":\"resolved\",\"delta\":-10,\"finish_ticks\":\"v1;2=940\"}";
    ranked_sender(make_outbox());
    assert(sent == 3 && runtime_ranked_result_copy(&r) && r.delta == 25 && r.mmr == 1045);
    assert(r.finish_count == 1 && r.finishes[0].pid == 2 && !r.finishes[1].pid);

    reset();
    post_replies[0] = resolved;
    post_replies[1] = "{\"status\":\"void\"}"; /* all witnesses contradicted */
    ranked_sender(make_outbox());
    assert(sent == 2 && runtime_ranked_result_copy(&r) && r.delta == 25 && !r.finish_count);

    reset();
    post_replies[0] = voided;
    post_replies[1] = "{\"status\":\"void\",\"finish_pending\":false,\"finish_ticks\":\"v1;3=1777\"}";
    ranked_sender(make_outbox());
    assert(sent == 2 && !runtime_ranked_result_copy(&r) && r.finish_count == 1 && r.finishes[0].ticks == 1777);
    assert(!strstr(sent_body, "1777"));

    reset();
    post_replies[0] = "{\"status\":\"void\",\"participants\":[{\"finish_pending\":true}]}";
    ranked_sender(make_outbox());
    assert(sent == 1 && !runtime_ranked_result_copy(&r));

    reset();
    post_replies[0] = resolved;
    post_replies[1] = resolved;
    start_new_race_at = 2;
    ranked_sender(make_outbox());
    assert(sent == 2 && !runtime_ranked_result_copy(&r) && !r.finish_count);

    reset();
    for (int i = 0; i < RANKED_RETRIES; ++i) post_replies[i] = i ? waiting : resolved;
    ranked_sender(make_outbox());
    assert(sent == 1 + RANKED_FINISH_POLLS && runtime_ranked_result_copy(&r) && !r.finish_count);
    reset();
    for (int i = 0; i < RANKED_RETRIES; ++i) post_replies[i] = i < RANKED_RETRIES - 2 ? waiting : voided;
    ranked_sender(make_outbox());
    assert(sent == RANKED_RETRIES && !runtime_ranked_result_copy(&r));
    reset();
}

static void test_tier_cache_replaces_departed_players(void) {
    session_room=0;session_mode=0;tier_cache_reset(UINT64_MAX,0);
    for (int i=0;i<RANKED_TIER_MEMBERS;++i) {
        char name[17];snprintf(name,sizeof name,"Racer_%02d",i);
        runtime_ranked_tier(name,NULL);
        tier_members[i].touched=(uint64_t)i+1;
    }
    tier_members[0].touched=UINT64_MAX; /* Still active. */
    runtime_ranked_tier("Fresh_Player",NULL);
    assert(tier_member_count==RANKED_TIER_MEMBERS);
    assert(!strcmp(tier_members[0].name,"Racer_00"));
    assert(!strcmp(tier_members[1].name,"Fresh_Player"));
    assert(tier_members[1].best_tier==-1 && !tier_members[1].mode_ready[0]);
}

static void test_tier_survives_room_change(void) {
    tier_cache_reset(UINT64_MAX, 0);
    session_room = 0;
    runtime_ranked_tier("HostRacer", NULL);
    tier_members[0].best_tier = 6;
    tier_members[0].best_mode = 1;
    tier_members[0].mode_ready[0] = tier_members[0].mode_ready[1] = 1;
    tier_members[0].mode_tier[0] = 5;
    tier_members[0].mode_tier[1] = 6;
    session_room = 42;
    session_mode = 1;
    assert(runtime_ranked_tier("HostRacer", NULL) == 6);
    session_room = 0;
    assert(runtime_ranked_badge("HostRacer", NULL) == 6);
}

int main(void) {
    test_status_contract();
    test_status_refresh();
    test_resolution();
    test_guest_pending_then_delta();
    test_migrated_pending_then_score();
    test_room_change_clears_the_card();
    test_gives_up_after_retries();
    test_rejected_report_drops_out();
    test_result_snapshot();
    test_display_finishes();
    test_late_finish_evidence();
    test_tier_batch_response();
    test_tier_before_first_race();
    test_best_badge();
    test_tier_worker_refresh();
    test_tier_cache_replaces_departed_players();
    test_tier_survives_room_change();
    puts("ranked-test: ok");
    return 0;
}
