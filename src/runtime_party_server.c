#define _GNU_SOURCE
/* Server-backed private-room party sessions (opt-in: BB_PARTY_SERVER=1).
 *
 * The default build keeps private-room parties entirely client-side
 * (cusa13795-session-<host> + sessions/members-<sid>.txt in runtime_services.c). When a
 * host leaves, its session is deleted, every guest gets a session-delete, and the game
 * tears down/recreates the native party on each guest — corrupting the TLSF allocator.
 *
 * With BB_PARTY_SERVER=1 the party lives on the RyuNET server (server/party_session.go).
 * The host promotes a successor BEFORE quitting so the session is never deleted: no guest
 * gets a delete, no teardown runs. A guest learns it became host by polling the member
 * view and flips its native role in place.
 *
 * SAFETY: nothing here touches native objects while a race is running
 * (runtime_room_mode_race_frozen()). A promotion seen mid-race is remembered and applied
 * only after runtime_room_mode_end_race(). This is the "no bug during a private race"
 * guarantee requested for stage 2.
 */
#include "runtime.h"
#include "runtime_http.h"
#include "runtime_json.h"
#include "runtime_np_online.h"
#include "runtime_friends.h"
#include "runtime_party_room.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static int enabled;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char session_id[96];      /* cusa13795-session-<host>, from the server */
static char my_name[24];
static char owner_name[24];      /* current server-side owner; tells us if we're still host */
static unsigned long long seen_generation;
static int pending_promote;       /* a promotion arrived while a race was frozen */
static int was_racing;            /* last tick saw a race running */
static char deferred_successor[24]; /* host: successor to promote once the race ends */
static enum { PARTY_PRIVATE, PARTY_QUEUE_GROUP, PARTY_QUEUE_SOLO } matchmaking_mode;
static int matchmaking_host_lost_done; /* requeue once when the queue's host disappears */

/* The members poll runs on a thread of its own. runtime_party_server_tick runs on lobby frames and online race frames;
 * a blocking request there, up to the socket's 8 s timeout,
 * froze the room (log of 19/11 19:22: a few frames in 5 s). At most one poll every 2 s; the tick reads the latest
 * reply, and what it does with it stays on the game's thread. */
#define POLL_INTERVAL_NS 2000000000ull
static int poll_busy, poll_ready;
static uint64_t poll_next;
static char poll_target[512], poll_reply[2048];
/* Session names are reusable. A private-room poll may arrive after a
 * search starts, even when both sessions have the same name. */
static uint64_t poll_epoch, poll_started_epoch;
static void invalidate_members_locked(void) {
    ++poll_epoch;
    poll_ready=0;
    poll_next=0;
    /* The one outstanding worker owns poll_busy until it finishes. */
}

static void *poll_members(void *unused) {
    (void)unused;
    char target[sizeof poll_target], body[sizeof poll_reply];
    pthread_mutex_lock(&lock);
    snprintf(target, sizeof target, "%s", poll_target);
    pthread_mutex_unlock(&lock);
    body[0] = 0;
    const int status = runtime_ryunet_request("GET", target, body, sizeof body);
    pthread_mutex_lock(&lock);
    if (status == 200 && poll_started_epoch==poll_epoch) {
        memcpy(poll_reply, body, sizeof poll_reply);
        poll_reply[sizeof poll_reply - 1] = 0;
        poll_ready = 1;
    }
    poll_busy = 0;
    pthread_mutex_unlock(&lock);
    return NULL;
}

int runtime_party_server_enabled(void) { return enabled; }

/* ---- Closed rooms and kicks (server: party_session.go partyAdmit / partySetClosed / partyKick) ----
 * want_closed: the player's choice (the menu's Room tab, kept in the settings): their own session takes invited
 * players only. room_closed: as the server last said. kicked_seen: this player's name is in the "kicked" list of
 * the session it is in (the host sent it away): handled once per session. */
