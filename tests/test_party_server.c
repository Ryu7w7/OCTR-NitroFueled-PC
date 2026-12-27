/* Tests for the server-backed private-party module (runtime_party_server.c).
 * Proves the stage-2 guarantee: no native state is touched while a private race runs —
 * a host leaving mid-race defers the promote until the race ends.
 * Standalone build: include the module source and stub its 4 runtime dependencies. */
#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Stubs the module links against. Declare before including the module. */
static int g_frozen, g_native_racing;
static int g_found_room, g_queue_aborts;
static char g_last_request[512];
static int g_requests;
static char g_reply[2048];
static char g_online_name[24] = "HostA";
static char g_promote_request[512];
static int g_kicks, g_hold_get;
static int g_status = 200;

void runtime_friends_notice(int kind, const char *name) { (void)kind; (void)name; }
void runtime_public_itemless_kicked(void) { ++g_kicks; }
int runtime_room_mode_race_frozen(void) { return g_frozen; }
int runtime_online_mode_race_running(void) { return g_native_racing; }
const char *runtime_np_get_online_name(void) { return g_online_name; }
int runtime_ryunet_request(const char *method, const char *target, char *body, size_t size) {
    ++g_requests;
    g_last_request[0] = 0;
    strncat(g_last_request, method, sizeof g_last_request - strlen(g_last_request) - 1);
    strncat(g_last_request, " ", sizeof g_last_request - strlen(g_last_request) - 1);
    strncat(g_last_request, target, sizeof g_last_request - strlen(g_last_request) - 1);
    if (strstr(target, "party-promote")) snprintf(g_promote_request, sizeof g_promote_request, "%s", g_last_request);
    if (body && size) {
        size_t n = strlen(g_reply);
        if (n >= size) n = size - 1;
        memcpy(body, g_reply, n);
        body[n] = 0;
    }
    if (!strcmp(method,"GET") && __atomic_load_n(&g_hold_get,__ATOMIC_ACQUIRE)==1) {
        __atomic_store_n(&g_hold_get,2,__ATOMIC_RELEASE);
        while (__atomic_load_n(&g_hold_get,__ATOMIC_ACQUIRE)==2) usleep(1000);
    }
    return g_status;
}
int runtime_public_found_room(void) { return g_found_room; }
void runtime_public_itemless_abort_queue(void) { ++g_queue_aborts; }
#include "../src/runtime_party_server.c"

/* The members poll runs on its own thread: wait for it to finish. */
static void wait_poll(void) {
    for (int i = 0; i < 2000; ++i) {
        pthread_mutex_lock(&lock);
        const int busy = poll_busy;
        pthread_mutex_unlock(&lock);
        if (!busy) return;
        usleep(1000);
    }
    assert(!"members poll never finished");
}

static void reset(void) {
    g_frozen = g_native_racing = 0; g_requests = 0;
    g_last_request[0] = 0; g_reply[0] = 0;
#ifdef _WIN32
    assert(!_putenv_s("BB_PARTY_SERVER", "1"));
#else
    setenv("BB_PARTY_SERVER", "1", 1);
#endif
    runtime_party_server_init();
    /* seed a session so promote/tick have an id */
    strcpy(g_reply, "{\"sessionId\":\"cusa13795-session-HostA\"}");
    runtime_party_server_create("cusa13795-session-HostA");
}

static void deliver(const char *body) {
    wait_poll();
    pthread_mutex_lock(&lock);
    assert(strlen(body)<sizeof poll_reply);
    strcpy(poll_reply,body);
    poll_ready=1;
    poll_next=UINT64_MAX;
    pthread_mutex_unlock(&lock);
    runtime_party_server_tick();
}

/* The server counts players no longer there: "full" is not a refusal, the room is followed all the same; kicked and closed are */
static void test_full_is_followed(void) {
    reset();
    g_status = 403;
    strcpy(g_reply, "{\"error\":\"full\"}");
    assert(runtime_party_server_join("cusa13795-session-Other") >= 0);
    assert(!strcmp(session_id, "cusa13795-session-Other"));
    strcpy(g_reply, "{\"error\":\"closed\"}");
    assert(runtime_party_server_join("cusa13795-session-Third") == -PARTY_REFUSED_CLOSED);
    strcpy(g_reply, "{\"error\":\"kicked\"}");
    assert(runtime_party_server_join("cusa13795-session-Third") == -PARTY_REFUSED_KICKED);
    assert(!strcmp(session_id, "cusa13795-session-Other"));
    g_status = 200;
    kicked_at_ms = 0;
    puts("PASS a room the server counts as full is followed");
}