static int want_closed, room_closed, kicked_seen;
static char kicked_by[24];
static uint64_t kicked_at_ms; /* runtime_wait_clock / 1e6 when the kick was acted on, 0 never */

struct Post {
    char target[512];
    const char *what;
};

static void *post_job(void *arg) {
    struct Post *job = arg;
    char body[256];
    const int status = runtime_ryunet_request("POST", job->target, body, sizeof body);
    fprintf(stderr, "Party server: %s status=%d\n", job->what, status);
    free(job);
    return NULL;
}

/* A POST on a thread of its own: the callers are the menu's thread and the game's. */
static void post_async(const char *target, const char *what) {
    struct Post *job = calloc(1, sizeof *job);
    pthread_t worker;
    if (!job) return;
    snprintf(job->target, sizeof job->target, "%s", target);
    job->what = what;
    if (pthread_create(&worker, NULL, post_job, job)) {
        free(job);
        return;
    }
    pthread_detach(worker);
}

/* Our own session: the one we created and still own. */
static int own_session_locked(void) {
    const char *me = runtime_np_get_online_name();
    char own[96];
    if (!me || !*me || !session_id[0]) return 0;
    snprintf(own, sizeof own, "cusa13795-session-%s", me);
    return !strcasecmp(session_id, own) && (!owner_name[0] || !strcasecmp(owner_name, me));
}

static void send_privacy(int closed) {
    pthread_mutex_lock(&lock);
    char target[512];
    const int own = own_session_locked();
    if (own) snprintf(target, sizeof target, "/v1/sessions/%s/privacy?name=%s&closed=%d", session_id, my_name, !!closed);
    pthread_mutex_unlock(&lock);
    if (own) post_async(target, closed ? "room closed (invited players only)" : "room open");
}

void runtime_party_server_set_closed(int closed) {
    /* Kept even before the party server is enabled: the menu sends the saved choice once at start, which can
     * come before runtime_party_server_init, and every session created later must still be closed (2026-12-02). */
    pthread_mutex_lock(&lock);
    const int changed = want_closed != !!closed;
    want_closed = !!closed;
    pthread_mutex_unlock(&lock);
    if (changed) send_privacy(closed);
}

int runtime_party_server_room_host(int *closed) {
    if (!enabled) return 0;
    pthread_mutex_lock(&lock);
    const int own = own_session_locked();
    if (closed) *closed = room_closed;
    pthread_mutex_unlock(&lock);
    return own;
}

void runtime_party_server_owner(char out[24]) {
    pthread_mutex_lock(&lock);
    snprintf(out, 24, "%s", enabled && session_id[0] ? owner_name : "");
    pthread_mutex_unlock(&lock);
}

int runtime_party_server_kick(const char *who) {
    if (!enabled || !who || !*who) return 0;
    for (const char *c = who; *c; ++c)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_' || *c == '-'))
            return 0;
    pthread_mutex_lock(&lock);
    char target[512];
    const int own = own_session_locked() && strcasecmp(who, my_name);
    if (own) snprintf(target, sizeof target, "/v1/sessions/%s/kick?name=%s&who=%s", session_id, my_name, who);
    pthread_mutex_unlock(&lock);
    if (!own) return 0;
    fprintf(stderr, "Party server: kicking %s from our room\n", who);
    post_async(target, "kick");
    return 1;
}

int runtime_party_server_admit(const char *sid) {
    if (!enabled || !sid || !*sid) return 0;
    const char *me = runtime_np_get_online_name();
    if (!me || !*me) return 0;
    char target[512], body[256];
    snprintf(target, sizeof target, "/v1/sessions/%s/admit?name=%s", sid, me);
    const int status = runtime_ryunet_request("GET", target, body, sizeof body);
    fprintf(stderr, "Party server: may %s join %s? status=%d %s\n", me, sid, status, status == 200 ? "" : body);
    if (status != 403) return 0; /* yes, or no answer: the game's own join decides, as before */
    if (strstr(body, "\"kicked\"")) return PARTY_REFUSED_KICKED;
    if (strstr(body, "\"closed\"")) return PARTY_REFUSED_CLOSED;
    if (strstr(body, "\"full\"")) return PARTY_REFUSED_FULL;
    return 0; /* "signed request needed": an unregistered nickname, as before */
}