static void test_guest_to_ranked(void) {
    const char *first="{\"owner\":\"FormerHost\",\"generation\":7}";
    const char *second="{\"owner\":\"Other\",\"generation\":8}";
    g_found_room=g_native_racing=g_frozen=g_queue_aborts=0;
    strcpy(g_reply,"{\"sessionId\":\"cusa13795-session-formerhost\"}");
    assert(runtime_party_server_join("cusa13795-session-FormerHost")==1);
    deliver(first);
    /* No native role or remote name during private party teardown. */
    runtime_party_server_matchmaking(0,"");
    deliver(second);
    assert(!g_queue_aborts && !matchmaking_mode);
    /* A response already waiting from the private party must not carry
     * over, even if the next party has the same deterministic id. */
    strcpy(poll_reply,second);
    poll_ready=1;
    runtime_party_server_matchmaking(0,"FormerHost");
    assert(!poll_ready && matchmaking_mode);
    deliver(first);
    assert(!g_queue_aborts);
    deliver(second);
    assert(g_queue_aborts==1);
    deliver(first);
    assert(g_queue_aborts==1);
    runtime_party_server_matchmaking_leave(1);
    /* Pause the real poll worker after the mock HTTP exchange and release
     * it after a new queue has reused the old deterministic session ID. */
    strcpy(g_reply,second);
    __atomic_store_n(&g_hold_get,1,__ATOMIC_RELEASE);
    poll_next=0;
    runtime_party_server_tick();
    for (int n=0;n<2000 && __atomic_load_n(&g_hold_get,__ATOMIC_ACQUIRE)!=2;++n) usleep(1000);
    assert(__atomic_load_n(&g_hold_get,__ATOMIC_ACQUIRE)==2);
    strcpy(g_reply,"{\"sessionId\":\"cusa13795-session-formerhost\"}");
    runtime_party_server_matchmaking(0,"FormerHost");
    __atomic_store_n(&g_hold_get,0,__ATOMIC_RELEASE);
    wait_poll();
    assert(!poll_ready && matchmaking_mode);
    deliver(first);
    assert(g_queue_aborts==1);
    runtime_party_server_matchmaking_leave(1);
    /* A host of a solo search is never following the previous owner. */
    strcpy(g_reply,"{\"sessionId\":\"cusa13795-session-hosta\"}");
    runtime_party_server_matchmaking(1,NULL);
    assert(matchmaking_mode);
    deliver(first);
    assert(g_queue_aborts==1);
    runtime_party_server_matchmaking_leave(1);
    assert(runtime_party_server_join("cusa13795-session-HostA")==1);
    deliver("{\"owner\":\"FormerHost\",\"generation\":9,\"kicked\":[\"hosta\"]}");
    assert(g_kicks==1 && !session_id[0]);
    puts("PASS stale private owner, in-flight reply, current queue follower, solo host and direct kick");
}

int main(void) {
    reset();
    assert(runtime_party_server_enabled());

    /* Host leaves mid-race: no promote request is sent, promote is deferred. */
    g_frozen = 1;
    g_requests = 0;
    runtime_party_server_defer_promote("GuestB");
    assert(g_requests == 0); /* nothing touched while racing */

    /* Still racing on the next tick: poll may happen (read-only) but no promote yet. */
    runtime_party_server_tick();
    wait_poll();
    assert(strstr(g_last_request, "GET") == g_last_request); /* only the read-only poll */
    assert(!strstr(g_last_request, "party-promote"));
    /* Lobby frames within the poll interval start no other request (it once ran every frame, blocking). */
    const int polls = g_requests;
    for (int frame = 0; frame < 50; ++frame) runtime_party_server_tick();
    wait_poll();
    assert(g_requests == polls);

    /* Race ends: tick applies the deferred promote. */
    g_frozen = 0;
    g_requests = 0;
    g_promote_request[0] = 0;
    strcpy(g_reply, "{\"owner\":\"GuestB\",\"generation\":2}");
    runtime_party_server_tick();
    assert(strstr(g_promote_request, "party-promote") != NULL); /* promote now sent */
    assert(strstr(g_promote_request, "to=GuestB") != NULL);

    /* Re-creating while racing is deduped: it must NOT reset the server session
     * (that desync caused the "loading on rejoin" bug). No request is sent. */
    g_frozen = 1;
    g_requests = 0;
    strcpy(g_reply, "{\"sessionId\":\"cusa13795-session-HostA\"}");
    assert(runtime_party_server_create("cusa13795-session-HostA") == 1);
    assert(g_requests == 0); /* skipped: session already active */

    /* Hosting a room after joining someone else's: our own session is created, not the joined one kept
     * (the host's points went to a session it did not own, 20/11). */
    g_frozen = 0;
    strcpy(g_reply, "{\"sessionId\":\"cusa13795-session-tachoghc\"}");
    runtime_party_server_join("cusa13795-session-TachoGHC");
    g_requests = 0;
    strcpy(g_reply, "{\"sessionId\":\"cusa13795-session-hosta\"}");
    assert(runtime_party_server_create("cusa13795-session-HostA") == 1);
    assert(g_requests == 1 && strstr(g_last_request, "POST /v1/sessions?name=HostA"));
    assert(!strcmp(session_id, "cusa13795-session-hosta"));
    g_requests = 0;
    assert(runtime_party_server_create("cusa13795-session-HostA") == 1);   /* our own: kept */
    assert(g_requests == 0);

    /* A party owner change must only abort a queue, never a found room or race. */
    wait_poll();
    for (int scenario = 0; scenario < 4; ++scenario) {
        g_found_room = scenario == 1;
        g_frozen = scenario == 2;
        g_native_racing = scenario == 3;
        g_queue_aborts = 0;
        pthread_mutex_lock(&lock);
        matchmaking_mode = 1;
        matchmaking_host_lost_done = 0;
        seen_generation = 1;
        strcpy(owner_name, "OldHost");
        strcpy(poll_reply, "{\"owner\":\"NewHost\",\"generation\":2}");
        poll_ready = 1;
        poll_next = UINT64_MAX;
        pthread_mutex_unlock(&lock);
        runtime_party_server_tick();
        assert(g_queue_aborts == (scenario == 0));
        runtime_party_server_tick();
        assert(g_queue_aborts == (scenario == 0));
    }

    g_requests = 0;
    matchmaking_mode = 1;
    runtime_party_server_matchmaking_leave(1);
    assert(!matchmaking_mode && !g_requests && !strcmp(session_id, "cusa13795-session-hosta"));

    test_full_is_followed();
    test_guest_to_ranked();
#ifdef _WIN32
    assert(!_putenv_s("BB_PARTY_SERVER", ""));
#else
    unsetenv("BB_PARTY_SERVER");
#endif
    puts("Party server: race-safety tests passed");
    return 0;
}