int runtime_party_server_kicked_recently(void) {
    pthread_mutex_lock(&lock);
    const uint64_t at = kicked_at_ms;
    pthread_mutex_unlock(&lock);
    return at && runtime_wait_clock() / 1000000ull - at < 12000; /* the server's cooldown is 10 s */
}

void runtime_party_server_init(void) {
    /* Server-backed parties are the default now. BB_PARTY_SERVER=0 remains as an escape hatch
     * for debugging the old native-teardown path; no command-line flag needed to use server. */
    const char *v = getenv("BB_PARTY_SERVER");
    enabled = !(v && !strcmp(v, "0"));
    if (!enabled) return;
    fprintf(stderr, "Party server: server-backed private sessions enabled (default)\n");
}

/* Create the party session on the server. Called from the client's POST /v1/sessions
 * interception once the host picks its session id. Returns 1 when the server created it. */
int runtime_party_server_create(const char *sid) {
    if (!enabled || !sid || !*sid) return 0;
    /* The native POST /v1/sessions interception fires again on every takeover recreation.
     * Do not replace an active session: that resets the server generation and desyncs every
     * guest (the "loading on rejoin" bug). Skip when we already track a session. */
    const char *me = runtime_np_get_online_name();
    if (!me || !*me) return 0;
    /* Only our own session counts as active: the one kept from joining someone else's room
     * (cusa13795-session-TachoGHC) made every later room of ours report to it, so the host's team
     * points went to a session it did not own and the guests polled the wrong one (20/11). */
    char own[96];
    snprintf(own, sizeof own, "cusa13795-session-%s", me);
    pthread_mutex_lock(&lock);
    const int have = session_id[0] != 0 && !strcasecmp(session_id, own);
    char stale[96];
    snprintf(stale, sizeof stale, "%s", session_id);
    pthread_mutex_unlock(&lock);
    if (have) {
        fprintf(stderr, "Party server: create skipped, session already active\n");
        return 1;
    }
    if (stale[0]) fprintf(stderr, "Party server: leaving the joined session %s for our own room\n", stale);
    char target[256], body[512];
    snprintf(target, sizeof target, "/v1/sessions?name=%s", me);
    if (runtime_ryunet_request("POST", target, body, sizeof body) != 200) {
        fprintf(stderr, "Party server: create failed for %s\n", me);
        return 0;
    }
    const char *id = runtime_json_field(body, "sessionId");
    pthread_mutex_lock(&lock);
    if (id && *id == '"') {
        size_t n = 0;
        ++id;
        while (id[n] && id[n] != '"' && n + 1 < sizeof session_id) { session_id[n] = id[n]; ++n; }
        session_id[n] = 0;
    } else {
        snprintf(session_id, sizeof session_id, "%s", sid);
    }
    snprintf(my_name, sizeof my_name, "%s", me);
    snprintf(owner_name, sizeof owner_name, "%s", me); /* we just created it */
    invalidate_members_locked();
    seen_generation = 0;
    pending_promote = 0;
    kicked_seen = 0;
    const int closed = want_closed;
    pthread_mutex_unlock(&lock);
    fprintf(stderr, "Party server: created %s\n", session_id);
    if (closed) send_privacy(1); /* the player's choice, kept in the settings, for every room of theirs */
    return 1;
}

/* Guest joining a private room: mirror the join on the server so it knows the members. */
int runtime_party_server_join(const char *sid) {
    if (!enabled || !sid || !*sid) return 0;
    const char *me = runtime_np_get_online_name();
    if (!me || !*me) return 0;
    char target[512], body[256];
    snprintf(target, sizeof target, "/v1/sessions/%s/members?name=%s", sid, me);
    int status = runtime_ryunet_request("POST", target, body, sizeof body);
    fprintf(stderr, "Party server: join %s status=%d\n", me, status);
    /* "Full" is the server's count, which kept the names of players no longer there (2026-12-26: 5 in the room, refused
     * three times). How many fit is the host's game's word: this player goes in as in any room, asks for its mode and its
     * members by the session's name, and does not leave it; a room really full refuses it in the game. */
    if (status == 403 && strstr(body, "\"full\""))
        fprintf(stderr, "Party server: the server counts that room as full: the host's game decides\n");
    else if (status == 403) {
        /* refused (runtime_party_room.h): this player stays where it was, its own session kept */
        fprintf(stderr, "Party server: the server refused the join: %s\n", body);
        /* the game joins the host's party anyway (it ignores the 403): it leaves again as a kicked player does,
         * and the takeover must not send it back meanwhile */
        kicked_at_ms = runtime_wait_clock() / 1000000ull;
        if (strstr(body, "\"kicked\"")) return -PARTY_REFUSED_KICKED;
        if (strstr(body, "\"closed\"")) return -PARTY_REFUSED_CLOSED;
    }
    /* The join response carries the session id; read it so guests poll the same id. */
    const char *id = runtime_json_field(body, "sessionId");
    pthread_mutex_lock(&lock);
    if (id && *id == '"') {
        size_t n = 0; ++id;
        while (id[n] && id[n] != '"' && n + 1 < sizeof session_id) { session_id[n] = id[n]; ++n; }
        session_id[n] = 0;
    } else {
        snprintf(session_id, sizeof session_id, "%s", sid);
    }
    snprintf(my_name, sizeof my_name, "%s", me);
    owner_name[0] = 0; /* guest: learn the real owner from the first poll */
    seen_generation = 0;
    invalidate_members_locked();
    kicked_seen = 0;
    room_closed = 0;
    pthread_mutex_unlock(&lock);
    return status == 200;
}

/* Matchmaking/Ranked parties get the same server-backed session as private rooms. While the
 * party is only queueing (no ctrRoom yet) there is no server host to detect a native quit, so
 * the shared session is the only place a survivor can learn the host left. Host creates it;
 * guests join the host's deterministic id and poll it like private rooms. */
void runtime_party_server_matchmaking(int i_am_host, const char *host_name) {
    if (!enabled) return;
    pthread_mutex_lock(&lock);
    /* A guest leaving a private race can have no role and no peer yet.
     * Never turn the previous private session into a queue by default. */
    matchmaking_mode = PARTY_PRIVATE;
    matchmaking_host_lost_done = 0;
    invalidate_members_locked();
    pthread_mutex_unlock(&lock);
    char sid[96];
    if (i_am_host) {
        const char *me = runtime_np_get_online_name();
        if (!me || !*me) return;
        snprintf(sid, sizeof sid, "cusa13795-session-%s", me);
        if (!runtime_party_server_create(sid)) return;
    } else if (host_name && *host_name) {
        snprintf(sid, sizeof sid, "cusa13795-session-%s", host_name);
        if (runtime_party_server_join(sid)!=1) return;
    } else return;
    pthread_mutex_lock(&lock);
    if (!strcasecmp(sid,session_id))
        matchmaking_mode = host_name && *host_name ? PARTY_QUEUE_GROUP : PARTY_QUEUE_SOLO;
    pthread_mutex_unlock(&lock);
}

struct Leave {
    char target[512], me[24];
};

static void *delete_member(void *arg) {
    struct Leave *job = arg;
    char body[256];
    const int status = runtime_ryunet_request("DELETE", job->target, body, sizeof body);
    fprintf(stderr, "Party server: queue leave %s status=%d\n", job->me, status);
    free(job);
    return NULL;
}

/* Quitting a queue: drop ourselves from the shared session so the server either promotes the
 * next member or deletes the session. The survivors poll that change and requeue immediately.
 * The request goes to a thread of its own: run on the game's thread (menu_return hook) it
 * stalled the frame for the server's round trip (log 20/11 12:46: 870 ms to 129.151.105.177). */
void runtime_party_server_matchmaking_leave(int keep_party) {
    if (!enabled) return;
    pthread_mutex_lock(&lock);
    const int mm = matchmaking_mode;
    char sid[96], me[24];
    snprintf(sid, sizeof sid, "%s", session_id);
    snprintf(me, sizeof me, "%s", my_name);
    matchmaking_mode = PARTY_PRIVATE;
    if (mm) invalidate_members_locked();
    pthread_mutex_unlock(&lock);
    if (keep_party || !mm || !sid[0] || !me[0]) return;
    struct Leave *job = calloc(1, sizeof *job);
    pthread_t worker;
    if (job) {
        snprintf(job->target, sizeof job->target, "/v1/sessions/%s/members/me?name=%s", sid, me);
        snprintf(job->me, sizeof job->me, "%s", me);
    }
    if (!job || pthread_create(&worker, NULL, delete_member, job)) {
        free(job);
        return; /* the server drops a silent member when the RyuNET connection closes */
    }
    pthread_detach(worker);
}

/* Host leaving: promote the successor on the server before the native quit.
 * successor is a nickname from the room roster (runtime_room_members). */
int runtime_party_server_promote(const char *successor) {
    if (!enabled || !successor || !*successor) return 0;
    pthread_mutex_lock(&lock);
    const int has = session_id[0] != 0;
    char sid[96], owner[24];
    snprintf(sid, sizeof sid, "%s", session_id);
    snprintf(owner, sizeof owner, "%s", owner_name);
    const char *me = my_name;
    pthread_mutex_unlock(&lock);
    if (!has) return 0;
    /* Only the current owner may promote. After an earlier promotion this client is no
     * longer host (403 from the server); skip instead of spamming a rejected request. */
    /* The server keeps nicknames in lower case (signedOwner): "ryu7w7" is "Ryu7w7". Compared
     * exactly, every host with a capital letter skipped the promotion and its leaving closed the
     * room for everyone (19/11). */
    if (owner[0] && me[0] && strcasecmp(owner, me) != 0) {
        fprintf(stderr, "Party server: promote skipped, not owner (owner=%s me=%s)\n", owner, me);
        return 0;
    }
    char target[512], body[256];
    snprintf(target, sizeof target, "/ryunet/party-promote?name=%s&sid=%s&to=%s",
             me ? me : "", sid, successor);
    int status = runtime_ryunet_request("POST", target, body, sizeof body);
    fprintf(stderr, "Party server: promote to %s status=%d\n", successor, status);
    if (status == 200) {
        pthread_mutex_lock(&lock);
        snprintf(owner_name, sizeof owner_name, "%s", successor); /* we handed it off */
        pthread_mutex_unlock(&lock);
    }
    return status == 200;
}

/* Host left during a race: remember the successor and promote once the race ends.
 * Never sends a request or touches native state while a race is running. */
void runtime_party_server_defer_promote(const char *successor) {
    if (!enabled || !successor || !*successor) return;
    pthread_mutex_lock(&lock);
    snprintf(deferred_successor, sizeof deferred_successor, "%s", successor);
    pthread_mutex_unlock(&lock);
    fprintf(stderr, "Party server: deferred promote to %s until race ends\n", successor);
}

/* Poll the member view for a host change. Called from the lobby frame.
 * While a race runs we never touch native state: we only remember that a promotion was
 * seen. When the race ends (tick no longer frozen), that deferred promotion is applied
 * through the normal host-change path below. This keeps private races bug-free. */
void runtime_party_server_tick(void) {
    if (!enabled) return;
    const int racing = runtime_online_mode_race_running() || runtime_room_mode_race_frozen();

    /* A promotion that arrived during a race is applied on the first frame after it ends. */
    if (was_racing && !racing) {
        pthread_mutex_lock(&lock);
        int deferred = pending_promote;
        pending_promote = 0;
        char succ[24];
        snprintf(succ, sizeof succ, "%s", deferred_successor);
        deferred_successor[0] = 0;
        pthread_mutex_unlock(&lock);
        if (deferred) fprintf(stderr, "Party server: race ended; server owner changed during race\n");
        /* A host that left mid-race must promote now that it is safe. */
        if (succ[0]) {
            fprintf(stderr, "Party server: race ended, promoting deferred successor %s\n", succ);
            /* runtime_party_server_promote uses its own lock-free path; safe to call here. */
            runtime_party_server_promote(succ);
        }
    }
    was_racing = racing;

    pthread_mutex_lock(&lock);
    char sid[96], me[24];
    snprintf(sid, sizeof sid, "%s", session_id);
    snprintf(me, sizeof me, "%s", my_name);
    const uint64_t epoch = poll_epoch;
    pthread_mutex_unlock(&lock);
    if (!sid[0] || !me[0]) return;

    /* Share a start reference without any extra request. Queue parties
     * receive their race timing through room-alive instead. */
    char target[512], body[sizeof poll_reply];
    snprintf(target, sizeof target, "/v1/sessions/%s/members?name=%s&race=%d", sid, me, !!racing);
    const uint64_t now = runtime_wait_clock();
    pthread_mutex_lock(&lock);
    if (epoch!=poll_epoch) { pthread_mutex_unlock(&lock); return; }
    const int start = !poll_busy && now >= poll_next;
    if (start) {
        poll_busy = 1;
        poll_started_epoch = epoch;
        poll_next = now + POLL_INTERVAL_NS;
        snprintf(poll_target, sizeof poll_target, "%s", target);
    }
    const int ready = poll_ready;
    if (ready) {
        memcpy(body, poll_reply, sizeof body);
        poll_ready = 0;
    }
    pthread_mutex_unlock(&lock);
    if (start) {
        pthread_t thread;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&thread, &attr, poll_members, NULL)) {
            pthread_mutex_lock(&lock);
            poll_busy = 0;
            pthread_mutex_unlock(&lock);
        }
        pthread_attr_destroy(&attr);
    }
    if (!ready) return;
    /* A reply about another session (a poll sent before we changed session: the host's room just before we
     * were kicked, then our own) says nothing about this one: on 02/12 an old "kicked" closed our own room. */
    const char *reply_id = runtime_json_field(body, "sessionId");
    const size_t sid_len = strlen(sid);
    if (reply_id && *reply_id == '"' && (strncasecmp(reply_id + 1, sid, sid_len) || reply_id[1 + sid_len] != '"'))
        return;

    const char *owner = runtime_json_field(body, "owner");
    const char *gen = runtime_json_field(body, "generation");
    unsigned long long g = 0;
    if (gen && *gen) g = strtoull(gen, NULL, 10);
    char ownern[24] = "";
    if (owner && *owner == '"') {
        size_t n = 0; ++owner;
        while (owner[n] && owner[n] != '"' && n + 1 < sizeof ownern) { ownern[n] = owner[n]; ++n; }
        ownern[n] = 0;
    }
    int is_host = ownern[0] && !strcasecmp(ownern, me);   /* the server's owner is lower case */

    /* The room's privacy, and whether its host sent us away: our name (lower case, as the server keeps names)
     * in "kicked". Acted on once, never during a race (after it ends: the poll still says so). */
    const char *closed_field = runtime_json_field(body, "closed");
    const int closed_now = closed_field && !strncmp(closed_field, "true", 4);
    int kicked_now = 0;
    const char *list = strstr(body, "\"kicked\":[");
    if (list && !is_host) {
        char quoted[32];
        size_t n = 0;
        quoted[n++] = '"';
        for (const char *c = me; *c && n + 2 < sizeof quoted; ++c)
            quoted[n++] = (*c >= 'A' && *c <= 'Z') ? (char)(*c - 'A' + 'a') : *c;
        quoted[n++] = '"';
        quoted[n] = 0;
        const char *end = strchr(list, ']');
        const char *hit = strstr(list, quoted);
        kicked_now = hit && end && hit < end;
    }
    pthread_mutex_lock(&lock);
    if (epoch!=poll_epoch) { pthread_mutex_unlock(&lock); return; }
    room_closed = closed_now;
    /* The host's own room says otherwise than its choice (a send lost, or the server restarted and revived it
     * open): send the choice again, at most every 5 s. */
    static uint64_t privacy_resent_ms;
    const uint64_t now_ms = runtime_wait_clock() / 1000000ull;
    const int resend = is_host && want_closed != closed_now && !strcasecmp(sid, session_id) &&
                       now_ms - privacy_resent_ms > 5000;
    if (resend) privacy_resent_ms = now_ms;
    const int resend_closed = want_closed;
    const int act_kick = kicked_now && !kicked_seen && !racing && !strcasecmp(sid, session_id);
    if (act_kick) {
        kicked_seen = 1;
        kicked_at_ms = runtime_wait_clock() / 1000000ull;
        snprintf(kicked_by, sizeof kicked_by, "%s", ownern);
        session_id[0] = 0; /* out of it: no more polls, promotions or points for that session */
        owner_name[0] = 0;
    }
    pthread_mutex_unlock(&lock);
    if (resend) {
        fprintf(stderr, "Party server: our room is %s on the server, sending our choice again\n",
                closed_now ? "closed" : "open");
        send_privacy(resend_closed);
    }
    if (act_kick) {
        fprintf(stderr, "Party server: %s kicked us from %s: leaving the room\n", ownern, sid);
        runtime_friends_notice(RF_EVENT_KICKED_OUT, ownern);
        runtime_public_itemless_kicked();
        return;
    }

    pthread_mutex_lock(&lock);
    if (epoch!=poll_epoch) { pthread_mutex_unlock(&lock); return; }
    int changed = g != seen_generation;
    seen_generation = g;
    char prev_owner[24];
    snprintf(prev_owner, sizeof prev_owner, "%s", owner_name);
    const int mm = matchmaking_mode;
    const int mm_done = matchmaking_host_lost_done;
    /* Keep local owner in sync with the server so promote() knows if we are still host. */
    if (ownern[0]) snprintf(owner_name, sizeof owner_name, "%s", ownern);
    pthread_mutex_unlock(&lock);

    if (changed) {
        fprintf(stderr, "Party server: session generation=%llu owner=%s%s%s\n",
                g, ownern, is_host ? " (me)" : "", racing ? " [racing: deferred]" : "");
        if (is_host && racing) {
            /* Remember it; never touch native state while a race is in progress. */
            pthread_mutex_lock(&lock);
            pending_promote = 1;
            pthread_mutex_unlock(&lock);
        }
        /* This records the server owner. Native race transport promotion is handled separately. */
        /* A queue has no ctrRoom to push us: when the session owner changes away from the
         * host we were following, the survivor requeues in the same mode instead of bengong. */
        if (mm==PARTY_QUEUE_GROUP && !mm_done && !racing && !runtime_public_found_room() &&
            prev_owner[0] && ownern[0] &&
            strcasecmp(prev_owner, ownern)) {   /* "Ryu7w7" (ours) and "ryu7w7" (the server's) are one */
            pthread_mutex_lock(&lock);
            if (epoch!=poll_epoch) { pthread_mutex_unlock(&lock); return; }
            matchmaking_host_lost_done = 1;
            pthread_mutex_unlock(&lock);
            fprintf(stderr, "Party server: queue host %s left (owner now %s), aborting queue\n",
                    prev_owner, ownern);
            runtime_public_itemless_abort_queue();
        }
    }
}
