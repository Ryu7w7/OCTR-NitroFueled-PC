/* Public Itemless: authenticated search extension and lobby confirmation. */
#define _GNU_SOURCE
#ifndef SACREDFIRE_RELEASE
#define SACREDFIRE_RELEASE "unversioned"
#endif
#include "runtime.h"
#include "runtime_http.h"
#include "runtime_json.h"
#include "runtime_track_time.h"
#include "runtime_track_path.h"
#include "runtime_hall_of_fame.h"
#include "runtime_np_online.h"
#include "runtime_ranked.h"
#include "bb_sha256.h"
#include "runtime_party_room.h"
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include <ctype.h>
#include <pthread.h>
#include <time.h>
#include <math.h>
#ifdef _WIN32
#include "compat_win.h"
#include <windows.h>
#else
#include <sys/random.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

static pthread_once_t device_once = PTHREAD_ONCE_INIT;
static char device_id[65];

static void init_ranked_device(void) {
    char machine[160] = "", input[224];
#ifdef _WIN32
    HMODULE library = LoadLibraryA("advapi32.dll");
    if (!library) return;
    typedef LSTATUS (WINAPI *ReadRegistry)(HKEY,LPCSTR,LPCSTR,DWORD,LPDWORD,PVOID,LPDWORD);
    ReadRegistry read = (ReadRegistry)GetProcAddress(library,"RegGetValueA");
    DWORD size = sizeof machine;
    LSTATUS status = read ? read(HKEY_LOCAL_MACHINE,"SOFTWARE\\Microsoft\\Cryptography","MachineGuid",
        RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY,NULL,machine,&size) : ERROR_INVALID_FUNCTION;
    FreeLibrary(library);
    if (status != ERROR_SUCCESS) return;
#else
    FILE *file = fopen("/etc/machine-id","r");
    if (!file) file = fopen("/var/lib/dbus/machine-id","r");
    if (!file) return;
    char *read = fgets(machine,sizeof machine,file);
    fclose(file);
    if (!read) return;
#endif
    size_t length = strcspn(machine,"\r\n");
    if (length < 16 || length >= sizeof machine - 1) return;
    machine[length] = 0;
    for (size_t i=0;i<length;++i) machine[i]=(char)tolower((unsigned char)machine[i]);
    int count = snprintf(input,sizeof input,"SacredFire Ranked device v1:%s",machine);
    if (count < 0 || (size_t)count >= sizeof input) return;
    uint8_t digest[32];
    bb_sha256((const unsigned char *)input,(uint64_t)count,digest);
    for (int i=0;i<32;++i) snprintf(device_id+i*2,3,"%02x",digest[i]);
}

static const char *ranked_device(void) {
    pthread_once(&device_once,init_ranked_device);
    return device_id;
}

static pthread_mutex_t mode_lock = PTHREAD_MUTEX_INITIALIZER;
static int installed, selected, ranked_selected, searching, allow_party;
/* The Online menu's background search (OCTR_RANKED_QUEUE_BUTTON, runtime_ranked_queue.c): its mode select's Go
 * puts the player in the server's Ranked queue instead of searching. */
static int background_choice;
void runtime_ranked_queue_join(int mode);
int runtime_ranked_queue_available(void);   /* runtime_ranked_queue.c: 0 unless BB_RANKED_QUEUE=1 */
void runtime_ranked_queue_leave(const char *why);
int runtime_ranked_queue_state(void);
void runtime_ranked_queue_tick(void);
void runtime_ranked_queue_discord(int mode, uint64_t room);   /* Discord's Join: ready at once, that room */
int runtime_online_mode_mode_select_index(void);   /* runtime_online_mode.c: 0 Normal, 1 Itemless */
int runtime_net_is_online(void);
/* The overlay menu's Ranked page (bbport_overlay.cpp RankedTab, its own thread): 0/1 search Normal/Itemless in the
 * background, 2 cancel; taken on the game's thread (runtime_public_itemless_poll_ranked_request). */
static int queue_request = -1;
void runtime_ranked_queue_request(int what) { __atomic_store_n(&queue_request, what, __ATOMIC_SEQ_CST); }
/* Whether the party is in a Ranked search. Survives reset_locked (which follows a leave) so a
 * guest that takes over as host re-searches Ranked, not Casual (2026-11-19). */
static int joined_ranked;
/* Snapshot of the found room's mode, used to return to the right ModeSelect on a party leave. */
static int joined_itemless;
__attribute__((weak)) void bbgpu_notify(const char *, const char *, const char *, int, const void *, uint64_t);
static uint64_t last_departure_room, last_departure_version, last_departure_pid;
static uint64_t room_alive_after;
static uint64_t left_room_pending; /* Survives lobby teardown until the actual leave. */
static volatile int room_left_reported; /* reset on join, dedups the two leave hooks */
static uint64_t race_host_room, race_host_pid, pending_host_room, host_attempt_until, host_retry_after;
static uint64_t prepromoted_room;
static int local_race_quitting;
static int had_public_race;
static void **match_session_manager;
static void (ABI *native_start_match_host)(void *);
static void (ABI *native_bind_race_connection)(void *, void *);
static void (ABI *native_set_race_connection)(void *, void *);
static void (ABI *native_race_switch_original)(void *, void *);
static uint64_t (ABI *native_take_racer_ownership)(void *, void *);
static void **race_racers, **race_object_root;
static _Thread_local uint64_t race_switch_departed;
static int (ABI *native_remove_player_original)(void *,void *);
static uint64_t (ABI *native_peer_leave_original)(void *);
static unsigned char *party_trace_image;
static size_t image_bytes;
static void (ABI *native_join_match_host)(void *, uint64_t, const char *, const char *);
static unsigned char *race_join_state_call;
static void *race_join_old_connection, *race_join_old_peer;
static int race_join_drained;
static uint64_t race_join_room, race_join_until, race_lobby_host_pid;
/* A guest joining the promoted host during a race (updated): the lobby, its host and document, to ask again.
 * The game gives a join about 5 s; a guest that reaches the new host only through the server's tunnel needs
 * longer, and when the join fails the game makes the guest the host of a session of its own: from then on it
 * races alone (26/11, TachoGHC: every other kart frozen). While the join is on (race_join_until), the game
 * may not start hosting (start_match_host); the join is asked again instead, at most every 2 s. */
static void *race_join_self;
static char *race_join_host, *race_join_doc;
static uint64_t race_join_retry_at;
static int race_join_blocked, race_join_attempts, race_join_wait_idle;
static uint64_t race_join_serial;
/* text up to n bytes (or its end), its own copy */
static char *copy_text(const char *s, unsigned n) {
    if (!s) return NULL;
    size_t len=strnlen(s,n);
    char *out=malloc(len+1);
    if (out) { memcpy(out,s,len); out[len]=0; }
    return out;
}
static uint64_t race_handoff_departed_pid;
static int handoff_host_lost;   /* the race connection is held after a host loss; the next bind is a handoff */
static uint64_t handoff_sync_until;
static int handoff_sync_role;
/* Old-connection drop notifications can trail the new connection's add. */
static uint64_t handoff_verify_until, handoff_verify_next;
/* Guest-to-guest proof after migration. Under mode_lock. The HTTP worker
 * only hands off PIDs. It never touches the native race or its connection. */
static struct GuestBinding {
    uint64_t room, host, serial, until;
    void *connection;
    uint64_t peers[8], received;
    int count;
} guest_binding;
static uint64_t guest_binding_serial;
/* Ranked crossings outlive a change of host, but never a different ballot.
 * mode_lock protects both directions. No native objects cross to the HTTP thread. */
struct LapRace {
    uint64_t room, seed, host, generation;
    int limit;
};
struct LapRow {
    uint64_t pid;
    int ticks[5], count;
};
static struct LapRace local_lap_race;
static struct LapRow local_laps;
static struct LapBatch {
    struct LapRace race;
    uint64_t sent;
    struct LapRow rows[8];
    int count;
} pending_laps;
/* The race held during a host loss and since when (HO.give_up_ms); handoff_given_up until the next race. */
static void *handoff_held_race;
static uint64_t handoff_held_since;
static int handoff_given_up;

static int confirmed_itemless, confirmed_ranked;
static uint64_t request_nonce, registration_nonce, confirmed_room;
static unsigned char *room_owner;
static uint64_t matchmaking_room;
/* Only the search that actually admitted this guest can be reused. */
static uint64_t lobby_join_search;
static unsigned char *matchmaking_owner;
static int matchmaking_search, matchmaking_created;
static int waiting_for_opponent, awaiting_public_peer, prepare_requeue_host;
static uint64_t lobby_host_retry_at;
static uint64_t public_search_since, departure_sent_room;
static void (ABI *native_send_departure)(void);
static int (ABI *native_remove_player)(void *, void *);
static void (ABI *native_disconnect_player)(void *, uint64_t);
static uint64_t requeued_room;
static struct PendingLobbyCreate {
    uint64_t room, search, version;
    unsigned host_len, backend_len;
    char docs[];
} *pending_lobby_create, *pending_lobby_join;

/* A same-room CreateLobby can reach a guest while its old peer connection is
 * still live. Keep the authenticated room documents, never a native object
 * from the previous transport. All fields are guarded by mode_lock. */
static struct LobbyPromotion {
    struct PendingLobbyCreate *create;
    uint64_t room, host, until, retry_at, limit;
    int detached, registered;
} lobby_promotion;
static uint64_t promoted_room, promoted_guard_until;
/* Only set by a confirmed Ranked vote recovery document. Cleared by the
 * release roster, a new room or a real exit. Access under mode_lock. */
static uint64_t vote_recovery_room;
static uint64_t vote_guard_until, vote_rows_until;
static uint64_t vote_back_until, vote_listener_hint, vote_listener_until;
/* The gameplay socket and the authenticated matchmaking seat are independent.
 * A native close can precede the replacement listener notice by a round trip.
 * Only a live heartbeat for this ballot can extend a transfer past 35s. */
enum { VOTE_TRANSFER_MAX_MS=300000, VOTE_RENEW_MS=35000 };
static uint64_t vote_transport_until, vote_paused_at, vote_paused_host;
static int vote_restore_screen;
static uint64_t vote_restore_after;
static int vote_locked_pick; /* 1..3, zero until native selection is final */
static int vote_recovered, vote_raced, vote_grid_committed;
/* Only the game thread reads the actual race timer. The HTTP worker
 * exchanges snapshots under mode_lock and never calls into the game. */
static struct GridProgress {
    uint64_t since, pending, leader;
    int moving, returning;
} grid_progress;
extern float rr_race_clock(void);
static int64_t vote_elapsed=-1;
static uint64_t vote_epoch;
/* Slot is a UI hint. A late entrant may have drawn a different third
 * choice, so also carry the original host's committed internal track ID. */
static struct VoteResult { char name[256]; int mode; } vote_result, vote_observed;
static int vote_observed_pick;
static struct VoteChoice { uint64_t pid; int slot; } vote_local, vote_choices[8];
static uint64_t vote_member_ids[8];
static void forget_ballot_locked(void) {
    grid_progress=(struct GridProgress){0};
    ++vote_epoch;
    vote_listener_hint=vote_listener_until=vote_back_until=0;
    vote_transport_until=vote_paused_at=vote_paused_host=vote_restore_after=0;
    vote_restore_screen=0;
    vote_rows_until=0;
    vote_locked_pick=vote_recovered=vote_raced=vote_grid_committed=0;
    vote_elapsed=-1;
    vote_result=vote_observed=(struct VoteResult){0};
    vote_observed_pick=0;
    vote_local=(struct VoteChoice){0};
    memset(vote_choices,0,sizeof vote_choices);
    memset(vote_member_ids,0,sizeof vote_member_ids);
}
static void clear_lobby_promotion_locked(void) {
    free(lobby_promotion.create);
    lobby_promotion=(struct LobbyPromotion){0};
    promoted_room=promoted_guard_until=0;
}

/* A surviving guest already owns the matchmaking lobby. Only its peer
 * connection needs replacing. Never reuse the in-race retry or binding state. */
static struct LobbyGuest {
    void *owner, *previous, *previous_peer;
    uint64_t room, host, version, until, retry_at, idle_retry_at;
    int attempts, fallback, drained, detached, registered;
    int prepare_attempts;
    uint64_t prepare_retry_at, limit;
    int recovering, bound, awaiting_roster, awaiting_election;
    uint64_t roster_deadline;
    uint64_t stable_until, back_until, retry_screen_at;
    int menu_returned, held_leave;
    struct PendingLobbyCreate *ready;
} lobby_guest;
static int guest_holding_locked(uint64_t room);
static int guest_recovery_locked(uint64_t room) {
    return room && confirmed_ranked && confirmed_room==room && lobby_guest.recovering &&
        lobby_guest.room==room && guest_holding_locked(room);
}
static int step_lobby_guest(uint64_t now);
static int step_lobby_promotion(uint64_t now);
static void restore_vote_screen(void);
static int transfer_locked(uint64_t room,uint64_t now);
static int outstanding_transfer_locked(uint64_t room,uint64_t now);
static int held_members_locked(uint64_t room,uint64_t now,uint64_t *ids,uint64_t *host);

static void clear_lobby_guest_locked(void) {
    free(lobby_guest.ready);
    lobby_guest=(struct LobbyGuest){0};
}

int runtime_public_waiting_for_opponent(void) {
    int count = __atomic_load_n(&waiting_for_opponent, __ATOMIC_ACQUIRE);
    return count ? count : __atomic_load_n(&awaiting_public_peer, __ATOMIC_ACQUIRE);
}
static int menu_party_returned = 1;
/* The player's own party when they last entered a lobby session (a search, a private room),
 * before any room member joined it: 1 when they went alone. */
static int party_at_entry = 1;
/* That session is a private room: leaving it never brings anyone along, not even a party that
 * came in together (2026-11-16, the user: leaving a private room must not group you with anyone). */
static int entry_private;
static int private_lobby_open;
static int guest_room_open; /* this player is on the room's own screens */
static int queue_return_pending, party_return_received, party_exit_sent;
static int ranked_return_party;
static void (ABI *native_party_quit_trace)(void *);
static int ranked_party_size(void);
/* Entering a lobby session: from now on, going back to the menus may bring the party along. */
static void arm_party_return(void) {
    if (__atomic_exchange_n(&menu_party_returned,0,__ATOMIC_SEQ_CST)) {
        ranked_return_party = 0;
        __atomic_store_n(&party_exit_sent,0,__ATOMIC_SEQ_CST);
        __atomic_store_n(&party_at_entry,ranked_party_size(),__ATOMIC_SEQ_CST);
        __atomic_store_n(&entry_private,0,__ATOMIC_SEQ_CST);
    }
}
static void arm_private_room(void) {
    arm_party_return();
    __atomic_store_n(&entry_private,1,__ATOMIC_SEQ_CST);
    __atomic_store_n(&private_lobby_open,0,__ATOMIC_SEQ_CST);
}
static void (ABI *native_party_return)(void *);
static uint64_t search_mark, search_ui_at, search_poll_after, search_policy_at, search_poll_serial;
static int search_elapsed_base, search_timeout = 180, search_range, search_is_ranked;
static int search_server_active, search_poll_running, search_timeout_pending;
static int party_return_check;
static void return_to_party_menu(void);
/* Stays up after the server reports "matched" so a party member leaving during the found
 * screen still notifies the remaining player. Cleared only on a real reset. */
static int match_found;
static void send_confirmed_departure(uint64_t departing_room);
static void notify_room_left_via(const char *via);
static void notify_room_left(void);
int runtime_public_vote_guest_hold(void);

typedef void *(ABI *Search)(void **, void *, const char *, unsigned, void *);
typedef void *(ABI *Register)(void **, void *, const char *, unsigned);
typedef void *(ABI *Cancel)(void **, void *, uint64_t, void *);
typedef void *(ABI *Leave)(void **, void *, uint64_t);
typedef void (ABI *Join)(void *, uint64_t, uint64_t, const char *, unsigned, const char *, unsigned);
typedef void (ABI *Create)(void *, uint64_t, uint64_t, uint64_t, const char *, unsigned, const char *, unsigned);
typedef void (ABI *Notice)(const char *, void *);
static Search native_search;
static Register native_register;
static Cancel native_cancel;
static Leave native_leave;
static Join native_join, native_update;
static Create native_create, native_merge;
static Notice native_notice;
static void (ABI *native_destroy)(void *);
static void (ABI *native_disbanded)(void *, uint64_t);
static void (ABI *native_kicked)(void *, uint64_t);
static char rejection[512];
static void **network_manager;
/* The lobby's state (0x94efa0's object, [0x2ab3cd8]): +0x160 the lobby type the game opens its menu by when it enters
 * a lobby (getLobbyMenuToEnter 0xeb8b50): 1 Octane_Lobby_Matchmaking (the search and public room), 4 PrivateGame,
 * else WaitingRoom / Main. The mode select's Go to lobby sets 1 (0xebd380); the direct entry does it itself. */
static void **lobby_state;
static void **participants;
static void **party_manager;
static void (ABI *native_placeable_event)(void *, void *);
static void (ABI *native_stop_matchmaking)(void *);
static void (ABI *native_cancel_queue)(void *);
static void (ABI *native_leave_race_session)(void *,int);
static void (ABI *native_reset_race_session)(void *);
static void (ABI *native_close_party_lobby)(int);
static void ABI stop_search_keep_party(void *self) {
    unsigned char *manager=self;
    native_cancel_queue(*(void **)(manager+0x58));
    void *session=*(void **)(manager+0x90);
    native_leave_race_session(session,1);
    native_reset_race_session(session);
    native_close_party_lobby(0);
}
static void (ABI *native_return_to_lobby)(void);
static uint64_t session_generation;
static void (ABI *native_make_handle)(void **, void *);
static void (ABI *native_resolve_handle)(void **);
static void *(ABI *native_meta_field)(void *, const char *);
static void *(ABI *native_leaderboard_ready)(void *);
static void (ABI *native_release_object)(void *);
static void (ABI *native_destroy_handle)(void **);

static int itemless_client_available(void) {
    const char *assets = getenv("BB_PRIVATE_ARCHIVE_PATCHES");
    return installed && assets && *assets;
}

static uint64_t check_clock(void);
static void *ptr(const void *,size_t);
static void *resolve_private_target(void **slot);
static void handoff_racers(const char *tag, int reclaim);
static void notice(const char *message);
static uint64_t capability_next;
static int capability_running, capability_supported;
static void *capability_worker(void *unused) {
    (void)unused;
    char body[16384] = "";
    const int status = runtime_ryunet_request("GET", "/ryunet/theme", body, sizeof body);
    const char *value = status == 200 ? runtime_json_field(body, "itemless_matchmaking") : NULL;
    if (value && *value == '1' && (value[1] == ',' || value[1] == '}' || isspace((unsigned char)value[1])))
        __atomic_store_n(&capability_supported, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&capability_running, 0, __ATOMIC_RELEASE);
    return NULL;
}
int runtime_public_itemless_available(void) {
    if (!itemless_client_available()) return 0;
    const char *v = getenv("BB_PUBLIC_ITEMLESS");
    if ((v && !strcmp(v, "1")) || __atomic_load_n(&capability_supported, __ATOMIC_ACQUIRE)) return 1;
    /* A server unavailable at launch must not disable Itemless for the whole session. */
    const uint64_t now = check_clock();
    if (now >= __atomic_load_n(&capability_next, __ATOMIC_RELAXED) && !__atomic_exchange_n(&capability_running, 1, __ATOMIC_ACQ_REL)) {
        __atomic_store_n(&capability_next, now + 5000, __ATOMIC_RELAXED);
        pthread_t worker;
        if (pthread_create(&worker, NULL, capability_worker, NULL))
            __atomic_store_n(&capability_running, 0, __ATOMIC_RELEASE);
        else pthread_detach(worker);
    }
    return 0;
}

/* mode_lock held. The guarded native call and its saved join data have the same lifetime. */
static void clear_race_join_locked(void) {
    if (race_join_room && race_join_state_call)
        memcpy(race_join_state_call,"\xe8\x85\xe8\xff\xff",5);
    race_join_room = race_join_until = race_join_retry_at = 0;
    race_join_attempts = race_join_blocked = race_join_wait_idle = 0;
    race_join_old_connection = race_join_old_peer = race_join_self = NULL;
    race_join_drained=0;
    free(race_join_host);
    free(race_join_doc);
    race_join_host = race_join_doc = NULL;
}

static void reset_locked(void) {
    vote_recovery_room=0;
    forget_ballot_locked();
    clear_lobby_promotion_locked();
    clear_race_join_locked();
    handoff_held_race = NULL;
    handoff_held_since = 0;
    handoff_given_up = 0;
    __atomic_store_n(&race_lobby_host_pid,0,__ATOMIC_RELEASE);
    host_retry_after = 0;
    clear_lobby_guest_locked();
    lobby_join_search=0;
    __atomic_add_fetch(&session_generation, 1, __ATOMIC_SEQ_CST);
    pending_host_room = 0;
    host_attempt_until = 0;
    race_handoff_departed_pid = 0;
    __atomic_store_n(&handoff_host_lost,0,__ATOMIC_RELEASE);
    handoff_sync_until = 0;
    handoff_sync_role = 0;
    handoff_verify_until=handoff_verify_next=0;
    guest_binding=(struct GuestBinding){0};
    local_lap_race=(struct LapRace){0};
    local_laps=(struct LapRow){0};
    pending_laps=(struct LapBatch){0};
    prepare_requeue_host = 0;
    free(pending_lobby_create);
    pending_lobby_create = NULL;
    free(pending_lobby_join);
    pending_lobby_join = NULL;
    __atomic_store_n(&awaiting_public_peer,0,__ATOMIC_RELEASE);
    requeued_room = public_search_since = departure_sent_room = 0;
    __atomic_store_n(&waiting_for_opponent, 0, __ATOMIC_RELEASE);
    matchmaking_room = 0;
    matchmaking_owner = NULL;
    matchmaking_search = matchmaking_created = 0;
    confirmed_room = 0;
    confirmed_itemless = confirmed_ranked = 0;
    room_owner = NULL;
    request_nonce = 0;
    searching = 0;
    allow_party = 0;
    search_mark = search_ui_at = search_poll_after = search_policy_at = 0;
    search_elapsed_base = search_range = search_is_ranked = search_server_active = search_poll_running = 0;
    match_found = 0;
    search_timeout = 180;
    search_timeout_pending = 0;
    party_return_check = 0;
    ++search_poll_serial;
}
void runtime_public_itemless_reset(void) {
    pthread_mutex_lock(&mode_lock);
    reset_locked();
    pthread_mutex_unlock(&mode_lock);
}
void runtime_public_itemless_party_ready(void) {
    pthread_mutex_lock(&mode_lock);
    allow_party = registration_nonce != 0;
    pthread_mutex_unlock(&mode_lock);
}
/* The host is back in the online menus: the room's private flag must not follow it into the
 * next mode (2026-11-17: matchmaking with a party opened the private lobby's map selector). */
static void clear_room_private(unsigned char *party) { if (party) party[0x6c] = 0; }
/* Takeover stays inside the same room. Reset only party-exit bookkeeping; a full online-session
 * reset destroys lobby-player state while the native room still references it. */
void runtime_public_itemless_takeover_host(void) {
    if (__atomic_load_n(&menu_party_returned, __ATOMIC_SEQ_CST))
        __atomic_store_n(&party_at_entry, ranked_party_size(), __ATOMIC_SEQ_CST);
    __atomic_store_n(&entry_private, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&queue_return_pending, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&party_return_received, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&menu_party_returned, 0, __ATOMIC_SEQ_CST);
    /* A guest never pressed the Ranked/Itemless button locally; it learned the mode from the
     * host's confirmation. Restore it before native re-issues start_search, else the party's
     * Ranked queue restarts as Casual. */
    if (joined_ranked) {
        ranked_selected = 1;
        search_is_ranked = 1;
    }
    if (joined_itemless) selected = 1;
}
/* A guest back in the menus has left the host's room for good, but nothing leaves the party:
 * both sides keep it in their Lobby Members list and the host never hears about it (2026-11-18).
 * Leave it the game's way: 0xa9ffd0 tells the host (message 0x29) and empties the roster. */
static uint64_t guest_quit_at;
/* 1 while this player is a guest in someone's party (the native connection's role). */
static int party_guest(void) {
    unsigned char *party = party_manager ? *party_manager : NULL;
    unsigned char *session = party ? *(void **)(party + 0x18) : NULL;
    if (!session || ranked_party_size() < 2) return 0;
    unsigned char *connection = *(void **)(session + 0x10);
    int role = 0;
    if (connection) memcpy(&role, connection + 0x118, sizeof role);
    return role >= 2;
}
static int leave_party_as_guest(void) {
    if (ranked_return_party) return 0;
    if (guest_quit_at && check_clock() - guest_quit_at < 5000) return 0;
    unsigned char *party = party_manager ? *party_manager : NULL;
    unsigned char *session = party ? *(void **)(party + 0x18) : NULL;
    if (!session || ranked_party_size() < 2) return 0;
    unsigned char *connection = *(void **)(session + 0x10);
    int role = 0;
    if (connection) memcpy(&role, connection + 0x118, sizeof role);
    if (role < 2) return 0;
    guest_quit_at = check_clock();
    if (native_party_quit_trace) native_party_quit_trace(party);
    puts("Online party: guest left the host's party");
    return 1;
}
/* The room's host kicked this player (runtime_party_room.h): it leaves the host's party the game's way, as a
 * guest leaving does (0xa9ffd0: message 0x29 to the host, whose roster drops it, and the roster emptied here);
 * a moment later a private room's screen still open is closed as a guest's is when its host goes back to the
 * menus (route 2, Waiting for Host). The takeover stays away from that room meanwhile
 * (runtime_party_server_kicked_recently). Game thread, never during a race. */
static uint64_t kicked_close_at;
void runtime_public_itemless_kicked(void) {
    guest_quit_at = 0;
    const int left = leave_party_as_guest();
    printf("Online party: the host kicked this player: party %s\n", left ? "left" : "not left (no party as guest)");
    runtime_room_mode_left();
    kicked_close_at = check_clock() + 1500;
}
/* A join the server refused (runtime_party_room.h): the game ignores the 403 and enters the host's party over P2P,
 * a private room or a group (2026-12-02: the group stayed joined while only private rooms were checked). Once it is a
 * guest again (and a moment after, as the room's players spawn), it leaves like a kick. Only a party it entered after
 * the refusal: it must first be seen out of every party (its own session), so a group it was already in stays. */
static uint64_t refused_until, refused_room_at;
static int refused_saw_solo;
void runtime_public_itemless_refused(int refused) {
    __atomic_store_n(&refused_room_at, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&refused_saw_solo, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&refused_until, refused ? check_clock() + 30000 : 0, __ATOMIC_SEQ_CST);
}
static void refused_tick(void) {
    const uint64_t until = __atomic_load_n(&refused_until, __ATOMIC_SEQ_CST);
    if (!until) return;
    const uint64_t now = check_clock();
    if (now > until) { runtime_public_itemless_refused(0); return; }
    if (!party_guest()) { __atomic_store_n(&refused_saw_solo, 1, __ATOMIC_SEQ_CST); return; } /* not in it (yet) */
    if (!__atomic_load_n(&refused_saw_solo, __ATOMIC_SEQ_CST)) return; /* a party it was in before the refusal */
    if (!refused_room_at) { refused_room_at = now + 800; return; }
    if (now < refused_room_at) return;
    __atomic_store_n(&refused_until, 0, __ATOMIC_SEQ_CST);
    refused_room_at = 0;
    puts("Online party: in a room the server refused: leaving it");
    runtime_public_itemless_kicked();
}
void runtime_public_itemless_kicked_tick(void) {
    refused_tick();
    if (!kicked_close_at || check_clock() < kicked_close_at) return;
    kicked_close_at = 0;
    const int screen = runtime_online_mode_matchmaking_screen(), in_private = runtime_online_mode_in_private();
    printf("Online party: kicked: room screen %d, private %d\n", screen, in_private);
    if (screen && in_private && runtime_online_mode_matchmaking_cancel(2))
        puts("Online party: kicked: the room's screen closed");
}
/* The game left a session that is not this player's own: a party guest back out of the host's
 * room. The party leave is the same, whatever screen the guest ended on. */
void runtime_public_itemless_guest_left(const char *sid) {
    const char *me = runtime_np_get_online_name();
    char mine[128];
    if (!me || !*me || !sid || !*sid) return;
    snprintf(mine, sizeof mine, "cusa13795-session-%s", me);
    if (!strncmp(sid, mine, strlen(mine))) return; /* its own session, not a host's room */
    leave_party_as_guest();
}
/* Inside the host's private room (its Lobby Members rows are up while the game's private flag is
 * set) and out of it again: the guest leaves the host's party, the game's own way. This does not
 * depend on which screen is focused, so every way out of the room reaches it. */
void runtime_public_itemless_guest_room(int inside) {
    if (inside) { guest_room_open = 1; return; }
    if (!guest_room_open) return;
    guest_room_open = 0;
    leave_party_as_guest();
}
void runtime_public_itemless_ranked_return(void) {
    /* Match teardown must not turn a premade member into a party departure. */
    ranked_return_party = !entry_private && party_at_entry > 1;
    __atomic_store_n(&queue_return_pending, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&party_return_received, 1, __ATOMIC_SEQ_CST);
    runtime_public_itemless_menu_return();
}
/* Use the party notification sent by native Quit with Party, without reloading the host. */
void runtime_public_itemless_menu_return(void) {
    /* Not all platform menu returns pass through the selector or the
     * focus graph. A retiring guest can arrive here directly as well. */
    if (!__atomic_load_n(&queue_return_pending,__ATOMIC_ACQUIRE) && runtime_public_vote_guest_hold()) return;
    if (__atomic_exchange_n(&menu_party_returned,1,__ATOMIC_SEQ_CST)) return;
    __atomic_store_n(&local_race_quitting,1,__ATOMIC_RELEASE);
    const int queue_return = __atomic_exchange_n(&queue_return_pending,0,__ATOMIC_SEQ_CST);
    const int received_return = __atomic_exchange_n(&party_return_received,0,__ATOMIC_SEQ_CST);
    notify_room_left_via("menu");
    runtime_public_itemless_reset();
    if (runtime_room_mode_following()) runtime_public_itemless_party_ready();
    const int private_room = runtime_private_match_active() || runtime_online_mode_in_private();
    if (network_manager && *network_manager) native_stop_matchmaking(*network_manager);
    unsigned char *party = party_manager ? *party_manager : NULL;
    clear_room_private(party);
    unsigned char *session = party ? *(void **)(party + 0x18) : NULL;
    unsigned char *connection = session ? *(void **)(session + 0x10) : NULL;
    int role = 0;
    if (connection) memcpy(&role, connection + 0x118, sizeof role);
    /* Native Quit with Party takes everyone in the session along: the room's members too. Only a
     * party that existed before the room (friends who searched or came in together) goes back
     * together; a player who came alone leaves the room's players behind (2026-11-15: after a
     * private, public or Ranked room everyone stayed grouped with its host). */
    const int before = __atomic_load_n(&party_at_entry, __ATOMIC_SEQ_CST);
    printf("Online party: menu return role=%d private=%d before=%d\n", role, private_room, before);
    if (role == 1 && before > 1 && (ranked_return_party || queue_return || (!entry_private && !private_room))) {
        /* In a found room the server addresses only this search's followers.
         * Before placement, the native party session contains the premade. */
        if (!__atomic_load_n(&party_exit_sent,__ATOMIC_SEQ_CST) && native_party_return) native_party_return(party);
    } else if (role == 1) {
        /* Server-backed private party: promote a staying member before the native quit so the
         * session is never deleted (no guest teardown -> no allocator churn). Never touch a
         * native role during a race: defer to the end-race hook. */
        if (private_room && runtime_party_server_enabled()) {
            char members[8][24];
            int n = runtime_room_members(members, 8);
            const char *me = runtime_np_get_online_name();
            const char *successor = NULL;
            for (int i = 0; i < n; ++i) {
                /* case-insensitive: the same pick as the game's takeover and the server */
                if (!members[i][0] || (me && !strcasecmp(members[i], me))) continue;
                if (!successor || strcasecmp(members[i], successor) < 0) successor = members[i];
            }
            if (successor) {
                if (runtime_room_mode_race_frozen())
                    runtime_party_server_defer_promote(successor); /* never touch native during a race */
                else
                    runtime_party_server_promote(successor);
            }
        }
        if (native_party_quit_trace) native_party_quit_trace(party);
        puts("Online party: host left alone; remaining members elect a new host");
    } else if (!received_return && !ranked_return_party && private_room) {
        leave_party_as_guest();
    }
}
void runtime_public_itemless_select(int enabled) {
    runtime_public_itemless_reset();
    selected = !!enabled;
}
/* The public Mode Select opened showing this mode (its last one, a returned search's, a Discord Join's): what a
 * search sends must be what the screen shows, also when the player does not touch the selector (staff, 09/12:
 * "no te deja buscar el modo de juego diferente al que hayas elegido antes"). */
void runtime_public_itemless_shown(int itemless) {
    if (selected == !!itemless) return;
    fprintf(stderr, "Mode Select: shows %s, the search had %s: now %s\n", itemless ? "ITEMLESS" : "NORMAL",
            selected ? "ITEMLESS" : "NORMAL", itemless ? "ITEMLESS" : "NORMAL");
    selected = !!itemless;
}
int runtime_public_itemless_selected(void) { return selected; }
int runtime_ranked_selected(void) { return ranked_selected; }
/* A search or a found match is in progress (used to tell the host when a party member bails). */
int runtime_public_itemless_match_active(void) {
    pthread_mutex_lock(&mode_lock);
    const int active = searching || matchmaking_search || search_server_active || match_found;
    pthread_mutex_unlock(&mode_lock);
    return active;
}
/* The host's roster shrank during matchmaking: tell the player (debounced) that a party member
 * left so they can drop the queue instead of continuing to match short-handed. */
void runtime_public_itemless_party_left_notice(void) {
    static uint64_t last_notice;
    const uint64_t now = check_clock();
    if (last_notice && now - last_notice < 10000) return;
    last_notice = now;
    notice("A player left your party during matchmaking. Leave and search again.");
}
/* CPartyManager owns the private session across scene changes. The lobby
 * scene's COctaneLobby::_isPrivateGame disappears when that scene unloads. */
int runtime_private_match_active(void) {
    const unsigned char *party = party_manager ? *party_manager : NULL;
    return installed && party && party[0x6c] != 0;
}

int runtime_public_itemless_active(void) {
    pthread_mutex_lock(&mode_lock);
    uint64_t native_room = 0;
    if (room_owner) memcpy(&native_room, room_owner + 0x958, 8);
    const int active = confirmed_itemless && confirmed_room && native_room == confirmed_room;
    pthread_mutex_unlock(&mode_lock);
    return active;
}

int runtime_public_itemless_lobby_mode(void) {
    pthread_mutex_lock(&mode_lock);
    uint64_t native_room = 0;
    if (room_owner) memcpy(&native_room, room_owner + 0x958, 8);
    int mode = confirmed_room && (native_room == confirmed_room ||
        (!native_room && (guest_recovery_locked(confirmed_room) ||
                          transfer_locked(confirmed_room,check_clock())))) ? confirmed_itemless : selected;
    pthread_mutex_unlock(&mode_lock);
    return !!mode;
}

int runtime_ranked_active(void) {
    pthread_mutex_lock(&mode_lock);
    uint64_t native_room = 0;
    if (room_owner) memcpy(&native_room, room_owner + 0x958, 8);
    const int active = confirmed_ranked && confirmed_room && (native_room == confirmed_room ||
        (!native_room && (guest_recovery_locked(confirmed_room) ||
                          transfer_locked(confirmed_room,check_clock()))));
    pthread_mutex_unlock(&mode_lock);
    return active;
}

/* Only read a ballot from an accepted Ranked document. Native create/join/update
 * runs after accept_entry, including for a guest promoted in the same lobby. */
static uint64_t vote_room, vote_seed;
static uint64_t vote_number(const char *p,uint64_t invalid) {
    if (!p || *p < '0' || *p > '9' || (*p=='0' && isdigit((unsigned char)p[1]))) return invalid;
    uint64_t seed = 0;
    do {
        const unsigned digit = (unsigned)(*p++ - '0');
        if (seed > (UINT64_MAX - digit) / 10) return invalid;
        seed = seed * 10 + digit;
    } while (*p >= '0' && *p <= '9');
    while (isspace((unsigned char)*p)) ++p;
    return *p==',' || *p=='}' ? seed : invalid;
}
/* The server returns only the signed votes of seated players. Reject the
 * entire field on any error. Never apply a partial list or mix two draws. */
static void receive_ballot_locked(const char *choices,const char *elapsed) {
    const uint64_t ms=vote_number(elapsed,UINT64_MAX);
    if (ms<=60000) {
        /* Keep the final five seconds for native roster and grid setup. */
        vote_elapsed=ms>55000 ? 55000 : (int64_t)ms;
        vote_recovered=1;
    }
    if (!choices || *choices++!='"') return;
    struct VoteChoice rows[8]={0};
    for (int n=0;n<8;n++) {
        uint64_t pid=0;
        if (*choices<'1' || *choices>'9') return;
        do {
            unsigned d=(unsigned)(*choices++-'0');
            if (pid>(UINT64_MAX-d)/10) return;
            pid=pid*10+d;
        } while (*choices>='0' && *choices<='9');
        for (int j=0;j<n;j++) if (rows[j].pid==pid) return;
        if (*choices++!='=' || *choices<'0' || *choices>'3') return;
        rows[n]=(struct VoteChoice){pid,*choices++-'0'};
        if (*choices=='"') {
            memcpy(vote_choices,rows,sizeof rows);
            return;
        }
        if (*choices++!=';') return;
    }
}
static int same_ballot_locked(uint64_t seed) {
    return seed && seed==vote_seed && confirmed_ranked && vote_room &&
        vote_room==matchmaking_room && vote_room==confirmed_room && !matchmaking_search;
}
/* Native identifiers are shared by both locales. They are never user-facing
 * names or file paths, and are safe to send unescaped in a signed query. */
static int valid_vote_id(const char *s,size_t len) {
    if (!s || !len || len>=256 || s[0]=='/' || s[len-1]=='/') return 0;
    for (size_t i=0;i<len;i++) {
        unsigned char c=s[i];
        if (c=='/' && i && s[i-1]=='/') return 0;
        if (!(c>='a' && c<='z') && !(c>='A' && c<='Z') &&
            !(c>='0' && c<='9') && c!='_' && c!='-' && c!='/') return 0;
    }
    return 1;
}
static void receive_result_locked(const char *field,const char *type) {
    if (vote_result.name[0] || !field || *field!='"') return;
    const uint64_t mode=vote_number(type,UINT64_MAX);
    const char *end=strchr(++field,'"');
    if (!end || mode!=1 || !valid_vote_id(field,(size_t)(end-field))) return;
    memcpy(vote_result.name,field,(size_t)(end-field));
    vote_result.mode=(int)mode;
    fprintf(stderr,"Ranked result: room %" PRIu64 " confirmed %s mode=%d\n",
            vote_room,vote_result.name,vote_result.mode);
}
int runtime_public_vote_result(uint64_t seed,const char *observed_name,int observed_mode,
                               char name[256],int *mode) {
    int ok=0;
    pthread_mutex_lock(&mode_lock);
    if (same_ballot_locked(seed) && !room_left_reported && left_room_pending==vote_room) {
        /* Save a guest's actual native winner as well. A new host can
         * inherit the room between selection and the old host's next poll.
         * Only the elected host can ever submit it to the server. */
        if ((matchmaking_created || (vote_locked_pick && !vote_recovered)) &&
            observed_name && !vote_observed.name[0] &&
            !vote_result.name[0] && observed_mode==1) {
            size_t n=strnlen(observed_name,256);
            if (valid_vote_id(observed_name,n)) {
                memcpy(vote_observed.name,observed_name,n+1);
                vote_observed.mode=observed_mode;
                vote_observed_pick=vote_locked_pick;
            }
        }
        if (vote_result.name[0] && name && mode) {
            memcpy(name,vote_result.name,sizeof vote_result.name);
            *mode=vote_result.mode;
            ok=1;
        }
    }
    pthread_mutex_unlock(&mode_lock);
    return ok;
}
int runtime_public_ranked_vote(uint64_t seed,uint64_t pid,int observed) {
    int choice=-1;
    pthread_mutex_lock(&mode_lock);
    if (pid && same_ballot_locked(seed)) {
        if (!vote_locked_pick && observed>=0 && observed<=3)
            vote_local=(struct VoteChoice){pid,observed};
        if (vote_recovered) {
            if (vote_local.pid==pid) choice=vote_local.slot;
            else for (int i=0;i<8;i++) if (vote_choices[i].pid==pid) choice=vote_choices[i].slot;
        }
    }
    pthread_mutex_unlock(&mode_lock);
    return choice;
}
int64_t runtime_public_vote_elapsed(uint64_t seed) {
    pthread_mutex_lock(&mode_lock);
    const int64_t ms=same_ballot_locked(seed) ? vote_elapsed : -1;
    pthread_mutex_unlock(&mode_lock);
    return ms;
}
/* Only the accepted backend's top-level players map names the seats that
 * survived a transfer. Neither an old vehicle slot nor a new peer is proof
 * of membership. Decode the whole map before publishing any rows. */
static void receive_vote_members_locked(const char *p) {
    uint64_t ids[8]={0};
    memset(vote_member_ids,0,sizeof vote_member_ids);
    if (!p || *p++!='{') return;
    for (int n=0;n<8;n++) {
        while (isspace((unsigned char)*p)) ++p;
        if (*p++!='"' || *p<'1' || *p>'9') return;
        uint64_t id=0;
        do {
            const unsigned d=(unsigned)(*p++-'0');
            if (id>(UINT64_MAX-d)/10) return;
            id=id*10+d;
        } while (*p>='0' && *p<='9');
        if (*p++!='"') return;
        while (isspace((unsigned char)*p)) ++p;
        if (*p++!=':') return;
        while (isspace((unsigned char)*p)) ++p;
        if (strncmp(p,"\"expected\"",10)) return;
        p+=10;
        int j=n;
        while (j>0 && ids[j-1]>id) {ids[j]=ids[j-1];--j;}
        if (j>0 && ids[j-1]==id) return;
        ids[j]=id;
        while (isspace((unsigned char)*p)) ++p;
        if (*p=='}') {
            ++p;
            while (isspace((unsigned char)*p)) ++p;
            if (*p==',' || *p=='}') memcpy(vote_member_ids,ids,sizeof ids);
            return;
        }
        if (*p++!=',') return;
    }
}

static void runtime_ranked_vote_accept(uint64_t room, const char *doc, int ranked) {
    const char *p = ranked && room ? runtime_json_field(doc, "octr_vote_seed") : NULL;
    const uint64_t seed=vote_number(p,0);
    if (!seed || room!=vote_room || seed!=vote_seed) forget_ballot_locked();
    vote_room = seed ? room : 0;
    vote_seed = seed;
    if (!seed) return;
    if (vote_recovery_room==room) vote_recovered=1;
    receive_vote_members_locked(runtime_json_field(doc,"players"));
    receive_ballot_locked(runtime_json_field(doc,"octr_vote_choices"),
                          runtime_json_field(doc,"octr_vote_elapsed_ms"));
    const uint64_t pick=vote_number(runtime_json_field(doc,"octr_locked_pick"),0);
    if (pick>=1 && pick<=3) {
        vote_locked_pick=(int)pick;
        vote_recovered=1;
        receive_result_locked(runtime_json_field(doc,"octr_vote_map"),runtime_json_field(doc,"octr_vote_mode"));
    }
}

/* Copy only the winning slot of the authenticated shared draw. Never
 * transport engine strings, a provisional leader or a Random vote. */
int runtime_public_locked_pick(uint64_t seed,int observed) {
    pthread_mutex_lock(&mode_lock);
    int result=0;
    if (seed && confirmed_ranked && vote_seed==seed && vote_room &&
        vote_room==matchmaking_room && vote_room==confirmed_room) {
        if (!vote_locked_pick && observed>=1 && observed<=3) {
            vote_locked_pick=observed;
            fprintf(stderr,"Ranked vote: room %" PRIu64 " selected track slot %d\n",vote_room,observed);
        }
        if (vote_recovered) result=vote_locked_pick;
    }
    pthread_mutex_unlock(&mode_lock);
    return result;
}

uint64_t runtime_ranked_vote_seed(void) {
    pthread_mutex_lock(&mode_lock);
    const uint64_t seed = confirmed_ranked && vote_room == confirmed_room && vote_room == matchmaking_room ? vote_seed : 0;
    pthread_mutex_unlock(&mode_lock);
    return seed;
}

/* Room id whose room-short POST was already sent (0 none). */
static uint64_t short_sent_room;
/* Room whose room-alive answer was fetched (0 none) and that answer. The native map-vote
 * handler is dispatched more than once for one match, so one request per room is enough. */
static uint64_t checked_room;
static int checked_status;

/* The confirmed ranked room and its queue (0 Normal, 1 Itemless), 0 not ranked. */
int runtime_ranked_session(uint64_t *room, int *mode) {
    pthread_mutex_lock(&mode_lock);
    uint64_t native_room = 0;
    if (room_owner) memcpy(&native_room, room_owner + 0x958, 8);
    const int active = confirmed_ranked && confirmed_room && native_room == confirmed_room;
    if (active) {
        if (room) *room = confirmed_room;
        if (mode) *mode = confirmed_itemless ? 1 : 0;
    }
    pthread_mutex_unlock(&mode_lock);
    return active;
}

/* Public Normal also overrides a party's lingering private-scene flag. */
int runtime_public_match_active(void) {
    pthread_mutex_lock(&mode_lock);
    uint64_t room = 0;
    if (matchmaking_owner) memcpy(&room, matchmaking_owner + 0x958, 8);
    const int active = matchmaking_search || (matchmaking_room &&
        (room == matchmaking_room || lobby_promotion.room == matchmaking_room ||
         (!room && (guest_recovery_locked(matchmaking_room) ||
                    transfer_locked(matchmaking_room,check_clock())))));
    pthread_mutex_unlock(&mode_lock);
    return active;
}
/* Room membership is independent of the UI timer and the Back legend. */
int runtime_public_found_room(void) {
    pthread_mutex_lock(&mode_lock);
    const int found = matchmaking_room != 0;
    pthread_mutex_unlock(&mode_lock);
    return found;
}
/* The found room this client is in, 0 in the queue. Callers need the id to act once per room. */
uint64_t runtime_public_room(void) {
    pthread_mutex_lock(&mode_lock);
    const uint64_t room = matchmaking_room;
    pthread_mutex_unlock(&mode_lock);
    return room;
}

/* Ranked needs enough live players. At the countdown, ask the server how many are really in the
 * room. If below the server's min_players, tell the server to dissolve it (room-short) so the
 * short-handed race cannot start; the server pushes every player back to the queue.
 *
 * min_players is the server's rule and is used as-is (there is no client-side copy of it).
 *
 * Returns:
 *   1  this client saw fewer than min_players live players, posted room-short -> caller shows
 *      the notice.
 *   0  room still raceable (>= min_players live players) -> countdown proceeds normally.
 *  -1  room already dissolved (another client triggered room-short) -> caller still shows the
 *      notice and cancels, so every player in the room gets the same native notice instead of
 *      only whoever polled first.
 *
 * The returned values are status codes, not booleans: -1 is truthy in C, so callers must compare
 * against 1 and -1 explicitly. */
static void *room_short_worker(void *arg) {
    const uint64_t room = (uint64_t)(uintptr_t)arg;
    const char *me = runtime_np_get_online_name();
    char target[512], body[256];
    if (!me || !*me) return NULL;
    snprintf(target, sizeof target, "/ryunet/room-short?name=%s&room=%llu", me, (unsigned long long)room);
    const int status = runtime_ryunet_request("POST", target, body, sizeof body);
    fprintf(stderr, "Public matchmaking: room %llu reported short (%d)\n", (unsigned long long)room, status);
    return NULL;
}

int runtime_public_ranked_short(void) {
    uint64_t room;
    int checked, cached;
    pthread_mutex_lock(&mode_lock);
    room = matchmaking_room;
    const int ranked = confirmed_ranked || joined_ranked || search_is_ranked;
    checked = checked_room == room;
    cached = checked_status;
    pthread_mutex_unlock(&mode_lock);
    if (!room) {
        /* New room, new short report. */
        __atomic_store_n(&short_sent_room, 0, __ATOMIC_SEQ_CST);
        pthread_mutex_lock(&mode_lock);
        checked_room = 0;
        pthread_mutex_unlock(&mode_lock);
        return 0;
    }
    if (!ranked) return 0;
    if (checked) return cached;
    /* No request here: this runs on the game's thread at the end of the map vote, and a server slow to
     * answer froze the game at 00 (20/11: queries of 3 to 18 s). The room-alive thread's latest
     * answer says how many players the room has (runtime_public_ranked_clock); without a fresh one the
     * race goes ahead. A room-dissolved answer is handled by check_found_room_alive. */
    int64_t since = 0;
    int players = 0;
    if (!runtime_public_ranked_clock(&since, &players)) return 0;
    const int min_required = runtime_public_ranked_min_players();
    /* The server's count is its lobby connections, which drop while a player is still in the game:
     * a room the game's own list holds at the minimum is not dissolved (20/11, room 23). Without a
     * list the server's count is the only word. */
    const int local = runtime_online_mode_room_players();
    fprintf(stderr, "Public matchmaking: ranked room %llu has %d live player(s) (min required: %d, game list: %d)\n",
            (unsigned long long)room, players, min_required, local);
    int status_code = 0;
    if (players > 0 && players < min_required && !(local > 0 && local >= min_required)) {
        /* Post once per room, on a thread of its own: the server dissolves the room and pushes
         * everyone back to the queue. */
        if (__atomic_exchange_n(&short_sent_room, room, __ATOMIC_SEQ_CST) != room) {
            pthread_t thread;
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&thread, &attr, room_short_worker, (void *)(uintptr_t)room))
                __atomic_store_n(&short_sent_room, 0, __ATOMIC_SEQ_CST);
            pthread_attr_destroy(&attr);
        }
        status_code = 1;
    }
    pthread_mutex_lock(&mode_lock);
    checked_room = room;
    checked_status = status_code;
    pthread_mutex_unlock(&mode_lock);
    return status_code;
}

static void notice(const char *message) {
    fprintf(stderr, "Public ITEMLESS: %s\n", message);
    /* Use the Online/offline error helper: one OK button and native modal input. */
    if (native_notice) native_notice(runtime_text(message), NULL);
}

/* Ranked needs a nickname linked to Discord or Steam (runtime_ranked_account, the server's
 * ranked_account.go): said before the Ranked lobby opens. The server's admission check refuses a
 * search without one anyway, with this same text (translated by it: scripts/octr_texts.py). */
#define RANKED_ACCOUNT_NOTICE "Ranked needs a Discord or Steam account linked to every player. Link yours in the launcher and try again."
static int ranked_ban_allowed(void);
static int ranked_account_allowed(void) {
    if (!ranked_ban_allowed()) return 0;
    if (runtime_ranked_account() != 0) return 1;
    notice(RANKED_ACCOUNT_NOTICE);
    return 0;
}

/* A ban from Ranked only (runtime_ranked_ban, the server's ranked_bans.go): "You are banned from Ranked for
 * 3 hours. Reason: cheating" in the game's language (scripts/octr_texts.py), the time left rounded up as the
 * server says it; the reason as the moderator wrote it. */
static void ranked_ban_span(long seconds, char *out, size_t size) {
    long n;
    const char *one, *many;
    if (seconds >= 2 * 86400) n = (seconds + 86399) / 86400, one = "1 day", many = "%d days";
    else if (seconds >= 3600) n = (seconds + 3599) / 3600, one = "1 hour", many = "%d hours";
    else n = (seconds + 59) / 60, one = "1 minute", many = "%d minutes";
    if (n < 1) n = 1;
    if (n == 1) snprintf(out, size, "%s", runtime_text(one));
    else snprintf(out, size, runtime_text(many), (int)n);
}

static int ranked_ban_allowed(void) {
    char reason[256] = "", span[64] = "", message[512];
    long left = 0;
    if (!runtime_ranked_ban(reason, sizeof reason, &left)) return 1;
    if (!left) {
        snprintf(message, sizeof message, runtime_text("You are permanently banned from Ranked. Reason: %s"), reason);
    } else {
        ranked_ban_span(left, span, sizeof span);
        snprintf(message, sizeof message, runtime_text("You are banned from Ranked for %s. Reason: %s"), span, reason);
    }
    fprintf(stderr, "Public ITEMLESS: %s\n", message);
    if (native_notice) native_notice(message, NULL);
    return 0;
}

/* Public matchmaking and Ranked take the game's own files and character mods only; any other mod or
 * executable patch is for private rooms (scripts/online_content.py, runtime_online_content). */
#define PUBLIC_CONTENT_NOTICE "Public matchmaking and Ranked allow only character, sound and HUD mods. Your game has other mods or patches: play them in private rooms."
/* A public search refused for its content: 1 the notice is up, 2 its Continue was pressed (go back) */
static int content_return;
#define TRACKS_MISSING_NOTICE "The new tracks are not loaded in your game. Public matchmaking and Ranked need them: restart the game, and if this stays, turn your mods off."
static const char *public_refusal_notice(void) {
    return runtime_port_content_ok() ? PUBLIC_CONTENT_NOTICE : TRACKS_MISSING_NOTICE;
}
static int public_content_allowed(void) {
    if (strcmp(runtime_online_content(), "modified")) return 1;
    notice(public_refusal_notice());
    return 0;
}

static int ranked_party_size(void) {
    unsigned char *party=party_manager ? *party_manager : NULL;
    void *roster=party ? *(void **)(party+0x30) : NULL;
    int count=roster ? *(int *)((char *)roster+12) : 0;
    void **items=roster ? *(void ***)((char *)roster+0x20) : NULL;
    if (count<0 || count>8 || (count && !items)) return 0;
    int total=1;
    for (int i=0;i<count;++i)
        if (items[i] && !*((unsigned char *)items[i]+0x2c)) ++total;
    return total;
}

int runtime_online_party_active(void) {
    unsigned char *party=party_manager ? *party_manager : NULL;
    if (!installed || !party) return 0;
    unsigned char *session=*(void **)(party+0x18);
    unsigned char *connection=session ? *(void **)(session+0x10) : NULL;
    int peers=0;
    if (connection) memcpy(&peers,connection+0x30,sizeof peers);
    return peers>0; /* Native hasActiveParty_VSC uses the transport count, not the race roster. */
}
static int ranked_entry_allowed(void) {
    if (!*ranked_device()) { notice("Cannot verify this device for Ranked. Check access to the OS device identifier."); return 0; }
    const int players=ranked_party_size();
    if (players>4) {
        char message[320];
        snprintf(message,sizeof message,runtime_text("Your party has %d players. Ranked supports at most 4, regardless of device. Reduce the party or choose Public Matchmaking (up to 8)."),players);
        notice(message);return 0;
    }
    return 1;
}

static void reject_search(const char *message) {
    pthread_mutex_lock(&mode_lock);
    reset_locked();
    snprintf(rejection, sizeof rejection, "%s", message);
    pthread_mutex_unlock(&mode_lock);
}

struct SearchPoll { uint64_t generation, serial; char target[160]; };

static int search_integer(const char *body, const char *key, int *out) {
    const char *value = runtime_json_field(body,key);
    if (!value) return 0;
    char *end;
    long n = strtol(value,&end,10);
    if (end==value || n < -1 || n > 10000 || (*end!=',' && *end!='}' && !isspace((unsigned char)*end))) return 0;
    *out=(int)n;
    return 1;
}

static void *search_poll(void *arg) {
    struct SearchPoll *job=arg;
    char body[512];
    int elapsed=0, timeout=0, range=0;
    int status=runtime_ryunet_request("GET",job->target,body,sizeof body);
    const char *state=status==200 ? runtime_json_field(body,"state") : NULL;
    int valid=state && search_integer(body,"elapsed",&elapsed) && search_integer(body,"timeout",&timeout) &&
        search_integer(body,"range",&range) && elapsed>=0 && elapsed<=timeout && timeout>=30 && timeout<=1800;
    const char *ranked=valid ? runtime_json_field(body,"ranked") : NULL;
    const uint64_t now=check_clock();
    pthread_mutex_lock(&mode_lock);
    if (job->generation==session_generation && job->serial==search_poll_serial) {
        search_poll_running=0;
        if (valid) {
            if (party_return_check == 1) {
                if (!strncmp(state,"\"searching\"",11) || !strncmp(state,"\"matched\"",9))
                    party_return_check=0;
                else if (!strncmp(state,"\"idle\"",6) || !strncmp(state,"\"timed_out\"",11))
                    party_return_check=2;
            }
            search_timeout=timeout;search_range=range;search_policy_at=now;
            if (!strncmp(state,"\"searching\"",11) || !strncmp(state,"\"timed_out\"",11)) {
                if (!matchmaking_room) match_found=0;
                arm_party_return();
                search_server_active=1;search_mark=now;search_elapsed_base=elapsed;
                search_is_ranked=ranked && !strncmp(ranked,"true",4);
                if (search_is_ranked) joined_ranked=1; /* sticky server signal for takeover */
            } else if (!strncmp(state,"\"matched\"",9)) {
                search_server_active=0;
                if (!matchmaking_search) search_mark=0;
                search_timeout_pending=0;
                match_found=1;
            } else {
                if (!matchmaking_room && !strncmp(state,"\"idle\"",6)) match_found=0;
                if (!matchmaking_search) {
                    search_server_active=0;search_mark=0;
                }
            }
        }
    }
    pthread_mutex_unlock(&mode_lock);
    free(job);
    return NULL;
}

int runtime_matchmaking_view(int *elapsed, int *timeout, int *range, int *ranked) {
    uint64_t now=check_clock();
    pthread_mutex_lock(&mode_lock);
    search_ui_at=now;
    int active=search_mark && !matchmaking_room && (matchmaking_search || search_server_active);
    *elapsed=search_elapsed_base+(int)((now>=search_mark ? now-search_mark : 0)/1000);
    *timeout=search_timeout;
    *elapsed=*elapsed>*timeout ? *timeout : *elapsed;
    *range=search_policy_at && now-search_policy_at<5000 ? search_range : 0;
    *ranked=search_is_ranked;
    if (!*ranked) *timeout=*range=0;
    /* The casual search stopwatch can outlive the old peer. An admitted
     * Ranked room owns both timer panels, even with no native owner. */
    if (matchmaking_room && public_search_since && !same_ballot_locked(vote_seed)) {
        active=1;
        *elapsed=(int)((now >= public_search_since ? now-public_search_since : 0)/1000);
        *timeout=*range=*ranked=0;
    }
    pthread_mutex_unlock(&mode_lock);
    return active;
}

static void update_search_clock(void) {
    uint64_t now=check_clock();
    pthread_mutex_lock(&mode_lock);
    int expired=search_mark && !matchmaking_room && (matchmaking_search || search_server_active) &&
        search_elapsed_base+(int)((now>=search_mark ? now-search_mark : 0)/1000)>=search_timeout;
    struct SearchPoll *job=NULL;
    const int poll_needed=party_return_check==1 ||
        (!__atomic_load_n(&menu_party_returned,__ATOMIC_SEQ_CST) && !expired && !search_timeout_pending &&
         search_ui_at && now-search_ui_at<500 && !matchmaking_room);
    if (!expired && poll_needed && !search_poll_running && now>=search_poll_after) {
        const char *name=runtime_np_get_online_name();
        if (name && *name && (job=calloc(1,sizeof *job))) {
            job->generation=session_generation;job->serial=++search_poll_serial;
            snprintf(job->target,sizeof job->target,"/ryunet/matchmaking-status?name=%s",name);
            search_poll_running=1;search_poll_after=now+1000;
        }
    }
    if (expired) search_timeout_pending=1;
    pthread_mutex_unlock(&mode_lock);
    if (expired) return;
    if (job) {
        pthread_t worker;
        if (!pthread_create(&worker,NULL,search_poll,job)) pthread_detach(worker);
        else {
            pthread_mutex_lock(&mode_lock);
            if (job->serial==search_poll_serial) search_poll_running=0;
            pthread_mutex_unlock(&mode_lock);
            free(job);
        }
    }
}

/* The party's players by name (a private room's are its host's party), copied on the game's
 * thread in the lobby for voice chat (gpu/shim/bbport_voice.cpp: the host tells the server who
 * may hear the room). */
static pthread_mutex_t members_lock = PTHREAD_MUTEX_INITIALIZER;
static char members_copy[8][24];
static int members_count;

static void members_tick(void) {
    char now[8][24];
    int n = 0;
    /* only a private room's (the host's party): public rooms' players are the server's own */
    unsigned char *party = party_manager && runtime_online_mode_in_private() ? *party_manager : NULL;
    void *roster = party ? *(void **)(party + 0x30) : NULL;
    const int count = roster ? *(int *)((char *)roster + 12) : 0;
    void **items = roster ? *(void ***)((char *)roster + 0x20) : NULL;
    for (int i = 0; items && count > 0 && count <= 8 && i < count && n < 8; ++i) {
        const char *name = items[i] ? *(const char **)((char *)items[i] + 0x10) : NULL;
        if (name && *name) snprintf(now[n++], sizeof now[0], "%s", name);
    }
    pthread_mutex_lock(&members_lock);
    memcpy(members_copy, now, sizeof now[0] * (size_t)n);
    members_count = n;
    pthread_mutex_unlock(&members_lock);
}

int runtime_room_members(char out[][24], int max) {
    pthread_mutex_lock(&members_lock);
    const int n = members_count < max ? members_count : max;
    memcpy(out, members_copy, sizeof members_copy[0] * (size_t)(n > 0 ? n : 0));
    pthread_mutex_unlock(&members_lock);
    return n;
}

static void *ABI start_search(void **result, void *self, const char *raw, unsigned limit, void *response);
/* Someone left the party while a queue/found room was active: cancel the search and send every
 * screen back to its ModeSelect. The native party stays intact (host reassignment is handled by
 * the existing takeover path), so the remaining players can queue again together. */
static volatile int queue_abort_pending;
static uint64_t suppress_search_until; /* briefly swallow the native auto-search after host loss */
void runtime_public_itemless_abort_queue(void) {
    pthread_mutex_lock(&mode_lock);
    const int resumed = requeued_room && matchmaking_search && !matchmaking_room;
    pthread_mutex_unlock(&mode_lock);
    if (resumed) return;
    __atomic_store_n(&suppress_search_until, check_clock() + 3000, __ATOMIC_SEQ_CST);
    __atomic_store_n(&queue_abort_pending, 1, __ATOMIC_SEQ_CST);
}
static void do_queue_abort(void) {
    if (!__atomic_exchange_n(&queue_abort_pending, 0, __ATOMIC_SEQ_CST)) return;
    pthread_mutex_lock(&mode_lock);
    const int leave_room = confirmed_ranked != 0 || joined_ranked;
    const int ret_mode = confirmed_ranked || joined_ranked ? 2 :
                         (confirmed_itemless || joined_itemless ? 1 : 0);
    pthread_mutex_unlock(&mode_lock);
    runtime_online_mode_set_return_mode(ret_mode);
    /* Only the promoted host (takeover cleared followed_host) returns to ModeSelect. A party
     * member still following stays in the party and sits at "Waiting on host...". */
    const int following = runtime_room_mode_following();
    fprintf(stderr, "Public matchmaking: party member left queue, following=%d mode=%d\n", following, ret_mode);
    if (!following && network_manager && *network_manager)
        runtime_online_mode_matchmaking_cancel(leave_room); /* route 1 ranked / 0 matchmaking */
    runtime_public_itemless_reset();
    runtime_public_itemless_party_ready();
}
/* The found room's liveness is asked on a thread of its own: this check runs on every lobby frame
 * of the game's thread, and the request (a round trip, up to the socket's 8 s timeout) made the
 * game stutter once a second in found rooms ("the polling is still deferred, not async", 20/11).
 * The frame only reads the answer: a room the server says is gone. */
static int room_alive_busy;
static int room_alive_racing; /* Written before starting the single polling worker. */
static uint64_t room_alive_gone;   /* a found room the server reported dissolved, 0 none */
/* The server's RYUNET_RANKED_MIN_PLAYERS, from room-alive; 0 unknown (no answer yet): a guess of 6 said
 * "WAITING 3/6" in a room of 3 that was already counting (20/11). */
static int ranked_min_seen = 0;

/* Players a Ranked room needs to start, as the server last said (6 until it answered). */
int runtime_public_ranked_min_players(void) { return __atomic_load_n(&ranked_min_seen, __ATOMIC_SEQ_CST); }

/* The server's countdown clock for a Ranked room (room-alive's ready_ms, ctr_foundroom.go): -1 short of
 * its minimum, else the milliseconds since the room reached it; with the server's count of its players.
 * Every client sets its map countdown from it, so all of them start together (runtime_online_mode.c). */
static pthread_mutex_t ranked_clock_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t ranked_clock_room, ranked_clock_at;
static int64_t ranked_clock_ready;
static int ranked_clock_players;
/* The server's clock placed on ours, NTP style: its now_ms against the middle of our request, from the
 * quickest round trip of the last half minute (the least room for a one-way delay). ready_at_ms is the
 * moment the room reached its minimum on that clock, 0 while it is short. */
static int64_t ranked_clock_offset, ranked_clock_ready_at;
static uint64_t ranked_clock_rtt, ranked_clock_rtt_at;
static int ranked_clock_synced;
static uint64_t grid_sample_seed;
/* The display clock can coast through HTTP delays. Starting a race cannot.
 * Read the last measured server time, not the extrapolation used for UI. */
static int ranked_grid_gate(uint64_t seed,int humans,int minimum,int commit) {
    pthread_mutex_lock(&mode_lock);
    pthread_mutex_lock(&ranked_clock_lock);
    const uint64_t now=check_clock();
    const int ok=same_ballot_locked(seed) && grid_sample_seed==seed &&
        ranked_clock_room==vote_room && ranked_clock_at && now>=ranked_clock_at &&
        now-ranked_clock_at<=3500 && ranked_clock_ready>=60000 &&
        minimum>0 && humans>=minimum && humans<=8 && ranked_clock_players==humans &&
        !outstanding_transfer_locked(vote_room,now) &&
        !room_left_reported && !queue_abort_pending && !local_race_quitting;
    /* Native loading sends the same GUI close as a failed peer. Record
     * permission on this ballot before the synchronous native callback. */
    if (ok && commit) {
        if (!vote_grid_committed) grid_progress=(struct GridProgress){0};
        vote_grid_committed=1;
    }
    pthread_mutex_unlock(&ranked_clock_lock);
    pthread_mutex_unlock(&mode_lock);
    return ok;
}
int runtime_public_grid_ready(uint64_t seed,int humans,int minimum) {
    return ranked_grid_gate(seed,humans,minimum,0);
}
int runtime_public_grid_commit(uint64_t seed,int humans,int minimum) {
    return ranked_grid_gate(seed,humans,minimum,1);
}

/* During transfer the local player list can still contain the old host,
 * or only our own kart. Only use the current admission's seated count.
 * A document opening a transfer also invalidates the old clock sample. */
int runtime_public_vote_players(void) {
    int count=0;
    pthread_mutex_lock(&mode_lock);
    const uint64_t room=matchmaking_room;
    if (room && confirmed_room==room && confirmed_ranked && left_room_pending==room &&
        !room_left_reported && !queue_abort_pending && !local_race_quitting &&
        (vote_recovery_room==room || guest_recovery_locked(room) || transfer_locked(room,check_clock()))) {
        if (vote_recovery_room==room)
            count=__atomic_load_n(&waiting_for_opponent,__ATOMIC_ACQUIRE);
        pthread_mutex_lock(&ranked_clock_lock);
        if (ranked_clock_room==room && ranked_clock_at && check_clock()-ranked_clock_at<3000 &&
            ranked_clock_players>=1 && ranked_clock_players<=8)
            count=ranked_clock_players;
        pthread_mutex_unlock(&ranked_clock_lock);
        if (!count) count=held_members_locked(room,check_clock(),NULL,NULL);
    }
    pthread_mutex_unlock(&mode_lock);
    return count>=1 && count<=8 ? count : 0;
}

int runtime_public_ranked_clock(int64_t *since_ms, int *players) {
    pthread_mutex_lock(&mode_lock);
    const uint64_t room = matchmaking_room;
    pthread_mutex_unlock(&mode_lock);
    const uint64_t now = check_clock();
    pthread_mutex_lock(&ranked_clock_lock);
    /* 20 s: once placed, the clock counts on ours, so a slow answer or two (3 to 18 s on 20/11) changes nothing */
    /* A countdown already on the server's clock goes on with it for 2 minutes without an answer (it
     * counts on our own clock): a stale one put it back to 60 mid-countdown (20/11, answers of 21 s). */
    const int fresh = room && ranked_clock_room == room && ranked_clock_at &&
                      (now - ranked_clock_at < 20000 ||
                       (ranked_clock_ready >= 0 && ranked_clock_synced && ranked_clock_ready_at > 0 && now - ranked_clock_at < 120000));
    if (fresh) {
        /* -1 short of players, -2 the lobby closed (the map vote ended, a race), else the time since */
        int64_t since = ranked_clock_ready < 0 ? ranked_clock_ready : 0;
        if (ranked_clock_ready >= 0) {
            since = ranked_clock_synced && ranked_clock_ready_at > 0
                        ? (int64_t)now + ranked_clock_offset - ranked_clock_ready_at   /* every frame, on our clock */
                        : ranked_clock_ready + (int64_t)(now - ranked_clock_at);       /* an older server */
            if (since < 0) since = 0;
        }
        if (since_ms) *since_ms = since;
        if (players) *players = ranked_clock_players;
    }
    pthread_mutex_unlock(&ranked_clock_lock);
    return fresh;
}
static void resume_room_search(uint64_t room);
static int binding_current_locked(uint64_t room,uint64_t now) {
    return room && room==matchmaking_room && room==confirmed_room && confirmed_ranked &&
        room==guest_binding.room && guest_binding.host && guest_binding.connection &&
        room==__atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE) &&
        guest_binding.host==__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE) &&
        !local_race_quitting && !__atomic_load_n(&handoff_host_lost,__ATOMIC_ACQUIRE) && now<guest_binding.until;
}

static int parse_bound_peers(const char *p,uint64_t ids[8]) {
    if (!p || strncmp(p,"\"v1;",4)) return 0;
    int n=0;
    p+=4;
    for (;;) {
        if (n>=8 || *p<'1' || *p>'9') return 0;
        uint64_t pid=0;
        do {
            unsigned digit=(unsigned)(*p++-'0');
            if (pid>(UINT64_MAX-digit)/10) return 0;
            pid=pid*10+digit;
        } while (*p>='0' && *p<='9');
        for (int i=0;i<n;++i) if (ids[i]==pid) return 0;
        ids[n++]=pid;
        if (*p=='"') return n;
        if (*p++!=';') return 0;
    }
}

static void receive_bound_peers_locked(uint64_t room,uint64_t serial,uint64_t host,
                                       uint64_t sent,uint64_t now,const char *body) {
    if (!serial || serial!=guest_binding.serial || host!=guest_binding.host ||
        !binding_current_locked(room,now) || now<sent || now-sent>2500) return;
    const char *alive=runtime_json_field(body,"alive"), *ranked=runtime_json_field(body,"ranked");
    guest_binding.count=alive && !strncmp(alive,"true",4) && ranked && !strncmp(ranked,"true",4)
        ? parse_bound_peers(runtime_json_field(body,"bound_peers"),guest_binding.peers) : 0;
    guest_binding.received=now;
}

static struct LapRace lap_race_locked(uint64_t room) {
    if (!room || room!=matchmaking_room || room!=confirmed_room || room!=vote_room ||
        !confirmed_ranked || !vote_seed || matchmaking_search || room==requeued_room ||
        room!=__atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE) ||
        room==__atomic_load_n(&room_alive_gone,__ATOMIC_ACQUIRE) ||
        __atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE) ||
        __atomic_load_n(&room_left_reported,__ATOMIC_ACQUIRE) ||
        __atomic_load_n(&queue_abort_pending,__ATOMIC_ACQUIRE)) return (struct LapRace){0};
    return (struct LapRace){room,vote_seed,__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE),
                            session_generation,confirmed_itemless ? 3 : 5};
}

static int same_lap_race(struct LapRace a,struct LapRace b) {
    return a.room && a.room==b.room && a.seed==b.seed && a.generation==b.generation && a.limit==b.limit;
}

/* Called only by the original local driver's checkpoint recorder. Preserve
 * the longest verified prefix even while that driver has lost the host. */
int runtime_public_lap_submit(uint64_t room,uint64_t seed,const int *ticks,int count) {
    if (!room || !seed || !ticks || count<1 || count>5) return 0;
    for (int i=0;i<count;++i) if (ticks[i]<1 || (i && ticks[i]<=ticks[i-1])) return 0;
    pthread_mutex_lock(&mode_lock);
    const struct LapRace race=lap_race_locked(room);
    if (race.seed==seed && count<=race.limit &&
        (!same_lap_race(race,local_lap_race) || (count>local_laps.count &&
          !memcmp(ticks,local_laps.ticks,(size_t)local_laps.count*sizeof *ticks)))) {
        local_lap_race=race;
        memcpy(local_laps.ticks,ticks,(size_t)count*sizeof *ticks);
        local_laps.count=count;
    }
    const int queued=race.seed==seed && same_lap_race(race,local_lap_race) &&
        count==local_laps.count && !memcmp(ticks,local_laps.ticks,(size_t)count*sizeof *ticks);
    pthread_mutex_unlock(&mode_lock);
    return queued;
}

/* Append before runtime_ryunet_request signs the complete target. No local
 * stamps yet is still a poll for peers, without erasing a previous sample. */
static struct LapRace append_laps_locked(uint64_t room,char *target,size_t cap) {
    const struct LapRace race=lap_race_locked(room);
    if (!race.host || !__atomic_load_n(&had_public_race,__ATOMIC_ACQUIRE)) return (struct LapRace){0};
    const int count=same_lap_race(race,local_lap_race) ? local_laps.count : 0;
    char query[112];
    int used=snprintf(query,sizeof query,"&lap_seed=%" PRIu64 "&lap_ticks=%d",race.seed,
                      count ? local_laps.ticks[0] : 0);
    for (int i=1;i<count;++i) {
        if (used<=0 || (size_t)used>=sizeof query) return (struct LapRace){0};
        used+=snprintf(query+used,sizeof query-(size_t)used,",%d",local_laps.ticks[i]);
    }
    const size_t offset=strlen(target);
    if (used<=0 || (size_t)used>=sizeof query || offset>=cap || (size_t)used>=cap-offset)
        return (struct LapRace){0};
    memcpy(target+offset,query,(size_t)used+1);
    return race;
}

static int lap_decimal(const char **cursor,uint64_t *out) {
    const char *p=*cursor;
    if (!p || *p<'1' || *p>'9') return 0;
    uint64_t n=0;
    do {
        const unsigned d=(unsigned)(*p++-'0');
        if (n>(UINT64_MAX-d)/10) return 0;
        n=n*10+d;
    } while (*p>='0' && *p<='9');
    *cursor=p;
    *out=n;
    return 1;
}

static const char *lap_skip_space(const char *p) {
    return p+strspn(p," \t\r\n");
}

/* room-alive is a flat object of booleans, integers and unescaped ASCII
 * strings. Reject a truncated or malformed envelope, including trailing
 * data. runtime_json_field separately rejects duplicate fields we consume. */
static int lap_envelope(const char *p) {
    if (!p || *p!='{') return 0;
    do {
        p=lap_skip_space(p+1);
        if (*p!='"') return 0;
        ++p;
        while ((*p>='a' && *p<='z') || *p=='_') ++p;
        if (*p!='"') return 0;
        p=lap_skip_space(p+1);
        if (*p!=':') return 0;
        p=lap_skip_space(p+1);
        if (*p=='"') {
            ++p;
            while (*p>=' ' && *p<='~' && *p!='"' && *p!='\\') ++p;
            if (*p!='"') return 0;
            ++p;
        } else if (!strncmp(p,"true",4)) p+=4;
        else if (!strncmp(p,"false",5)) p+=5;
        else {
            uint64_t value;
            if (*p=='-') ++p;
            if (*p=='0') ++p;
            else if (!lap_decimal(&p,&value)) return 0;
        }
        p=lap_skip_space(p);
    } while (*p==',');
    return *p=='}' && !*lap_skip_space(p+1);
}

/* Validate every row before publishing any. */
static int parse_lap_batch(const char *body,struct LapBatch *batch) {
    const char *p=runtime_json_field(body,"lap_sync");
    if (!p || strncmp(p,"\"v1;",4) || !lap_envelope(body)) return 0;
    const char *alive=runtime_json_field(body,"alive"), *ranked=runtime_json_field(body,"ranked");
    const char *host=runtime_json_field(body,"host_pid");
    uint64_t id,seed;
    if (!alive || strncmp(alive,"true",4) || !ranked || strncmp(ranked,"true",4) ||
        !lap_decimal(&host,&id) || id!=batch->race.host) return 0;
    p+=4;
    if (!lap_decimal(&p,&seed) || seed!=batch->race.seed) return 0;
    while (*p==';') {
        ++p;
        if (batch->count>=8 || !lap_decimal(&p,&id) || *p!='=') return 0;
        for (int i=0;i<batch->count;++i) if (batch->rows[i].pid==id) return 0;
        struct LapRow *row=&batch->rows[batch->count++];
        row->pid=id;
        do {
            ++p;
            uint64_t tick;
            if (row->count>=batch->race.limit || !lap_decimal(&p,&tick) || tick>INT32_MAX ||
                (row->count && tick<=(uint64_t)row->ticks[row->count-1])) return 0;
            row->ticks[row->count++]=(int)tick;
        } while (*p==',');
    }
    return batch->count && *p=='"';
}

static int lap_reply_current_locked(struct LapRace race,uint64_t from,uint64_t now) {
    const struct LapRace current=lap_race_locked(race.room);
    return same_lap_race(race,current) && race.host && race.host==current.host &&
        __atomic_load_n(&had_public_race,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&handoff_host_lost,__ATOMIC_ACQUIRE) && now>=from && now-from<=2500;
}

static void receive_laps_locked(struct LapRace race,uint64_t sent,uint64_t now,const char *body) {
    if (!race.room || !lap_reply_current_locked(race,sent,now)) return;
    struct LapBatch batch={.race=race,.sent=sent};
    if (parse_lap_batch(body,&batch)) pending_laps=batch;
}

/* On the game thread only. The callback may itself consult matchmaking. */
static void dispatch_laps(uint64_t now) {
    pthread_mutex_lock(&mode_lock);
    const struct LapBatch batch=pending_laps;
    pending_laps.count=0;
    pthread_mutex_unlock(&mode_lock);
    if (!batch.count || !runtime_replay_race_active()) return;
    for (int i=0;i<batch.count;++i) {
        pthread_mutex_lock(&mode_lock);
        const int live=lap_reply_current_locked(batch.race,batch.sent,now);
        pthread_mutex_unlock(&mode_lock);
        if (!live) break;
        const struct LapRow *r=&batch.rows[i];
        runtime_online_lap_sync(batch.race.room,batch.race.seed,r->pid,r->ticks,r->count);
    }
}

/* Only report a live guest transport after the native session and the
 * roster both identify the successor. The HTTP worker never reads game
 * memory. Voting, like race binding, uses the signed room heartbeat. */
static void append_ballot_locked(uint64_t room,char *target,size_t capacity) {
    if (room!=vote_room || !same_ballot_locked(vote_seed) || room_left_reported ||
        left_room_pending!=room || queue_abort_pending || local_race_quitting) return;
    size_t used=strlen(target);
    if (vote_local.pid || (matchmaking_created && vote_locked_pick)) {
        snprintf(target+used,capacity-used,"&vote_seed=%" PRIu64,vote_seed);
        if (vote_local.pid) {
            used=strlen(target);
            snprintf(target+used,capacity-used,"&vote_choice=%d",vote_local.slot);
        }
        if (matchmaking_created && vote_locked_pick) {
            used=strlen(target);
            snprintf(target+used,capacity-used,"&vote_locked=%d",vote_locked_pick-1);
            if (vote_observed.name[0] && !vote_result.name[0] &&
                (!vote_observed_pick || vote_observed_pick==vote_locked_pick)) {
                used=strlen(target);
                snprintf(target+used,capacity-used,"&vote_map=%s&vote_mode=%d",
                         vote_observed.name,vote_observed.mode);
            }
        }
    }
    if (!matchmaking_created && lobby_guest.room==room && lobby_guest.recovering &&
        lobby_guest.host==__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE)) {
        used=strlen(target);
        if (lobby_guest.awaiting_election) {
            if (vote_listener_hint && check_clock()<vote_listener_until)
                snprintf(target+used,capacity-used,"&need_listener=%" PRIu64,vote_listener_hint);
        } else if (!lobby_guest.ready || (!lobby_guest.bound && lobby_guest.attempts &&
            (lobby_guest.drained || lobby_guest.detached || check_clock()>=lobby_guest.idle_retry_at)))
            snprintf(target+used,capacity-used,"&need_listener=%" PRIu64,lobby_guest.host);
        else if (lobby_guest.bound && !lobby_guest.detached)
            snprintf(target+used,capacity-used,"&bound_host=%" PRIu64,lobby_guest.host);
    } else if (!matchmaking_created && !lobby_guest.room && vote_listener_hint &&
               check_clock()<vote_listener_until && check_clock()>=vote_back_until) {
        used=strlen(target);
        snprintf(target+used,capacity-used,"&need_listener=%" PRIu64,vote_listener_hint);
    }
}
/* A signed heartbeat can request re-delivery of the lobby notice. It
 * cannot change the host, admit anyone or supply native join data. */
static void observe_paused_host_locked(uint64_t room,uint64_t epoch,uint64_t pid,
                                       const char *body,uint64_t now) {
    const uint64_t previous=__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE);
    if (!pid || !previous || !room || epoch!=vote_epoch ||
        !same_ballot_locked(vote_seed) || vote_room!=room ||
        matchmaking_search || entry_private || queue_abort_pending || local_race_quitting ||
        left_room_pending!=room || room_left_reported || room_alive_gone==room ||
        party_return_received || now<vote_back_until || vote_raced) return;
    const char *alive=runtime_json_field(body,"alive");
    const char *ready=runtime_json_field(body,"ready_ms");
    if (!alive || strncmp(alive,"true",4) || !ready || strncmp(ready,"-1",2) ||
        (ready[2]!=',' && ready[2]!='}') ||
        vote_number(runtime_json_field(body,"vote_seed"),0)!=vote_seed ||
        vote_number(runtime_json_field(body,"vote_elapsed_ms"),UINT64_MAX)>60000) return;
    if (pid==previous) {
        if (vote_recovery_room==room) {
            vote_paused_at=now;
            vote_paused_host=pid;
        }
        return;
    }
    if (!lobby_join_search || !native_join || matchmaking_created ||
        ((!matchmaking_owner || lobby_guest.room) && !lobby_guest.awaiting_election) ||
        (vote_listener_hint==pid && now<vote_listener_until)) return;
    vote_listener_hint=pid;
    vote_listener_until=now+9000;
    fprintf(stderr,"Ranked guest recovery: room %" PRIu64 " requesting missed listener pid=%" PRIu64 "\n",room,pid);
}
/* room_alive_busy serialises the snapshot until the worker finishes. */
static struct LapRace grid_sample;
static int grid_phase;
enum { GRID_NONE, GRID_WAIT, GRID_STUCK, GRID_GO, GRID_BACK };

/* Only a previously bound guest may ask to reattach to the SAME host.
 * An ordinary host departure continues through the election path. */
static int retry_peer_locked(struct LapRace race) {
    return race.room && race.host && race_handoff_departed_pid && handoff_host_lost &&
        !entry_private && !matchmaking_created && !pending_host_room && !race_join_room &&
        guest_binding.room==race.room && guest_binding.host==race.host &&
        guest_binding.serial && guest_binding.connection && !local_race_quitting;
}

static int grid_sample_locked(uint64_t room, uint64_t now, int racing, int loading, float seconds) {
    struct GridProgress *g=&grid_progress;
    grid_sample=lap_race_locked(room);
    if (!grid_sample.host || entry_private) return GRID_NONE;
    if (!racing) {
        g->since=g->pending=0;
        return g->returning && g->leader==grid_sample.host ? GRID_BACK : GRID_NONE;
    }
    if (seconds>0 || (same_lap_race(grid_sample,local_lap_race) && local_laps.count)) {
        if (!g->moving) fprintf(stderr,"Ranked grid: room %" PRIu64 " clock running\n",room);
        g->moving=1;
        g->pending=g->since=0;
    }
    if (g->moving) return GRID_GO;
    if (loading || !isfinite(seconds) || seconds!=0 || g->returning || !native_return_to_lobby) {
        g->since=g->pending=0;
        return GRID_NONE;
    }
    if (!g->since || now<g->since) {
        g->since=now;
        fprintf(stderr,"Ranked grid: room %" PRIu64 " loaded, waiting for start\n",room);
    }
    if (race_join_room || pending_host_room || handoff_host_lost) return GRID_WAIT;
    return now-g->since>=35000 ? GRID_STUCK : GRID_WAIT;
}
static void grid_receive_locked(struct LapRace request, uint64_t host, uint64_t sent,
                                uint64_t now, const char *body) {
    if (grid_phase!=GRID_STUCK || !host || now<sent || now-sent>2500 ||
        !same_lap_race(request,grid_sample) || host!=request.host || host!=grid_sample.host ||
        grid_progress.moving || grid_progress.returning || !grid_progress.since ||
        vote_number(runtime_json_field(body,"grid_retry"),0)!=request.seed) return;
    const struct LapRace current=lap_race_locked(request.room);
    if (!same_lap_race(current,request) || current.host!=host) return;
    grid_progress.pending=now;
    grid_progress.leader=host;
}
static int grid_retry_locked(uint64_t room,uint64_t now,float seconds) {
    struct GridProgress *g=&grid_progress;
    const uint64_t at=g->pending;
    g->pending=0;
    const struct LapRace race=lap_race_locked(room);
    if (!at || now<at || now-at>1500 || !race.host || race.host!=g->leader ||
        !g->since || now<g->since || now-g->since<35000 || g->moving || g->returning ||
        seconds!=0 || race_join_room || pending_host_room || handoff_host_lost ||
        !native_return_to_lobby || entry_private ||
        (same_lap_race(race,local_lap_race) && local_laps.count)) return 0;
    g->returning=1;
    vote_grid_committed=vote_raced=0;
    pthread_mutex_lock(&ranked_clock_lock);
    ranked_clock_at=grid_sample_seed=0;
    pthread_mutex_unlock(&ranked_clock_lock);
    return 1;
}
static void *room_alive_worker(void *arg) {
    const uint64_t room = (uint64_t)(uintptr_t)arg;
    const char *me = runtime_np_get_online_name();
    char target[768], body[2048]; /* room, winner, 8 bound peers and 8 x (PID + 5 splits) */
    struct LapRace lap_request={0};
    if (me && *me) {
        /* host_lost=1 while this game holds the race after losing its host: a host whose internet died
         * keeps its TCP to the server for minutes, so the guests' word is what lets the server promote
         * the next one (server ctr_foundroom.go hostLostByGuests). */
        snprintf(target, sizeof target, "/ryunet/room-alive?name=%s&room=%llu&race=%d%s", me, (unsigned long long)room,
                 room_alive_racing,room_alive_racing && __atomic_load_n(&handoff_host_lost,__ATOMIC_ACQUIRE) ? "&host_lost=1" : "");
        uint64_t serial=0,epoch=0,sampled_seed=0;
        const uint64_t sent = check_clock();
        if (room_alive_racing) {
            pthread_mutex_lock(&mode_lock);
            /* A rematch can rotate the ballot without changing rooms.
             * Keep had_public_race for results but scope the lobby guard
             * to the draw that actually reached gameplay. */
            if (room==vote_room && same_ballot_locked(vote_seed)) vote_raced=1;
            if (binding_current_locked(room,sent)) {
                serial=guest_binding.serial;
                const size_t used=strlen(target);
                snprintf(target+used,sizeof target-used,"&bound_host=%" PRIu64,guest_binding.host);
            }
            lap_request=append_laps_locked(room,target,sizeof target);
            char late[8*17];
            if (lap_request.room && matchmaking_created && !pending_host_room && runtime_grid_late(late,sizeof late)) {
                const size_t used=strlen(target);
                if (used+6+strlen(late)<sizeof target-96) snprintf(target+used,sizeof target-used,"&late=%s",late);
            }
            if (grid_phase>=GRID_WAIT && grid_phase<=GRID_GO && same_lap_race(lap_request,grid_sample) &&
                lap_request.host==grid_sample.host) {
                size_t used=strlen(target);
                snprintf(target+used,sizeof target-used,"&grid=%s",
                         grid_phase==GRID_GO ? "go" : grid_phase==GRID_STUCK ? "stuck" : "wait");
                if (grid_phase==GRID_GO && retry_peer_locked(lap_request)) {
                    used=strlen(target);
                    snprintf(target+used,sizeof target-used,"&rejoin_host=%" PRIu64,lap_request.host);
                } else if (grid_phase==GRID_GO && matchmaking_created && !pending_host_room &&
                           !handoff_host_lost && race_handoff_departed_pid && host_attempt_until>sent+7000) {
                    used=strlen(target);
                    snprintf(target+used,sizeof target-used,"&rejoin_ready=%" PRIu64,lap_request.seed);
                }
            }
            pthread_mutex_unlock(&mode_lock);
        } else {
            pthread_mutex_lock(&mode_lock);
            epoch=vote_epoch;
            sampled_seed=vote_seed;
            append_ballot_locked(room,target,sizeof target);
            if (grid_phase==GRID_BACK && grid_progress.returning &&
                same_lap_race(grid_sample,lap_race_locked(room))) {
                size_t used=strlen(target);
                snprintf(target+used,sizeof target-used,"&grid_back=%" PRIu64,grid_sample.seed);
            }
            pthread_mutex_unlock(&mode_lock);
        }
        const int status = runtime_ryunet_request("GET", target, body, sizeof body);
        const uint64_t answered = check_clock();
        {   /* the countdown clock's answers, when they change (20/11: a host went 20 s without one) */
            static int last_status = -2;
            static uint64_t last_room;
            static int last_racing = -1;
            if (status != last_status || room != last_room || room_alive_racing != last_racing) {
                last_racing = room_alive_racing;
                last_status = status;
                last_room = room;
                printf("Ranked clock: room %llu answered %d in %llu ms (race=%d): %.160s\n", (unsigned long long)room, status,
                       (unsigned long long)(answered - sent), room_alive_racing, status == 200 ? body : "");
            }
        }
        if (status == 200) {
            const char *host = runtime_json_field(body, "host_pid");
            if (host && *host) {
                const uint64_t pid = strtoull(host, NULL, 10);
                pthread_mutex_lock(&mode_lock);
                if (matchmaking_room == room) race_host_room = room, race_host_pid = pid;
                if (!room_alive_racing) observe_paused_host_locked(room,epoch,pid,body,answered);
                const uint64_t locked=vote_number(runtime_json_field(body,"vote_locked"),3);
                if (!room_alive_racing && epoch==vote_epoch && vote_seed && room==matchmaking_room && room==confirmed_room &&
                    room==vote_room && confirmed_ranked && pid==__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE) &&
                    vote_number(runtime_json_field(body,"vote_seed"),0)==vote_seed) {
                    receive_ballot_locked(runtime_json_field(body,"vote_choices"),runtime_json_field(body,"vote_elapsed_ms"));
                    if (locked<3) {
                        vote_recovered=1;
                        vote_locked_pick=(int)locked+1;
                        receive_result_locked(runtime_json_field(body,"vote_map"),runtime_json_field(body,"vote_mode"));
                    }
                }
                receive_bound_peers_locked(room,serial,pid,sent,answered,body);
                grid_receive_locked(lap_request,pid,sent,answered,body);
                if (pid && lap_request.host==pid && matchmaking_created && !pending_host_room &&
                    !entry_private && !handoff_host_lost && race_handoff_departed_pid &&
                    answered>=sent && answered-sent<2500 && grid_phase==GRID_GO &&
                    pid==race_lobby_host_pid && same_lap_race(lap_request,lap_race_locked(room)) &&
                    vote_number(runtime_json_field(body,"rejoin_window"),0)==lap_request.seed &&
                    host_attempt_until<answered+16000)
                    __atomic_store_n(&host_attempt_until,answered+16000,__ATOMIC_RELEASE);
                receive_laps_locked(lap_request,sent,answered,body);
                pthread_mutex_unlock(&mode_lock);
            }
            const char *alive = runtime_json_field(body, "alive");
            if (alive && !strncmp(alive, "false", 5)) {
                const char *queued = runtime_json_field(body, "requeued");
                pthread_mutex_lock(&mode_lock);
                /* A response sent before promotion cannot evict the new admission. */
                if (matchmaking_room==room && (room_alive_racing || epoch==vote_epoch)) {
                    if (queued && !strncmp(queued,"true",4)) resume_room_search(room);
                    else __atomic_store_n(&room_alive_gone, room, __ATOMIC_SEQ_CST);
                }
                pthread_mutex_unlock(&mode_lock);
            }
            const char *min_str = runtime_json_field(body, "min_players");
            const int min_players = min_str && *min_str ? (int)strtol(min_str, NULL, 10) : 0;
            if (min_players >= 1 && min_players <= 8) __atomic_store_n(&ranked_min_seen, min_players, __ATOMIC_SEQ_CST);
            const char *ready = runtime_json_field(body, "ready_ms"), *players = runtime_json_field(body, "players");
            const char *server_now = runtime_json_field(body, "now_ms"), *ready_at = runtime_json_field(body, "ready_at_ms");
            pthread_mutex_lock(&mode_lock);
            if (room==matchmaking_room && (room_alive_racing || epoch==vote_epoch) &&
                ready && *ready && players && *players) {
                pthread_mutex_lock(&ranked_clock_lock);
                if (ranked_clock_room != room) ranked_clock_synced = 0;
                ranked_clock_room = room;
                grid_sample_seed=(room==vote_room && sampled_seed==vote_seed &&
                    alive && !strncmp(alive,"true",4)) ? sampled_seed : 0;
                ranked_clock_ready = strtoll(ready, NULL, 10);
                ranked_clock_players = (int)strtol(players, NULL, 10);
                ranked_clock_at = answered;
                if (server_now && *server_now && ready_at && *ready_at) {
                    /* timed from when the request went out, once connected: a connect that lost its first
                     * packets (3 to 6 s on 20/11) is not a round trip, and halving it put a screen 0.5 to 2 s
                     * off. The quickest answer of the room is kept: the clocks do not drift in a minute. */
                    const uint64_t went = runtime_ryunet_last_sent_ms();
                    const uint64_t from = went && went >= sent && went <= answered ? went : sent;
                    const uint64_t rtt = answered - from;
                    const int64_t offset = strtoll(server_now, NULL, 10) - (int64_t)(from + rtt / 2);
                    if (!ranked_clock_synced || rtt <= ranked_clock_rtt) {
                        ranked_clock_offset = offset;
                        ranked_clock_rtt = rtt;
                        ranked_clock_rtt_at = answered;
                        ranked_clock_synced = 1;
                    }
                    ranked_clock_ready_at = strtoll(ready_at, NULL, 10);
                }
                pthread_mutex_unlock(&ranked_clock_lock);
            }
            pthread_mutex_unlock(&mode_lock);
        }
    }
    __atomic_store_n(&room_alive_busy, 0, __ATOMIC_SEQ_CST);
    return NULL;
}

static void poll_room_alive(uint64_t room, uint64_t now) {
    if (!room || now < room_alive_after ||
        __atomic_exchange_n(&room_alive_busy, 1, __ATOMIC_SEQ_CST)) return;
    room_alive_racing=runtime_replay_race_active();
    const int loading=room_alive_racing && runtime_level_loading();
    const float seconds=room_alive_racing && !loading ? rr_race_clock() : 0;
    pthread_mutex_lock(&mode_lock);
    grid_phase=grid_sample_locked(room,now,room_alive_racing,loading,seconds);
    pthread_mutex_unlock(&mode_lock);
    if (room_alive_racing) __atomic_store_n(&had_public_race,1,__ATOMIC_RELEASE);
    room_alive_after = now + 1000;
    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&thread, &attr, room_alive_worker, (void *)(uintptr_t)room))
        __atomic_store_n(&room_alive_busy, 0, __ATOMIC_SEQ_CST);
    pthread_attr_destroy(&attr);
}

uint64_t runtime_public_race_host_pid(void) {
    pthread_mutex_lock(&mode_lock);
    const uint64_t pid = race_host_room == matchmaking_room ? race_host_pid : 0;
    pthread_mutex_unlock(&mode_lock);
    return pid;
}

static int preserve_race_ids(void) {
    return __atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE) &&
        !runtime_online_mode_lobby_open() &&
        (runtime_replay_race_active() || runtime_online_mode_race_running());
}

static void (ABI *native_rejoin_players)(void *);
static void ABI rejoin_players(void *manager) {
    unsigned char *players[8];
    unsigned ids[8];
    int saved=0;
    if (manager && preserve_race_ids()) {
        unsigned char *list=ptr(manager,0x10);
        const int count=list ? *(int *)(list+12) : 0;
        void **rows=list ? ptr(list,0x20) : NULL;
        for (int i=0;rows && count<=8 && i<count;++i) {
            unsigned char *player=rows[i];
            if (!player || *(unsigned *)(player+0x20)>7 || *(unsigned *)(player+0xc8)>=8) continue;
            players[saved]=player;ids[saved++]=*(unsigned *)(player+0xc8);
        }
    }
    /* Native rejoin registers the local players, then replaces race IDs with join slots. */
    native_rejoin_players(manager);
    for (int i=0;i<saved;++i) {
        unsigned *id=(unsigned *)(players[i]+0xc8);
        if (*id!=ids[i]) {
            fprintf(stderr,"Matchmaking: restored race ID pid=%" PRIu64 " id=%u join_slot=%u after native rejoin\n",
                *(uint64_t *)(players[i]+0xa8),ids[i],*id);
            *id=ids[i];
        }
    }
}

static void (ABI *native_reset_local_racer_ids)(void *);
static void ABI reset_local_racer_ids(void *list) {
    /* Session teardown must not replace an active race ID with a local controller slot. */
    if (preserve_race_ids()) {
        const int count=*(int *)((char *)list+12);
        void **rows=ptr(list,0x20);
        for (int i=0; rows && count<=8 && i<count; ++i) {
            unsigned char *player=rows[i];
            if (player && *(unsigned *)(player+0x20)<=7)
                fprintf(stderr,"Matchmaking: retained race player pid=%" PRIu64 " id=%u local=%u during session reset\n",
                    *(uint64_t *)(player+0xa8),*(unsigned *)(player+0xc8),*(unsigned *)(player+0xb0));
        }
        return;
    }
    native_reset_local_racer_ids(list);
}

static int stale_host_roster_removal(void *player,uint64_t pid,uintptr_t caller);

static int ABI remove_race_player(void *manager,void *player) {
    uint64_t pid=0;
    if (player) memcpy(&pid,(char *)player+0xa8,sizeof pid);
    /* Replacing a transport is not a departure of every player on that transport. */
    if (race_switch_departed && pid && pid!=race_switch_departed) return 0;
    if (pid && preserve_race_ids()) {
        const uintptr_t caller=(uintptr_t)__builtin_return_address(0)-(uintptr_t)party_trace_image;
        if (stale_host_roster_removal(player,pid,caller)) return 0;
        runtime_online_mode_racer_left(pid);
    }
    return native_remove_player_original(manager,player);
}

/* Binding a race to another connection drops every peer of the old one, and the native drop
 * (0x433090 -> 0x432e60) takes every object a dropped peer owned: on a host handoff each game took
 * the karts of players who are still racing, from its own copy of them, 3-5 s old after the outage.
 * Both sides then claimed the same kart and the stale one won (test 25/11: the new host's kart went
 * back to where it had been seconds before; earlier, the new host saw everyone frozen). During a
 * handoff bind the karts of players still racing are left without owner until their real owner
 * syncs them over the new connection; on a guest so are the AI and the departed host's kart, which
 * the new host takes. BB_HANDOFF_NATIVE_OWNERS=1 keeps the native behaviour (to compare). */
/* ---- The host handoff's behaviour, from RyuNET (26/11: the server's handoff.go, its admin panel's "Relevo de
 * host" card): GET /ryunet/handoff once online and every minute, so it changes without a new build. Until an
 * answer (or with an older server), these defaults: the behaviour of test3 + the guest sync fix.
 *   enabled     hold the race connection when the host is lost (the handoff at all); 0 the game's own (the
 *               default since 27/11, the user: off for the release while it is in development; the server
 *               can turn it on)
 *   bind_keep   while binding, leave racing players' karts to their owners (0: the game takes them)
 *   guest_sync  a guest's first sync to the new host: 0 everything, 1 not its stale copy of the new host's
 *               kart (given to it), 2 also not the other karts it does not drive, 3 those given to it too
 *               (the new host relays them: without an owner they stayed still on every guest)
 *   host_sync   the new host's syncs to surviving guests: 0 everything, 1 not owner-less racing-player karts
 *               or the target guest's own kart (handoff3 froze everyone with guest_sync 1, when those karts had no owner on
 *               the guests either; with guest_sync 3 they are the new host's there. 1 since 27/11: the new host's
 *               stale copy of TachoGHC's kart reached him before his own sync reached the host, took his kart
 *               from him and threw it 9000 units back)
 *   sync_ms     how long after the bind those first syncs are filtered
 *   reclaim     after the bind, this PC's players take their karts back at once
 *   watch_ms    the per-frame "handoff watch" log after a host loss (0 none)
 *   give_up_ms  no new host this long after the loss: let the game drop the race connection (0 never) */
/*   diag_ms     the detailed "HO diag" snapshots: from the host loss until this long after the bind (0 none)
 *   diag_every_ms  one snapshot every so often in that span (and one every 15 s of a matchmaking race before) */
static struct {
    int enabled, bind_keep, guest_sync, host_sync, sync_ms, reclaim, watch_ms, give_up_ms, diag_ms, diag_every_ms;
} HO = {0, 1, 3, 1, 15000, 1, 20000, 0, 30000, 1000};   /* enabled 0 for v0.9.5 (27/11: still in development) */
int runtime_net_is_online(void);   /* runtime_net.c */
int runtime_net_peer_stats(char *out, size_t cap);   /* runtime_net.c */
int runtime_host_readable(const void *p, size_t n);  /* runtime_hero_guard.c */
void runtime_host_readable_cache(int on);           /* runtime_hero_guard.c: one region asked once while on */
static pthread_mutex_t handoff_settings_lock = PTHREAD_MUTEX_INITIALIZER;
static int handoff_settings_asking;

static int handoff_value(const char *body, const char *key, int fallback, int lo, int hi) {
    char pattern[32];
    snprintf(pattern, sizeof pattern, "\n%s=", key);
    const char *at = strstr(body, pattern);
    if (!at) return fallback;
    char *end;
    const long v = strtol(at + strlen(pattern), &end, 10);
    return end != at + strlen(pattern) && v >= lo && v <= hi ? (int)v : fallback;
}

static void *handoff_settings_worker(void *unused) {
    (void)unused;
    char body[512];
    for (;;) {
        if (runtime_ryunet_request("GET", "/ryunet/handoff", body, sizeof body) == 200 && !strncmp(body, "ok\n", 3)) {
            pthread_mutex_lock(&handoff_settings_lock);
            const int old[10] = {HO.enabled, HO.bind_keep, HO.guest_sync, HO.host_sync, HO.sync_ms, HO.reclaim,
                                 HO.watch_ms, HO.give_up_ms, HO.diag_ms, HO.diag_every_ms};
            HO.enabled = handoff_value(body, "enabled", HO.enabled, 0, 1);
            HO.bind_keep = handoff_value(body, "bind_keep", HO.bind_keep, 0, 1);
            HO.guest_sync = handoff_value(body, "guest_sync", HO.guest_sync, 0, 3);
            HO.host_sync = handoff_value(body, "host_sync", HO.host_sync, 0, 1);
            HO.sync_ms = handoff_value(body, "sync_ms", HO.sync_ms, 0, 120000);
            HO.reclaim = handoff_value(body, "reclaim", HO.reclaim, 0, 1);
            HO.watch_ms = handoff_value(body, "watch_ms", HO.watch_ms, 0, 120000);
            HO.give_up_ms = handoff_value(body, "give_up_ms", HO.give_up_ms, 0, 600000);
            HO.diag_ms = handoff_value(body, "diag_ms", HO.diag_ms, 0, 300000);
            HO.diag_every_ms = handoff_value(body, "diag_every_ms", HO.diag_every_ms, 100, 60000);
            const int now[10] = {HO.enabled, HO.bind_keep, HO.guest_sync, HO.host_sync, HO.sync_ms, HO.reclaim,
                                 HO.watch_ms, HO.give_up_ms, HO.diag_ms, HO.diag_every_ms};
            pthread_mutex_unlock(&handoff_settings_lock);
            if (memcmp(old, now, sizeof old))
                fprintf(stderr, "Matchmaking handoff settings from RyuNET: enabled=%d bind_keep=%d guest_sync=%d host_sync=%d "
                        "sync_ms=%d reclaim=%d watch_ms=%d give_up_ms=%d diag_ms=%d diag_every_ms=%d\n", now[0], now[1],
                        now[2], now[3], now[4], now[5], now[6], now[7], now[8], now[9]);
        }
#ifdef _WIN32
        Sleep(60000);
#else
        sleep(60);
#endif
    }
    return NULL;
}

/* once online (runtime_public_itemless_poll_race_host, every frame) */
static void handoff_settings_start(void) {
    if (handoff_settings_asking || !runtime_net_is_online()) return;
    handoff_settings_asking = 1;
    pthread_t thread;
    if (pthread_create(&thread, NULL, handoff_settings_worker, NULL) == 0) pthread_detach(thread);
}

static int handoff_setting(const int *field) {
    pthread_mutex_lock(&handoff_settings_lock);
    const int v = *field;
    pthread_mutex_unlock(&handoff_settings_lock);
    return v;
}

static uint64_t (ABI *take_ownership_original)(void *, void *);
static void (ABI *racer_world_position)(float *, void *);
static int handoff_bind_role;   /* connection role (1 host, 2 guest) while a handoff bind runs */
static int handoff_kept, handoff_taken;

static unsigned char *racer_of_entity(void *entity, unsigned char **player_out) {
    void *list=race_racers && *race_racers ? ptr(*race_racers,0x10) : NULL;
    const int count=list ? *(int *)((char *)list+12) : 0;
    void **rows=list ? ptr(list,0x20) : NULL;
    *player_out=NULL;
    for (int i=0;rows && count<=8 && i<count;++i) {
        unsigned char *racer=rows[i];
        if (!racer || resolve_private_target((void **)(racer+0x20))!=entity) continue;
        if (ptr(racer,0x10)) *player_out=resolve_private_target((void **)(racer+0x10));
        return racer;
    }
    return NULL;
}

/* ---- "HO diag": what each game sees around a host handoff (26/11: with 4 players each game saw the others
 * barely move after the bind, a different race on each PC; with 3 it worked). From the host loss until
 * HO.diag_ms after the bind, every HO.diag_every_ms: this game's role and connection, the datagrams it got
 * from each peer (runtime_net_peer_stats: who it still hears, and by which path), and for each kart whose it
 * is, who owns it here (entity +0x3b), its replication record's owner (the peer this game takes it from:
 * record +0x48 -> peer +0x10 -> net peer +0x10 key), its laps, place and how far it moved. Also the
 * replication manager's records by owner, every peer added, and each kart record of a new peer's sync.
 * Replication manager (0x432710): +0x28 record count, +0x38 records; record: +0x10 object (+0x18 entity),
 * +0x48 owner (0: none, manager: this game, peer: that peer). Before a host loss, one snapshot every 15 s. */
static void *diag_manager;            /* the replication manager the last peer was added to */
static uint64_t diag_start, diag_until, diag_next, diag_baseline_next;
static int diag_phase;                /* 0 none, 1 host lost (no new host yet), 2 bound */
static void *diag_entity[8];
static float diag_at[8][3];

static uint64_t diag_key(void *owner) {   /* an owner peer's net peer key (0 unknown) */
    if (!owner || !runtime_host_readable(owner,0x18)) return 0;
    void *net=ptr(owner,0x10);
    if (!net || !runtime_host_readable(net,0x18)) return 0;
    return (uint64_t)ptr(net,0x10);
}

static const char *diag_name_of(uint64_t pid) {   /* a racer's name by pid, "" if none */
    void *list=race_racers && *race_racers ? ptr(*race_racers,0x10) : NULL;
    const int count=list ? *(int *)((char *)list+12) : 0;
    void **rows=list ? ptr(list,0x20) : NULL;
    for (int i=0;pid && rows && count<=8 && i<count;++i) {
        unsigned char *racer=rows[i];
        unsigned char *player=racer && ptr(racer,0x10) ? resolve_private_target((void **)(racer+0x10)) : NULL;
        uint64_t p=0;
        if (player) memcpy(&p,player+0xa8,sizeof p);
        const char *name=player && p==pid ? ptr(player,0x68) : NULL;
        if (name && runtime_host_readable(name,1)) return name;
    }
    return "";
}

static void diag_owner_text(void *owner, char *out, size_t cap) {
    if (!owner) { snprintf(out,cap,"none"); return; }
    if (owner==diag_manager) { snprintf(out,cap,"this game"); return; }
    const uint64_t key=diag_key(owner);
    const char *name=diag_name_of(key);
    snprintf(out,cap,"peer %p key %" PRIx64 "%s%s",owner,key,*name ? " = " : "",name);
}

/* The first readable record for each requested kart. Resolve each object
 * handle at most once per sweep. Results are local to the caller's pass. */
static void find_kart_records(void *const *entities,void **matches,int n) {
    if (n<1 || n>8) return;
    int remaining=0;
    for (int k=0;k<n;++k) {
        matches[k]=NULL;
        if (entities[k]) ++remaining;
    }
    void *m=diag_manager;
    if (!remaining || !m || !runtime_host_readable(m,0x40)) return;
    const int count=*(int *)((char *)m+0x28);
    void **records=ptr(m,0x38);
    if (count<1 || count>4096 || !records || !runtime_host_readable(records,(size_t)count*sizeof *records)) return;
    for (int i=0;i<count && remaining;++i) {
        void *rec=records[i];
        if (!rec || !runtime_host_readable(rec,0x50)) continue;
        void *object=ptr(rec,0x10);
        if (!object || !runtime_host_readable(object,0x20)) continue;
        void *entity=resolve_private_target((void **)((char *)object+0x18));
        if (!entity) continue;
        for (int k=0;k<n;++k) if (!matches[k] && entities[k]==entity) {
            matches[k]=rec;
            --remaining;
        }
    }
}

static void diag_records_by_owner(char *out, size_t cap) {
    void *m=diag_manager;
    out[0]=0;
    if (!m || !runtime_host_readable(m,0x40)) return;
    const int count=*(int *)((char *)m+0x28);
    void **records=ptr(m,0x38);
    if (count<0 || count>4096 || !records || !runtime_host_readable(records,(size_t)count*8)) return;
    void *owners[8]={0};
    int counts[8]={0}, owners_n=0, none=0, here=0, other=0;
    for (int i=0;i<count;++i) {
        void *rec=records[i];
        if (!rec || !runtime_host_readable(rec,0x50)) { ++other; continue; }
        void *owner=ptr(rec,0x48);
        if (!owner) { ++none; continue; }
        if (owner==m) { ++here; continue; }
        int k=0;
        while (k<owners_n && owners[k]!=owner) ++k;
        if (k==owners_n) { if (owners_n==8) { ++other; continue; } owners[owners_n++]=owner; }
        ++counts[k];
    }
    size_t used=(size_t)snprintf(out,cap,"%d records: %d none, %d here",count,none,here);
    for (int k=0;k<owners_n && used<cap;++k) {
        const uint64_t key=diag_key(owners[k]);
        const char *name=diag_name_of(key);
        used+=(size_t)snprintf(out+used,cap-used,", %d %p(%s)",counts[k],owners[k],*name ? name : "?");
    }
    if (other && used<cap) snprintf(out+used,cap-used,", %d unreadable/more",other);
}

static void diag_snapshot_inner(uint64_t now, const char *tag);
/* A snapshot asks whether many objects can be read: the regions found are remembered meanwhile (each look at
 * the system is slow here), and one that still takes long is told. */
static void diag_snapshot(uint64_t now, const char *tag) {
    /* Keep the lightweight owner checks and handoff watch in normal runs. */
    const char *verbose=getenv("OCTR_VERBOSE_HANDOFF");
    if (!verbose || strcmp(verbose,"1")) return;
    const uint64_t started=check_clock();
    runtime_host_readable_cache(1);
    diag_snapshot_inner(now,tag);
    runtime_host_readable_cache(0);
    const uint64_t took=check_clock()-started;
    if (took>=8) fprintf(stderr,"HO diag: the snapshot took %" PRIu64 " ms\n",took);
}

static void diag_snapshot_inner(uint64_t now, const char *tag) {
    void *network=network_manager ? *network_manager : NULL;
    void *race=network ? ptr(network,0x78) : NULL;
    void *replication=race ? ptr(race,0x20) : NULL;
    void *connection=replication ? ptr(replication,0x10) : NULL;
    int role=0;
    if (connection && runtime_host_readable((char *)connection+0x118,4)) memcpy(&role,(char *)connection+0x118,sizeof role);
    char peers[1024], owners[512];
    runtime_net_peer_stats(peers,sizeof peers);
    diag_records_by_owner(owners,sizeof owners);
    const uint64_t host=__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE);
    fprintf(stderr,"HO diag +%" PRIu64 " ms %s: role=%s conn=%p repl=%p manager=%p host pid=%" PRIu64 " (%s); %s\n",
            diag_start ? now-diag_start : 0,tag,role==1 ? "host" : role==2 ? "guest" : "none",connection,replication,
            diag_manager,host,diag_name_of(host),owners);
    fprintf(stderr,"HO diag   net: %s\n",*peers ? peers : "no peer traffic");
    void *list=race_racers && *race_racers ? ptr(*race_racers,0x10) : NULL;
    const int count=list ? *(int *)((char *)list+12) : 0;
    void **rows=list ? ptr(list,0x20) : NULL;
    if (!rows || count<1 || count>8) return;
    void *entities[8]={0}, *records[8];
    for (int i=0;i<count;++i)
        if (rows[i]) entities[i]=resolve_private_target((void **)((char *)rows[i]+0x20));
    find_kart_records(entities,records,count);
    for (int i=0;i<count;++i) {
        unsigned char *racer=rows[i];
        if (!racer) continue;
        unsigned char *player=ptr(racer,0x10) ? resolve_private_target((void **)(racer+0x10)) : NULL;
        unsigned char *entity=entities[i];
        uint64_t pid=0;
        unsigned slot=UINT32_MAX;
        if (player) { memcpy(&pid,player+0xa8,sizeof pid); memcpy(&slot,player+0x20,sizeof slot); }
        const char *name=player ? ptr(player,0x68) : NULL;
        if (name && !runtime_host_readable(name,1)) name=NULL;
        float at[3]={0,0,0};
        if (entity && racer_world_position) racer_world_position(at,entity);
        float moved=-1.0f;
        if (entity && diag_entity[i]==entity) {
            const float dx=at[0]-diag_at[i][0], dy=at[1]-diag_at[i][1], dz=at[2]-diag_at[i][2];
            moved=sqrtf(dx*dx+dy*dy+dz*dz);
        }
        diag_entity[i]=entity;
        memcpy(diag_at[i],at,sizeof at);
        unsigned char *laps=ptr(racer,0x90);
        int lap=-1, place=0;
        if (laps && runtime_host_readable(laps,0x10)) memcpy(&lap,laps+12,sizeof lap);
        memcpy(&place,racer+0x58,sizeof place);
        void *rec=records[i];
        char owner[160];
        if (rec) diag_owner_text(ptr(rec,0x48),owner,sizeof owner);
        else snprintf(owner,sizeof owner,"no record");
        fprintf(stderr,"HO diag   r%d %-16s pid=%" PRIu64 " %s owned=%d rec=%p owner=%s lap=%d place=%d fin=%d moved=%.0f "
                "at %.0f,%.0f,%.0f\n",i,name ? name : !ptr(racer,0x10) ? "(AI)" : "?",pid,
                !ptr(racer,0x10) ? "AI" : !player ? "unresolved" : slot<=7 ? "local" : "remote",
                entity ? (entity[0x3b]&1) : -1,rec,owner,lap,place,racer[0x8c],moved,at[0],at[1],at[2]);
    }
}

static void diag_begin(uint64_t now, int phase, const char *tag) {
    if (!handoff_setting(&HO.diag_ms)) return;
    if (phase==1 && diag_phase!=1) {
        diag_start=now;
        memset(diag_entity,0,sizeof diag_entity);
    }
    if (!diag_start) diag_start=now;
    diag_phase=phase;
    diag_until=now+(uint64_t)(phase==1 ? 60000 : handoff_setting(&HO.diag_ms));
    diag_next=now+(uint64_t)handoff_setting(&HO.diag_every_ms);
    diag_snapshot(now,tag);
}

static void handoff_diag(uint64_t now) {
    if (diag_phase) {
        if (now>diag_until) {
            diag_snapshot(now,"last");
            fprintf(stderr,"HO diag ended at +%" PRIu64 " ms\n",now-diag_start);
            diag_phase=0;
            diag_start=0;
        } else if (now>=diag_next) {
            diag_next=now+(uint64_t)handoff_setting(&HO.diag_every_ms);
            diag_snapshot(now,diag_phase==1 ? "host lost" : "bound");
        }
        return;
    }
    /* A matchmaking race: one snapshot 5 s in, how it looks before any handoff (every 15 s cost frames, 26/11).
     * diag_baseline_next stays set for the race (the add-peer lines are told during one). */
    const int racing=matchmaking_room && (runtime_online_mode_race_running() || runtime_replay_race_active());
    if (!racing || !handoff_setting(&HO.diag_ms)) { diag_baseline_next=0; return; }
    if (!diag_baseline_next) diag_baseline_next=now+5000;
    if (diag_baseline_next!=UINT64_MAX && now>=diag_baseline_next) {
        diag_baseline_next=UINT64_MAX;
        diag_start=0;
        diag_snapshot(now,"race");
    }
}

/* The native mask's owner schedules removal. Replicas get the model and
 * protection, but no timer. Never promote such a replica to local authority
 * during a bind. It must keep receiving state from the original driver. */
static void **handoff_mask_meta, **handoff_entity_table;
static void *(ABI *handoff_component)(void *,void *,int);
static void (ABI *handoff_end_mask)(void *);

/* The same active slots used by the game's spawned-item scan. Reacquire
 * these on each pass, since native removal may replace the table. */
static int handoff_mask_entities(void ***entities,uint16_t **ids) {
    void *table=handoff_entity_table ? *handoff_entity_table : NULL;
    void *keys=table ? ptr(table,0x28) : NULL;
    *entities=table ? ptr(table,0x20) : NULL;
    *ids=keys ? ptr(keys,0x20) : NULL;
    int count=keys ? *(int *)((char *)keys+12) : 0;
    if (!*entities || !*ids || count<1 || count>32768) return 0;
    return count>4096 ? 4096 : count;
}

/* The expiry poll already walks live slots on the game thread. Only the
 * handoff callbacks need the extra memory probes for replication targets. */
static int handoff_component_list(unsigned char *entity,int from_record) {
    if (!entity || (from_record && !runtime_host_readable(entity,0x3c))) return 0;
    void *list=ptr(entity,0x18);
    if ((uintptr_t)list<0x10000 || (from_record && !runtime_host_readable(list,0x28))) return 0;
    unsigned count=*(unsigned *)((char *)list+12);
    void **items=ptr(list,0x20);
    return count && count<=1024 && (uintptr_t)items>=0x10000 &&
        (!from_record || runtime_host_readable(items,count*sizeof *items));
}

static unsigned char *handoff_world_mask(unsigned char *entity,int from_record) {
    if (!handoff_component || !handoff_mask_meta || !*handoff_mask_meta ||
        !handoff_component_list(entity,from_record) || (entity[0x3b]&1)) return NULL;
    unsigned char *mask=handoff_component(entity,*handoff_mask_meta,0);
    if (!mask || ptr(mask,0x18)!=entity || *(int *)(mask+0x34)!=4 ||
        ptr(mask,0x50) || ptr(mask,0x58) || ptr(mask,0x60)) return NULL;
    return mask;
}

/* Full peer sync also carries handles to non-entities. At 0x3dbfb4 the
 * native component lookup follows [target+0x18]+0x20 unconditionally.
 * Compare identity before reading even the ownership bit from a target. */
static unsigned char *handoff_replica_mask(unsigned char *target) {
    if (!handoff_component || !target) return NULL;
    void **entities;
    uint16_t *ids;
    const int count=handoff_mask_entities(&entities,&ids);
    for (int i=0;i<count;++i)
        if (entities[i]==target && (ids[i]&0x8000)) return handoff_world_mask(target,1);
    return NULL;
}

static uint64_t mask_driver(unsigned char *mask) {
    void *kart=resolve_private_target((void **)(mask+0x28));
    unsigned char *player=NULL;
    if (!kart || !racer_of_entity(kart,&player) || !player) return 0;
    uint64_t pid=0;
    memcpy(&pid,player+0xa8,8);
    return pid;
}

/* A driver's expiry can fall in the gap between connections. Only watch
 * replicas exposed to a handoff. Reacquire each entity from the live world
 * on the game thread. No component is retained or destroyed in a net callback. */
struct MaskWatch {
    uintptr_t entity, component, model, request;
    uint64_t pid, end;
    int slot, state;
};
static struct {
    uint64_t room, generation, scan_until, next;
    void *race;
    struct MaskWatch items[16];
} mask_watch;

static void watch_handoff_masks(uint64_t room,void *race,uint64_t now) {
    if (!handoff_component || !handoff_end_mask || !room || !race) return;
    const uint64_t generation=__atomic_load_n(&session_generation,__ATOMIC_ACQUIRE);
    if (mask_watch.room!=room || mask_watch.race!=race || mask_watch.generation!=generation)
        memset(&mask_watch,0,sizeof mask_watch);
    mask_watch.room=room;
    mask_watch.race=race;
    mask_watch.generation=generation;
    /* The loss and the bind each open a short window. Later new pickups
     * follow normal replication and aren't put on a second clock. */
    mask_watch.scan_until=now+2500;
    mask_watch.next=now;
}

static void poll_handoff_masks(uint64_t room,uint64_t now) {
    if (!mask_watch.room || now<mask_watch.next) return;
    void *net=network_manager ? *network_manager : NULL;
    if (!room || mask_watch.room!=room || !net || ptr(net,0x78)!=mask_watch.race ||
        __atomic_load_n(&session_generation,__ATOMIC_ACQUIRE)!=mask_watch.generation ||
        __atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE) ||
        room!=__atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE) ||
        !(runtime_replay_race_active() || runtime_online_mode_race_running())) {
        mask_watch.room=0;
        return;
    }
    mask_watch.next=now+250;
    void **entities;
    uint16_t *ids;
    const int count=handoff_mask_entities(&entities,&ids);
    if (!count) return;
    struct MaskWatch live[16]={0};
    int kept=0;
    for (int i=0;i<count && kept<16;++i) {
        if (!(ids[i]&0x8000) || !entities[i]) continue;
        unsigned char *mask=handoff_world_mask(entities[i],0);
        if (!mask || *(unsigned *)(mask+0xa8)>=3 || (!ptr(mask,0x48) && !ptr(mask,0x68))) continue;
        uint64_t pid=mask_driver(mask);
        if (!pid) continue;
        struct MaskWatch current={.entity=(uintptr_t)entities[i],.component=(uintptr_t)mask,
            .model=(uintptr_t)ptr(mask,0x48),.request=(uintptr_t)ptr(mask,0x68),.pid=pid,.slot=i,
            .state=*(int *)(mask+0xa8)};
        for (int j=0;j<16;++j) {
            const struct MaskWatch *old=&mask_watch.items[j];
            if (old->slot==i && old->entity==current.entity && old->component==current.component &&
                old->model==current.model && old->request==current.request && old->pid==pid &&
                !(old->state==2 && current.state<2))
                current.end=old->end;
        }
        if (!current.end) {
            if (now>mask_watch.scan_until) continue;
            unsigned char *data=ptr(mask,0x10);
            float seconds=data ? *(float *)(data+0x14) : 0;
            if (!(seconds>0 && seconds<=60)) seconds=12.5f;
            /* Allow a full pickup lifetime even for a just-activated mask
             * plus transport jitter. */
            current.end=now+(uint64_t)(seconds*1000)+1200;
        }
        if (now>=current.end) {
            fprintf(stderr,"Matchmaking handoff mask: expired timerless replica pid=%" PRIu64 "\n",pid);
            /* Native removal may recycle the table. Reacquire it next pass. */
            handoff_end_mask(mask);
            mask_watch.next=now;
            return;
        }
        live[kept++]=current;
    }
    memcpy(mask_watch.items,live,sizeof live);
    if (!kept && now>mask_watch.scan_until) mask_watch.room=0;
}

/* 1.21 track movement. The movement message (0xe80810) uses only its second
 * argument, the component. It reads the game's simulation delta, applies
 * time modifiers, advances active controllers and updates the native body.
 * Never integrate a separate position or restart a controller on migration.
 *
 * The low 12 ID bits index the game's 4096 CEntity slots (0xc04525).
 * Publish native delivery across dispatcher threads. Only the game thread
 * may make up a missing update. Identify live controllers by behaviour and
 * engine type, never by a map name or an assumed cycle duration. */
const char *rr_current_level(void);
typedef void (ABI *MotionUpdate)(void *,void *);
static MotionUpdate motion_update_original;
static void **motion_clock, **motion_meta, **motion_item_meta, **motion_kart_meta;
static void *motion_types[3]; /* first vtable entry of spline, rotation, bob */
static void *motion_velocity_type; /* owned by gameplay, never advance it here */
enum { MOTION_SLOTS=4096 };
struct MotionStamp {
    uintptr_t component;
    uint64_t generation;
    uint32_t id, native_seen;
    uint64_t update; /* low word: simulation frame. High word: source. */
};
static const uint64_t motion_local=UINT64_C(1)<<32;
static const uint64_t motion_resumed=UINT64_C(2)<<32;
static struct MotionStamp motion_stamp[MOTION_SLOTS];
struct MotionSlot {
    uintptr_t entity, component;
    uint32_t id;
    uint16_t slot, key;
    int watching;
};
enum { MOVE_PATH=1, MOVE_SPIN, MOVE_BOB, MOVE_OFFSET, MOVE_TARGET, MOVE_LIMIT };
/* 1.21 preallocates a pool with a slot per registered controller type.
 * An idle velocity instance is common even on a single active rotor. */
enum { MAX_TRACK_PARTS=4, MAX_TRACK_POOL=64 };
struct MotionPart {
    uintptr_t controller, source;
    unsigned kind;
    float phase;
};
struct MotionSet {
    unsigned count, ending, delivered;
    float position[3];
    /* Only a single, unparented, replicated loop can use orientation as
     * its progress signal. A slider is a separate clock in 1.21. */
    uintptr_t transform, rejected_transform;
    float rotation[4];
    struct MotionPart parts[MAX_TRACK_PARTS];
};
/* One component can run multiple controllers in the same native call. Keep
 * observations separate from the dispatcher stamps and on the game thread. */
static struct MotionSet motion_sets[MOTION_SLOTS];
/* A paused slider or a path waiting for a trigger may be reconsidered on
 * every poll without ever producing a complete MotionSet. Cache successful
 * layout checks, never the result of testing whether it may move. Guest
 * mappings are invalidated by runtime_memory.c before they change. */
extern volatile unsigned runtime_memory_changes;
struct TrackLayout {
    uintptr_t component,controller,slider;
    unsigned changes,kind;
};
static struct TrackLayout track_layouts[MOTION_SLOTS][MAX_TRACK_PARTS];
static struct {
    uint64_t room, generation;
    void *race;
    int count, reported, preloss;
    uint32_t polled;
    unsigned scans, summaries;
    float until_scan;
    /* Keep dormant movement components in the compact polling list. Compare
     * just the slot table for newly spawned entities between full scans. */
    int candidates, size;
    uint16_t keys[MOTION_SLOTS];
    void *entities[MOTION_SLOTS];
    uint16_t index[MOTION_SLOTS];
    struct MotionSlot slots[MOTION_SLOTS];
    /* Only image getters, never pointers to controllers or metadata. */
    struct { void *getter; int resolved; } rejected[32];
    unsigned rejection_count;
} motion_watch;

#define PRIVATE_TRACK_ROOM UINT64_MAX
uint32_t rr_world_id(void);
typedef void (ABI *MotionSeek)(void *,float);
static MotionSeek motion_seek;
/* Only the pad thread edits the watch and advances time. Native dispatch
 * reads a published timestamp and a capability for this live entity, never
 * an old controller or a pointer retained by a previous frame. */
static struct {
    struct TrackTime time;
    uint64_t room,generation;
    void *race;
    uint32_t frame,world;
    int running;
} track_session;
static uint64_t track_instant;
static uint64_t track_path_us,track_since,track_epoch;
typedef int (ABI *TrackPathUpdate)(void *,void *,void *,float *,unsigned char *,unsigned char *,float,int);
static TrackPathUpdate track_path_original;
static void *track_path_type;
/* Never retain game pointers across native dispatch boundaries. The
 * resolved spline already carries length, so no additional handle lookup. */
static _Thread_local unsigned char *track_current_path;
static int ABI track_move_path(void *mover,void *spline,void *xf,float *distance,
                               unsigned char *reverse,unsigned char *wrapped,float dt,int mode) {
    unsigned char *c=track_current_path;
    if (c && (unsigned char *)distance==c+176 && reverse==c+180) {
        const uint64_t us=__atomic_load_n(&track_path_us,__ATOMIC_ACQUIRE);
        if (us) dt=track_path_step(c,mover,spline,distance,reverse,mode,dt,(double)us/1000000.,track_path_type);
    }
    return track_path_original(mover,spline,xf,distance,reverse,wrapped,dt,mode);
}

static int track_path_supported(unsigned char *c) {
    unsigned char *m=ptr(c,56);
    if (!track_path_type || !track_path_original || c[12]!=1 || *(int *)(c+92)!=1 ||
        (uintptr_t)m<0x10000 || (uintptr_t)ptr(m,0)<0x10000 || ptr(ptr(m,0),0)!=track_path_type ||
        !__atomic_load_n(&track_path_us,__ATOMIC_ACQUIRE)) return 0;
    return !c[128] && !c[208] && !c[224] && !c[240] && !c[241] && !c[242] && !c[243] && !c[244] &&
        *(float *)(c+200)==0.f && c[88]==c[180] && *(float *)(m+12)==0.f &&
        m[16]==1 && *(float *)(m+24)>0.f && *(float *)(m+24)==*(float *)(m+36) &&
        *(float *)(m+28)==1.f && *(float *)(m+32)==0.f;
}
static struct TrackPermit {
    uintptr_t component;
    uint32_t id;
} track_permits[MOTION_SLOTS];

static void track_mark(uint32_t id,void *component) {
    struct TrackPermit *p=&track_permits[id&(MOTION_SLOTS-1)];
    __atomic_store_n(&p->id,id,__ATOMIC_RELAXED);
    __atomic_store_n(&p->component,(uintptr_t)component,__ATOMIC_RELEASE);
}

static int track_allowed(uint32_t id,void *component) {
    struct TrackPermit *p=&track_permits[id&(MOTION_SLOTS-1)];
    return __atomic_load_n(&p->component,__ATOMIC_ACQUIRE)==(uintptr_t)component &&
        __atomic_load_n(&p->id,__ATOMIC_RELAXED)==id;
}

/* A mover may carry several active controllers. Never replace its transform
 * or update a separate visual clock. The ordinary native component evaluates
 * motion, physical bodies and attached children together. */
static int track_rotor(unsigned char *c,unsigned char *slider) {
    if (!motion_seek || (uintptr_t)slider<0x10000 || c[12]!=1 ||
        (slider[60]&15)!=1 || slider[64]>1 || *(int *)(c+96)!=0 ||
        ptr(slider,112) || ptr(slider,120) || ptr(slider,128)) return 0;
    const int mode=*(int *)(c+92);
    const float period=*(float *)(slider+40),degrees=*(float *)(c+84);
    return mode==*(int *)(slider+56) && period>=.1f && period<=3600.f &&
        period==*(float *)(c+100) && isfinite(degrees) &&
        ((mode==1 && fabsf(degrees)==360.f) || (mode==2 && fabsf(degrees)<=360.f));
}

static int track_bob(unsigned char *c) {
    const float hz=*(float *)(c+112),amp=*(float *)(c+108);
    const float x=*(float *)(c+72),y=*(float *)(c+76),z=*(float *)(c+80);
    const float axis=x*x+y*y+z*z;
    /* +52 and +60 are additive random ranges. +104 must remain the last
     * displacement actually applied by this client's movement tick. */
    return c[12]==1 && axis>0.f && isfinite(axis) && *(float *)(c+68)==-1.f && *(float *)(c+64)==0.f &&
        *(float *)(c+52)==0.f && *(float *)(c+60)==0.f &&
        hz==*(float *)(c+56) && hz>=.001f && hz<=10.f &&
        amp==*(float *)(c+48) && isfinite(amp) && isfinite(*(float *)(c+104));
}

/* Only invoked on a live native callback or a freshly revalidated fallback.
 * Missing, paused, scripted and unknown types stay on their native clock.
 * Never query process memory or resolve a class name from this loop. */
static int track_prepare(unsigned char *entity,unsigned char *component,unsigned char *clock,
                         uint64_t instant,int apply) {
    if (!instant || !clock || clock[0x28] || !entity || !component ||
        (entity[0x38]&0x7a) || !(entity[0x39]&1) ||
        (entity[0x8d]&1) || (component[0x20]&0x59)!=0x41 ||
        (*(uint32_t *)(component+32)&0x7f80) ||
        !track_allowed(*(uint32_t *)(entity+0x88),component)) return 0;
    void *manager=ptr(component,0x48);
    if (manager) {
        void *mods=ptr(manager,0x28);
        if (mods && *(int *)((char *)mods+12)!=0) return 0;
    }
    const float dt=*(float *)(clock+0x24);
    if (!(dt>0.f && dt<=.25f)) return 0;
    void *list=ptr(component,0x28);
    if ((uintptr_t)list<0x10000) return 0;
    int n=*(int *)((char *)list+12);
    void **items=ptr(list,32);
    if (n<1 || n>MAX_TRACK_POOL || (uintptr_t)items<0x10000) return 0;
    unsigned char *active[MAX_TRACK_PARTS];
    int count=0;
    for (int i=0;i<n;++i) {
        unsigned char *c=items[i];
        if ((uintptr_t)c<0x10000) return 0;
        const int state=*(int *)(c+24);
        if (state==-1 || state==1 || state==3) continue;
        if (state || count>=MAX_TRACK_PARTS || (uintptr_t)ptr(c,0)<0x10000) return 0;
        void *type=ptr(ptr(c,0),0);
        if (!type || (type!=motion_types[0] && type!=motion_types[1] && type!=motion_types[2])) return 0;
        active[count++]=c;
    }
    int supported=0;
    const double seconds=(double)instant/1000000.;
    for (int i=0;i<count;++i) {
        unsigned char *c=active[i];
        void *type=ptr(ptr(c,0),0);
        if (type==motion_types[1]) {
            unsigned char *sl=ptr(c,120);
            if (!track_rotor(c,sl)) continue;
            if (apply) {
                const double duration=*(float *)(sl+40);
                double t;
                if (*(int *)(sl+56)==2)
                    t=duration-fabs(duration-fmod(seconds,duration*2.));
                else t=fmod(seconds,duration);
                motion_seek(sl,(float)(sl[64] ? duration-t : t));
            }
            ++supported;
        } else if (type==motion_types[0] && track_path_supported(c)) {
            if (apply) track_current_path=c;
            ++supported;
        } else if (type==motion_types[2] && track_bob(c) && !ptr(entity,16)) {
            if (apply) {
                const double hz=*(float *)(c+112);
                *(float *)(c+96)=(float)(fmod((seconds-dt)*hz,1.)/hz);
            }
            ++supported;
        }
    }
    /* No invented ticks on a mixed scripted assembly before a host loss. */
    return supported && supported==count;
}

static void track_dispatch(void *message,unsigned char *entity,void *component,
                           unsigned char *clock,uint64_t instant) {
    unsigned char *previous=track_current_path;
    track_current_path=NULL;
    if (instant) track_prepare(entity,component,clock,instant,1);
    motion_update_original(message,component);
    track_current_path=previous;
}

static struct MotionStamp *motion_history(uint32_t id) {
    return &motion_stamp[id & (MOTION_SLOTS-1)];
}

static int motion_known(struct MotionStamp *s,uint32_t id,void *component,uint64_t generation) {
    return __atomic_load_n(&s->component,__ATOMIC_ACQUIRE)==(uintptr_t)component &&
           __atomic_load_n(&s->id,__ATOMIC_ACQUIRE)==id &&
           __atomic_load_n(&s->generation,__ATOMIC_ACQUIRE)==generation;
}

/* Establish the first frame to observe. A first native delivery in this same
 * frame always wins. A scan must never replace an existing delivery time. */
static void motion_begin(struct MotionStamp *s,uint32_t id,void *component,uint64_t generation,
                         uint32_t frame,int native) {
    __atomic_store_n(&s->update,frame,__ATOMIC_RELEASE);
    __atomic_store_n(&s->native_seen,native,__ATOMIC_RELEASE);
    __atomic_store_n(&s->id,id,__ATOMIC_RELEASE);
    __atomic_store_n(&s->generation,generation,__ATOMIC_RELEASE);
    __atomic_store_n(&s->component,(uintptr_t)component,__ATOMIC_RELEASE);
}

static void ABI motion_update(void *message,void *component) {
    unsigned char *clock=motion_clock ? *motion_clock : NULL;
    unsigned char *entity=component ? ptr(component,0x18) : NULL;
    const uint64_t instant=__atomic_load_n(&track_instant,__ATOMIC_ACQUIRE);
    if (clock && entity && (instant || __atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE))) {
        uint32_t frame=*(uint32_t *)(clock+0x10);
        const uint32_t id=*(uint32_t *)(entity+0x88);
        const uint64_t generation=__atomic_load_n(&session_generation,__ATOMIC_ACQUIRE);
        struct MotionStamp *s=motion_history(id);
        if (!motion_known(s,id,component,generation)) {
            motion_begin(s,id,component,generation,frame,1);
        } else {
            if (!__atomic_load_n(&s->native_seen,__ATOMIC_ACQUIRE))
                __atomic_store_n(&s->native_seen,1,__ATOMIC_RELEASE);
            uint64_t prev=__atomic_load_n(&s->update,__ATOMIC_ACQUIRE);
            for (;;) {
                /* If the fallback won this frame, yield to normal dispatch
                 * next frame. Never suppress ordinary native-only messages. */
                if (prev==(motion_resumed|frame)) return;
                int recovered=prev==(motion_local|frame);
                uint64_t next=recovered ? motion_resumed|frame : frame;
                if (__atomic_compare_exchange_n(&s->update,&prev,next,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) {
                    if (recovered) return;
                    break;
                }
            }
        }
    }
    track_dispatch(message,entity,component,clock,instant);
}

/* Read metadata only from the same simple class accessor layout checked
 * in motion_layout. Never call a method on an unrecognised component. */
static const char *motion_class(void *object) {
    if (!party_trace_image || image_bytes<8 || (uintptr_t)object<0x10000 ||
        !runtime_host_readable(object,8)) return NULL;
    void *vt=ptr(object,0);
    if ((uintptr_t)vt-(uintptr_t)party_trace_image>image_bytes-8 ||
        !runtime_host_readable(vt,8)) return NULL;
    unsigned char *get=ptr(vt,0);
    uintptr_t at=(uintptr_t)get-(uintptr_t)party_trace_image;
    if (at>image_bytes-8 || !runtime_host_readable(get,8) ||
        memcmp(get,"\x48\x8b\x05",3) || get[7]!=0xc3) return NULL;
    int32_t rel;
    memcpy(&rel,get+3,4);
    uintptr_t field=at+7+rel;
    if (field>image_bytes-8 || !runtime_host_readable(party_trace_image+field,8)) return NULL;
    void *meta=ptr(party_trace_image+field,0);
    if ((uintptr_t)meta<0x10000 || !runtime_host_readable(meta,24)) return NULL;
    const char *name=ptr(meta,16);
    if ((uintptr_t)name<0x10000 || !runtime_host_readable(name,96) || !memchr(name,0,96)) return NULL;
    return name;
}

static unsigned motion_kind(unsigned char *controller,int polling) {
    void *vt=ptr(controller,0);
    if ((uintptr_t)vt<0x10000) return 0;
    void *method=ptr(vt,0);
    if (!method || method==motion_velocity_type) return 0;
    for (int i=0;i<3;++i) if (method==motion_types[i]) return MOVE_PATH+i;
    /* Only immutable image getters are cached, never entity pointers. */
    static _Thread_local struct { void *image,*getter; } extra[MOVE_LIMIT];
    for (int i=MOVE_PATH;i<MOVE_LIMIT;++i)
        if (extra[i].image==party_trace_image && extra[i].getter==method) return i;
    /* Test 8 spent whole frames on repeated lookups of unsupported types.
     * Only the game-thread poll sees these misses. The replication path
     * still checks ownership independently. */
    if (polling)
        for (unsigned i=0;i<motion_watch.rejection_count;++i)
            if (motion_watch.rejected[i].getter==method) return 0;
    const char *name=motion_class(controller);
    static const char *const names[MOVE_LIMIT]={NULL,"CSplineController","CRotationController",
        "CBobController","CMoveToOffsetController","CTrackTargetController"};
    for (int i=MOVE_PATH;name && i<MOVE_LIMIT;++i) if (!strcmp(name,names[i])) {
        extra[i].image=party_trace_image;
        extra[i].getter=method;
        return i;
    }
    if (polling && motion_watch.rejection_count<sizeof motion_watch.rejected/sizeof *motion_watch.rejected) {
        const unsigned i=motion_watch.rejection_count++;
        motion_watch.rejected[i].getter=method;
        motion_watch.rejected[i].resolved=name && *name;
    }
    return 0;
}

static unsigned controller_kind(unsigned char *controller) {
    return motion_kind(controller,0);
}

/* Check live controllers, including ones attached by the track's script.
 * A trigger, a physics body or a replicated animation alone is not motion.
 * The controller list belongs to this component, not the shared asset. */
static int motion_controllers(unsigned char *component,int from_record) {
    void *list=ptr(component,0x28);
    if ((uintptr_t)list<0x10000 || (from_record && !runtime_host_readable(list,0x28))) return 0;
    int count=*(int *)((char *)list+12);
    void **items=ptr(list,0x20);
    /* Scripted movers can be between cycles when a peer drops. Preserve
     * their lifetime but let the script supply the next controller. */
    if (!count) return from_record;
    if (count<0 || count>MAX_TRACK_POOL || (uintptr_t)items<0x10000 ||
        (from_record && !runtime_host_readable(items,count*sizeof *items))) return 0;
    int running=0,stock=1;
    for (int i=0;i<count;++i) {
        unsigned char *controller=items[i];
        if ((uintptr_t)controller<0x10000 || (from_record && !runtime_host_readable(controller,0x1c))) return 0;
        void *vt=ptr(controller,0);
        if ((uintptr_t)vt<0x10000 || (from_record && !runtime_host_readable(vt,8))) return 0;
        /* State 2 still needs the normal completion callback at 0xe80df0. */
        int state=*(int *)(controller+0x18);
        /* Same inactive states as motion_parts. Never admit an active
         * unknown sibling or change the replication ownership rules. */
        if (state==-1 || state==1 || state==3) {
            if (from_record && !motion_kind(controller,0)) stock=0;
            continue;
        }
        if (state!=0 && state!=2) return 0;
        if (!motion_kind(controller,!from_record)) return 0;
        if (state==0 || state==2) running=1;
    }
    /* A stock mover resting between two cycles at the host loss keeps its
     * instance too, like an empty list above. */
    return running || (from_record && stock);
}

static unsigned char *motion_component(unsigned char *entity,int from_record) {
    if (!motion_meta || !*motion_meta || !handoff_component || !handoff_component_list(entity,from_record)) return NULL;
    unsigned char *c=handoff_component(entity,*motion_meta,0);
    if ((uintptr_t)c<0x10000 || (from_record && !runtime_host_readable(c,0x30)) ||
        ptr(c,0x18)!=entity || (c[0x20]&0x18)) return NULL;
    if (!motion_item_meta || !*motion_item_meta || !motion_kart_meta || !*motion_kart_meta ||
        handoff_component(entity,*motion_item_meta,0) || handoff_component(entity,*motion_kart_meta,0)) return NULL;
    return c;
}

/* Race trigger replicators and their script listeners can be separate
 * entities. Keep both in the normal host/guest ownership handoff, without
 * trying to tick a script, replay an activation or generate a hit locally. */
static int motion_listener(const char *name) {
    if (!name) return 0;
    if (!strncmp(name,"Scripts.Graph.",14)) name+=14;
    static const char *const handlers[]={
        "gatewallopenbehavior","t213tinytemplefirestatuemanager","t221meteorgorgetraptrigger",
        "t231outoftimejumpalternatebehavior","t232clockworkwumpatrapactivator",
        "t233thunderstruckstatuemanager","t243electronavenuefirsttunnelmanager",
        "t504octoberspookyoverlordmanager"
    };
    char key[96];
    size_t n=0;
    for (;*name && n<sizeof key-1;++name)
        if (*name!='_') key[n++]=(char)tolower((unsigned char)*name);
    if (*name) return 0;
    key[n]=0;
    if (n>=4 && !strcmp(key+n-4,"data")) key[n-4]=0;
    for (size_t i=0;i<sizeof handlers/sizeof *handlers;++i)
        if (!strcmp(key,handlers[i])) return 1;
    return 0;
}

static int motion_script_record(unsigned char *entity) {
    if (!party_trace_image || !motion_item_meta || !*motion_item_meta ||
        !motion_kart_meta || !*motion_kart_meta || !handoff_component ||
        !handoff_component_list(entity,1) || handoff_component(entity,*motion_item_meta,0) ||
        handoff_component(entity,*motion_kart_meta,0)) return 0;
    void *list=ptr(entity,0x18);
    void **parts=ptr(list,0x20);
    const int n=*(int *)((char *)list+12);
    for (int i=0;i<n;++i) {
        unsigned char *p=parts[i];
        if ((uintptr_t)p<0x10000 || !runtime_host_readable(p,0x28) ||
            ptr(p,24)!=entity || (p[32]&0x18)) continue;
        const char *name=motion_class(p);
        if (name && (!strcmp(name,"CRaceNetworkedTriggerComponent") || motion_listener(name))) return 1;
        const char *data=motion_class(ptr(p,16));
        if (data && (!strcmp(data,"CRaceNetworkedTriggerComponentData") || motion_listener(data))) return 1;
    }
    return 0;
}

/* Records include arbitrary objects. Resolve only active entity slots
 * before calling the component getter. */
static int motion_record(void *target) {
    if (!motion_meta || !target) return 0;
    void **entities;
    uint16_t *ids;
    const int n=handoff_mask_entities(&entities,&ids);
    for (int i=0;i<n;++i) {
        if (!(ids[i]&0x8000) || entities[i]!=target) continue;
        unsigned char *component=motion_component(target,1);
        return (component && motion_controllers(component,1)) || motion_script_record(target);
    }
    return 0;
}

/* Honor script disable, removal, entity disable and intentional controller
 * pauses. Never balance the game's counted disable stack by hand. */
static int motion_active(unsigned char *entity,unsigned char *component) {
    return (entity[0x39]&1) && (component[0x20]&0x59)==0x41 &&
        !(*(uint32_t *)(component+0x20)&0x7f80) && motion_controllers(component,0);
}

/* A replicated level actor may arrive with no local movement messages.
 * Sample its live controller set, including any installed by a script. Never
 * infer motion from a trigger, animation, model name, or elapsed wall time.
 * Nothing here changes spline distance, slider state or network authority. */
static int motion_parts(void *component,struct MotionSet *set,const struct MotionSet *prior) {
    void *list=ptr(component,0x28);
    if ((uintptr_t)list<0x10000) return 0;
    int n=*(int *)((char *)list+12);
    void **items=ptr(list,0x20);
    if (n<1 || n>MAX_TRACK_POOL || (uintptr_t)items<0x10000) return 0;
    set->count=set->ending=set->delivered=0;
    set->transform=set->rejected_transform=0;
    for (int i=0;i<n;++i) {
        unsigned char *c=items[i];
        if ((uintptr_t)c<0x10000) return 0;
        int state=*(int *)(c+24);
        if (state==-1 || state==1 || state==3) continue;
        /* A completed actor only gets its ordinary completion dispatch, never
         * an invented start. It cannot establish a new observation. */
        if ((state!=0 && state!=2) || set->count>=MAX_TRACK_PARTS) return 0;
        unsigned k=controller_kind(c);
        static const unsigned bytes[MOVE_LIMIT]={0,272,192,120,80,96};
        if (!k || k>=MOVE_LIMIT) return 0;
        const struct MotionPart *prev=NULL;
        struct TrackLayout *layout=NULL;
        if (prior) {
            if (set->count>=prior->count) return 0;
            prev=&prior->parts[set->count];
            if (prev->controller!=(uintptr_t)c || prev->kind!=k) return 0;
        } else {
            unsigned char *owner=ptr(component,24);
            if ((uintptr_t)owner<0x10000) return 0;
            unsigned slot=*(uint32_t *)(owner+0x88)&(MOTION_SLOTS-1);
            layout=&track_layouts[slot][set->count];
            const unsigned changes=__atomic_load_n(&runtime_memory_changes,__ATOMIC_ACQUIRE);
            if (layout->component!=(uintptr_t)component || layout->controller!=(uintptr_t)c ||
                layout->kind!=k || layout->changes!=changes) {
                if (!runtime_host_readable(c,bytes[k])) return 0;
                *layout=(struct TrackLayout){(uintptr_t)component,(uintptr_t)c,0,changes,k};
            }
        }
        unsigned char *source=NULL;
        float phase;
        if (state==2) {
            set->ending|=1u<<set->count;
            phase=prev ? prev->phase : 0.f;
            source=prev ? (unsigned char *)prev->source : NULL;
        } else if (k==MOVE_PATH) {
            source=ptr(c,48);
            int end=*(int *)(c+92);
            if ((uintptr_t)source<0x10000 || (uintptr_t)ptr(c,56)<0x10000 ||
                c[128] || c[208] || c[224] || c[240] || c[241] || c[242] || c[243] || c[244] ||
                end<0 || end>2) return 0;
            phase=*(float *)(c+176);
        } else if (k==MOVE_SPIN) {
            source=ptr(c,120);
            if ((uintptr_t)source<0x10000 || (prev && prev->source!=(uintptr_t)source)) return 0;
            if (layout && layout->slider!=(uintptr_t)source) {
                if (!runtime_host_readable(source,136)) return 0;
                layout->slider=(uintptr_t)source;
            }
            int mode=*(int *)(source+56);
            float duration=*(float *)(source+40);
            if ((source[60]&15)!=1 || mode<0 || mode>2 || mode!=*(int *)(c+92) ||
                !isfinite(duration) || duration<=0.f || !isfinite(*(float *)(c+100)) ||
                *(float *)(c+100)<=0.f) return 0;
            phase=*(float *)(source+72);
            /* A full local turn with its own networked slider can lose
             * pose delivery even when its time keeps advancing. Never
             * write the transform, the collision rig, or the clock. */
            if (!set->count && mode==1 && c[88]==1 && c[89]==1 &&
                fabsf(*(float *)(c+84))==360.f) {
                void *owner=ptr(component,24);
                unsigned char *xf=(uintptr_t)owner>=0x10000 && !ptr(owner,16) ? ptr(owner,48) : NULL;
                if ((uintptr_t)xf>=0x10000) {
                    if ((prev && prior->rejected_transform==(uintptr_t)xf) ||
                        (!(prev && prior->transform==(uintptr_t)xf) && !runtime_host_readable(xf,32))) {
                        set->rejected_transform=(uintptr_t)xf;
                    } else {
                        memcpy(set->rotation,xf+16,sizeof set->rotation);
                        float norm=0.f;
                        for (int j=0;j<4;++j) norm+=set->rotation[j]*set->rotation[j];
                        if (norm>.98f && norm<1.02f) set->transform=(uintptr_t)xf;
                        else set->rejected_transform=(uintptr_t)xf;
                    }
                }
            }
        } else if (k==MOVE_BOB) {
            float duration=*(float *)(c+68), frequency=*(float *)(c+112);
            phase=*(float *)(c+96);
            if (!isfinite(frequency) || frequency<=0.f || !isfinite(*(float *)(c+108)) ||
                !isfinite(duration) || !(duration==-1.f || duration>phase) || phase<0.f) return 0;
        } else if (k==MOVE_OFFSET) {
            float duration=*(float *)(c+64);
            phase=*(float *)(c+76);
            if (!isfinite(duration) || duration<=0.f || phase<0.f || phase>=duration) return 0;
        } else {
            source=ptr(c,72);
            if ((uintptr_t)source<0x10000 || !isfinite(*(float *)(c+56)) || *(float *)(c+56)<=0.f) return 0;
            /* Velocity can stay constant for an entire leg. Observe the
             * actual parent-space XYZ position, including vertical travel. */
            unsigned char *owner=ptr(component,24);
            if ((uintptr_t)owner<0x10000) return 0;
            memcpy(set->position,owner+32,sizeof set->position);
            for (int j=0;j<3;++j) if (!isfinite(set->position[j])) return 0;
            phase=0.f;
        }
        if (!isfinite(phase) || (prev && prev->source!=(uintptr_t)source)) return 0;
        set->parts[set->count++]=(struct MotionPart){(uintptr_t)c,(uintptr_t)source,k,phase};
    }
    if (set->count!=1) set->transform=0;
    return set->count && (!prior || prior->count==set->count);
}

static int motion_same_set(const struct MotionSet *a,const struct MotionSet *b) {
    if (!a->count || a->count!=b->count) return 0;
    for (unsigned i=0;i<a->count;++i)
        if (a->parts[i].controller!=b->parts[i].controller || a->parts[i].source!=b->parts[i].source ||
            a->parts[i].kind!=b->parts[i].kind) return 0;
    return 1;
}

/* Native completion changes 2 to 3 before notifying the script. The script
 * can also remove or reorder controllers. Retain only a verified subset of
 * the old set, and move phase and completion bits with their controller.
 * A different controller or source has to arm independently. */
static int motion_retain(struct MotionSet *prior,struct MotionSet *sample) {
    if (!sample->count || prior->count<sample->count) return 0;
    if (!sample->ending && !prior->ending && motion_same_set(prior,sample)) return 1;
    struct MotionSet kept={.count=sample->count};
    memcpy(kept.position,prior->position,sizeof kept.position);
    unsigned used=0;
    for (unsigned j=0;j<sample->count;++j) {
        unsigned i=0;
        for (;i<prior->count;++i)
            if (!(used&(1u<<i)) && prior->parts[i].controller==sample->parts[j].controller &&
                prior->parts[i].kind==sample->parts[j].kind) break;
        if (i==prior->count) return 0;
        used|=1u<<i;
        if (sample->ending&(1u<<j))
            sample->parts[j].source=prior->parts[i].source;
        else if (prior->parts[i].source!=sample->parts[j].source) return 0;
        kept.parts[j]=prior->parts[i];
        if (prior->ending&(1u<<i)) kept.ending|=1u<<j;
        if (prior->delivered&(1u<<i)) kept.delivered|=1u<<j;
    }
    *prior=kept;
    return 1;
}

/* Fast path for an unchanged controller list. A shape change warrants one
 * fresh validation, rather than losing healthy siblings until a rescan. */
static int motion_resample(unsigned char *component,struct MotionSet *prior,struct MotionSet *sample) {
    if (motion_parts(component,sample,prior)) return 1;
    return motion_parts(component,sample,NULL) && motion_retain(prior,sample);
}

static int motion_moved(const struct MotionSet *a,const struct MotionSet *b) {
    if (a->count==1 && b->count==1 && !b->ending && a->transform && b->transform) {
        /* A changed parent orientation is authoritative even if no
         * dispatcher was observed. The caller still checks dispatch age
         * and claims at most one fallback in this simulation frame. */
        return a->transform!=b->transform || memcmp(a->rotation,b->rotation,sizeof a->rotation)!=0;
    }
    for (unsigned i=0;i<a->count;++i) {
        if (b->ending&(1u<<i)) continue;
        if (a->parts[i].phase!=b->parts[i].phase) return 1;
        if (b->parts[i].kind==MOVE_TARGET)
            for (int j=0;j<3;++j) if (a->position[j]!=b->position[j]) return 1;
    }
    return 0;
}

static int motion_enabled(unsigned char *entity,unsigned char *component) {
    /* 0x10000 requests a culling policy. The result is the actual enabled
     * bit 0x100 checked by motion_active. Active tunnel rigs carry both. */
    return !(entity[0x38]&0x7a) && motion_active(entity,component);
}

static void motion_retire(int at) {
    struct MotionSlot *slot=&motion_watch.slots[at];
    track_mark(slot->id,NULL);
    memset(track_layouts[slot->slot],0,sizeof track_layouts[0]);
    motion_watch.count-=slot->watching;
    motion_sets[slot->slot].count=0;
    motion_watch.index[slot->slot]=0;
    if (at!=--motion_watch.candidates) {
        *slot=motion_watch.slots[motion_watch.candidates];
        motion_watch.index[slot->slot]=(uint16_t)(at+1);
    }
}

static struct MotionSlot *motion_candidate(int i,unsigned char *entity,uint16_t key) {
    unsigned char *component=motion_component(entity,0), *driver=NULL;
    if (!component || racer_of_entity(entity,&driver)) return NULL;
    struct MotionSlot *slot=&motion_watch.slots[motion_watch.candidates++];
    motion_watch.index[i]=(uint16_t)motion_watch.candidates;
    *slot=(struct MotionSlot){(uintptr_t)entity,(uintptr_t)component,
                              *(uint32_t *)(entity+0x88),(uint16_t)i,key,0};
    return slot;
}

/* New entities can arrive just after host loss, including after an empty
 * entity table. Only resolve types for newly occupied or replaced slots.
 * A slower rediscovery pass covers new components on surviving entities. */
static void motion_spawns(void **entities,uint16_t *ids,int n) {
    if (n==motion_watch.size && (!n ||
        (!memcmp(motion_watch.keys,ids,n*sizeof *ids) &&
         !memcmp(motion_watch.entities,entities,n*sizeof *entities)))) return;
    for (int i=0;i<n || i<motion_watch.size;++i) {
        void *p=i<n ? entities[i] : NULL;
        uint16_t key=i<n ? ids[i] : 0;
        if (i<motion_watch.size && p==motion_watch.entities[i] && key==motion_watch.keys[i]) continue;
        if (motion_watch.index[i]) motion_retire(motion_watch.index[i]-1);
        motion_watch.entities[i]=p;
        motion_watch.keys[i]=key;
        if (p && (key&0x8000)) motion_candidate(i,p,key);
    }
    motion_watch.size=n;
}

static int motion_eligible(struct MotionSlot *slot,struct MotionStamp *s,uint32_t frame,
                           struct MotionSet *sample,int *armed,int *unseen) {
    unsigned char *entity=(void *)slot->entity,*component=(void *)slot->component;
    struct MotionSet *prior=&motion_sets[slot->slot];
    int known=motion_known(s,slot->id,component,motion_watch.generation);
    int native=known && __atomic_load_n(&s->native_seen,__ATOMIC_ACQUIRE);
    if (!known) prior->count=0;
    /* At discovery, allow an incomplete transform to register again. */
    if (armed) prior->rejected_transform=0;
    if (!native && ((slot->id&(MOTION_SLOTS-1))!=slot->slot ||
        ((uintptr_t)ptr(entity,0x40)<0x10000 && !(entity[0x8c]&0x40)))) {
        if (unseen) ++*unseen;
        return 0;
    }
    /* A scan during a scripted pause must preserve the same baseline as
     * a pause wholly between scans. Never advance the paused interval. */
    if (!motion_enabled(entity,component)) return 0;
    /* Discovery must still check live state and identity, but an unchanged
     * controller set has the same validated layout as the last game tick. */
    if (!(known && prior->count && motion_parts(component,sample,prior)) &&
        !motion_parts(component,sample,NULL)) return 0;
    int same=known && motion_retain(prior,sample);
    if (sample->ending && !native && (!same || !(__atomic_load_n(&s->update,__ATOMIC_ACQUIRE)&motion_local)))
        return 0;
    if (!native && !same) {
        motion_begin(s,slot->id,component,motion_watch.generation,frame,0);
        if (armed) ++*armed;
    }
    if (!same) *prior=*sample;
    track_mark(slot->id,component);
    slot->watching=1;
    ++motion_watch.count;
    return 1;
}

static void scan_track_motion(uint32_t frame) {
    void **entities;
    uint16_t *ids;
    const int n=handoff_mask_entities(&entities,&ids);
    const int previous=motion_watch.count;
    int live=0,components=0,unseen=0,armed=0,detail=0,pose=0,disabled=0;
    unsigned kinds[MOVE_LIMIT]={0},scan=motion_watch.scans++;
    motion_watch.count=motion_watch.candidates=0;
    /* Drop incomplete registrations at each discovery pass. A different
     * getter is considered immediately, even on a reused entity slot. */
    unsigned keep=0;
    for (unsigned i=0;scan && i<motion_watch.rejection_count;++i)
        if (motion_watch.rejected[i].resolved)
            motion_watch.rejected[keep++]=motion_watch.rejected[i];
    motion_watch.rejection_count=keep;
    memset(motion_watch.index,0,sizeof motion_watch.index);
    runtime_host_readable_cache(1);
    for (int i=0;i<n;++i) {
        unsigned char *entity=entities[i];
        if (i>=motion_watch.size || ids[i]!=motion_watch.keys[i] || entity!=motion_watch.entities[i]) {
            motion_sets[i].count=0;
            memset(track_layouts[i],0,sizeof track_layouts[i]);
        }
        motion_watch.keys[i]=ids[i];
        motion_watch.entities[i]=entity;
        if (!(ids[i]&0x8000) || !entity) continue;
        ++live;
        struct MotionSlot *slot=motion_candidate(i,entity,ids[i]);
        if (!slot) continue;
        ++components;
        struct MotionStamp *s=motion_history(slot->id);
        struct MotionSet sample={0};
        if (!motion_eligible(slot,s,frame,&sample,&armed,&unseen)) {
            const unsigned char *part=(void *)slot->component;
            if ((entity[0x38]&0x7a) || !(entity[0x39]&1) ||
                (part[0x20]&0x59)!=0x41 || (*(uint32_t *)(part+0x20)&0x7f80)) ++disabled;
            continue;
        }
        if (sample.transform) ++pose;
        for (unsigned j=0;j<sample.count;++j) ++kinds[sample.parts[j].kind];
        if (!motion_watch.preloss && scan<6 && detail++<12)
            fprintf(stderr,"Matchmaking track motion: scan=%u slot=%d controllers=%u first=%u phase=%.4f native=%d local=%d\n",
                    scan,i,sample.count,sample.parts[0].kind,sample.parts[0].phase,
                    !!__atomic_load_n(&s->native_seen,__ATOMIC_ACQUIRE),
                    !!(__atomic_load_n(&s->update,__ATOMIC_ACQUIRE)&motion_local));
    }
    runtime_host_readable_cache(0);
    motion_watch.size=n;
    int inactive=components-unseen-motion_watch.count;
    if ((scan<4 || previous!=motion_watch.count || armed) && motion_watch.summaries<12) {
        ++motion_watch.summaries;
        fprintf(stderr,"%s: scan=%u live=%d candidates=%d inactive_or_unsupported=%d unseen=%d path=%u rotation=%u bob=%u offset=%u target=%u armed=%d watching=%d rejected_types=%u disabled=%d pose=%d\n",
                motion_watch.preloss ? "Track cycles" : "Matchmaking track motion",
                scan,live,components,inactive,unseen,kinds[MOVE_PATH],kinds[MOVE_SPIN],
                kinds[MOVE_BOB],kinds[MOVE_OFFSET],kinds[MOVE_TARGET],armed,motion_watch.count,
                motion_watch.rejection_count,disabled,pose);
    }
}

static void begin_track_motion(uint64_t room,void *race,int preloss) {
    unsigned char *clock=motion_clock ? *motion_clock : NULL;
    const uint64_t generation=__atomic_load_n(&session_generation,__ATOMIC_ACQUIRE);
    if (room!=motion_watch.room || race!=motion_watch.race || generation!=motion_watch.generation) {
        for (int i=0;i<motion_watch.candidates;++i) track_mark(motion_watch.slots[i].id,NULL);
        memset(motion_sets,0,sizeof motion_sets);
        memset(track_layouts,0,sizeof track_layouts);
    }
    motion_watch.room=0;
    motion_watch.count=0;
    if (!clock || !motion_update_original || !room || !race) return;
    const uint32_t frame=*(uint32_t *)(clock+0x10);
    motion_watch.reported=0;
    motion_watch.preloss=preloss;
    motion_watch.room=room;
    motion_watch.race=race;
    motion_watch.generation=generation;
    motion_watch.polled=frame-1;
    motion_watch.scans=motion_watch.summaries=0;
    motion_watch.until_scan=preloss ? 1.f : .1f;
    scan_track_motion(frame);
    if (!preloss) fprintf(stderr,"Matchmaking track motion: watching %d active movers at host loss\n",motion_watch.count);
}

static void watch_track_motion(uint64_t room,void *race) {
    /* Keep the already trained time and the same per-entity history. */
    begin_track_motion(room,race,0);
}

static void track_stop(void) {
    if (!track_session.running) return;
    __atomic_store_n(&track_instant,0,__ATOMIC_RELEASE);
    __atomic_store_n(&track_path_us,0,__ATOMIC_RELEASE);
    track_session.running=0;
    if (motion_watch.preloss) motion_watch.room=0;
}

/* The race object and loaded world scope the clock. Changing the peer
 * transport, including a second promotion, never changes its epoch. */
static uint64_t track_frame(uint64_t room,uint64_t now) {
    unsigned char *clock=motion_clock ? *motion_clock : NULL;
    void *net=network_manager ? *network_manager : NULL;
    void *race=net ? ptr(net,0x78) : NULL;
    const int private_room=!room;
    if (!clock || !motion_update_original || !race || handoff_given_up ||
        __atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE) ||
        !runtime_replay_race_active() ||
        (private_room ? (!runtime_online_mode_race_running() || !runtime_online_mode_in_private()) :
         room!=__atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE))) {
        track_stop();
        return room;
    }
    if (private_room) room=PRIVATE_TRACK_ROOM;
    const uint32_t world=rr_world_id(),frame=*(uint32_t *)(clock+0x10);
    const uint64_t generation=__atomic_load_n(&session_generation,__ATOMIC_ACQUIRE);
    const float dt=*(float *)(clock+0x24);
    if (!track_session.running || track_session.world!=world || track_session.room!=room ||
        track_session.race!=race || track_session.generation!=generation) {
        track_stop();
        track_session.time=(struct TrackTime){0};
        track_since=now;
        track_epoch=0;
        track_session.room=room;
        track_session.generation=generation;
        track_session.world=world;
        track_session.race=race;
        track_session.running=1;
        track_session.frame=frame-1;
    }
    if (clock[0x28] || !(dt>0.f && dt<=.25f)) {
        __atomic_store_n(&track_instant,0,__ATOMIC_RELEASE);
        return room;
    }
    if (track_session.frame==frame) return room;
    track_session.frame=frame;
    const int first=!track_session.time.offset;
    const double ms=track_advance(&track_session.time,now,runtime_track_offset(private_room,now),dt);
    if (ms>0 && !track_epoch) {
        const int64_t origin=runtime_track_epoch(private_room,track_since);
        if (origin>0 && ms>=origin && ms-origin<86400000.) {
            track_epoch=(uint64_t)origin;
            fprintf(stderr,"Track cycles: received shared loop origin\n");
        }
    }
    const double elapsed=ms-track_epoch;
    __atomic_store_n(&track_path_us,track_epoch && elapsed>0 ? (uint64_t)(elapsed*1000.) : 0,__ATOMIC_RELEASE);
    if (ms>0 && first) {
        if (motion_watch.room!=room || motion_watch.race!=race || motion_watch.generation!=generation)
            begin_track_motion(room,race,1);
        fprintf(stderr,"Track cycles: shared time active, role=%s, world=%u\n",
                private_room ? "private" : "public",world);
    }
    __atomic_store_n(&track_instant,(uint64_t)(ms*1000.),__ATOMIC_RELEASE);
    return room;
}

static void poll_track_motion(uint64_t room) {
    if (!motion_watch.room) return;
    void *net=network_manager ? *network_manager : NULL;
    unsigned char *clock=motion_clock ? *motion_clock : NULL;
    if (!room || room!=motion_watch.room || !clock || !net || ptr(net,0x78)!=motion_watch.race ||
        motion_watch.generation!=__atomic_load_n(&session_generation,__ATOMIC_ACQUIRE) ||
        (room!=PRIVATE_TRACK_ROOM && room!=__atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE)) ||
        __atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE) || handoff_given_up ||
        !(runtime_replay_race_active() || runtime_online_mode_race_running())) {
        motion_watch.room=0;
        motion_watch.count=0;
        return;
    }
    const uint32_t frame=*(uint32_t *)(clock+0x10);
    const float dt=*(float *)(clock+0x24);
    if (frame==motion_watch.polled || clock[0x28] || !(dt>0 && dt<=0.25f)) return;
    motion_watch.polled=frame;
    /* Revisit the live world even after an empty snapshot. The replication
     * table can be transiently empty and script controllers can reappear. */
    motion_watch.until_scan-=dt;
    if (motion_watch.until_scan<=0.f) {
        scan_track_motion(frame);
        motion_watch.until_scan=motion_watch.preloss ? 2.f : (motion_watch.scans<8 ? .25f : .5f);
    }
    void **entities;
    uint16_t *ids;
    int n=handoff_mask_entities(&entities,&ids);
    motion_spawns(entities,ids,n);
    for (int i=0;i<motion_watch.candidates;) {
        struct MotionSlot *slot=&motion_watch.slots[i];
        int index=slot->slot;
        struct MotionStamp *s=motion_history(slot->id);
        /* Always reacquire. Even a completion callback can remove another mover. */
        if (index>=n || ids[index]!=slot->key || (uintptr_t)entities[index]!=slot->entity) goto retired;
        unsigned char *entity=entities[index];
        if (*(uint32_t *)(entity+0x88)!=slot->id) goto retired;
        /* Ordinary dispatch has already moved this live slot. Before a
         * handoff avoid reclassifying it on every game tick. */
        if (motion_watch.preloss && slot->watching &&
            motion_known(s,slot->id,(void *)slot->component,motion_watch.generation) &&
            frame-(uint32_t)__atomic_load_n(&s->update,__ATOMIC_ACQUIRE)<=1 &&
            !(__atomic_load_n(&s->update,__ATOMIC_ACQUIRE)&motion_local)) { ++i; continue; }
        unsigned char *component=motion_component(entity,0);
        if ((uintptr_t)component!=slot->component) goto retired;
        struct MotionSet *baseline=&motion_sets[index];
        if (!slot->watching) {
            struct MotionSet sample={0};
            if (!motion_eligible(slot,s,frame,&sample,NULL,NULL)) { ++i; continue; }
        }
        if (!motion_known(s,slot->id,component,motion_watch.generation)) goto retired;
        uint64_t last=__atomic_load_n(&s->update,__ATOMIC_ACQUIRE);
        uint32_t age=frame-(uint32_t)last;
        if (!motion_enabled(entity,component)) { ++i; continue; }
        struct MotionSet current={0};
        if (!motion_resample(component,baseline,&current)) goto dormant;
        if (current.ending && !(last&motion_local) &&
            !__atomic_load_n(&s->native_seen,__ATOMIC_ACQUIRE)) goto dormant;
        current.delivered=baseline->delivered & current.ending;
        const uint64_t instant=__atomic_load_n(&track_instant,__ATOMIC_ACQUIRE);
        const int missed=age && ((last&motion_local) || age>1);
        /* For a verified ambient rotor, replicated angle/slider traffic
         * alone cannot stand in for a missing native body/child tick.
         * External motion still wins for scripts and stateful paths. */
        const int rotor_due=missed && instant && current.count==1 && !current.ending &&
            current.parts[0].kind==MOVE_SPIN && track_prepare(entity,component,clock,instant,0);
        if (current.delivered || (!rotor_due && motion_moved(baseline,&current))) {
            *baseline=current;
            ++i;
            continue;
        }
        if (!missed) { ++i; continue; }
        if (motion_watch.preloss && !rotor_due && !track_prepare(entity,component,clock,instant,0)) { ++i; continue; }
        if (!__atomic_compare_exchange_n(&s->update,&last,motion_local|frame,0,
                                         __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) { ++i; continue; }
        if (!motion_watch.reported) {
            motion_watch.reported=1;
            fprintf(stderr,"Matchmaking track motion: local updates started after missed dispatch (first slot %d)\n",index);
        }
        track_dispatch(NULL,entity,component,clock,instant);
        n=handoff_mask_entities(&entities,&ids);
        {
            struct MotionSet after={0};
            if (index>=n || ids[index]!=slot->key || (uintptr_t)entities[index]!=slot->entity ||
                *(uint32_t *)(entity+0x88)!=slot->id || motion_component(entity,0)!=component) goto retired;
            current.delivered=current.ending;
            if (!motion_resample(component,&current,&after)) goto dormant;
            after.delivered=current.delivered & after.ending;
            *baseline=after;
        }
        ++i;
        continue;
dormant:
        /* Revalidate a scripted replacement next step. Keep its parent in
         * the polling list even if its controller list is between cycles. */
        slot->watching=0;
        --motion_watch.count;
        baseline->count=0;
        ++i;
        continue;
retired:
        motion_retire(i);
    }
}

static _Thread_local int sync_read_cache;
static uint64_t ABI handoff_take_ownership(void *objects, void *entity) {
    const int role=handoff_bind_role;
    if (!role || !entity) return take_ownership_original(objects,entity);
    unsigned char *player=NULL;
    unsigned char *racer=racer_of_entity(entity,&player);
    /* Share validated regions for this one ownership decision. Do not
     * carry them across native ownership callbacks or entity lifetimes. */
    unsigned char *mask=NULL;
    int track=0;
    if (!racer) {
        if (!sync_read_cache) runtime_host_readable_cache(1);
        mask=handoff_replica_mask(entity);
        if (!mask) track=motion_record(entity);
        if (!sync_read_cache) runtime_host_readable_cache(0);
    }
    if (mask && mask_driver(mask)) return 0;
    if (track) {
        /* The drop has cleared the old owner. A return of 1 queues native
         * removal. Keep the scene instance on both roles. Only the successor
         * runs the normal authority callback for transferable actors. */
        if (role==1) take_ownership_original(objects,entity);
        return 0;
    }
    int keep=0;
    uint64_t pid=0;
    if (racer) {
        unsigned slot=UINT32_MAX;
        if (player) { memcpy(&pid,player+0xa8,sizeof pid); memcpy(&slot,player+0x20,sizeof slot); }
        const int ai=!ptr(racer,0x10);
        const int live_remote=player && slot>7 && pid && pid!=race_handoff_departed_pid;
        keep=live_remote || (role==2 && (ai || (player && slot>7)));
        fprintf(stderr,"Matchmaking handoff bind (%s): %s pid=%" PRIu64 " %s\n",role==1 ? "host" : "guest",
                ai ? "AI kart" : !player ? "unresolved kart" : slot<=7 ? "local kart" :
                pid==race_handoff_departed_pid ? "departed host's kart" : "racing player's kart",
                pid,keep ? "left to its owner" : "taken");
    }
    if (keep) { ++handoff_kept; return 0; }   /* 0 = handled: the native drop neither takes nor deletes it */
    ++handoff_taken;
    return take_ownership_original(objects,entity);
}

/* A new peer gets a full sync of every record (0x432710 queues each with 0x432c40), owned or not.
 * That exchange is also what gives the records left without owner above an owner again (test 25/11
 * 20:03: holding all of them back left every kart frozen). One of them must not go: the guest's
 * stale copy of the new host's own kart, which the new host applied to its kart (test 19:53: thrown
 * back 10240 units, onto the spot where the guest still saw it). On a guest that copy is held back
 * and given straight to the peer being added, the new host, whose updates then move it. */
static void (ABI *add_peer_original)(void *, void *);
static void (ABI *queue_record_original)(void *, void *, int);
static _Thread_local void *sync_manager, *sync_peer;
static _Thread_local void *sync_held_records[8];
/* guest_sync 3: the other karts not driven here, held back and then given to the new host too (26/11, 5 players:
 * before the handoff a guest gets every other kart through the host, 8 of its 15 records the host's; after it,
 * only the new host's kart had an owner again, and each other guest's kart stayed still on every guest's screen
 * for good: the new host relays them, so it is their owner). */
static _Thread_local void *sync_other_records[16];
static _Thread_local int sync_other_count;
static _Thread_local uint64_t sync_host_pid;
static _Thread_local int sync_sent, sync_held, sync_held_other;

/* Test 26/11 with players (S_97, TachoGHC, new host Ryu7w7): each guest also sent the new host its stale copy
 * of the OTHER guest's kart; the new host kept the first copy it got and gave that kart to its sender, so ~2.5 s
 * after the handoff each guest lost its own kart (owned 1->0) and it was thrown onto the other guest's old copy.
 * So a guest sends the new host only the karts it drives: every other kart without an owner here (another
 * racing player's, the departed host's, the AI's) is held back too, and comes back with its owner in the new
 * host's own full sync (the host side is never filtered: that sync is what gives owners back, handoff3). */
static _Thread_local int sync_guest_level, sync_host_level;   /* HO.guest_sync / host_sync for the sync in progress */

/* On Turbo Track (room 21), guests sent their local karts but both replicas on
 * the promoted host stayed ownerless. The native receiver needs an authority
 * before it can apply their deltas. Match each admitted session peer by account,
 * never by join order, position in the standings, or network address.
 *
 * Native add (a44780) wraps the connection peer at address+0x10; disconnect
 * (a54180) looks up that same peer in the live connection table by its +0x20
 * account, matching CPlayer+0xa8. Snapshot only for this native add callback.
 * No peer handles survive into the next connection or the next race. */
struct HandoffGrid {
    void *address, *session[8], *destination[8], *record;
    void *mask_peer, *mask_record;
    int mask_sender, mask_bound;
    uint64_t pid[8], joining;
    int count, destinations, sender;
};
static _Thread_local struct HandoffGrid *sync_grid;

static int handoff_grid_begin(struct HandoffGrid *g, void *address) {
    const uint64_t room=__atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE);
    if (!room || room!=__atomic_load_n(&matchmaking_room,__ATOMIC_ACQUIRE) ||
        __atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE) ||
        (!__atomic_load_n(&had_public_race,__ATOMIC_ACQUIRE) && !runtime_replay_race_active()) ||
        !address || !runtime_host_readable(address,0x18)) return 0;
    void *network=network_manager ? *network_manager : NULL;
    void *race=network ? ptr(network,0x78) : NULL;
    void *repl=race ? ptr(race,0x20) : NULL;
    unsigned char *c=repl ? ptr(repl,0x10) : NULL;
    if (!c || !runtime_host_readable(c,0x11c)) return 0;
    unsigned role,count,capacity;
    memcpy(&role,c+0x118,4);
    memcpy(&count,c+0x30,4);
    memcpy(&capacity,c+0x34,4);
    void **buckets=ptr(c,0x40);
    if (role!=1 || !count || count>8 || !capacity || capacity>4096 || !buckets ||
        !runtime_host_readable(buckets,capacity*sizeof *buckets)) return 0;
    void *incoming=ptr(address,0x10);
    for (unsigned i=0;i<capacity;++i) {
        for (void *node=buckets[i];node;node=ptr(node,0x10)) {
            if ((unsigned)g->count>=count || !runtime_host_readable(node,0x18)) return 0;
            unsigned char *session=ptr(node,0);
            if (!session || !runtime_host_readable(session,0x28)) return 0;
            uint64_t pid;
            memcpy(&pid,session+0x20,8);
            for (int j=0;j<g->count;++j)
                if (session==g->session[j] || (pid && pid==g->pid[j])) return 0;
            g->session[g->count]=session;
            g->pid[g->count++]=pid;
            if (incoming==session) g->joining=pid;
        }
    }
    if ((unsigned)g->count!=count || !g->joining || g->joining==race_handoff_departed_pid ||
        g->joining==__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE)) return 0;
    void *list=race_racers && *race_racers ? ptr(*race_racers,0x10) : NULL;
    void **rows=list ? ptr(list,0x20) : NULL;
    const int n=list ? *(int *)((char *)list+12) : 0;
    int matches=0;
    for (int i=0;rows && i<n && n<=8;++i) {
        unsigned char *racer=rows[i];
        unsigned char *player=racer && ptr(racer,0x10) ? resolve_private_target((void **)(racer+0x10)) : NULL;
        if (!player) continue;
        uint64_t pid;
        memcpy(&pid,player+0xa8,8);
        if (pid==g->joining) ++matches;
    }
    g->address=address;
    return matches==1;
}

/* Register a native transmitter for each direction of the relay. The add loop
 * already sends earlier guests to the newcomer. Earlier peers also need the
 * newcomer's replica, which was withheld when it still had no owner. Queue it
 * once, under the native add lock, regardless of the order of the records. */
static void handoff_grid_mask(struct HandoffGrid *g) {
    if (!g->record || !g->mask_record || g->mask_bound ||
        ptr(g->record,0x48)!=g->mask_peer || ptr(g->mask_record,0x48)) return;
    memcpy((char *)g->mask_record+0x48,&g->mask_peer,sizeof g->mask_peer);
    g->mask_bound=1;
    for (int i=0;i<g->destinations;++i)
        queue_record_original(g->destination[i],g->mask_record,g->mask_sender);
    fprintf(stderr,"Matchmaking handoff mask: rebound to driver pid=%" PRIu64 "\n",g->joining);
}
static void handoff_grid_kart(struct HandoffGrid *g, void *peer, void *record, int sender,
                              unsigned char *entity, unsigned char *player, void *owner) {
    if (!peer || ptr(peer,0x10)!=g->address || !entity || (entity[0x3b]&1)) return;
    uint64_t pid;
    memcpy(&pid,player+0xa8,8);
    if (!pid || pid==race_handoff_departed_pid) return;
    if (pid==g->joining) {
        if (owner || g->record) return;
        memcpy((unsigned char *)record+0x48,&peer,sizeof peer);
        g->record=record;
        g->sender=sender;
        for (int i=0;i<g->destinations;++i)
            queue_record_original(g->destination[i],record,sender);
        handoff_grid_mask(g);
        return;
    }
    if (!owner || owner==sync_manager || owner==peer || !runtime_host_readable(owner,0x18)) return;
    void *address=ptr(owner,0x10);
    if (!address || !runtime_host_readable(address,0x18)) return;
    for (int i=0;i<g->count;++i) {
        if (g->pid[i]!=pid || g->session[i]!=ptr(address,0x10)) continue;
        for (int j=0;j<g->destinations;++j) if (g->destination[j]==owner) return;
        if (g->destinations>=8) return;
        g->destination[g->destinations++]=owner;
        if (g->record) queue_record_original(owner,g->record,g->sender);
        if (g->mask_bound) queue_record_original(owner,g->mask_record,g->mask_sender);
        return;
    }
}
/* HO diag: each kart record of a handoff sync, what became of it. */
static void diag_sync_record(void *peer, void *record, const char *what) {
    if (!diag_phase || !record || !runtime_host_readable(record,0x50)) return;
    void *object=ptr(record,0x10);
    void *entity=object && runtime_host_readable(object,0x20) ? resolve_private_target((void **)((char *)object+0x18)) : NULL;
    unsigned char *player=NULL;
    unsigned char *racer=entity ? racer_of_entity(entity,&player) : NULL;
    if (!racer) return;
    uint64_t pid=0;
    if (player) memcpy(&pid,player+0xa8,sizeof pid);
    char owner[160];
    diag_owner_text(ptr(record,0x48),owner,sizeof owner);
    fprintf(stderr,"HO diag   sync to peer %p: kart pid=%" PRIu64 " %s (record %p, owner %s, owned here %d) %s\n",peer,pid,
            player ? diag_name_of(pid) : "(AI)",record,owner,entity ? (((unsigned char *)entity)[0x3b]&1) : -1,what);
}
static void handoff_queue_record_inner(void *peer, void *record, int sender) {
    if (motion_meta && sync_manager && sync_guest_level && peer && record) {
        void *object=ptr(record,0x10);
        void *target=object ? resolve_private_target((void **)((char *)object+0x18)) : NULL;
        unsigned char *driver=NULL;
        if (target && !racer_of_entity(target,&driver) && motion_record(target)) {
            /* Full sync gives the sender authority. A surviving guest must
             * never send its old obstacle phase upstream during rebind.
             * Keep normal corrections from the successor where supported. */
            if (!ptr(record,0x48)) memcpy((char *)record+0x48,&peer,sizeof peer);
            ++sync_held_other;
            return;
        }
    }
    if (sync_manager && sync_host_level && record) {   /* the new host's sync to a guest */
        void *owner=ptr(record,0x48);
        void *object=ptr(record,0x10);
        void *entity=object ? resolve_private_target((void **)((char *)object+0x18)) : NULL;
        unsigned char *player=NULL;
        unsigned char *racer=entity ? racer_of_entity(entity,&player) : NULL;
        unsigned char *mask=racer ? NULL : handoff_replica_mask(entity);
        if (mask) {
            const uint64_t pid=mask_driver(mask);
            /* Ownerless replicas cannot originate a new mask. Link one
             * live mask to its verified driver after the kart pass, even
             * when its record comes before the kart in the native list. */
            if (!owner && sync_grid && pid==sync_grid->joining && peer &&
                ptr(peer,0x10)==sync_grid->address && !sync_grid->mask_record &&
                *(unsigned *)(mask+0xa8)<3) {
                sync_grid->mask_record=record;
                sync_grid->mask_peer=peer;
                sync_grid->mask_sender=sender;
                handoff_grid_mask(sync_grid);
            }
            if (pid && (!owner || owner==peer || owner==sync_manager ||
                (sync_grid && sync_grid->joining==pid))) {
                ++sync_held_other;
                return;
            }
        }
        unsigned slot=UINT32_MAX;
        if (player) memcpy(&slot,player+0x20,sizeof slot);
        if (sync_grid && racer && player && slot>7)
            handoff_grid_kart(sync_grid,peer,record,sender,entity,player,owner);
        /* Receiving a full-sync record makes its sender the owner. Do not send a guest its own kart,
         * or a kart for which the promoted host has not received an authoritative owner yet. */
        if (racer && player && slot>7 && (!owner || owner==peer)) {
            ++sync_held_other;
            return;
        }
    }
    if (sync_manager && sync_host_pid && sync_guest_level && record && !ptr(record,0x48)) {
        void *object=ptr(record,0x10);
        void *entity=object ? resolve_private_target((void **)((char *)object+0x18)) : NULL;
        unsigned char *player=NULL;
        uint64_t pid=0;
        unsigned char *racer=entity ? racer_of_entity(entity,&player) : NULL;
        if (racer && player) memcpy(&pid,player+0xa8,sizeof pid);
        if (pid==sync_host_pid && sync_held<(int)(sizeof sync_held_records/sizeof *sync_held_records)) {
            sync_held_records[sync_held++]=record;
            sync_peer=peer;
            return;
        }
        unsigned slot=UINT32_MAX;
        if (player) memcpy(&slot,player+0x20,sizeof slot);
        unsigned char *mask=racer ? NULL : handoff_replica_mask(entity);
        if (mask && mask_driver(mask)) {
            /* The add lock protects the record here. Never keep the mask
             * pointer beyond this callback or use one of the kart slots. */
            if (sync_guest_level>=3 && peer)
                memcpy((char *)record+0x48,&peer,sizeof peer);
            ++sync_held_other;
            return;
        }
        if (sync_guest_level>=2 && racer && !(player && slot<=7)) {
            ++sync_held_other;
            if (sync_guest_level>=3 && sync_other_count<(int)(sizeof sync_other_records/sizeof *sync_other_records)) {
                sync_other_records[sync_other_count++]=record;
                sync_peer=peer;
            }
            return;
        }
    }
    if (sync_manager) ++sync_sent;
    queue_record_original(peer,record,sender);
}

static void ABI handoff_queue_record(void *peer, void *record, int sender) {
    if (!sync_manager) {
        queue_record_original(peer,record,sender);
        return;
    }
    const int sent_before=sync_sent, held_before=sync_held, other_before=sync_held_other;
    handoff_queue_record_inner(peer,record,sender);
    diag_sync_record(peer,record,sync_held!=held_before ? "held back, given to the new host" :
                     sync_held_other!=other_before ? "held back" : sync_sent!=sent_before ? "sent" : "?");
}

static void ABI handoff_add_peer(void *manager, void *net_peer) {
    diag_manager=manager;
    const uint64_t now=check_clock();
    /* A promoted host can receive surviving guests in any order or after sync_ms. The filter is safe for
     * every later peer too, and reset_locked ends it with the matchmaking session. */
    const int filtered=handoff_sync_until && (handoff_sync_role==1 || now<=handoff_sync_until);
    if (diag_phase || diag_baseline_next) {
        const uint64_t key=net_peer && runtime_host_readable(net_peer,0x18) ? (uint64_t)ptr(net_peer,0x10) : 0;
        fprintf(stderr,"HO diag +%" PRIu64 " ms: peer added to replication %p: net peer %p key %" PRIx64 " %s; sync %s\n",
                diag_start ? check_clock()-diag_start : 0,manager,net_peer,key,diag_name_of(key),
                filtered ? "filtered (handoff)" : "native");
    }
    if (!filtered) {
        add_peer_original(manager,net_peer);
        return;
    }
    /* No mode_lock: the native caller may run under it. */
    sync_host_pid=handoff_sync_role==2 ? __atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE) : 0;
    sync_guest_level=handoff_sync_role==2 ? handoff_setting(&HO.guest_sync) : 0;
    sync_host_level=handoff_sync_role==1 ? handoff_setting(&HO.host_sync) : 0;
    sync_sent=sync_held=sync_held_other=sync_other_count=0;
    sync_peer=NULL;
    struct HandoffGrid grid={0};
    const int cache_reads=sync_host_level || sync_guest_level;
    if (cache_reads && sync_read_cache++==0) runtime_host_readable_cache(1);
    sync_grid=sync_host_level && handoff_grid_begin(&grid,net_peer) ? &grid : NULL;
    sync_manager=manager;
    add_peer_original(manager,net_peer);
    sync_manager=NULL;
    if (cache_reads && --sync_read_cache==0) runtime_host_readable_cache(0);
    if (grid.record) {
        handoff_verify_next=now;
        handoff_verify_until=now+2000;
    }
    if (sync_host_level)
        fprintf(stderr,"Matchmaking handoff kart: pid=%" PRIu64 " status=%s relays=%d\n",
                grid.joining,!sync_grid ? "unmatched" : grid.record ? "bound" : "unchanged",
                grid.record ? grid.destinations : 0);
    sync_grid=NULL;
    for (int i=0;i<sync_held && sync_peer;++i)
        memcpy((char *)sync_held_records[i]+0x48,&sync_peer,sizeof sync_peer);   /* owner: the new host */
    for (int i=0;i<sync_other_count && sync_peer;++i)
        memcpy((char *)sync_other_records[i]+0x48,&sync_peer,sizeof sync_peer);  /* relayed by the new host */
    fprintf(stderr,"Matchmaking handoff sync to a new peer (%s): %d record(s) sent; %d stale copies of the new host's "
            "kart (pid=%" PRIu64 ") held back and given to it; %d other karts not driven here held back, %d of them "
            "given to the new host\n",
            handoff_sync_role==2 ? "guest" : "host",sync_sent,sync_held,sync_host_pid,sync_held_other,
            sync_peer ? sync_other_count : 0);
    /* A guest adds one replacement host. A promoted host adds every surviving guest. */
    if (handoff_sync_role==2 && (sync_held || sync_other_count)) handoff_sync_until=0;
    sync_guest_level=sync_host_level=0;
}

/* Every frame from the host loss until a few seconds after the bind: each kart whose owner changes
 * or that moves more than a kart can in one frame (a snap), with the time since the host loss. */
static uint64_t handoff_watch_start, handoff_watch_until;
static void *watch_entity[8];
static float watch_at[8][3];
static int watch_owned[8];

static void handoff_watch_begin(uint64_t now, uint64_t span) {
    const uint64_t most=(uint64_t)handoff_setting(&HO.watch_ms);
    if (span>most) span=most;
    if (!span) return;
    if (!handoff_watch_until) {
        handoff_watch_start=now;
        memset(watch_entity,0,sizeof watch_entity);
    }
    if (now+span>handoff_watch_until) handoff_watch_until=now+span;
}

static void handoff_watch(uint64_t now) {
    if (!handoff_watch_until) return;
    if (now>handoff_watch_until || !racer_world_position) {
        fprintf(stderr,"Matchmaking handoff watch ended at +%" PRIu64 " ms\n",now-handoff_watch_start);
        handoff_watch_until=0;
        return;
    }
    void *list=race_racers && *race_racers ? ptr(*race_racers,0x10) : NULL;
    const int count=list ? *(int *)((char *)list+12) : 0;
    void **rows=list ? ptr(list,0x20) : NULL;
    for (int i=0;rows && count<=8 && i<count;++i) {
        unsigned char *racer=rows[i];
        unsigned char *entity=racer ? resolve_private_target((void **)(racer+0x20)) : NULL;
        if (!entity) continue;
        unsigned char *player=ptr(racer,0x10) ? resolve_private_target((void **)(racer+0x10)) : NULL;
        uint64_t pid=0;
        unsigned slot=UINT32_MAX;
        if (player) { memcpy(&pid,player+0xa8,sizeof pid); memcpy(&slot,player+0x20,sizeof slot); }
        float at[3]={0,0,0};
        racer_world_position(at,entity);
        const int owned=entity[0x3b]&1;
        if (watch_entity[i]!=entity) {
            watch_entity[i]=entity;
            memcpy(watch_at[i],at,sizeof at);
            watch_owned[i]=owned;
            continue;
        }
        const float dx=at[0]-watch_at[i][0], dy=at[1]-watch_at[i][1], dz=at[2]-watch_at[i][2];
        const float moved=sqrtf(dx*dx+dy*dy+dz*dz);
        if (owned!=watch_owned[i] || moved>400.0f) {
            fprintf(stderr,"Matchmaking handoff watch +%" PRIu64 " ms: racer %d kart %p pid=%" PRIu64 " %s owned %d->%d, "
                    "jumped %.0f from %.1f,%.1f,%.1f to %.1f,%.1f,%.1f\n",now-handoff_watch_start,i,(void *)entity,pid,
                    !ptr(racer,0x10) ? "AI" : !player ? "unresolved" : slot<=7 ? "local" : "remote",
                    watch_owned[i],owned,moved,watch_at[i][0],watch_at[i][1],watch_at[i][2],at[0],at[1],at[2]);
            /* Test 27/11 (4 players, new host Ryu7w7): ~1-2.5 s after TachoGHC's game bound to the new host, its own
             * kart went owned 1->0, its record's owner the new host: the new host's full sync reached it before its
             * own had reached the new host, which then had that kart without an owner. Nobody drove it: frozen on
             * every screen until the next handoff gave it back. A kart of this PC's players that loses its owner
             * while the watch runs is taken back (the native transfer, which tells the peers too), at most 4 times. */
            static uint64_t reclaim_watch;
            static int reclaims;
            if (reclaim_watch!=handoff_watch_start) { reclaim_watch=handoff_watch_start; reclaims=0; }
            if (player && slot<=7 && watch_owned[i] && !owned && reclaims<4 && native_take_racer_ownership &&
                handoff_setting(&HO.reclaim)) {
                void *root=race_object_root ? *race_object_root : NULL;
                void *objects=root ? ptr(root,0x28) : NULL;
                if (objects) {
                    native_take_racer_ownership(objects,entity);
                    ++reclaims;
                    fprintf(stderr,"Matchmaking handoff watch +%" PRIu64 " ms: this PC's kart pid=%" PRIu64 " lost its owner; "
                            "taken back (owned=%d now, %d of 4)\n",now-handoff_watch_start,pid,entity[0x3b]&1,reclaims);
                }
            }
            /* Where everyone else is in that frame: whose spot a kart of this PC was thrown onto. */
            if (player && slot<=7 && moved>400.0f)
                for (int j=0;j<count;++j) {
                    unsigned char *other=rows[j];
                    unsigned char *kart=other && j!=i ? resolve_private_target((void **)(other+0x20)) : NULL;
                    if (!kart) continue;
                    unsigned char *who=ptr(other,0x10) ? resolve_private_target((void **)(other+0x10)) : NULL;
                    uint64_t other_pid=0;
                    if (who) memcpy(&other_pid,who+0xa8,sizeof other_pid);
                    float there[3]={0,0,0};
                    racer_world_position(there,kart);
                    fprintf(stderr,"Matchmaking handoff watch   meanwhile racer %d kart %p pid=%" PRIu64 " owned=%d at %.1f,%.1f,%.1f\n",
                            j,(void *)kart,other_pid,kart[0x3b]&1,there[0],there[1],there[2]);
                }
        }
        memcpy(watch_at[i],at,sizeof at);
        watch_owned[i]=owned;
    }
}

/* "<name> is now the host": told once by the overlay (bbport_overlay.cpp PollFriends) when a
 * mid-race handoff has bound this game to its new host, or made this game the host. */
static pthread_mutex_t host_change_lock = PTHREAD_MUTEX_INITIALIZER;
static char host_change_name[24];
static int host_change_self, host_change_pending;

static void announce_host(uint64_t pid, int self) {
    const char *name = NULL;
    void *list = race_racers && *race_racers ? ptr(*race_racers,0x10) : NULL;
    const int count = list ? *(int *)((char *)list+12) : 0;
    void **rows = list ? ptr(list,0x20) : NULL;
    for (int i=0; !self && rows && count<=8 && i<count; ++i) {
        unsigned char *racer = rows[i];
        unsigned char *player = racer && ptr(racer,0x10) ? resolve_private_target((void **)(racer+0x10)) : NULL;
        uint64_t player_pid = 0;
        if (player) memcpy(&player_pid,player+0xa8,sizeof player_pid);
        if (player && pid && player_pid==pid) name = ptr(player,0x68);
    }
    if (self) name = runtime_np_get_online_name();
    if (!name || !*name) return;
    pthread_mutex_lock(&host_change_lock);
    snprintf(host_change_name,sizeof host_change_name,"%s",name);
    host_change_self = self;
    host_change_pending = 1;
    pthread_mutex_unlock(&host_change_lock);
    fprintf(stderr,"Matchmaking: %s is now the host%s\n",host_change_name,self ? " (this game)" : "");
}

int runtime_public_itemless_take_host_change(char name[24], int *self) {
    pthread_mutex_lock(&host_change_lock);
    const int pending = host_change_pending;
    if (pending) {
        memcpy(name,host_change_name,sizeof host_change_name);
        if (self) *self = host_change_self;
        host_change_pending = 0;
    }
    pthread_mutex_unlock(&host_change_lock);
    return pending;
}

static void ABI race_connection_switch(void *race, void *connection) {
    void *network=network_manager ? *network_manager : NULL;
    void *replication=race ? ptr(race,0x20) : NULL;
    if (!replication) return;
    const uint64_t room=__atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE);
    const int seen=__atomic_load_n(&had_public_race,__ATOMIC_ACQUIRE);
    /* Lobby teardown must release the old roster even after this room raced. */
    if (!connection && (seen || runtime_replay_race_active())) {
        /* A second handoff must not inherit a promoted host's persistent filter. */
        if (network && ptr(network,0x78)==race) {
            handoff_sync_until=0;
            handoff_sync_role=0;
            handoff_verify_until=handoff_verify_next=0;
        }
        const int keep=!__atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE) &&
            !runtime_online_mode_lobby_open() && room && network && ptr(network,0x78)==race &&
            handoff_setting(&HO.enabled) && !handoff_given_up;
        if (keep) {
            fprintf(stderr,"Matchmaking: holding race connection during host loss\n");
            watch_handoff_masks(room,race,check_clock());
            if (handoff_held_race!=race) {
                handoff_held_since=check_clock();
                watch_track_motion(room,race);
            }
            handoff_held_race=race;
            handoff_racers("host lost",0);
            handoff_watch_begin(check_clock(),20000);
            diag_begin(check_clock(),1,"host lost");
            __atomic_store_n(&handoff_host_lost,1,__ATOMIC_RELEASE);
            return;
        }
        if (!ptr(race,0x18)) {
            if (native_set_race_connection) native_set_race_connection(replication,NULL);
            else {
                void *empty=NULL;
                memcpy((unsigned char *)replication+0x10,&empty,sizeof empty);
            }
            return;
        }
    }
    const uint64_t previous=race_switch_departed;
    int handoff=0;
    pthread_mutex_lock(&mode_lock);
    if (connection && room && room==matchmaking_room &&
        !local_race_quitting && (seen || runtime_replay_race_active())) {
        race_switch_departed=race_handoff_departed_pid;
        handoff=1;
    }
    pthread_mutex_unlock(&mode_lock);
    const char *native_owners=getenv("BB_HANDOFF_NATIVE_OWNERS");
    handoff=handoff && handoff_host_lost && handoff_held_race==race &&
        network && ptr(network,0x78)==race;
    int role=0;   /* read only for a handoff: any other switch's connection is left alone */
    if (handoff) memcpy(&role,(unsigned char *)connection+0x118,sizeof role);
    handoff=handoff && (role==1 || role==2);
    if (handoff && take_ownership_original && !(native_owners && *native_owners=='1') &&
        handoff_setting(&HO.bind_keep)) {
        handoff_kept=handoff_taken=0;
        handoff_bind_role=role;
        watch_handoff_masks(room,race,check_clock());
        /* The native switch may add a peer synchronously. The guest callback can
         * consume this window before the switch returns. Never reopen it there. */
        const int sync_ms=handoff_setting(&HO.sync_ms);
        if (add_peer_original && sync_ms>0 && handoff_setting(&HO.enabled)) {
            handoff_sync_role=role;
            handoff_sync_until=check_clock()+(uint64_t)sync_ms;
        }
    }
    native_race_switch_original(race,connection);
    if (handoff_bind_role) {
        fprintf(stderr,"Matchmaking handoff bind (%s): %d kart(s) left to their owners, %d taken\n",
                handoff_bind_role==1 ? "host" : "guest",handoff_kept,handoff_taken);
        handoff_bind_role=0;
    }
    if (handoff) {
        handoff_held_race=NULL;
        handoff_held_since=0;
        pthread_mutex_lock(&mode_lock);
        __atomic_store_n(&handoff_host_lost,0,__ATOMIC_RELEASE);
        const uint64_t bound_host=__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE);
        if (role==2 && handoff_sync_role==2 && confirmed_ranked && room==confirmed_room && room==matchmaking_room &&
            bound_host && race_handoff_departed_pid && bound_host!=race_handoff_departed_pid &&
            ptr(replication,0x10)==connection && !local_race_quitting) {
            guest_binding=(struct GuestBinding){.room=room,.host=bound_host,.serial=++guest_binding_serial,
                .until=check_clock()+20000,.connection=connection};
        } else guest_binding=(struct GuestBinding){0};
        pthread_mutex_unlock(&mode_lock);
        handoff_watch_begin(check_clock(),8000);
        handoff_racers(role==1 ? "host bound" : "guest bound",0);
        diag_begin(check_clock(),2,role==1 ? "host bound" : "guest bound");
        announce_host(role==1 ? 0 : __atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE),role==1);
    }
    race_switch_departed=previous;
}

/* A delayed native 0x33 packet names only a PID. After that PID rejoins the same
 * room, it would remove the new player. Lobby departures come from room updates. */
static uint64_t ABI peer_leave_message(void *message) {
    pthread_mutex_lock(&mode_lock);
    const int lobby = matchmaking_room != 0;
    pthread_mutex_unlock(&mode_lock);
    if (lobby && !runtime_replay_race_active() && !runtime_online_mode_race_running()) {
        fprintf(stderr,"Matchmaking: ignored native peer leave; server room update owns lobby departure\n");
        return 1;
    }
    return native_peer_leave_original(message);
}

/* Both roles re-read eligibility and authority on the game thread. No
 * record or owner is kept across frames or native ownership transfers. */
static void remote_kart_owners(void **rows,int count,uint64_t departed,uint64_t left,
                               uint64_t ids[],void *owners[]) {
    void *entities[8]={0}, *records[8];
    for (int i=0;i<count;++i) {
        unsigned char *row=rows[i];
        unsigned char *player=row ? resolve_private_target((void **)(row+0x10)) : NULL;
        if (!player || *(unsigned *)(player+0x20)<=7) continue;
        memcpy(&ids[i],player+0xa8,8);
        if (!ids[i] || ids[i]==departed || ids[i]==left) continue;
        unsigned char *entity=resolve_private_target((void **)(row+0x20));
        if (entity && !(entity[0x3b]&1)) entities[i]=entity;
    }
    find_kart_records(entities,records,count);
    for (int i=0;i<count;++i) {
        void *owner=records[i] ? ptr(records[i],0x48) : NULL;
        if (owner && owner!=diag_manager && runtime_host_readable(owner,0x18)) owners[i]=owner;
    }
}

/* The native roster scan can still be reconciling the old slots when the new
 * host has already bound a driver's kart. Letting the scan remove that driver
 * also adds them to the race's dropped list. Restoring the flags afterwards
 * does not remove that list entry. Only ignore a stale reconciliation, never
 * an explicit disconnect. This callback can run under mode_lock. */
static int current_host_driver(void *player,uint64_t pid) {
    void *root=race_object_root ? *race_object_root : NULL;
    if (!root || !diag_manager || ptr(root,0x28)!=diag_manager) return 0;
    void *list=race_racers && *race_racers ? ptr(*race_racers,0x10) : NULL;
    int count=list ? *(int *)((char *)list+12) : 0;
    void **rows=list ? ptr(list,0x20) : NULL;
    if (!rows || count<2 || count>8) return 0;
    for (int i=0;i<count;++i) {
        unsigned char *row=rows[i];
        if (!row || resolve_private_target((void **)(row+0x10))!=player) continue;
        uint64_t id=0;
        void *owner=NULL;
        remote_kart_owners(rows+i,1,0,0,&id,&owner);
        struct HandoffGrid current={0};
        return id==pid && owner && handoff_grid_begin(&current,ptr(owner,0x10)) && current.joining==pid;
    }
    return 0;
}

static int stale_host_roster_removal(void *player,uint64_t pid,uintptr_t caller) {
    const uint64_t room=__atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE);
    const uint64_t until=__atomic_load_n(&host_attempt_until,__ATOMIC_ACQUIRE);
    if (!pid || !player || !room || room!=__atomic_load_n(&matchmaking_room,__ATOMIC_ACQUIRE) ||
        !until || handoff_sync_role!=1 || !handoff_sync_until || !race_handoff_departed_pid ||
        pid==race_handoff_departed_pid || pid==__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE) ||
        (room==__atomic_load_n(&last_departure_room,__ATOMIC_ACQUIRE) &&
            pid==__atomic_load_n(&last_departure_pid,__ATOMIC_ACQUIRE)) ||
        __atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE) || check_clock()>=until) return 0;

    /* Return PC of the per-frame missing-slot scan. All other removal paths
     * retain their native behaviour, even while the peer is still registered. */
    int keep=0;
    if (caller==0xa3bd51 && !sync_grid && !handoff_bind_role) {
        runtime_host_readable_cache(1);
        keep=current_host_driver(player,pid);
        runtime_host_readable_cache(0);
    }
    static _Thread_local struct {
        uint64_t until, room, id[8];
        unsigned char logged[8];
    } trace;
    if (trace.until!=until || trace.room!=room) {
        memset(&trace,0,sizeof trace);
        trace.until=until;
        trace.room=room;
    }
    const unsigned char flag=keep ? 1 : caller==0xa3bd51 ? 2 : 4;
    for (int i=0;i<8;++i) if (!trace.id[i] || trace.id[i]==pid) {
        if (!(trace.logged[i]&flag)) {
            trace.id[i]=pid;
            trace.logged[i]|=flag;
            fprintf(stderr,"Matchmaking handoff roster: room=%" PRIu64 " pid=%" PRIu64
                    " caller=0x%" PRIxPTR " %s\n",room,pid,caller,keep ? "kept verified driver" : "native removal");
        }
        break;
    }
    return keep;
}

/* Guests receive every other kart through a single host. The owner pointer
 * alone cannot distinguish a returning peer from the old host's abandoned
 * kart. Require confirmation from that peer's own recent race heartbeat too.
 * Consume each reply once, outside the native replication add/drop callbacks. */
static void restore_guest_racers(uint64_t room,uint64_t now) {
    struct GuestBinding proof;
    pthread_mutex_lock(&mode_lock);
    if (!guest_binding.count || !binding_current_locked(room,now) ||
        now<guest_binding.received || now-guest_binding.received>1000) {
        guest_binding.count=0;
        pthread_mutex_unlock(&mode_lock);
        return;
    }
    proof=guest_binding;
    guest_binding.count=0;
    const uint64_t departed=race_handoff_departed_pid;
    const uint64_t left=last_departure_room==room ? last_departure_pid : 0;
    pthread_mutex_unlock(&mode_lock);
    if (!(runtime_replay_race_active() || runtime_online_mode_race_running())) return;
    void *network=network_manager ? *network_manager : NULL;
    void *race=network ? ptr(network,0x78) : NULL;
    void *replication=race ? ptr(race,0x20) : NULL;
    void *connection=replication ? ptr(replication,0x10) : NULL;
    void *root=race_object_root ? *race_object_root : NULL;
    if (!connection || connection!=proof.connection || *(int *)((char *)connection+0x118)!=2 ||
        !root || !diag_manager || ptr(root,0x28)!=diag_manager) return;
    void *list=race_racers && *race_racers ? ptr(*race_racers,0x10) : NULL;
    int count=list ? *(int *)((char *)list+12) : 0;
    void **rows=list ? ptr(list,0x20) : NULL;
    if (!rows || count<2 || count>8) return;
    uint64_t ids[8]={0};
    void *owners[8]={0}, *relay=NULL;
    int hosts=0;
    runtime_host_readable_cache(1);
    remote_kart_owners(rows,count,departed,left,ids,owners);
    runtime_host_readable_cache(0);
    for (int i=0;i<count;++i)
        if (owners[i] && ids[i]==proof.host) { relay=owners[i]; ++hosts; }
    if (hosts!=1 || !relay) return;
    for (int i=0;i<count;++i) {
        if (owners[i]!=relay || ids[i]==proof.host) continue;
        for (int j=0;j<proof.count;++j) if (ids[i]==proof.peers[j]) {
            if (runtime_online_mode_racer_rejoined(ids[i],rows[i]))
                fprintf(stderr,"Matchmaking handoff guest: pid=%" PRIu64 " verified on host=%" PRIu64
                        ", removed stale drop\n",ids[i],proof.host);
            break;
        }
    }
}

static void restore_host_racers(uint64_t room, uint64_t now) {
    pthread_mutex_lock(&mode_lock);
    const int handoff=room && room==matchmaking_room && now<host_attempt_until && !local_race_quitting;
    const uint64_t departed=race_handoff_departed_pid;
    const uint64_t left=last_departure_room==room ? last_departure_pid : 0;
    pthread_mutex_unlock(&mode_lock);
    if (!handoff || !native_take_racer_ownership ||
        !(runtime_replay_race_active() || runtime_online_mode_race_running())) return;
    void *network=network_manager ? *network_manager : NULL;
    void *race=network ? ptr(network,0x78) : NULL;
    void *replication=race ? ptr(race,0x20) : NULL;
    void *connection=replication ? ptr(replication,0x10) : NULL;
    if (!connection || *(int *)((char *)connection+0x118)!=1) return;
    void *root=race_object_root ? *race_object_root : NULL;
    void *objects=root ? ptr(root,0x28) : NULL;
    void *list=race_racers && *race_racers ? ptr(*race_racers,0x10) : NULL;
    int count=list ? *(int *)((char *)list+12) : 0;
    void **rows=list ? ptr(list,0x20) : NULL;
    if (!objects || !rows || count<1 || count>8) return;
    const int verify=handoff_sync_role==1 && objects==diag_manager &&
        handoff_verify_until && now<=handoff_verify_until && now>=handoff_verify_next;
    if (verify) {
        handoff_verify_next=now+100;
        uint64_t ids[8]={0};
        void *owners[8]={0};
        runtime_host_readable_cache(1);
        remote_kart_owners(rows,count,departed,left,ids,owners);
        for (int i=0;i<count;++i) if (owners[i]) {
            struct HandoffGrid current={0};
            if (!handoff_grid_begin(&current,ptr(owners[i],0x10)) || current.joining!=ids[i]) continue;
            if (runtime_online_mode_racer_rejoined(ids[i],rows[i]))
                fprintf(stderr,"Matchmaking handoff kart: pid=%" PRIu64 " restored verified remote racer\n",ids[i]);
        }
        runtime_host_readable_cache(0);
    }
    /* Native transfers can invalidate the records above. Finish verification first. */
    for (int i=0;i<count;++i) {
        unsigned char *racer=rows[i];
        if (!racer) continue;
        unsigned char *player=resolve_private_target((void **)(racer+0x10));
        if (ptr(racer,0x10) && !player) continue;
        uint64_t pid=0;
        if (player) memcpy(&pid,player+0xa8,sizeof pid);
        unsigned char *entity=resolve_private_target((void **)(racer+0x20));
        if (player && *(unsigned *)(player+0x20)>7 && (!departed || pid!=departed)) continue;
        /* Rejoining guests reclaim old-host objects; native transfer also notifies the peer. */
        if (entity && !(entity[0x3b]&1)) native_take_racer_ownership(objects,entity);
    }
}

/* The racers around a host handoff in a race: which kart is whose, who owns it and where it is (the
 * log), and this PC's own karts kept by this PC. A handoff took 3-4 s (test 25/11, 3 instances) and
 * everyone was then thrown back to where they had been when the host left (stuck in walls, the old
 * host's videos): the new connection's copy of a kart is the last state it had then. A local player
 * (+0x20 controller slot <= 7) whose kart the bind left to another owner takes it back at once, before
 * any packet of the new connection is applied (native transfer, as restore_host_racers). */
static void handoff_racers(const char *tag, int reclaim) {
    void *root=race_object_root ? *race_object_root : NULL;
    void *objects=root ? ptr(root,0x28) : NULL;
    void *list=race_racers && *race_racers ? ptr(*race_racers,0x10) : NULL;
    int count=list ? *(int *)((char *)list+12) : 0;
    void **rows=list ? ptr(list,0x20) : NULL;
    if (!rows || count<1 || count>8) return;
    for (int i=0;i<count;++i) {
        unsigned char *racer=rows[i];
        if (!racer) continue;
        unsigned char *player=ptr(racer,0x10) ? resolve_private_target((void **)(racer+0x10)) : NULL;
        unsigned char *entity=resolve_private_target((void **)(racer+0x20));
        uint64_t pid=0;
        unsigned slot=UINT32_MAX;
        if (player) {
            memcpy(&pid,player+0xa8,sizeof pid);
            memcpy(&slot,player+0x20,sizeof slot);
        }
        float at[3]={0,0,0};
        if (entity && racer_world_position) racer_world_position(at,entity);
        int took=0;
        if (reclaim && objects && entity && player && slot<=7 && !(entity[0x3b]&1) && native_take_racer_ownership) {
            native_take_racer_ownership(objects,entity);
            took=1;
        }
        fprintf(stderr,"Matchmaking handoff %s: racer %d pid=%" PRIu64 " %s owned=%d%s at %.1f,%.1f,%.1f\n",tag,i,pid,
                !ptr(racer,0x10) ? "AI" : !player ? "unresolved" : slot<=7 ? "local" : "remote",
                entity ? (entity[0x3b]&1) : -1,took ? " (reclaimed)" : "",at[0],at[1],at[2]);
    }
}

/* Native calls can re-enter lobby callbacks. Copy the retry arguments under mode_lock
 * so a reset or a second promotion can release the previous documents safely. */
struct GuestJoinCall {
    void *owner;
    uint64_t room;
    char *host, *doc;
    int attempt;
    uint64_t serial;
};

static void dispatch_guest_join(struct GuestJoinCall *call) {
    if (!call->owner) return;
    pthread_mutex_lock(&mode_lock);
    const int current=call->serial==race_join_serial && call->room==race_join_room &&
        call->owner==matchmaking_owner && call->room==matchmaking_room &&
        !__atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE);
    pthread_mutex_unlock(&mode_lock);
    if (current) {
        fprintf(stderr,"Matchmaking: room %" PRIu64 " guest joining promoted host (join %d)\n",call->room,call->attempt);
        native_join_match_host(call->owner,call->room,call->host,call->doc);
    }
    free(call->host);
    free(call->doc);
}

/* A later promotion supersedes the outstanding join, including any retry timer.
 * The manager can still be finishing the old join. Drain both native task slots
 * before taking a connection baseline for the replacement. */
static void queue_guest_join_locked(void *self, uint64_t room, const char *host, unsigned hn,
                                    const char *doc, unsigned bn, uint64_t now) {
    if (!room || matchmaking_room!=room || matchmaking_owner!=self) return;
    pending_host_room=host_attempt_until=0;
    if (!native_join_match_host || !race_join_state_call || !host || !hn || hn>65536 || !doc || bn>65536) {
        clear_race_join_locked();
        return;
    }
    char *next_host=copy_text(host,hn), *next_doc=copy_text(doc,bn);
    if (!next_host || !next_doc) {
        free(next_host);
        free(next_doc);
        clear_race_join_locked();
        return;
    }
    if (!race_join_room) memcpy(race_join_state_call,"\x90\x90\x90\x90\x90",5);
    free(race_join_host);
    free(race_join_doc);
    race_join_host=next_host;
    race_join_doc=next_doc;
    race_join_self=self;
    race_join_room=room;
    ++race_join_serial;
    race_join_until=now+20000;
    race_join_blocked=race_join_attempts=0;
    race_join_retry_at=0;
    race_join_old_connection=race_join_old_peer=NULL;
    race_join_drained=0;
    race_join_wait_idle=1;
}

static void poll_guest_join_locked(uint64_t room, uint64_t now, void **race_network,
                                   void **host_connection, struct GuestJoinCall *call) {
    if (!race_join_room) return;
    if (race_join_room!=room || (race_join_self && race_join_self!=matchmaking_owner) ||
        __atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE)) {
        clear_race_join_locked();
        return;
    }
    if (now>=race_join_until) {
        fprintf(stderr,"Matchmaking: room %" PRIu64 " guest host reconnect timed out after %d join(s)\n",room,race_join_attempts);
        clear_race_join_locked();
        return;
    }
    void *candidate=match_session_manager ? *match_session_manager : NULL;
    if (!candidate || ptr(candidate,0x18) || ptr(candidate,0x20)) return;
    void *session=ptr(candidate,0x28);
    void *connection=session ? ptr(session,0x10) : NULL;
    int role=0;
    if (connection) memcpy(&role,(unsigned char *)connection+0x118,sizeof role);
    void *peer=role==2 ? ptr(connection,0x110) : NULL;
    if (!race_join_wait_idle) {
        /* Native may reuse both allocations. A changed upstream or an
         * observed peer teardown proves renewal even at the same address.
         * The untouched old guest never qualifies merely by surviving. */
        if (!peer && race_join_old_peer) race_join_drained=1;
        const int renewed=peer && (connection!=race_join_old_connection ||
                                   peer!=race_join_old_peer || race_join_drained);
        void *network=network_manager ? *network_manager : NULL;
        void *race=network && ptr(network,0x90)==candidate ? ptr(network,0x78) : NULL;
        if (renewed && race && ptr(race,0x18) && ptr(race,0x20) && native_bind_race_connection) {
            /* The switch callback can finish while the native join task
             * still owns the manager. A second bind tears down that peer.
             * Require the room, host and fresh binding proof as well as
             * pointer identity, since the game reuses connections. */
            if (guest_binding.room==room && guest_binding.host==race_lobby_host_pid &&
                guest_binding.connection==connection && guest_binding.until>now &&
                !handoff_host_lost && ptr(ptr(race,0x20),0x10)==connection) {
                fprintf(stderr,"Matchmaking: room %" PRIu64 " retained completed guest bind\n",room);
                clear_race_join_locked();
                return;
            }
            *race_network=race;
            *host_connection=connection;
            fprintf(stderr,"Matchmaking: room %" PRIu64 " guest reconnected to promoted host (join %d)\n",room,race_join_attempts);
            clear_race_join_locked();
            return;
        }
        /* A failed join can return the manager to idle with no upstream,
         * without ever attempting to host. Give that silent failure one
         * retry at 9s within the existing 20s budget. Never replace a new
         * peer while the replication manager is still starting. */
        const int stranded=peer && !renewed && handoff_host_lost && race &&
            handoff_held_race==race && handoff_held_since && now>=handoff_held_since &&
            now-handoff_held_since>=9000;
        const int silent=(!peer || stranded) && race_join_attempts==1 && now>=race_join_retry_at+7000;
        if (renewed || (!race_join_blocked && !silent) || now<race_join_retry_at) return;
    }
    if (!race_join_self || !race_join_host || !race_join_doc) return;
    char *host=copy_text(race_join_host,65536), *doc=copy_text(race_join_doc,65536);
    if (!host || !doc) {
        free(host);
        free(doc);
        clear_race_join_locked();
        return;
    }
    if (race_join_wait_idle) {
        race_join_old_connection=connection;
        race_join_old_peer=peer;
    }
    race_join_wait_idle=race_join_blocked=0;
    race_join_retry_at=now+2000;
    *call=(struct GuestJoinCall){race_join_self,room,host,doc,++race_join_attempts,race_join_serial};
}

void runtime_public_itemless_poll_race_host(void) {
    struct GuestJoinCall call={0};
    pthread_mutex_lock(&mode_lock);
    uint64_t room=matchmaking_room;
    const uint64_t now=check_clock();
    const int have_guest_proof=guest_binding.count>0;
    /* The normal lobby tick can disappear with the old native owner. Keep
     * servicing both roles, including their deadline ticks, on this thread.
     * guest_recovery_locked() is already false ON the timeout frame. */
    const int pending_vote_guest=room && lobby_guest.room==room && lobby_guest.recovering;
    const int pending_vote_host=room && lobby_promotion.room==room && vote_recovery_room==room;
    const int pending_screen=vote_restore_screen;
    const int have_laps=pending_laps.count>0;
    if (grid_progress.pending) {
        pthread_mutex_unlock(&mode_lock);
        const int loaded=runtime_replay_race_active() && !runtime_level_loading() && !runtime_online_mode_lobby_open();
        const float timer=loaded ? rr_race_clock() : -1;
        pthread_mutex_lock(&mode_lock);
        const int retry=grid_retry_locked(room,check_clock(),timer);
        pthread_mutex_unlock(&mode_lock);
        if (retry) {
            fprintf(stderr,"Ranked grid: room %" PRIu64 " stalled, returning to retry the locked track\n",room);
            native_return_to_lobby();
        }
        return;
    }
    void *manager=NULL, *race_network=NULL, *host_connection=NULL;
    poll_guest_join_locked(room,now,&race_network,&host_connection,&call);
    if (pending_host_room && pending_host_room==room) {
        if (now >= host_attempt_until) {
            fprintf(stderr, "Matchmaking: room %" PRIu64 " native host session timed out\n", room);
            pending_host_room = 0;
        } else if (match_session_manager && *match_session_manager) {
            void *candidate = *match_session_manager;
            void *session = ptr(candidate, 0x28);
            void *connection = session ? ptr(session, 0x10) : NULL;
            int role = 0;
            if (connection) memcpy(&role, (unsigned char *)connection + 0x118, sizeof role);
            if (!ptr(candidate, 0x18) && !ptr(candidate, 0x20)) {
                if (role == 1) {
                    void *network = network_manager ? *network_manager : NULL;
                    void *race = network && ptr(network, 0x90) == candidate ? ptr(network, 0x78) : NULL;
                    void *replication = race ? ptr(race, 0x20) : NULL;
                    if (replication && ptr(replication, 0x10) == connection) {
                        fprintf(stderr, "Matchmaking: room %" PRIu64 " race uses promoted host connection\n", room);
                        pending_host_room = 0;
                    } else if (replication && ptr(race, 0x18) && native_bind_race_connection && now >= host_retry_after) {
                        race_network = race;
                        host_connection = connection;
                        host_retry_after = now + 1000;
                    }
                } else if ((!session || connection) && now >= host_retry_after) {
                    manager = candidate;
                    host_retry_after = now + 1000;
                }
            }
        }
    }
    pthread_mutex_unlock(&mode_lock);
    dispatch_guest_join(&call);
    if ((pending_vote_guest || pending_vote_host || pending_screen) && !runtime_online_mode_lobby_open()) {
        if (pending_vote_host) step_lobby_promotion(now);
        else if (pending_vote_guest) step_lobby_guest(now);
        if (pending_screen) restore_vote_screen();
    }
    if (manager) native_start_match_host(manager);
    /* Both roles need native peer cleanup and ownership rebinding; a transport swap skips them. */
    if (race_network) {
        handoff_racers("before bind",0);
        native_bind_race_connection(race_network,host_connection);
        handoff_racers("after bind",handoff_setting(&HO.reclaim));
    }
    restore_host_racers(room,now);
    if (have_guest_proof) restore_guest_racers(room,now);
    poll_handoff_masks(room,now);
    poll_track_motion(track_frame(room,now));
    if (have_laps) dispatch_laps(check_clock());
    handoff_watch(now);
    handoff_diag(now);
    handoff_settings_start();
    /* No new host in time (HO.give_up_ms): the game's own path, as without the handoff. */
    const int give_up=handoff_setting(&HO.give_up_ms);
    if (handoff_held_race && handoff_host_lost && give_up && now>=handoff_held_since &&
        now-handoff_held_since>=(uint64_t)give_up &&
        native_race_switch_original) {
        fprintf(stderr,"Matchmaking: no new host %d ms after the host loss: the race connection is let go\n",give_up);
        void *race_held=handoff_held_race;
        handoff_held_race=NULL;
        handoff_held_since=0;
        __atomic_store_n(&handoff_host_lost,0,__ATOMIC_RELEASE);
        void *network=network_manager ? *network_manager : NULL;
        if (network && ptr(network,0x78)==race_held) {
            handoff_given_up=1;
            race_connection_switch(race_held,NULL);
        }
    }
    if (!handoff_held_race && !runtime_replay_race_active() && !runtime_online_mode_race_running()) handoff_given_up=0;
    poll_room_alive(room ? room : __atomic_load_n(&left_room_pending, __ATOMIC_SEQ_CST), now);
}

/* mode_lock held. A replacement search owns its own timer and keeps the original mode token. */
static void resume_room_search(uint64_t room) {
    vote_recovery_room=0;
    clear_lobby_promotion_locked();
    clear_lobby_guest_locked();
    lobby_join_search=0;
    free(pending_lobby_create);
    pending_lobby_create = NULL;
    free(pending_lobby_join);
    pending_lobby_join = NULL;
    requeued_room = room;
    prepare_requeue_host = 1;
    lobby_host_retry_at = 0;
    __atomic_store_n(&queue_abort_pending, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&suppress_search_until, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&waiting_for_opponent, 1, __ATOMIC_RELEASE);
    selected = joined_itemless = confirmed_itemless;
    ranked_selected = search_is_ranked = joined_ranked = confirmed_ranked;
    matchmaking_room = confirmed_room = 0;
    matchmaking_owner = room_owner = NULL;
    confirmed_ranked = confirmed_itemless = matchmaking_created = match_found = 0;
    matchmaking_search = 1;
    search_mark = check_clock();
    search_elapsed_base = search_timeout_pending = search_poll_running = 0;
    ++search_poll_serial; /* Discard matched status from before the departure. */
    search_poll_after = search_policy_at = 0;
    __atomic_store_n(&left_room_pending, 0, __ATOMIC_SEQ_CST);
    fprintf(stderr, "Matchmaking: searching again after room=%" PRIu64 " ranked=%d\n", room, ranked_selected);
}

/* Only a public, live, admitted guest may hold the same room across teardown.
 * Explicit exit, requeue, kick, race and server dissolution always win. */
static int lobby_guest_current_locked(uint64_t room) {
    return room && room==matchmaking_room && !matchmaking_created && !matchmaking_search &&
        room!=requeued_room && !entry_private && !pending_lobby_join && !pending_lobby_create &&
        !prepare_requeue_host && !race_join_room && !pending_host_room && party_return_check!=2 &&
        !__atomic_load_n(&party_return_received,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&queue_abort_pending,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&room_left_reported,__ATOMIC_ACQUIRE) &&
        __atomic_load_n(&room_alive_gone,__ATOMIC_ACQUIRE)!=room &&
        __atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE)==room;
}
static int lobby_guest_live_locked(void *owner, uint64_t room) {
    return owner && owner==matchmaking_owner && lobby_guest_current_locked(room);
}
static int guest_holding_locked(uint64_t room) {
    return lobby_guest.room==room && lobby_guest_current_locked(room) &&
        lobby_guest.host==__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE) &&
        check_clock()<lobby_guest.until;
}

/* A shadow session, an owner pointer or a local player count alone is not
 * admission. Keep only the current Ranked seat and honour real exits first. */
static int seated_ballot_locked(uint64_t room,uint64_t now) {
    return room && room==vote_room && same_ballot_locked(vote_seed) &&
        !entry_private && room!=requeued_room && left_room_pending==room &&
        !room_left_reported && !queue_abort_pending && !local_race_quitting &&
        !vote_raced && !queue_return_pending && !party_return_received &&
        party_return_check!=2 && room_alive_gone!=room && now>=vote_back_until;
}

/* Native selection may be final before the server has echoed the winning
 * slot. This is a hold condition only, never authority to change the map. */
int runtime_public_countdown_locked(uint64_t seed) {
    pthread_mutex_lock(&mode_lock);
    const int locked=seed && seed==vote_seed && vote_locked_pick &&
        seated_ballot_locked(matchmaking_room,check_clock());
    pthread_mutex_unlock(&mode_lock);
    return locked;
}
static int vote_panel_locked(uint64_t room,uint64_t now);
static int transfer_locked(uint64_t room,uint64_t now) {
    return seated_ballot_locked(room,now) && (vote_panel_locked(room,now) ||
        guest_recovery_locked(room) || now<vote_transport_until ||
        (vote_listener_hint && now<vote_listener_until && lobby_guest_current_locked(room)));
}

/* The old socket can close before either the election push or the next
 * heartbeat. Buy one short grace per ballot, never a new search ticket.
 * This is only armed by a real teardown signal, never an ordinary UI tick. */
static int transport_close_locked(uint64_t room,uint64_t now) {
    if (transfer_locked(room,now)) return 1;
    if (!seated_ballot_locked(room,now) || !vote_locked_pick || !lobby_join_search ||
        !native_join || !matchmaking_owner || !lobby_guest_current_locked(room) ||
        vote_transport_until || vote_recovery_room || lobby_guest.room) return 0;
    vote_transport_until=now+8000;
    fprintf(stderr,"Ranked locked lobby: room %" PRIu64 " holding seat before listener notice\n",room);
    return 1;
}
int runtime_public_vote_transport_close(void) {
    if (runtime_replay_race_active() || runtime_online_mode_race_running() ||
        runtime_room_mode_race_frozen()) return 0;
    pthread_mutex_lock(&mode_lock);
    int keep=!vote_grid_committed && transport_close_locked(matchmaking_room,check_clock());
    pthread_mutex_unlock(&mode_lock);
    return keep;
}

/* Both project and direct root dispatch can be first. The native event
 * order varies between the promoted player and the remaining guests. */
static int hold_public_root_event(const char *tag,const char *event) {
    return tag && !strcmp(tag,"OCTR_PUBLIC_LOBBY") && event &&
        (!strcmp(event,"CGuiEventCloseMatchMakingLobby") || !strcmp(event,"CGuiEventLobbyDisbanded")) &&
        runtime_public_vote_transport_close();
}

/* A prompt handshake normally finishes inside the first budget. Slow
 * devices can renew only from the same acknowledged host, paused seed and
 * room. No renewal on stale clock data, lost authority or after five minutes. */
static int renew_transfer_locked(uint64_t room,uint64_t host,uint64_t now,
                                 uint64_t limit,uint64_t *until) {
    if (!limit || now>=limit || !host || host!=vote_paused_host || !vote_paused_at ||
        now<vote_paused_at || now-vote_paused_at>8000 || vote_recovery_room!=room ||
        host!=__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE) ||
        !seated_ballot_locked(room,now)) return 0;
    *until=now+VOTE_RENEW_MS<limit ? now+VOTE_RENEW_MS : limit;
    vote_guard_until=*until;
    fprintf(stderr,"Ranked locked lobby: room %" PRIu64 " still paused, keeping listener %" PRIu64 "\n",
            room,host);
    return 1;
}

/* A native guest join can emit leave and ModeSelect callbacks as it
 * retires the old session. A player's Back event, a server kick, queue
 * cancellation or transition into gameplay always takes priority. */
static int guest_return_pending_locked(uint64_t id) {
    const uint64_t room=matchmaking_room;
    const uint64_t now=check_clock();
    if ((!id || id==room) && !vote_grid_committed && now>=vote_back_until &&
        ((vote_listener_hint && now<vote_listener_until) ||
         (now<vote_transport_until && seated_ballot_locked(room,now))) &&
        lobby_guest_current_locked(room)) return 1;
    return (!id || id==room) && guest_recovery_locked(room) &&
        check_clock()>=lobby_guest.back_until && check_clock()>=vote_back_until &&
        (!lobby_guest.bound || lobby_guest.detached);
}
int runtime_public_vote_guest_holding(void) {
    if (runtime_replay_race_active() || runtime_online_mode_race_running() ||
        runtime_room_mode_race_frozen()) return 0;
    pthread_mutex_lock(&mode_lock);
    int keep=guest_return_pending_locked(0);
    pthread_mutex_unlock(&mode_lock);
    return keep;
}
static int retain_vote_guest(uint64_t id,int transport) {
    pthread_mutex_lock(&mode_lock);
    const uint64_t room=matchmaking_room;
    /* Native can deliver the old socket's leave after the replacement
     * peer opens but before the server has confirmed its full roster. */
    const int keep=(!id || id==room) && transport_close_locked(room,check_clock());
    if (keep && lobby_guest.room && transport && !lobby_guest.held_leave) {
        lobby_guest.held_leave=1;
        fprintf(stderr,"Ranked guest recovery: keeping room %" PRIu64 " through transport leave (ready=%d attempts=%d)\n",
                room,!!lobby_guest.ready,lobby_guest.attempts);
    }
    if (keep && !transport) {
        if (lobby_guest.room) lobby_guest.menu_returned=1;
        else vote_restore_screen=1;
    }
    pthread_mutex_unlock(&mode_lock);
    return keep;
}
int runtime_public_vote_guest_hold(void) {
    return !runtime_replay_race_active() && !runtime_online_mode_race_running() &&
        !runtime_room_mode_race_frozen() && retain_vote_guest(0,0);
}
static void ranked_guest_back_pressed(void) {
    pthread_mutex_lock(&mode_lock);
    if (confirmed_ranked && matchmaking_room && matchmaking_room==confirmed_room)
        vote_back_until=check_clock()+4000;
    if (guest_recovery_locked(matchmaking_room))
        lobby_guest.back_until=check_clock()+4000;
    pthread_mutex_unlock(&mode_lock);
}
extern int runtime_online_mode_public_input(const void *project);
static int lobby_back_input(const char *tag,const void *project,int pressed) {
    /* A submenu Back must still close the submenu. The tagged root can
     * receive input before its live project handle has been recorded. */
    if (!(tag && !strcmp(tag,"OCTR_PUBLIC_LOBBY")) && !runtime_online_mode_public_input(project)) return 0;
    /* Consume repeats too. A blocked input must never arm the leave marker
     * that distinguishes a deliberate Back from a genuine host disconnect. */
    if (runtime_online_mode_ranked_exit_locked()) return 1;
    if (pressed) ranked_guest_back_pressed();
    return 0;
}

static int vote_guard_locked(uint64_t room) {
    return room && room==vote_recovery_room && room==matchmaking_room &&
        confirmed_ranked && confirmed_room==room && !matchmaking_search && !entry_private &&
        !room_left_reported && !queue_abort_pending && !local_race_quitting &&
        left_room_pending==room && room_alive_gone!=room && check_clock()<vote_guard_until;
}

/* A short room can outlive the original handshake. */
static int vote_panel_locked(uint64_t room, uint64_t now) {
    if (vote_guard_locked(room)) return 1;
    if (room!=vote_recovery_room || !room || room==requeued_room) return 0;
    pthread_mutex_lock(&ranked_clock_lock);
    const int paused=ranked_clock_room==room && ranked_clock_at && now>=ranked_clock_at &&
        now-ranked_clock_at<3000 && ranked_clock_ready==-1 &&
        ranked_clock_players>0 && ranked_clock_players<=8;
    pthread_mutex_unlock(&ranked_clock_lock);
    return paused;
}
/* Suppress the GUI teardown of the old peer only during an authenticated
 * transfer. Actual room loss, Back, party return and gameplay win. */
int runtime_public_vote_keep_screen(void) {
    if (runtime_replay_race_active() || runtime_online_mode_race_running() ||
        runtime_room_mode_race_frozen()) return 0;
    pthread_mutex_lock(&mode_lock);
    const uint64_t room=matchmaking_room, now=check_clock();
    int keep=transfer_locked(room,now);
    pthread_mutex_unlock(&mode_lock);
    return keep;
}

/* The visual roster follows the server, separately from the game's native
 * peer list. Holding native player pointers here would prevent real joins. */
static int held_members_locked(uint64_t room,uint64_t now,uint64_t *ids,uint64_t *host) {
    if (!seated_ballot_locked(room,now)) return 0;
    const int hinted=vote_listener_hint && now<vote_listener_until && lobby_guest_current_locked(room);
    /* Release can arrive before this client's peer list is repopulated.
     * Keep the verified display rows through that gap only. */
    const int settling=room!=vote_recovery_room && now<vote_rows_until;
    if (vote_grid_committed || (!hinted && now>=vote_transport_until &&
        !vote_panel_locked(room,now) && !settling &&
        !(guest_recovery_locked(room) && !lobby_guest.bound))) return 0;
    /* A paused heartbeat can reach us before the replacement's document.
     * Only show the successor if already seated. Keep the real transport
     * untouched until a verified listener arrives. */
    const uint64_t previous=__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE);
    const uint64_t leader=hinted ? vote_listener_hint : previous;
    int seated=0;
    for (int i=0;i<8 && vote_member_ids[i];i++)
        if (vote_member_ids[i]==leader) seated=1;
    if (!seated) return 0;
    if (host) *host=leader;
    if (ids) ids[0]=leader;
    int count=1;
    for (int i=0;i<8 && vote_member_ids[i];i++) {
        const uint64_t id=vote_member_ids[i];
        if (id==leader || (hinted && id==previous)) continue;
        if (ids) ids[count]=id;
        ++count;
    }
    return count;
}
int runtime_public_vote_members(uint64_t *ids, uint64_t *host) {
    if (!ids || !host) return 0;
    *host=0;
    memset(ids,0,8*sizeof *ids);
    if (runtime_replay_race_active() || runtime_online_mode_race_running() ||
        runtime_room_mode_race_frozen()) return 0;
    pthread_mutex_lock(&mode_lock);
    const int count=held_members_locked(vote_room,check_clock(),ids,host);
    pthread_mutex_unlock(&mode_lock);
    return count;
}

/* Opening a new peer socket can precede the host roster by several frames.
 * Keep retry ownership until the successor appears, not just any old peer. */
static int lobby_has_successor(uint64_t pid) {
    void *manager=participants ? *participants : NULL;
    if (!manager) return runtime_online_mode_room_players()>1;
    void *list=ptr(manager,0x10);
    void **rows=list ? ptr(list,0x20) : NULL;
    int count=list ? *(int *)((char *)list+12) : 0;
    for (int i=0;rows && i<count && count<=8;i++) {
        uint64_t account=0;
        if (rows[i]) memcpy(&account,(char *)rows[i]+0xa8,sizeof account);
        if (account==pid) return 1;
    }
    return 0;
}

/* Both the timer and grid gate must stop immediately, even if the last
 * heartbeat still says GO. This helper never takes ranked_clock_lock. */
static int outstanding_transfer_locked(uint64_t room,uint64_t now) {
    return room && (room==vote_recovery_room || room==lobby_promotion.room ||
        (!lobby_guest.bound && guest_holding_locked(room)) ||
        (seated_ballot_locked(room,now) && (now<vote_transport_until ||
            (vote_listener_hint && now<vote_listener_until))));
}
int runtime_public_vote_recovering(void) {
    pthread_mutex_lock(&mode_lock);
    const uint64_t room=matchmaking_room;
    const int hold=room && confirmed_ranked && confirmed_room==room &&
        !matchmaking_search && !entry_private && room!=requeued_room &&
        __atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE)==room &&
        !__atomic_load_n(&room_left_reported,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&queue_abort_pending,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE) &&
        outstanding_transfer_locked(room,check_clock());
    pthread_mutex_unlock(&mode_lock);
    return hold;
}

/* The server's pending phase and the actual peer handshake use separate
 * budgets. A native join normally gives up after ~5s, sometimes silently.
 * Never restart a join with live native tasks or just because a frame ran. */
static int step_lobby_guest(uint64_t now) {
    const int racing=runtime_replay_race_active() || runtime_online_mode_race_running() ||
                     runtime_room_mode_race_frozen();
    pthread_mutex_lock(&mode_lock);
    struct LobbyGuest *g=&lobby_guest;
    const uint64_t room=g->room;
    if (!room) {
        pthread_mutex_unlock(&mode_lock);
        return 0;
    }
    if (racing || !lobby_guest_current_locked(room) ||
        (g->detached ? matchmaking_owner!=NULL : !g->owner || g->owner!=matchmaking_owner) ||
        __atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE)!=g->host) {
        clear_lobby_guest_locked();
        pthread_mutex_unlock(&mode_lock);
        return 0;
    }
    /* Poll before testing the deadline so late arrivals cannot lose their
     * seat between a busy manager frame and a freshly confirmed heartbeat.
     * Never interrupt a live peer which is still assembling its roster. */
    if (g->recovering && g->until<=now+3000 && g->until<g->limit &&
        renew_transfer_locked(room,g->host,now,g->limit,&g->until)) {
        g->prepare_attempts=0;
        g->prepare_retry_at=0;
    }
    void *manager=match_session_manager ? *match_session_manager : NULL;
    int busy=!manager || ptr(manager,0x18) || ptr(manager,0x20);
    unsigned char *owner=busy ? NULL : ptr(manager,0x10);
    int idle=g->ready && owner && (g->detached ? g->registered : owner==g->owner);
    int reconnect=0;
    void *session=idle ? ptr(manager,0x28) : NULL;
    void *connection=session ? ptr(session,0x10) : NULL;
    int role=0;
    if (connection) memcpy(&role,(unsigned char *)connection+0x118,sizeof role);
    void *peer=role==2 ? ptr(connection,0x110) : NULL;
    if (idle) {
        uint64_t current=0;
        memcpy(&current,owner+0x958,sizeof current);
        if (current!=room && (current || !g->ready->search || !native_join)) {
            clear_lobby_guest_locked();
            pthread_mutex_unlock(&mode_lock);
            return 0;
        }
        if (g->recovering && (now<vote_back_until || now<g->back_until)) {
            pthread_mutex_unlock(&mode_lock);
            return 0;
        }
        /* The JoinLobby adapter (a14890) and the four-argument join both
         * end at a17070. Its completion reuses manager+28 and the session's
         * +18 state. Calling either on the departing host's role-2 session
         * can admit a socket without ever exchanging lobby players.
         * Prepare the same clean local session that precedes a normal
         * guest join. This creates no matchmaking room and sends no search.
         * Only the verified successor may receive the actual join. */
        const int stale_guest=!g->attempts && current==room && role==2;
        const int inactive=role==0 && (!session || connection);
        if (g->recovering && !g->bound && !g->detached && now>=g->retry_at &&
            (stale_guest || inactive) && g->ready->search && native_join && native_start_match_host &&
            vote_recovery_room==room && now<g->until && g->prepare_attempts<2) {
            if (now<g->prepare_retry_at) {
                pthread_mutex_unlock(&mode_lock);
                return 1;
            }
            const int attempt=++g->prepare_attempts;
            g->prepare_retry_at=now+2000;
            pthread_mutex_unlock(&mode_lock);
            fprintf(stderr,"Ranked guest recovery: room %" PRIu64 " preparing fresh local session (%d)\n",room,attempt);
            native_start_match_host(manager);
            return 1;
        }
        /* A refused local preparation must not spin on the native
         * manager. Allow the final asynchronous task time to start, then
         * fall back to the original same-room join on an idle manager. */
        if (!g->attempts && g->prepare_attempts && role==2 &&
            now<g->prepare_retry_at && now<g->until) {
            pthread_mutex_unlock(&mode_lock);
            return 1;
        }
        reconnect=g->recovering && (!g->attempts || peer) && !g->detached &&
            current==room && role==2 && native_join_match_host && g->ready->search && native_join;
        if (g->detached) {
            matchmaking_owner=owner;
            if (confirmed_room==room) room_owner=owner;
            g->owner=owner;
            g->detached=g->registered=0;
        }
        if (g->bound) {
            if (peer && current==room && lobby_has_successor(g->host)) {
                const int show=g->menu_returned && now>=g->retry_screen_at &&
                    now>=g->back_until && g->owner==matchmaking_owner && !busy;
                if (show) {
                    g->retry_screen_at=now+1500;
                    g->menu_returned=0;
                }
                /* Do not pause a resumed timer for the extra safety window.
                 * Native may still retire the replacement on a late timeout. */
                if ((vote_recovery_room!=room && now>=g->stable_until) || now>=g->until)
                    clear_lobby_guest_locked();
                pthread_mutex_unlock(&mode_lock);
                if (show && !runtime_online_mode_matchmaking_screen() &&
                    !runtime_online_mode_open_matchmaking_room()) {
                    /* The replacement GUI manager can still be busy for
                     * a frame. Retry on the same bounded ticket only. */
                    pthread_mutex_lock(&mode_lock);
                    if (g->retry_screen_at==now+1500 && g->owner==owner &&
                        guest_recovery_locked(room) && now>=g->back_until)
                        g->menu_returned=1;
                    pthread_mutex_unlock(&mode_lock);
                }
                return 0;
            }
            g->bound=0;
            g->fallback=1;
            /* A transient CPlayer removal does not make the live peer
             * obsolete. Keep its proof of renewal until it actually drains. */
            if (g->retry_at<now+2000) g->retry_at=now+2000;
            if (!peer) g->drained=1;
        }
        /* The preparation's local session has no upstream peer. Its
         * absence is not a transport failure during the first join. */
        if (g->attempts && !peer && (g->previous_peer || g->awaiting_roster || !g->prepare_attempts)) {
            g->drained=1;
            g->awaiting_roster=0;
        }
        const int fresh=g->attempts && peer && current==room &&
            (connection!=g->previous || peer!=g->previous_peer || g->drained);
        if (fresh && g->recovering && !lobby_has_successor(g->host)) {
            /* A new peer can be alive several seconds before its first
             * CPlayer update. Replaying JoinLobby here destroys that peer.
             * The seat can renew for longer than this particular peer.
             * Retry a silent peer once its own handshake window runs out. */
            if (!g->awaiting_roster) {
                g->fallback=0; /* Discard an old fallback that preceded this fresh peer. */
                fprintf(stderr,"Ranked guest recovery: room %" PRIu64 " waiting for roster on live peer\n",room);
            }
            g->awaiting_roster=1;
            if (now<g->until && now<g->roster_deadline && (!g->fallback || now<g->idle_retry_at)) {
                pthread_mutex_unlock(&mode_lock);
                return 0;
            }
        } else if (fresh) {
            fprintf(stderr,"Matchmaking: room %" PRIu64 " lobby guest reconnected to pid=%" PRIu64
                    " after %d join(s)\n",room,g->host,g->attempts);
            if (g->recovering) {
                g->bound=1;
                g->awaiting_roster=0;
                g->stable_until=now+10000;
                g->fallback=0;
            } else clear_lobby_guest_locked();
            pthread_mutex_unlock(&mode_lock);
            return 1;
        }
    }
    if (g->bound && now>=g->until) {
        clear_lobby_guest_locked();
        pthread_mutex_unlock(&mode_lock);
        return 0;
    }
    if (now>=g->until) {
        fprintf(stderr,"Matchmaking: room %" PRIu64 " lobby guest timed out after %d join(s)"
                " ready=%d busy=%d role=%d owner=%d prepared=%d peer=%d waiting_roster=%d fallback=%d\n",
                room,g->attempts,!!g->ready,busy,role,!!idle,g->prepare_attempts,!!peer,g->awaiting_roster,g->fallback);
        const int admitted=lobby_join_search && native_join;
        clear_lobby_guest_locked();
        pthread_mutex_unlock(&mode_lock);
        /* Never strand a real player looking at cached tracks in a dead session. */
        if (admitted) {
            runtime_public_itemless_abort_queue();
            notify_room_left_via("guest_timeout");
            notice("Could not reach the new lobby host. Please rejoin matchmaking.");
        }
        return admitted;
    }
    const int full=!reconnect && g->ready && g->ready->search && native_join;
    const int drained=g->recovering && g->drained && !peer;
    if (!idle || (g->recovering && role==0) || (!full && (!native_join_match_host || role==1)) ||
        (session && !connection) || g->attempts>=(g->recovering ? (g->limit ? 34 : 5) : 3) ||
        (g->attempts && now<((g->fallback || drained) ? g->retry_at : g->idle_retry_at))) {
        pthread_mutex_unlock(&mode_lock);
        return 1;
    }
    /* Native callbacks can synchronously retire or replace the owner. */
    const unsigned hn=g->ready->host_len, bn=g->ready->backend_len;
    const uint64_t search=g->ready->search;
    const size_t bytes=(size_t)hn+bn+2;
    char *docs=malloc(bytes);
    if (!docs) {
        pthread_mutex_unlock(&mode_lock);
        return 1;
    }
    memcpy(docs,g->ready->docs,bytes);
    const char *backend=docs+hn+1;
    g->previous=connection;
    g->previous_peer=peer;
    g->drained=g->fallback=g->awaiting_roster=0;
    /* The ranked transport can briefly show an idle manager with no
     * upstream socket while the previous native join is still completing.
     * Give it the handshake plus a relay round trip before ANY retry. */
    g->retry_at=now+(g->recovering ? 9000 : 2000);
    g->idle_retry_at=g->recovering ? g->retry_at : now+6500;
    g->roster_deadline=now+VOTE_RENEW_MS;
    g->held_leave=0;
    int attempt=++g->attempts;
    pthread_mutex_unlock(&mode_lock);
    fprintf(stderr,"Matchmaking: room %" PRIu64 " guest joining lobby successor (join %d, role=%d, full=%d)\n",
            room,attempt,role,full);
    if (full) native_join(owner,search,room,docs,hn,backend,bn);
    else native_join_match_host(owner,room,docs,backend);
    free(docs);
    return 1;
}

/* Fresh searches already own a native host session. A solo survivor was a guest
 * and can be selected as the next host without another native startSearch. */
static void update_lobby_connection(void) {
    if (step_lobby_promotion(check_clock())) return;
    if (step_lobby_guest(check_clock())) return;
    void *start = NULL, *owner = NULL, *join_owner = NULL;
    struct PendingLobbyCreate *ready = NULL, *join = NULL;
    pthread_mutex_lock(&mode_lock);
    void *join_manager=pending_lobby_join && match_session_manager ? *match_session_manager : NULL;
    if (pending_lobby_join && join_manager && !ptr(join_manager,0x18) && !ptr(join_manager,0x20)) {
        join=pending_lobby_join;
        pending_lobby_join=NULL;
        if (join->room==matchmaking_room) join_owner=matchmaking_owner;
    }
    if (__atomic_load_n(&awaiting_public_peer,__ATOMIC_RELAXED) && runtime_online_mode_room_players() > 1) {
        __atomic_store_n(&awaiting_public_peer,0,__ATOMIC_RELEASE);
        if (!waiting_for_opponent) public_search_since = 0;
    }
    if (prepare_requeue_host && native_start_match_host && match_session_manager && *match_session_manager) {
        void *manager = *match_session_manager;
        void *session = ptr(manager,0x28);
        void *connection = session ? ptr(session,0x10) : NULL;
        uint64_t now = check_clock();
        if (!ptr(manager,0x18) && !ptr(manager,0x20)) {
            if (connection && *(int *)((char *)connection+0x118)==1) {
                prepare_requeue_host = 0;
                ready = pending_lobby_create;
                pending_lobby_create = NULL;
                if (ready && ready->room == matchmaking_room) owner = matchmaking_owner;
            }
            else if ((!session || connection) && now >= lobby_host_retry_at) {
                start = manager;
                lobby_host_retry_at = now + 1000;
            }
        }
    }
    pthread_mutex_unlock(&mode_lock);
    if (join_owner) {
        fprintf(stderr,"Matchmaking: native session ready for deferred join room=%" PRIu64 "\n",join->room);
        native_join(join_owner,join->search,join->room,join->docs,join->host_len,
                    join->docs+join->host_len+1,join->backend_len);
    }
    free(join);
    if (start) native_start_match_host(start);
    if (owner) {
        fprintf(stderr,"Matchmaking: native host ready for Public rematch room=%" PRIu64 "\n",ready->room);
        native_create(owner,ready->search,ready->room,ready->version,ready->docs,ready->host_len,
                      ready->docs + ready->host_len + 1,ready->backend_len);
    }
    free(ready);
}

/* A focus return is not a command to leave. Most transfers never unload
 * the public panel. If native replaced the project, use only the live
 * manager on the game thread, without invoking startSearch. */
static void restore_vote_screen(void) {
    pthread_mutex_lock(&mode_lock);
    const uint64_t now=check_clock(), room=matchmaking_room;
    const int show=vote_restore_screen && now>=vote_restore_after && transfer_locked(room,now);
    if (show) {
        vote_restore_screen=0;
        vote_restore_after=now+1500;
    }
    pthread_mutex_unlock(&mode_lock);
    if (!show || runtime_replay_race_active() || runtime_online_mode_race_running() ||
        runtime_room_mode_race_frozen() || runtime_online_mode_matchmaking_screen() ||
        runtime_online_mode_open_matchmaking_room()) return;
    pthread_mutex_lock(&mode_lock);
    if (matchmaking_room==room && transfer_locked(room,check_clock())) vote_restore_screen=1;
    pthread_mutex_unlock(&mode_lock);
}

static void check_found_room_alive(void) {
    pthread_mutex_lock(&mode_lock);
    const uint64_t room = matchmaking_room;
    pthread_mutex_unlock(&mode_lock);
    const uint64_t gone = __atomic_exchange_n(&room_alive_gone, 0, __ATOMIC_SEQ_CST);
    const uint64_t now = check_clock();
    {   /* the countdown clock's queries (20/11: a host went 20 s without an answer): the room this game
         * asks about when it changes, and a query still running after 3 s */
        static uint64_t logged_room = UINT64_MAX, busy_logged_at;
        if (room != logged_room) {
            logged_room = room;
            printf("Ranked clock: asking about room %llu (host %d)\n", (unsigned long long)room, runtime_room_mode_following() ? 0 : 1);
        }
        if (__atomic_load_n(&room_alive_busy, __ATOMIC_SEQ_CST) && now > room_alive_after + 2000 &&
            now - busy_logged_at > 3000) {
            busy_logged_at = now;
            printf("Ranked clock: room %llu query still running %llu ms after it started\n", (unsigned long long)room,
                   (unsigned long long)(now - (room_alive_after - 1000)));
        }
    }
    if (gone != room) poll_room_alive(room, now);
    if (!room || gone != room) return;   /* an answer about an older room is dropped */
    /* The server dissolved this found room (short-handed / room-short from another player).
     * Tell every client still in the found room before dumping them back to ModeSelect, so no
     * player is left confused on the unranked screen without a notice. Ranked only: classic
     * rooms dissolve for other reasons and keep their own flow. */
    pthread_mutex_lock(&mode_lock);
    const int ranked = confirmed_ranked || joined_ranked || search_is_ranked;
    pthread_mutex_unlock(&mode_lock);
    if (ranked) notice("Not enough players to start Ranked. Back to queue.");
    fprintf(stderr, "Public matchmaking: found room %llu gone, returning to ModeSelect\n",
            (unsigned long long)room);
    runtime_public_itemless_abort_queue();
}

static void ranked_preflight(void);
static int party_member_ids(char *ids, size_t size);

void runtime_public_itemless_update(void) {
    members_tick();
    ranked_preflight();
    runtime_party_server_tick(); /* poll owner changes on lobby frames; race frames use note_frame */
    runtime_public_itemless_kicked_tick();
    update_lobby_connection();
    restore_vote_screen();
    update_search_clock();
    pthread_mutex_lock(&mode_lock);
    const int returned=party_return_check==2;
    if (returned) party_return_check=0;
    pthread_mutex_unlock(&mode_lock);
    if (returned) { return_to_party_menu(); return; }
    check_found_room_alive();
    do_queue_abort();
    /* the content notice was dismissed: out of the refused search, back to the lobby (start_search) */
    if (__atomic_load_n(&content_return, __ATOMIC_SEQ_CST) == 2) {
        __atomic_store_n(&content_return, 0, __ATOMIC_SEQ_CST);
        fprintf(stderr, "Public ITEMLESS: content notice dismissed: back to the lobby\n");
        if (network_manager && *network_manager) {
            native_stop_matchmaking(*network_manager);
            native_return_to_lobby();
        }
        return;
    }
    pthread_mutex_lock(&mode_lock);
    const int ranked=confirmed_ranked || (matchmaking_search && ranked_selected);
    const int leave_room=confirmed_ranked!=0;
    pthread_mutex_unlock(&mode_lock);
    if (ranked && ranked_party_size()>4) {
        pthread_mutex_lock(&mode_lock);search_timeout_pending=2;pthread_mutex_unlock(&mode_lock);
    }
    pthread_mutex_lock(&mode_lock);
    const int cancelled=search_timeout_pending;
    pthread_mutex_unlock(&mode_lock);
    if (cancelled) {
        /* Followers wait for the host's native party notification instead of leaving independently. */
        if (runtime_room_mode_following()) return;
        const int timeout_return = cancelled == 1;
        if (timeout_return) __atomic_store_n(&queue_return_pending,1,__ATOMIC_SEQ_CST);
        if (runtime_online_mode_matchmaking_cancel(leave_room)) {
            runtime_public_itemless_reset();
            runtime_public_itemless_party_ready();
            if (cancelled==2 && !runtime_room_mode_following())
                notice("Ranked supports at most 4 party members. Ranked was cancelled because another player joined. Your party stays together; use Public Matchmaking for up to 8.");
        } else if (timeout_return) {
            __atomic_store_n(&queue_return_pending,0,__ATOMIC_SEQ_CST);
        }
        return;
    }
    char message[sizeof rejection];
    pthread_mutex_lock(&mode_lock);
    memcpy(message, rejection, sizeof message);
    rejection[0] = 0;
    pthread_mutex_unlock(&mode_lock);
    if (!message[0]) return;
    /* Unwind the native search task before cancelling it and notifying party peers. */
    if (network_manager && *network_manager) {
        native_stop_matchmaking(*network_manager);
        native_return_to_lobby();
    }
    notice(message);
}

static uint64_t nonce(void) {
    uint64_t value = 0;
#ifdef _WIN32
    if (compat_random(&value, sizeof value)) return 0;
#else
    if (getrandom(&value, sizeof value, 0) != sizeof value) return 0;
#endif
    return value;
}

int runtime_public_itemless_announce(void) {
    if (!itemless_client_available()) return 0;
    const char *name = runtime_np_get_online_name();
    if (!name || !*name) return 0;
    pthread_mutex_lock(&mode_lock);
    if (!registration_nonce) registration_nonce = nonce();
    uint64_t token = registration_nonce;
    pthread_mutex_unlock(&mode_lock);
    if (!token) return 0;
    char target[512], body[128];
    snprintf(target, sizeof target, "/ryunet/itemless-client?name=%s&version=1&nonce=%016" PRIx64 "&cup=1&teams=1&difficulty=1&collision_rules=1&ranked=2&release=%s&device=%s", name, token, SACREDFIRE_RELEASE, ranked_device());
    int status = runtime_ryunet_request("POST", target, body, sizeof body);
    int accepted = status == 200 && !strcmp(body, "ok");
    pthread_mutex_lock(&mode_lock);
    if (accepted && registration_nonce == token) allow_party = 1;
    pthread_mutex_unlock(&mode_lock);
    return accepted;
}

/* Only immutable request text crosses to the HTTP worker. Native roster/UI
 * access stays on the game thread; exact roster+feature keys prevent reuse. */
static pthread_mutex_t check_lock=PTHREAD_MUTEX_INITIALIZER;
static char check_key[512], check_body[512];
static int check_running, check_done, check_status;
static uint64_t check_until, check_generation;
struct CheckRequest { uint64_t generation; char key[512]; };
static uint64_t check_clock(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}
#define PRIVATE_CHECK_MS 45000u   /* how long entering a room waits for the server's checks (defer_private) */
#define CHECK_RETRY_MS 30000u     /* no new try after this: the answer would come after the room's wait */

static void *check_worker(void *arg) {
    struct CheckRequest *request=arg;
    char *key=request->key, body[512]="";
    const uint64_t started=check_clock();
    /* A request that failed (no answer, the lobby connection not back yet: 409 "connect first", a 5xx) is tried
     * again twice, 1.5 s apart; every failure is logged with the server's answer (02/12: "Cannot verify Ranked server
     * and party compatibility" after switching Ranked mode, with nothing in the log to say why). */
    int status=0;
    for (int attempt=0; attempt<3; ++attempt) {
        if (attempt) {
            if (check_clock()-started >= CHECK_RETRY_MS) break;
            struct timespec pause={1,500000000}; nanosleep(&pause,NULL);
        }
        body[0]=0;
        const int announced=runtime_public_itemless_announce();
        status=announced ? runtime_ryunet_request("GET",key,body,sizeof body) : 0;
        if (status==200 || (announced && status>=400 && status<500 && status!=409)) break;
        if (announced && status==409 && strcmp(body,"connect first")) break;   /* a real refusal: its text is shown */
        fprintf(stderr,"Compatibility check: attempt %d failed (%s, status %d \"%.120s\")\n",attempt+1,
                announced ? "check" : "registration",status,body);
    }
    if (status!=200) fprintf(stderr,"Compatibility check: %.160s -> status %d \"%.160s\"\n",key,status,body);
    pthread_mutex_lock(&check_lock);
    if (request->generation == __atomic_load_n(&session_generation, __ATOMIC_SEQ_CST) &&
        request->generation == check_generation && !strcmp(key,check_key)) {
        check_status=status; memcpy(check_body,body,sizeof body);
        check_done=1; check_until=check_clock()+5000;
    }
    check_running=0;
    pthread_mutex_unlock(&check_lock);
    free(request); return NULL;
}
/* -1 means pending: never wait for a network operation on the game thread. */
static int compatibility_check(const char *target,char *body,size_t size) {
    pthread_mutex_lock(&check_lock);
    uint64_t generation=__atomic_load_n(&session_generation, __ATOMIC_SEQ_CST);
    if (check_generation != generation || strcmp(check_key,target)) {
        check_generation=generation;
        snprintf(check_key,sizeof check_key,"%s",target); check_done=0;
    }
    int result=-1;
    if (check_done && check_clock()<check_until) {
        result=check_status; snprintf(body,size,"%s",check_body);
    } else if (!check_running) {
        struct CheckRequest *request=malloc(sizeof *request); pthread_t worker;
        if (request) { request->generation=generation; snprintf(request->key,sizeof request->key,"%s",target); }
        check_done=0; check_running=1;
        if (!request || pthread_create(&worker,NULL,check_worker,request)) {
            free(request); check_running=0; result=0;
        } else pthread_detach(worker);
    }
    pthread_mutex_unlock(&check_lock);
    return result;
}

static int ranked_party_check(const char *doc) {
    const char *members = runtime_json_field(doc, "members");
    char ids[192], target[512], body[512];
    size_t n = 0;
    if (!members || *members++ != '[') return 0;
    while (*members && *members != ']') {
        if (isdigit((unsigned char)*members) || *members == ',') {
            if (n + 1 >= sizeof ids) return 0;
            ids[n++] = *members;
        } else if (!isspace((unsigned char)*members)) return 0;
        ++members;
    }
    ids[n] = 0;
    const char *name = runtime_np_get_online_name();
    if (*members != ']' || !n || !name) return 0;
    snprintf(target, sizeof target, "/ryunet/ranked-party?name=%s&members=%s&mode=%d", name, ids, selected);
    /* No wait here: this runs on the game's thread, inside startSearch. The 50 ms poll loop that
     * used to wait for the answer froze the frame where Play started the search for 1.5 s
     * (log 20/11 13:03: 1522/1623/1521 ms, guest CPU 3-4 ms). ranked_preflight keeps the answer
     * cached while the lobby is open, so the press normally finds it here. */
    const int status = compatibility_check(target, body, sizeof body);
    if (status == -1) return -1;
    if (status != 200 || strcmp(body, "ok")) {
        reject_search(status == 409 ? body : "Cannot verify Ranked server and party compatibility. Please retry.");
        return 0;
    }
    return 1;
}

/* Keep the Ranked party answer warm while Ranked is the chosen mode, from the ModeSelect screen
 * on. The check only runs on a thread of its own; startSearch reads whatever answer is there and
 * otherwise lets the server's own startSearch validate the party. */
static void ranked_preflight(void) {
    if (!ranked_selected || matchmaking_search || confirmed_ranked) return;
    if (runtime_public_match_active() || !itemless_client_available()) return;
    char body[512], target[512], ids[192];
    const char *name = runtime_np_get_online_name();
    if (!name || !*name || !party_member_ids(ids, sizeof ids)) return;
    snprintf(target, sizeof target, "/ryunet/ranked-party?name=%s&members=%s&mode=%d",
             name, ids, selected);
    /* This cache holds one key. Warming the previous search too would
     * discard this roster's answer every frame after switching parties or modes. */
    (void)compatibility_check(target, body, sizeof body);
}

/* Check before private Ready/Start can run its VSC side effects.
 * Read the same participant IDs used by the native manager. */
static _Thread_local const char *dispatch_approved_party;
static _Thread_local char checked_party[512];
/* The account ids the native search document carries: the primary local account, then the party's
 * remote members (a5d286 / a5d329 / a5d51e). The login gate and the Ranked party check key on
 * this same list, so both build it here. */
static int party_member_ids(char *ids, size_t size) {
    ids[0] = 0;
    void *manager = participants ? *participants : NULL;
    void *list = manager ? *(void **)((char *)manager + 0x10) : NULL;
    int count = list ? *(int *)((char *)list + 0xc) : 0;
    void **items = list ? *(void ***)((char *)list + 0x20) : NULL;
    uint64_t seen[8];
    int total = 0;
    size_t length = 0;
    if (!items || count < 1 || count > 8) return 0;
    /* Native search constructor (a5d286) takes the primary local account. */
    for (int i = 0; i < count; ++i) {
        if (!items[i]) return 0;
        unsigned kind;
        memcpy(&kind, (char *)items[i] + 0x20, sizeof kind);
        if (kind > 7) continue;
        memcpy(&seen[total++], (char *)items[i] + 0xa8, sizeof seen[0]);
        break;
    }
    if (!total || !seen[0]) return 0;
    /* a5d329 / a5d51e append remote party accounts, not local participants. */
    void *party = party_manager ? *party_manager : NULL;
    void *roster = party ? *(void **)((char *)party + 0x30) : NULL;
    int remote_count = roster ? *(int *)((char *)roster + 0xc) : -1;
    void **remote = roster ? *(void ***)((char *)roster + 0x20) : NULL;
    if (remote_count < 0 || remote_count > 8 || (remote_count && !remote)) return 0;
    for (int i = 0; i < remote_count; ++i) {
        if (!remote[i]) return 0;
        if (*((unsigned char *)remote[i] + 0x2c)) continue;
        uint64_t pid;
        memcpy(&pid, (char *)remote[i] + 0x18, sizeof pid);
        if (!pid || total == 8) return 0;
        for (int j = 0; j < total; ++j) if (seen[j] == pid) return 0;
        seen[total++] = pid;
    }
    for (int i = 0; i < total; ++i)
        length += (size_t)snprintf(ids + length, size - length,
                                  "%s%" PRIu64, i ? "," : "", seen[i]);
    return length < size;
}

static int early_party_check(const char *feature, int notify) {
    char ids[192] = "", target[512], body[512] = "";
    checked_party[0]=0;
    const char *online_name=runtime_np_get_online_name();
    int total = 1;
    if (!itemless_client_available() || !online_name || !*online_name ||
        !party_member_ids(ids, sizeof ids))
        goto unavailable;
    for (const char *at = ids; *at; ++at) if (*at == ',') ++total;
    if (notify) fprintf(stderr, "ITEMLESS: pre-transition roster members=%s local=1 remote=%d\n", ids, total-1);
    if (feature)
        snprintf(target, sizeof target, "/ryunet/private-party?name=%s&feature=%s&release=%s&members=%s",
                 online_name, feature, SACREDFIRE_RELEASE, ids);
    else
        snprintf(target, sizeof target, "/ryunet/itemless-party?name=%s&members=%s",
                 online_name, ids);
    snprintf(checked_party, sizeof checked_party, "%s", target);
    if (dispatch_approved_party && !strcmp(dispatch_approved_party, target)) return 1;
    int status = compatibility_check(target, body, sizeof body);
    if (status == 200 && !strcmp(body, feature ? "ok-private-release:" SACREDFIRE_RELEASE : "ok")) {
        if (notify) fprintf(stderr, "ITEMLESS: pre-transition gate accepted %d party members\n", total);
        return 1;
    }
    if (status == -1) return -1;
    /* a server from before these two (400) cannot answer: the race starts as it did then */
    if (status == 400 && feature && (!strcmp(feature, "warped") || !strcmp(feature, "track"))) return 1;
    if (notify) notice(status == 409 ? body : "Cannot verify party compatibility. Please retry before starting this race.");
    return 0;
unavailable:
    if (notify) notice("Cannot verify party compatibility. Please retry before starting this race.");
    return 0;
}

static int ranked_lobby_check(int notify) {
    char ids[192], body[512] = "";
    const char *name = runtime_np_get_online_name();
    checked_party[0] = 0;
    if (!name || !*name || !party_member_ids(ids, sizeof ids)) {
        if (notify) notice("Cannot verify Ranked server and party compatibility. Please retry.");
        return 0;
    }
    snprintf(checked_party, sizeof checked_party,
             "/ryunet/ranked-party?name=%s&members=%s&mode=%d", name, ids, selected);
    const int status = compatibility_check(checked_party, body, sizeof body);
    if (status == -1) return -1;
    if (status == 200 && !strcmp(body, "ok")) return 1;
    if (notify) notice(status == 409 ? body : "Cannot verify Ranked server and party compatibility. Please retry.");
    return 0;
}

static const char *private_feature(void) {
    const int difficulty = runtime_private_difficulty_modified();
    if (runtime_online_mode_private_cup()) return difficulty ? "cup,difficulty" : "cup";
    if (runtime_online_mode_private_teams()) return difficulty ? "teams,difficulty" : "teams";
    if (difficulty) return "difficulty";
    if (runtime_speed_mode_enabled()) return "itemless";
    /* the host's: a guest's own look at it says nothing about the room */
    if (runtime_room_mode_following()) return NULL;
    return runtime_crossworld_mode_enabled() ? "warped" : runtime_online_mode_private_newer_track() ? "track" : NULL;
}

/* Recheck at native Start as well: the roster can change in team selection. */
int runtime_private_party_check(void) {
    if (!runtime_online_mode_in_private()) return 1;
    const char *feature = private_feature();
    if (!feature && !runtime_speed_mode_enabled()) return 1;
    return early_party_check(feature,1);
}

/* Native handles track object lifetime; never retain a raw UI pointer across frames.
 * FocusInputPressed is 0x28 bytes: sender handle at +0x10, signal at +0x18. */
struct GuiFocusInputEvent {
    void *vtable;
    uint64_t flags;
    void *sender;
    unsigned signal;
    unsigned char tail[12];
};
static void *(ABI *native_deferred_event_create)(void *, void *, int);
static void (ABI *native_deferred_event_release)(void *);
static struct PendingPrivate {
    void *target;
    struct GuiFocusInputEvent *event;
    void (ABI *resume)(void *);
    uint64_t generation, deadline;
    int ranked;
    char party[512];
} pending_private;

static void release_handle(void **slot) {
    void *handle=*slot;
    if (!handle) return;
    unsigned before=__atomic_fetch_sub((unsigned *)handle,1,__ATOMIC_SEQ_CST);
    if ((before & 0xffff) == ((before & 0x90000000) ? 3u : 2u)) native_destroy_handle(slot);
    *slot=NULL;
}
static void *resolve_private_target(void **slot) {
    for (int depth=0; depth<16 && *slot; ++depth) {
        unsigned flags=*(unsigned *)*slot;
        if (flags & 0x10000000) native_resolve_handle(slot);
        if (!*slot) return NULL;
        flags=*(unsigned *)*slot;
        void *object=*(void **)((char *)*slot+0x28);
        if (!(flags & 0x20000000) || !object) return object;
        slot=(void **)((char *)object+0x10);
    }
    return NULL;
}
static void clear_private_pending(void) {
    struct PendingPrivate cancelled=pending_private;
    memset(&pending_private,0,sizeof pending_private);
    release_handle(&cancelled.target);
    if (cancelled.event) native_deferred_event_release(cancelled.event);
}
void runtime_private_party_cancel(void) { clear_private_pending(); }

static void defer_private(void *self, void *event, void (ABI *resume)(void *)) {
    if (pending_private.target) return; /* Repeated confirm must not restart the deadline. */
    if (!native_make_handle || !checked_party[0]) return;
    native_make_handle(&pending_private.target,self);
    if (!pending_private.target) {
        notice("Cannot prepare the compatibility check. Please try again.");
        return;
    }
    if (event) {
        typedef void *(ABI *EventType)(void *);
        EventType type = (*(EventType **)event)[0];
        pending_private.event = native_deferred_event_create(type(event), NULL, 0);
        if (!pending_private.event) {
            clear_private_pending();
            notice("Cannot prepare the compatibility check. Please try again.");
            return;
        }
        /* Keep the factory-owned identity; only copy the input payload. */
        memcpy(&pending_private.event->sender, (char *)event + 0x10,
               sizeof *pending_private.event - 0x10);
        void *sender=pending_private.event->sender;
        if (sender) __atomic_fetch_add((unsigned *)sender,1,__ATOMIC_SEQ_CST);
    }
    pending_private.resume=resume;
    pending_private.generation=__atomic_load_n(&session_generation,__ATOMIC_SEQ_CST);
    /* 45 s (12/12: 15 were too few for a player whose connection drops packets: each try can wait 8 s per form
     * of the request, runtime_http.c, and check_worker tries three times; "Ranked status check timed out" was common) */
    pending_private.deadline=check_clock()+PRIVATE_CHECK_MS;
    snprintf(pending_private.party,sizeof pending_private.party,"%s",checked_party);
    fputs("Lobby entry: waiting for server check\n",stderr);
}
void runtime_private_party_defer_start(void *self, void (ABI *resume)(void *)) {
    defer_private(self,NULL,resume);
}

/* Cancel only the automatic search after an abort. A new, approved public
 * Go to Lobby press must reach start_search even if native never retried. */
static void dispatch_lobby_event(void *self,void *event,int go_to_lobby) {
    if (go_to_lobby && !__atomic_load_n(&queue_abort_pending,__ATOMIC_SEQ_CST))
        __atomic_store_n(&suppress_search_until,0,__ATOMIC_SEQ_CST);
    native_placeable_event(self,event);
}

/* Returns 1 after dispatch: callers must not touch the old scene afterward. */
int runtime_private_party_update(void) {
    const char *feature=runtime_online_mode_in_private() ? private_feature() : NULL;
    if (!pending_private.ranked && !feature) { clear_private_pending(); return 0; }
    if (!pending_private.target) { (void)early_party_check(feature,0); return 0; }
    void *target=resolve_private_target(&pending_private.target);
    if (!target || pending_private.generation != __atomic_load_n(&session_generation,__ATOMIC_SEQ_CST)) {
        clear_private_pending(); return 0;
    }
    if (pending_private.ranked && (!ranked_selected || runtime_online_mode_in_private())) {
        clear_private_pending(); return 0;
    }
    int status=pending_private.ranked ? runtime_ranked_status(0) : early_party_check(feature,0);
    if (!pending_private.ranked && strcmp(pending_private.party,checked_party)) { clear_private_pending(); return 0; }
    if (status == -1 && check_clock()<pending_private.deadline) return 0;
    if (status != 1) {
        const int ranked = pending_private.ranked;
        clear_private_pending();
        if (status == -1) notice(ranked ? "Ranked status check timed out. Please try again." :
            "Player compatibility check timed out. Please try again.");
        else if (feature) (void)early_party_check(feature,1);
        return 0;
    }
    if (pending_private.ranked && (runtime_ranked_account() == 0 || runtime_ranked_ban(NULL, 0, NULL) ||
                                   !strcmp(runtime_online_content(), "modified"))) {
        clear_private_pending();
        if (ranked_account_allowed()) (void)public_content_allowed();     /* the notice */
        return 0;
    }
    if (pending_private.ranked) {
        status = ranked_lobby_check(1);
        if (status == -1 && check_clock() < pending_private.deadline) return 0;
        if (status != 1) {
            clear_private_pending();
            if (status == -1) notice("Ranked status check timed out. Please try again.");
            return 0;
        }
    }
    struct PendingPrivate ready=pending_private;
    memset(&pending_private,0,sizeof pending_private);
    const char *previous=dispatch_approved_party;
    dispatch_approved_party=ready.ranked ? previous : ready.party;
    if (ready.resume) ready.resume(target);
    else dispatch_lobby_event(target,ready.event,ready.ranked);
    dispatch_approved_party=previous;
    release_handle(&ready.target);
    if (ready.event) native_deferred_event_release(ready.event);
    return 1;
}

static const char *meta_name(void *object) {
    if (!object) return NULL;
    typedef void *(ABI *GetType)(void *);
    GetType type = (*(GetType **)object)[0];
    void *meta = type(object);
    return meta ? *(const char **)((char *)meta + 0x10) : NULL;
}
static const char *vsc_graph_name(void *item) {
    const char *name = meta_name(item);
    if (name && !strcmp(name, "igGuiVscBehavior")) {
        void *graph = *(void **)((char *)item + 0x20);
        name = graph ? *(const char **)((char *)graph + 0x10) : NULL;
    }
    return name;
}
/* The navigation item resolves the shared prefab's label placeable at +0xf0 ('Text_LevelListName',
 * the RNEX reference); the button's own tree has no children (the visuals live in the shared
 * comp instance). Set the label on it and on the focused variant inside the same comp. */
static void menu_text_walk(void *node, int depth, const char *label) {
    if (!node || depth > 8) return;
    const char *name = *(const char **)((char *)node + 0x28);
    if (name && (!strcmp(name, "[LevelListName]") ||
                 !strcmp(name, "LevelListName_focused")))
        runtime_online_mode_set_text(node, label);
    void *list = *(void **)((char *)node + 0x48);
    int count = list ? *(int *)((char *)list + 0xc) : 0;
    void **children = list ? *(void ***)((char *)list + 0x20) : NULL;
    for (int i = 0; children && i < count && i < 40; ++i)
        menu_text_walk(children[i], depth + 1, label);
}
static void menu_label(void *button, const char *label) {
    void *list = *(void **)((char *)button + 0xe8);
    int count = list ? *(int *)((char *)list + 0xc) : 0;
    void **items = list ? *(void ***)((char *)list + 0x20) : NULL;
    for (int i = 0; items && i < count && i < 16; ++i) {
        const char *name = meta_name(items[i]);
        if (!name || strcmp(name, "CGuiBehaviorOctaneNavigationItem")) continue;
        void *text = *(void **)((char *)items[i] + 0xf0);
        if (!text) continue;
        menu_text_walk(text, 0, label);
        menu_text_walk(*(void **)((char *)text + 0x40), 0, label);
    }
}

static void ranked_gate_walk(void *node, int ranked, int state, int depth) {
    if (!node || depth > 12) return;
    void *list = *(void **)((char *)node + 0xe8);
    int count = list ? *(int *)((char *)list + 0xc) : 0;
    void **items = list ? *(void ***)((char *)list + 0x20) : NULL;
    for (int i = 0; items && i < count && i < 32; ++i) {
        const char *name = vsc_graph_name(items[i]);
        if (!name || strcmp(name, "Scripts.Graph.Octane_Lobby_ModeSelect_GoToLobbyButton")) continue;
        /* Keep focus/navigation available; only Confirm is gated. */
        const float alpha = ranked && state != 1 ? 0.45f : 1.0f;
        memcpy((char *)node + 0xe0, &alpha, sizeof alpha);
        if (ranked)
            menu_label(node, "GO TO LOBBY");
    }
    list = *(void **)((char *)node + 0x48);
    count = list ? *(int *)((char *)list + 0xc) : 0;
    items = list ? *(void ***)((char *)list + 0x20) : NULL;
    for (int i = 0; items && i < count && i < 64; ++i)
        ranked_gate_walk(items[i], ranked, state, depth + 1);
}

void runtime_ranked_gate_update(void *root, int ranked) {
    int state = ranked ? runtime_ranked_status(0) : 1;
    if (ranked && state == 1 && (runtime_ranked_account() == 0 || runtime_ranked_ban(NULL, 0, NULL)))
        state = 0;   /* no linked account, or banned from Ranked: dimmed */
    ranked_gate_walk(root, ranked, state, 0);
}

/* BB_GUI_DUMP=1: print the whole placeable tree above the ranked button: children tables and
 * sibling chains from the topmost ancestor, with names, sprite textures and behavior graphs. */
static void *gui_seen[4096];
static int gui_seen_count;
static int gui_seen_add(void *node) {
    for (int i = 0; i < gui_seen_count; ++i)
        if (gui_seen[i] == node) return 0;
    if (gui_seen_count < (int)(sizeof gui_seen / sizeof *gui_seen))
        gui_seen[gui_seen_count++] = node;
    return 1;
}
static void gui_dump_node(void *node, int depth) {
    if (!node || depth > 12 || !gui_seen_add(node)) return;
    const char *type = meta_name(node);
    const char *name = *(const char **)((char *)node + 0x28);
    fprintf(stderr, "GUI%d %*s%s \"%s\" [node=%p]", depth, depth * 2, "", type ? type : "?",
            name ? name : "", node);
    if (type && strstr(type, "Sprite")) {
        const char *texture = *(const char **)((char *)node + 0x10);
        fprintf(stderr, " texture=\"%s\"", texture ? texture : "");
    } else if (type && strstr(type, "Text")) {
        const char *text = *(const char **)((char *)node + 0x10);
        fprintf(stderr, " text=\"%s\"", text ? text : "");
    } else if (type && strstr(type, "VscBehavior")) {
        void *graph = *(void **)((char *)node + 0x20);
        fprintf(stderr, " graph=\"%s\"", graph ? *(const char **)((char *)graph + 0x10) : "");
    }
    fprintf(stderr, " asset=%p\n", *(void **)((char *)node + 0x38));
    void *list = *(void **)((char *)node + 0x48);
    int count = list ? *(int *)((char *)list + 0xc) : 0;
    void **children = list ? *(void ***)((char *)list + 0x20) : NULL;
    for (int i = 0; children && i < count && i < 40; ++i)
        gui_dump_node(children[i], depth + 1);
    gui_dump_node(*(void **)((char *)node + 0x58), depth); /* the next sibling */
}
static void gui_dump(void *button) {
    void *node = button, *top = button;
    for (int depth = 0; node && depth < 16; ++depth) {
        void *parent = *(void **)((char *)node + 0x40);
        if (!parent) break;
        node = parent;
        top = node;
    }
    gui_seen_count = 0;
    fprintf(stderr, "==== GUI DUMP (ranked button %p, top ancestor %p) ====\n", button, top);
    gui_dump_node(top, 0);
    fprintf(stderr, "==== GUI DUMP end (%d nodes) ====\n", gui_seen_count);
}

static void *return_button_in(void *node, const char *name, int depth);

static void (ABI *native_hof_focus)(void *, void *, int);
void runtime_hof_focus_list(void *placeable) {
    void *project = placeable ? *(void **)((char *)placeable + 0x20) : NULL;
    if (!project) return;
    void *root = runtime_online_mode_content(*(void **)((char *)project + 0x10));
    void *focused = *(void **)((char *)project + 0x50);
    const char *tag = focused ? *(const char **)((char *)focused + 0x28) : NULL;
    int in_list = tag && !strncmp(tag, "OCTR_HOF_ROW_", 13);
    void *target = return_button_in(root, in_list ? "OCTR_HOF_MODE" : "OCTR_HOF_ROW_0", 0);
    if (target) {
        native_hof_focus(project, target, 1);
        runtime_online_mode_hof_legend(project);
    }
}

void runtime_hof_native_ready(void *project) {
    if (!project) return;
    void *root = runtime_online_mode_content(*(void **)((char *)project + 0x10));
    const char *tags[] = {"OCTR_HOF_MODE", "OCTR_HOF_POPULATION", "OCTR_HOF_SEASON", "OCTR_HOF_LIST"};
    void *controls[4];
    for (unsigned i = 0; i < 4; ++i) controls[i] = return_button_in(root, tags[i], 0);
    for (unsigned i = 0; i < 4; ++i) {
        void *list = controls[i] ? *(void **)((char *)controls[i] + 0xe8) : NULL;
        void **items = list && *(int *)((char *)list + 12) > 0 ?
            *(void ***)((char *)list + 0x20) : NULL;
        if (!items || !items[0]) continue;
        /* Native selectors normally populate these links from Time Trial data. */
        *(void **)((char *)items[0] + 0x110) = i ? controls[i - 1] : NULL;
        *(void **)((char *)items[0] + 0x118) = i + 1 < 3 ? controls[i + 1] : NULL;
    }
    void *rows[8];
    for (unsigned i = 0; i < 8; ++i) {
        char tag[32]; snprintf(tag, sizeof tag, "OCTR_HOF_ROW_%u", i);
        rows[i] = return_button_in(root, tag, 0);
    }
    for (unsigned i = 0; i < 8; ++i) {
        void *list = rows[i] ? *(void **)((char *)rows[i] + 0xe8) : NULL;
        void **items = list && *(int *)((char *)list + 12) > 0 ?
            *(void ***)((char *)list + 0x20) : NULL;
        if (!items || !items[0]) continue;
        *(void **)((char *)items[0] + 0x110) = i ? rows[i - 1] : NULL;
        *(void **)((char *)items[0] + 0x118) = i + 1 < 8 ? rows[i + 1] : NULL;
    }
    unsigned char *event = native_leaderboard_ready(NULL);
    if (!event) return;
    /* HOF owns loading/empty labels; native HasData reveals the selectors and list. */
    event[0x18] = 0;
    typedef void (ABI *Dispatch)(void *, void *);
    Dispatch dispatch = *(Dispatch *)((char *)*(void **)project + 0xb0);
    dispatch(project, event);
    native_release_object(event);
    runtime_online_mode_hof_legend(project);
    puts("HOF: dispatched native LeaderboardReady");
}

/* MainMenu_Base_ButtonIndex remains 0 for clones; preserve their native focus target. */
static int online_return_button;

/* ---- Join from Discord: a Ranked room still filling (the server's ranked_lfg.go) -----------------
 * Its "Join" button opens sacredfire://ranked?mode=N; the launcher writes ryunet_ranked.txt
 * ("mode=N", "time=<unix>") next to bbport.ini, as ryunet_join.txt for invites. Picked up here at
 * most once a second, on the game's thread, and removed. Since 08/12 the game then goes into the room
 * by itself, as the background search does (discord_join_tick). Where it cannot (the server has the
 * background search off, a game session under way), the old way: the online menu's focus lands on
 * Ranked with a notice once, and its Mode Select opens on that mode (0 Normal, 1 Itemless): the
 * player confirms, and the server puts them in the room that waits. Kept for 10 minutes. */
static int ranked_request_mode = -1, ranked_request_notice, ranked_request_pending;
static uint64_t ranked_request_until;
/* The announced room ("room=<id>", 0 for a mode's queue): sent with the next Ranked search of that
 * mode as octr_ranked.room, which the server places first (ranked_lfg.go, ctr_async.go place). */
static uint64_t ranked_request_room;

/* The same request straight from the Discord bot's "Unirse" button (the server's ranked_join.go): the
 * bot tells the server which player pressed it, and the game asks every 3 seconds on a thread of its
 * own, with no browser. "ok\nmode=N\nroom=R" once, else "none". */
static int bot_join_busy, bot_join_ready, bot_join_mode;
static uint64_t bot_join_room, bot_join_next;

static void *bot_join_worker(void *unused) {
    (void)unused;
    const char *me = runtime_np_get_online_name();
    char target[256], body[128] = "";
    if (me && *me) {
        /* direct=1: this game enters the room by itself (the bot words its answer with it) */
        snprintf(target, sizeof target, "/ryunet/ranked-join?name=%s&direct=%d", me, runtime_ranked_queue_available());
        if (runtime_ryunet_request("GET", target, body, sizeof body) == 200 && !strncmp(body, "ok\n", 3)) {
            const char *mode = strstr(body, "mode="), *room = strstr(body, "room=");
            if (mode && room) {
                __atomic_store_n(&bot_join_mode, atoi(mode + 5), __ATOMIC_SEQ_CST);
                __atomic_store_n(&bot_join_room, strtoull(room + 5, NULL, 10), __ATOMIC_SEQ_CST);
                __atomic_store_n(&bot_join_ready, 1, __ATOMIC_SEQ_CST);
            }
        }
    }
    __atomic_store_n(&bot_join_busy, 0, __ATOMIC_SEQ_CST);
    return NULL;
}

static void ranked_request_apply(int mode, uint64_t room, uint64_t now, const char *from);
/* The background queue's "go" (runtime_ranked_queue.c): the Online menu opens on Ranked, and the next Ranked
 * search of that mode goes to the room, as with the Discord Join. */
void runtime_public_itemless_ranked_go(int mode, uint64_t room) {
    ranked_request_apply(mode, room, check_clock(), "the background search");
}

static void ranked_request_apply(int mode, uint64_t room, uint64_t now, const char *from) {
    __atomic_store_n(&ranked_request_mode, mode, __ATOMIC_SEQ_CST);
    __atomic_store_n(&ranked_request_pending, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&ranked_request_notice, 1, __ATOMIC_SEQ_CST);
    ranked_request_until = now + 600000;
    __atomic_store_n(&ranked_request_room, room, __ATOMIC_SEQ_CST);
    online_return_button = 1;   /* the online menu opens with Ranked focused */
    printf("Ranked join: Discord asks for Ranked %s (room %llu, %s)\n", mode ? "Itemless" : "Normal",
           (unsigned long long)room, from);
}

/* The background queue's "go", straight into the Ranked room (28/11: it loads the room directly,
 * not a script through the menus; joining the host's session as an invitation fails for public rooms: "Failed to
 * join host"). Matchmaking needs the online lobby (its party session and async matchmaking: called from the main
 * menu, the party went to state 2 and stayed there, test 28/11), so the game's own functions, in turn:
 *   1. a race (time trial, bots): quit to the main menu (runtime_online_mode_quit_race, the pause menu's Quit);
 *   2. the main menu: the online lobby loaded as its Online button does (loadMap2_VSC's level load, 0x1043dd0,
 *      EU 0x10 lower: the zone by name, "Octane/Octane_OnlineLobby/Octane_OnlineLobby");
 *   3. the online menu on screen: the Ranked choice made as the mode select would (ranked, the mode, the chosen
 *      room for the search's document: extend) and "Go to lobby"'s own function called (startMatchMaking_VSC,
 *      0x104ba40, EU 0x10 lower: manager +0x33, party to state 2; the party registers, searches and joins).
 * Each step and the manager's/party's state are logged; 60 s at most. */
enum { DIRECT_OFF, DIRECT_LEAVE, DIRECT_LOBBY, DIRECT_MENU, DIRECT_SEARCH, DIRECT_ROOM };
static int direct_phase, direct_mode, direct_quit_sent, direct_load_sent, direct_attempts, direct_room_notice_sent;
static uint64_t direct_room_until, direct_room_joined_at, direct_host_opened_at;
static int direct_host_notice_sent;
/* 0xebb080(private): the game's "entered the lobby" notice (the session's join event 0x31, 0xa5b4b0), sent to the menu
 * named at [race_manager 0x2acde48]+0xdf0: the room's screen moves on with it (to the countdown and the map vote). */
static void (ABI *native_enter_lobby_notice)(unsigned char);
/* 0xeb81c0: the menus' enter-the-lobby script node (vtable 0x258b098). It sets the lobby type from node+0x20, opens
 * that type's room menu (Octane_Lobby_Matchmaking for 1) unless it is open already, and closes Octane_Lobby_Main and
 * Octane_Lobby_WaitingRoom. Only node+0x20 is read. */
static void (ABI *native_enter_lobby_node)(void *);
/* The node's own checks (the same addresses in USA and EU): it does nothing unless [0x2acc7b0] (the network game) is set and the
 * session's host flag [[0x2a30500]+0x28]+0xc is clear, and it needs the online lobby's object (the registry handle
 * [0x2a92888] in the table [0x2a92880], cast 0x3dbf90 to the type [0x2ae3230]) with its byte +0x90 set. */
static unsigned char *enter_gate_image;
static void *(ABI *native_dynamic_cast)(void *, void *, int);

/* The online lobby's object (USA and EU), as the game finds it: the registry handle [0x2a92888] in the table
 * [0x2a92880], cast 0x3dbf90 to the type [0x2ae3230]. Its fields (meta 0x2750c80): _pendingUpdates, _lockControls,
 * _pendingRemovals, _customizationEnabled, _isLobbyHost, _gameStarted, _useNewLobby, _isPrivateGame (+0x44),
 * _mapVoteMapList, _raceModesList, _lobbyTimerEntity, _votedMapName, _votedRaceMode, _finalVoteCount,
 * _lobbyMenuName, _currentLobbyCamera, _paintJobDirty, _pendingSetupPlayers, _lobbyStarted (+0x90, the lobby UI
 * active), _lobbyTimerState (+0x94). */
static unsigned char *lobby_object_now(void) {
    unsigned char *im = enter_gate_image;
    if (!im || !native_dynamic_cast || !im[0x2a92868]) return NULL;
    const unsigned char *table = *(unsigned char **)(im + 0x2a92880);
    const unsigned short handle = *(unsigned short *)(im + 0x2a92888), none = *(unsigned short *)(im + 0x2a922d0);
    if (!table || handle == none || (short)handle >= 0) return NULL;
    const unsigned idx = handle & 0x7fff;
    const unsigned char *keys = *(unsigned char **)(table + 0x28);
    if (!keys || idx >= *(unsigned *)(keys + 0xc) || (unsigned)(idx | 0x8000) != (*(unsigned short **)(keys + 0x20))[idx])
        return NULL;
    void *object = (*(void ***)(table + 0x20))[idx];
    return object ? native_dynamic_cast(object, *(void **)(im + 0x2ae3230), 0) : NULL;
}

/* Use the current lobby object, never a pointer saved across a listener
 * change. Do not touch a dismantled party, a search, or a different draw. */
unsigned char *runtime_public_vote_lobby(uint64_t room, uint64_t seed) {
    pthread_mutex_lock(&mode_lock);
    const int live = room && seed && confirmed_ranked && room == confirmed_room &&
        room == matchmaking_room && room == vote_room && seed == vote_seed &&
        !matchmaking_search && requeued_room != room &&
        __atomic_load_n(&left_room_pending, __ATOMIC_ACQUIRE) == room &&
        !__atomic_load_n(&room_left_reported, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&queue_abort_pending, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&local_race_quitting, __ATOMIC_ACQUIRE);
    pthread_mutex_unlock(&mode_lock);
    if (!live || !lobby_state || !*lobby_state || *(int *)((unsigned char *)*lobby_state + 0x160) != 1)
        return NULL;
    return lobby_object_now();
}

static void enter_lobby_node(const char *when) {
    if (!native_enter_lobby_node) return;
    unsigned char *im = enter_gate_image;
    if (im && native_dynamic_cast) {
        const uint64_t g1 = *(uint64_t *)(im + 0x2acc7b0);
        const unsigned char *s = *(unsigned char **)(im + 0x2a30500), *s28 = s ? *(unsigned char **)(s + 0x28) : NULL;
        const int flag = s28 ? s28[0xc] : -1;
        const unsigned char *table = *(unsigned char **)(im + 0x2a92880);
        const unsigned short handle = *(unsigned short *)(im + 0x2a92888), none = *(unsigned short *)(im + 0x2a922d0);
        int lobby90 = -1;
        void *object = NULL, *cast = NULL;
        if (im[0x2a92868] && table && handle != none && (short)handle < 0) {
            const unsigned idx = handle & 0x7fff;
            const unsigned char *keys = *(unsigned char **)(table + 0x28);
            if (keys && idx < *(unsigned *)(keys + 0xc) &&
                (unsigned)(idx | 0x8000) == (*(unsigned short **)(keys + 0x20))[idx])
                object = (*(void ***)(table + 0x20))[idx];
            if (object) cast = native_dynamic_cast(object, *(void **)(im + 0x2ae3230), 0);
            if (cast) lobby90 = ((unsigned char *)cast)[0x90];
        }
        /* the session's players (0xa90b10 -> 0x43c650: [[session+0x20]+0x30]); the node picks the room menu only with
         * some (0xeb8b50), else Octane_Lobby_Main, already open */
        const unsigned char *s20 = s28 ? *(unsigned char **)(s28 + 0x20) : NULL;
        const int players = s20 ? *(const int *)(s20 + 0x30) : -1;
        printf("Ranked direct: enter-the-lobby node (%s): [2acc7b0] %s, host flag %d, session players %d, lobby object "
               "%p cast %p +0x90 %d\n", when, g1 ? "set" : "clear", flag, players, object, cast, lobby90);
        if (!g1 || !s28 || !cast || !lobby90 || players <= 0) return;
        /* 01/12 test 14: [[0x2a30500]+0x28]+0xc is the session's host flag (0xa177d0: set -> "lobby_quit_host", clear
         * -> "lobby_quit_guest"). The node is the guests' side of the host's "go to the lobby" (0xebd380 sends it), so
         * it returns at once for a host, whose own screen the menu's "Go to lobby" opens in the normal way. Test 15:
         * with the flag cleared for the call, the host's screen came up but no countdown nor map vote started. So a
         * host gets the node's own steps with its flag left alone: lobby type 1, the room's screen opened and the
         * online menu closed (runtime_online_mode_open_matchmaking_room); a guest gets the node. */
        if (flag) {
            unsigned char *state = lobby_state ? *lobby_state : NULL;
            const int matchmaking = 1;
            if (state) memcpy(state + 0x160, &matchmaking, sizeof matchmaking);
            const int opened = runtime_online_mode_open_matchmaking_room();
            printf("Ranked direct: the room's host: its screen %s\n", opened ? "opened" : "not opened");
            if (opened) { direct_host_opened_at = check_clock(); direct_host_notice_sent = 0; }
        } else {
            unsigned char node[0x40] = {0};
            const int lobby_type = 1;   /* matchmaking: Octane_Lobby_Matchmaking */
            memcpy(node + 0x20, &lobby_type, 4);
            native_enter_lobby_node(node);
            puts("Ranked direct: enter-the-lobby node run (a guest)");
        }
    } else {
        printf("Ranked direct: enter-the-lobby node (%s): its addresses are missing, not run\n", when);
    }
}
static uint64_t direct_room, direct_until, direct_next_log, direct_lobby_at, direct_ready_at, direct_search_at,
                direct_idle_since, direct_menu_since, direct_pressed_at, online_root_seen_ms;
/* In a private room, for the background search (01/12, the user: not in matchmaking nor private rooms): one entered
 * through Private Match and not left (entry_private until the menus come back), or a session shared with others
 * that is no public match (an invitation's room, a party). The game's own private flag is no use here: the online
 * menu's party of one reads as private. */
static int queue_private_room(void) {
    if (runtime_public_match_active()) return 0;
    if (__atomic_load_n(&entry_private, __ATOMIC_SEQ_CST) && !__atomic_load_n(&menu_party_returned, __ATOMIC_SEQ_CST))
        return 1;
    return runtime_online_mode_room_players() > 1;
}
static void (ABI *native_start_matchmaking)(void);       /* startMatchMaking_VSC */
static void (ABI *native_use_async_matchmaking)(unsigned char); /* setUseAsyncMatchMaking_VSC's setter (0x104bbb0) */
/* The last public search's matchmaking game type and playlist (network +0x13c / +0x140, written by the mode select's
 * setMatchmakingGameType_VSC / setMatchmakingPlaylistId_VSC): the direct entry skips that screen and puts them back.
 * 01/12 test 6: a lobby reached from outside, after a private room, kept other values and its search never started. */
static int mm_known, mm_game_type, mm_playlist;
/* Kept between sessions next to the settings (ryunet_matchmaking.txt), so the first direct entry after a restart
 * has them too. */
static void mm_values_path(char *path, size_t size) {
    const char *cfg = getenv("BB_LAUNCHER_CONFIG");
    if (!cfg || !*cfg) cfg = getenv("BB_CONFIG");
    const char *slash = cfg ? strrchr(cfg, '/') : NULL, *bslash = cfg ? strrchr(cfg, '\\') : NULL;
    if (bslash && (!slash || bslash > slash)) slash = bslash;
    if (slash) snprintf(path, size, "%.*s/ryunet_matchmaking.txt", (int)(slash - cfg), cfg);
    else snprintf(path, size, "ryunet_matchmaking.txt");
}
static void mm_values_save(void) {
    char path[600];
    mm_values_path(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "game_type=%d\nplaylist=%d\n", mm_game_type, mm_playlist);
    fclose(f);
}
static void mm_values_load(void) {
    if (mm_known) return;
    char path[600], line[64];
    mm_values_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    int type = -1, playlist = -1;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "game_type=", 10)) type = atoi(line + 10);
        else if (!strncmp(line, "playlist=", 9)) playlist = atoi(line + 9);
    }
    fclose(f);
    if (type >= 0 && type != 2 && playlist >= 0) { mm_game_type = type; mm_playlist = playlist; mm_known = 1; }
}
static void (ABI *native_load_level)(const char *, void *); /* the zone loaded by name (0x1043dd0) */
int runtime_online_mode_quit_race(void);                  /* runtime_online_mode.c */

void runtime_public_itemless_ranked_direct(int mode, uint64_t room) {
    direct_mode = mode & 1;
    direct_room = room;
    direct_phase = DIRECT_LEAVE;
    direct_quit_sent = direct_load_sent = 0;
    direct_lobby_at = direct_ready_at = direct_idle_since = 0;
    direct_menu_since = direct_pressed_at = 0;
    direct_attempts = 0;
    direct_until = check_clock() + 60000;
    direct_next_log = 0;
    runtime_ranked_status(1);   /* asked now: the search is refused until the server's Ranked status is known */
    printf("Ranked direct: into Ranked %s, room %llu (load %s, start %s)" "\n", direct_mode ? "Itemless" : "Normal",
           (unsigned long long)room, native_load_level ? "found" : "missing", native_start_matchmaking ? "found" : "missing");
}

/* 25/12 (a player: "Join from the Ranked channel, then Circle back to the main menu, and the game closes; the same if
 * the connection drops for a second"): going back to the main menu left the entry two ways to act on a level that was
 * going or had just come. It loaded the online lobby in the very frame the main menu's level said it was loaded, its
 * scripts still starting; and "Go to lobby" or the room's screen could be run on an online lobby being closed. So:
 *   - a level is loaded from a main menu that has been up for DIRECT_SETTLE_MS, the server answering, and nothing is started within
 *     DIRECT_PRESS_MS of the player's own Cross or Circle (the game may be about to load what they chose);
 *   - once the search has started, leaving the online lobby ends the entry. */
#define DIRECT_SETTLE_MS 3000u
#define DIRECT_PRESS_MS 1500u
uint32_t runtime_pad_host_buttons(void);   /* runtime_pad.c */

static void ranked_direct_stop(const char *why) {
    printf("Ranked direct: %s" "\n", why);
    direct_phase = DIRECT_OFF;
}

/* Not in: the banner goes, and Online opens on Ranked with the room still asked for. */
static void ranked_direct_failed(const char *why) {
    ranked_direct_stop(why);
    runtime_ranked_queue_leave("the room could not be entered");
    ranked_request_apply(direct_mode, direct_room, check_clock(), "the direct entry failed");
    __atomic_store_n(&ranked_request_notice, 0, __ATOMIC_SEQ_CST);
    notice("Could not enter the Ranked room. Open Online > Ranked to join it.");
}

static void ranked_direct_watch(void) {
    if (direct_phase == DIRECT_OFF) return;
    const uint64_t now = check_clock();
    if (runtime_pad_host_buttons() & 0x6000u) direct_pressed_at = now;   /* Circle, Cross */
    const int pressed = direct_pressed_at && now - direct_pressed_at < DIRECT_PRESS_MS;
    if (direct_phase == DIRECT_SEARCH || direct_phase == DIRECT_ROOM) {
        const char *here = rr_current_level();
        if (runtime_level_loading() || !here || !strstr(here, "octane_onlinelobby")) {
            ranked_direct_stop("the online lobby was left");
            if (!runtime_public_match_active()) runtime_ranked_queue_leave("the player left the online lobby");
            return;
        }
    }
    if (direct_phase == DIRECT_ROOM) {
        /* After the search the online menu can stay on screen: always for the room's host (01/12 tests 9-14; the
         * guests get the room's screen from the game). The menus' enter-the-lobby node (0xeb81c0, lobby type 1,
         * see enter_lobby_node) opens it: run 3 s after this player is in the room (party state 8) if the screen is
         * still not open, again every 2.5 s, 3 times at most. */
        if (runtime_online_mode_matchmaking_screen()) {
            /* 01/12 test 15: the host's screen opened by us sat in the room with no countdown nor map vote. The
             * session's "entered the lobby" notice reached it before it was open (the guests' screens get theirs
             * open); it is sent again 1 s after, the screen running. */
            if (!direct_host_opened_at) { ranked_direct_stop("the room's screen is open"); return; }
            if (!direct_host_notice_sent && now - direct_host_opened_at >= 1000) {
                direct_host_notice_sent = 1;
                const char *menu = NULL;
                if (enter_gate_image) {
                    unsigned char *race = *(unsigned char **)(enter_gate_image + 0x2acde48);
                    menu = race ? *(const char **)(race + 0xdf0) : NULL;
                }
                printf("Ranked direct: the host's room screen: the game's entered-the-lobby notice to %s\n",
                       menu ? menu : "(no name)");
                if (native_enter_lobby_notice) native_enter_lobby_notice(0);
                direct_host_opened_at = 0;
                ranked_direct_stop("the room's screen is open (host)");
            }
            return;
        }
        if (now > direct_room_until) { ranked_direct_stop("no room screen to open (20 s)"); return; }
        unsigned char *party = party_manager ? *party_manager : NULL;
        const int state = party ? *(int *)(party + 0x54) : -1, following = runtime_room_mode_following();
        if (state == 8 && !direct_room_joined_at) direct_room_joined_at = now;
        if (direct_room_notice_sent < 3 && native_enter_lobby_node && !following && state == 8 &&
            now - direct_room_joined_at >= 3000u + 2500u * (unsigned)direct_room_notice_sent) {
            ++direct_room_notice_sent;
            enter_lobby_node("in the room, the online menu still on screen");
        } else if (!direct_room_notice_sent && now >= direct_next_log) {
            direct_next_log = now + 2000;
            printf("Ranked direct: room screen wait: node %s, following %d, party %d, found %d\n",
                   native_enter_lobby_node ? "found" : "missing", following, state, runtime_public_found_room());
        }
        return;
    }
    if (runtime_public_match_active() && ranked_selected) {
        printf("Ranked direct: the Ranked search started\n");
        direct_phase = DIRECT_ROOM;
        direct_search_at = now;
        direct_room_until = now + 20000;
        direct_room_notice_sent = 0;
        direct_room_joined_at = direct_host_opened_at = 0;
        direct_host_notice_sent = 0;
        return;
    }
    if (now > direct_until) {
        ranked_direct_failed("not in within 60 s");
        return;
    }
    const char *level = rr_current_level();
    const int lobby = level && strstr(level, "octane_onlinelobby") != NULL;
    const int menu = level && strstr(level, "octane_startscreen") != NULL;
    if (now >= direct_next_log) {
        direct_next_log = now + 2000;
        unsigned char *manager = match_session_manager ? *match_session_manager : NULL;
        unsigned char *party = party_manager ? *party_manager : NULL;
        unsigned char *network = network_manager ? *network_manager : NULL;
        printf("Ranked direct: step %d level %s loading %d race %d private %d manager +28=%p +30=%d party+54=%d net+228=%d" "\n",
               direct_phase, level ? level : "-", runtime_level_loading(), runtime_replay_race_active(), queue_private_room(),
               manager ? *(void **)(manager + 0x28) : NULL, manager ? manager[0x30] : -1, party ? *(int *)(party + 0x54) : -1,
               network ? network[0x228] : -1);
    }
    switch (direct_phase) {
    case DIRECT_LEAVE:
        /* a level loading (02/12: the go came on a race's loading screen; the race was not active yet, the entry
         * went on to wait for the main menu and stayed there once the race had loaded): wait for it first */
        if (runtime_level_loading()) return;
        if (runtime_replay_race_active()) {
            if (!direct_quit_sent) {
                direct_quit_sent = 1;
                printf("Ranked direct: quitting the race (%d)" "\n", runtime_online_mode_quit_race());
            }
            return;
        }
        direct_phase = DIRECT_LOBBY;
        /* fall through */
    case DIRECT_LOBBY:
        if (lobby) {
            direct_phase = DIRECT_MENU;
            direct_lobby_at = now;
            return;
        }
        if (runtime_level_loading()) { direct_menu_since = 0; return; }
        if (runtime_replay_race_active()) {   /* a race loaded meanwhile: out of it first */
            direct_phase = DIRECT_LEAVE;
            direct_quit_sent = 0;
            puts("Ranked direct: a race loaded meanwhile: leaving it first");
            return;
        }
        if (!menu) { direct_menu_since = 0; return; }
        if (!direct_menu_since) direct_menu_since = now;
        {
            /* the server answers (a connection that dropped for a moment brings the player back here) */
            const int answers = runtime_ranked_status(0) == 1;
            if (now - direct_menu_since < DIRECT_SETTLE_MS || pressed || !answers) return;
        }
        if (!direct_load_sent && native_load_level) {
            direct_load_sent = 1;
            puts("Ranked direct: loading the online lobby");
            native_load_level("Octane/Octane_OnlineLobby/Octane_OnlineLobby", NULL);
        }
        return;
    case DIRECT_MENU:
        if (queue_private_room()) return;   /* a private room: its player leaves it first (for now) */
        if (!lobby) {   /* left the online lobby meanwhile (01/12 test 7: Go to lobby was pressed on the main menu) */
            direct_phase = DIRECT_LOBBY;
            direct_load_sent = 0;
            direct_lobby_at = direct_ready_at = direct_idle_since = direct_menu_since = 0;
            return;
        }
        if (pressed) return;
        /* The online menu on screen: the lobby level finished loading (runtime_level_loading), then 2 s for its menu
         * (01/12 test: loaded by name, the game's own "online flag" reads private (its party of one) and the main
         * root never reports its focus: both waited forever). The root's focus, when it comes, is enough. */
        if (runtime_level_loading()) { direct_ready_at = 0; return; }
        if (!direct_ready_at) direct_ready_at = now;
        if (!(online_root_seen_ms > direct_lobby_at && now - direct_lobby_at >= 1500) && now - direct_ready_at < 2000)
            return;
        {
            /* The party settled: idle (state 1) for 3 s. 01/12 test 5: right after a lobby loaded by name, the game
             * still resets the party once (0xa181fd, after the party server's session answer); a search started before
             * that was wiped and the player stayed on "Entering...". The normal way is slower than that anyway. */
            unsigned char *party = party_manager ? *party_manager : NULL;
            if (!party || *(int *)(party + 0x54) != 1) { direct_idle_since = 0; return; }
            if (!direct_idle_since) direct_idle_since = now;
            if (now - direct_idle_since < 3000) return;
        }
        /* The server's Ranked status known and open (runtime_ranked.c): start_search refuses a Ranked search before it
         * (01/12 test 7: the Ranked menu asks for it when it opens; the direct entry skips that menu, so its first Go to
         * lobby was refused unseen and only a later one searched). */
        if (runtime_ranked_status(0) != 1) return;
        ++direct_attempts;
        ranked_request_apply(direct_mode, direct_room, now, "the background search (direct)");
        __atomic_store_n(&ranked_request_notice, 0, __ATOMIC_SEQ_CST);
        selected = direct_mode == 1;
        ranked_selected = 1;
        direct_phase = DIRECT_SEARCH;
        {
            /* The network manager's +0x228 (async matchmaking) ON BEFORE Go to lobby, as the normal way has it: the
             * party then goes 2 -> registers (0xa53a30 from the manager's update 0xa53560) -> 6 -> its search -> 7.
             * 01/12 tests: without it the party waited in 2 for the manager's session (+0x28, party state machine
             * 0xa56860); set only 1.5 s later, the registration took the party straight from 2 to 7, no search. */
            unsigned char *network = network_manager ? *network_manager : NULL;
            mm_values_load();
            if (network && mm_known) {
                memcpy(network + 0x13c, &mm_game_type, sizeof mm_game_type);
                memcpy(network + 0x140, &mm_playlist, sizeof mm_playlist);
            }
            if (network) {
                int type = 0, playlist = 0;
                memcpy(&type, network + 0x13c, sizeof type);
                memcpy(&playlist, network + 0x140, sizeof playlist);
                printf("Ranked direct: matchmaking game type %d, playlist %d (%s)" "\n", type, playlist,
                       mm_known ? "from the last search" : "not known yet: as the game has them");
            }
            if (network && !network[0x228]) {
                /* the mode select's own setUseAsyncMatchMaking_VSC: +0x228 and the match manager told (0xa9ea60) */
                if (native_use_async_matchmaking) native_use_async_matchmaking(1);
                else network[0x228] = 1;
                printf("Ranked direct: async matchmaking on before Go to lobby" "\n");
            }
            /* 01/12 test 8: three from outside made a room together, but its host's screen stayed on the online
             * menu: the lobby type was not 1, so on entering the room the game opened Octane_Lobby_Main. */
            unsigned char *state = lobby_state ? *lobby_state : NULL;
            if (state) {
                int was = 0;
                const int matchmaking = 1;
                memcpy(&was, state + 0x160, sizeof was);
                memcpy(state + 0x160, &matchmaking, sizeof matchmaking);
                printf("Ranked direct: lobby type %d -> 1 (the matchmaking room's menu)" "\n", was);
            }
        }
        printf("Ranked direct: the online menu is up: Go to lobby (startMatchMaking_VSC)" "\n");
        {   /* 01/12 test 18 (Lobby watch): the lobby object's _isPrivateGame (+0x44) was 1 in all three games from the
             * online lobby's load on, so the matchmaking room was taken for a private one: no map countdown nor vote
             * (a private room waits for its host's Start). The mode select's own setIsPrivateGame_VSC(false)
             * (0x1210850 -> 0xf505a0: that byte only), which this way skips, done here. */
            unsigned char *lobby = lobby_object_now();
            if (lobby) {
                printf("Ranked direct: the lobby's private flag %d -> 0 (setIsPrivateGame false, as the mode select)\n",
                       lobby[0x44]);
                lobby[0x44] = 0;
            } else {
                puts("Ranked direct: no lobby object: its private flag left as it is");
            }
        }
        if (native_start_matchmaking) native_start_matchmaking();
        /* 01/12 test 16: a host whose room screen opened after the room was made (sent the entered-the-lobby notice
         * too) never started the map countdown nor the vote: the screen's script missed the room's making and the
         * players joining. The menu's "Go to lobby" opens it with the search, before all that: done so here (the
         * search panel first, then the room), as the normal way. */
        if (!runtime_online_mode_matchmaking_screen()) {
            const int opened = runtime_online_mode_open_matchmaking_room();
            printf("Ranked direct: the search/room screen %s with the search\n", opened ? "opened" : "not opened");
        }
        direct_search_at = now;
        return;
    case DIRECT_SEARCH: {
        /* The party reset while the search was starting (back to 0/1, no search): Go to lobby again, 3 times at most. */
        unsigned char *party = party_manager ? *party_manager : NULL;
        const int state = party ? *(int *)(party + 0x54) : -1;
        if ((state == 0 || state == 1) && now - direct_search_at >= 2000) {
            if (direct_attempts >= 3) {
                ranked_direct_failed("the party reset 3 times, no search");
                return;
            }
            printf("Ranked direct: the game reset the party (state %d), no search: Go to lobby again\n", state);
            direct_phase = DIRECT_MENU;
            direct_idle_since = 0;
        }
        return;
    }
    default:
        return;
    }
}

/* Matchmaking watch (01/12, the background search's direct entry, test build): the party's and the match manager's
 * state written each time it changes, in the normal way into Ranked as in the direct one, to compare them. */
static void matchmaking_watch(void) {
    unsigned char *manager = match_session_manager ? *match_session_manager : NULL;
    unsigned char *party = party_manager ? *party_manager : NULL;
    unsigned char *network = network_manager ? *network_manager : NULL;
    if (!manager || !party || !network) return;
    unsigned char *session = *(unsigned char **)(manager + 0x28);
    char now_text[200];
    snprintf(now_text, sizeof now_text, "party %d priv %d | mgr +10 %d +18 %d +20 %d +28 %d (+30 %d) +30 %d +31 %d +33 %d | net +228 %d +144 %d type %d playlist %d lobby %d",
             *(int *)(party + 0x54), party[0x6c], *(void **)(manager + 0x10) != NULL, *(void **)(manager + 0x18) != NULL,
             *(void **)(manager + 0x20) != NULL, session != NULL, session ? *(void **)(session + 0x30) != NULL : -1,
             manager[0x30], manager[0x31], manager[0x33], network[0x228], network[0x144], *(int *)(network + 0x13c),
             *(int *)(network + 0x140), lobby_state && *lobby_state ? *(int *)((unsigned char *)*lobby_state + 0x160) : -1);
    static char last[200];
    if (strcmp(now_text, last)) {
        snprintf(last, sizeof last, "%s", now_text);
        const char *level = rr_current_level();
        printf("MM watch: %s | %s" "\n", now_text, level ? level : "-");
    }
}

/* Discord's Join (the bot's button or the join page's link), straight into the room (08/12: the player is joined
 * to the room directly): the request waits here until the game can act on it, then goes the background search's
 * way (runtime_ranked_queue_discord: banner, 3 s, runtime_public_itemless_ranked_direct). It waits
 *   - while the game starts: until the main menu has been on screen (main_menu_seen_ms) for 3 s;
 *   - in a private room or a party, and where the entry has no way out (the adventure's hub, a replay, a load): until
 *     the player leaves it. A private room also gets the old way at once: Online opens on Ranked with the room.
 * In a public search or match, or with the background search off on the server: only the old way. 5 minutes at most. */
static int join_wait, join_wait_mode, join_wait_steered;
static uint64_t join_wait_room, join_wait_until, main_menu_seen_ms;
static const char *join_wait_from = "";

static void discord_join(int mode, uint64_t room, uint64_t now, const char *from) {
    join_wait = 1;
    join_wait_mode = mode;
    join_wait_room = room;
    join_wait_from = from;
    join_wait_steered = 0;
    join_wait_until = now + 300000;
    printf("Ranked join: Discord asks for Ranked %s, room %llu (%s)\n", mode ? "Itemless" : "Normal",
           (unsigned long long)room, from);
}

static void discord_join_tick(uint64_t now) {
    if (!join_wait) return;
    if (now > join_wait_until) {
        join_wait = 0;
        puts("Ranked join: the request expired (5 minutes)");
        return;
    }
    const int available = runtime_ranked_queue_available();   /* asks the server the first time */
    if (!main_menu_seen_ms || now - main_menu_seen_ms < 3000) return;
    if (runtime_public_match_active()) {
        join_wait = 0;
        if (!ranked_selected) ranked_request_apply(join_wait_mode, join_wait_room, now, join_wait_from);
        return;
    }
    /* the server's answer comes a moment after the first ask */
    if (!runtime_net_is_online() || (!available && now - main_menu_seen_ms >= 15000)) {
        join_wait = 0;
        ranked_request_apply(join_wait_mode, join_wait_room, now, join_wait_from);
        return;
    }
    if (!available || runtime_level_loading()) return;
    if (queue_private_room()) {
        if (!join_wait_steered) ranked_request_apply(join_wait_mode, join_wait_room, now, join_wait_from);
        join_wait_steered = 1;
        return;
    }
    const char *level = rr_current_level();
    if (!runtime_replay_race_active() &&
        (!level || (!strstr(level, "octane_startscreen") && !strstr(level, "octane_onlinelobby")))) return;
    join_wait = 0;
    if (!ranked_entry_allowed() || !ranked_account_allowed() || !public_content_allowed()) return;   /* told why */
    if (direct_phase != DIRECT_OFF) ranked_direct_stop("another room asked for from Discord");
    runtime_ranked_queue_discord(join_wait_mode, join_wait_room);
}

void runtime_public_itemless_poll_ranked_request(void) {
    static uint64_t next_check;
    const uint64_t now = check_clock();
    matchmaking_watch();
    runtime_ranked_queue_tick();
    ranked_direct_watch();
    const int queue_want = __atomic_exchange_n(&queue_request, -1, __ATOMIC_SEQ_CST);
    if (queue_want == 2 && runtime_ranked_queue_state()) {
        runtime_ranked_queue_leave("cancelled from the menu");
        if (direct_phase != DIRECT_OFF) ranked_direct_stop("the background search was cancelled");
        notice("Background Ranked search cancelled.");
    } else if ((queue_want == 0 || queue_want == 1) && !runtime_ranked_queue_state() &&
               (queue_private_room() || runtime_public_match_active())) {
        /* 01/12, the user: the background search goes with anything but online matchmaking and private rooms */
        notice("The background Ranked search is not available in online matchmaking or private rooms.");
    } else if ((queue_want == 0 || queue_want == 1) && !runtime_ranked_queue_state() && runtime_net_is_online() &&
               ranked_entry_allowed() && ranked_account_allowed()) {
        runtime_ranked_queue_join(queue_want);
        notice("Searching Ranked in the background... you will be told when the match is ready.");
    }
    /* Into a private room while searching (its invitation, or one created): out of the queue, said once. Not while
     * the search's own entry is under way (the online lobby it loads is no private room anyway). */
    if (runtime_ranked_queue_state() == 1 && queue_private_room()) {
        runtime_ranked_queue_leave("a private room");
        notice("Background Ranked search cancelled: you are in a private room.");
    }
    if (__atomic_exchange_n(&bot_join_ready, 0, __ATOMIC_SEQ_CST)) {
        const int mode = __atomic_load_n(&bot_join_mode, __ATOMIC_SEQ_CST);
        if (mode == 0 || mode == 1)
            discord_join(mode, __atomic_load_n(&bot_join_room, __ATOMIC_SEQ_CST), now, "the bot's button");
    }
    discord_join_tick(now);
    /* Not while searching or in a room (public, Ranked or private): a join from the bot could not be taken
     * there anyway, and these asks were ~90 a second on the server at 140 players (21/11). A private room is
     * queue_private_room (08/12): the game's list of players also has this one alone on the online menu, the very
     * place a Join is waited for. Every 5 s instead of 3, as more games ask now. */
    const int busy_online = runtime_public_match_active() || queue_private_room() || direct_phase != DIRECT_OFF;
    if (busy_online) bot_join_next = now + 3000;
    if (!busy_online && now >= bot_join_next && !__atomic_exchange_n(&bot_join_busy, 1, __ATOMIC_SEQ_CST)) {
        bot_join_next = now + 5000;
        pthread_t thread;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&thread, &attr, bot_join_worker, NULL)) __atomic_store_n(&bot_join_busy, 0, __ATOMIC_SEQ_CST);
        pthread_attr_destroy(&attr);
    }
    if (now < next_check) return;
    next_check = now + 1000;
    char path[600];
    const char *cfg = getenv("BB_LAUNCHER_CONFIG");   /* mod sessions redirect BB_CONFIG */
    if (!cfg || !*cfg) cfg = getenv("BB_CONFIG");
    const char *slash = cfg ? strrchr(cfg, '/') : NULL;
    const char *bslash = cfg ? strrchr(cfg, '\\') : NULL;
    if (bslash && (!slash || bslash > slash)) slash = bslash;
    if (slash) snprintf(path, sizeof path, "%.*s/ryunet_ranked.txt", (int)(slash - cfg), cfg);
    else snprintf(path, sizeof path, "ryunet_ranked.txt");
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[128];
    int mode = -1;
    long long written = 0;
    unsigned long long room = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "mode=", 5)) mode = atoi(line + 5);
        else if (!strncmp(line, "time=", 5)) written = atoll(line + 5);
        else if (!strncmp(line, "room=", 5)) room = strtoull(line + 5, NULL, 10);
    }
    fclose(f);
    remove(path);
    const long long wall = (long long)time(NULL);
    /* A stale file (a game that never started) must not steer the menus much later. */
    if ((mode != 0 && mode != 1) || written < wall - 300 || written > wall + 60) {
        printf("Ranked join: ignored a request file (mode=%d age=%llds)\n", mode, wall - written);
        return;
    }
    discord_join(mode, (uint64_t)room, now, "the join page");
}

/* Mode Select (runtime_online_mode.c), Ranked chosen: the mode the Discord join asked for, once; -1 none. */
int runtime_public_itemless_ranked_request_take(void) {
    if (!__atomic_exchange_n(&ranked_request_pending, 0, __ATOMIC_SEQ_CST)) return -1;
    if (check_clock() > ranked_request_until) return -1;
    __atomic_store_n(&ranked_request_notice, 0, __ATOMIC_SEQ_CST);
    return __atomic_load_n(&ranked_request_mode, __ATOMIC_SEQ_CST);
}

static void *return_button_in(void *node, const char *name, int depth) {
    if (!node || depth > 8) return NULL;
    const char *tag = *(const char **)((char *)node + 0x28);
    if (tag && !strcmp(tag, name)) return node;
    void *list = *(void **)((char *)node + 0x48);
    int count = list ? *(int *)((char *)list + 12) : 0;
    void **children = list ? *(void ***)((char *)list + 0x20) : NULL;
    for (int i = 0; children && i < count; ++i) {
        void *found = return_button_in(children[i], name, depth + 1);
        if (found) return found;
    }
    return return_button_in(runtime_online_mode_content(node), name, depth + 1);
}
/* Each online lobby screen this player focuses, once per name, so the next run shows the screens
 * the guest really visited next to the room decision below (2026-11-18). */
static void note_room_screen(const char *name) {
    static char seen[12][48];
    static int count;
    if (!name || strncmp(name, "Scripts.Graph.", 14)) return;
    for (int i = 0; i < count; ++i)
        if (!strcmp(seen[i], name)) return;
    if (count >= 12) return;
    snprintf(seen[count++], sizeof seen[0], "%s", name);
    printf("Online party: focus graph %.48s following=%d\n", name, runtime_room_mode_following());
}
/* The room's screen: the dump's Octane_Lobby_PrivateGame_en.lng labels this graph's two buttons
 * "Start Game" (host) and "Ready" (guest), so this graph is the room both roles sit in
 * (2026-11-18). Octane_Lobby_WaitingRoom is "Waiting on host..." and ModeSelect is the setup
 * screen before the room, which is where Back from the room lands. */
static int room_screen(const char *name) {
    return name && !strcmp(name, "Scripts.Graph.Octane_Lobby_PrivateGame_Root");
}
/* A screen change to ModeSelect/Main is only a room exit when the view BEFORE it was a room or
 * the mode-select screen. OnlineMode -> ModeSelect is forward navigation into a mode, not Back. */
static char last_lobby_graph[64];
static int lobby_graph_back(const char *now, const char *prev) {
    if (!now || !prev || !*prev) return 0;
    const int exit_screen = !strcmp(now, "Scripts.Graph.Octane_Lobby_ModeSelect_Root") ||
                            !strcmp(now, "Scripts.Graph.Octane_Lobby_Main_Root");
    if (!exit_screen) return 0;
    return !strcmp(prev, "Scripts.Graph.Octane_Lobby_PrivateGame_Root") ||
           !strcmp(prev, "Scripts.Graph.Octane_Lobby_Matchmaking_Root") ||
           !strcmp(prev, "Scripts.Graph.Octane_Lobby_WaitingRoom_Root") ||
           (!strcmp(now, "Scripts.Graph.Octane_Lobby_Main_Root") &&
            !strcmp(prev, "Scripts.Graph.Octane_Lobby_ModeSelect_Root"));
}
static void native_return_focus(void *node, int ancestors) {
    for (int depth = 0; node && depth < 16; ++depth) {
        void *list = *(void **)((char *)node + 0xe8);
        int count = list ? *(int *)((char *)list + 12) : 0;
        void **items = list ? *(void ***)((char *)list + 0x20) : NULL;
        for (int i = 0; items && i < count; ++i) {
            const char *name = vsc_graph_name(items[i]);
            const int was_in_room = guest_room_open;
            if (!ancestors) {
                if (!main_menu_seen_ms && name && !strncmp(name, "Scripts.Graph.Octane_MainMenu", 29))
                    main_menu_seen_ms = check_clock();   /* past the title screen, the save loaded (discord_join_tick) */
                note_room_screen(name);
                if (name && !strncmp(name, "Scripts.Graph.Octane_Lobby_", 27)) {
                    if ((!strcmp(name,"Scripts.Graph.Octane_Lobby_ModeSelect_Root") ||
                         !strcmp(name,"Scripts.Graph.Octane_Lobby_WaitingRoom_Root") ||
                         !strcmp(name,"Scripts.Graph.Octane_Lobby_Main_Root")) &&
                        runtime_public_vote_guest_hold()) return;
                    if (lobby_graph_back(name, last_lobby_graph)) notify_room_left_via("focus");
                    snprintf(last_lobby_graph, sizeof last_lobby_graph, "%s", name);
                }
            }
            /* The room itself (host: "Start Game", guest: "Ready"). Focus inside it also comes
             * back to it when its quit dialog closes: that visit changes nothing. */
            if (!ancestors && !guest_room_open && room_screen(name)) {
                printf("Online party: in the room screen %.40s\n", name);
                runtime_public_itemless_guest_room(1);
            }
            if (!ancestors && name && !strcmp(name, "Scripts.Graph.Octane_Lobby_Matchmaking_Root")) {
                arm_party_return();
                return;
            }
            if (!ancestors && name && was_in_room &&
                !strcmp(name, "Scripts.Graph.Octane_Lobby_ModeSelect_Root")) {
                /* Back out of the room lands on its setup screen. Complete the same party return
                 * as every other room exit before this early return. */
                runtime_public_itemless_guest_room(0);
                runtime_public_itemless_menu_return();
                return;
            }
            if (!ancestors && name && (!strcmp(name, "Scripts.Graph.Octane_Lobby_ModeSelect_Root") ||
                                      !strcmp(name, "Scripts.Graph.Octane_Lobby_WaitingRoom_Root"))) {
                if (__atomic_load_n(&menu_party_returned,__ATOMIC_SEQ_CST)) return;
                /* ModeSelect appears before PrivateGame while entering, and after it on Back. */
                if (__atomic_load_n(&entry_private,__ATOMIC_SEQ_CST) &&
                    !__atomic_exchange_n(&private_lobby_open,0,__ATOMIC_SEQ_CST)) return;
                runtime_public_itemless_menu_return();
                return;
            }
            if (!name || strcmp(name, "Scripts.Graph.Octane_Lobby_Main_Root")) continue;
            online_root_seen_ms = check_clock();   /* the online menu on screen (ranked_direct_watch) */
            __atomic_store_n(&private_lobby_open,0,__ATOMIC_SEQ_CST);
            if (!ancestors && !__atomic_load_n(&menu_party_returned,__ATOMIC_SEQ_CST)) {
                runtime_public_itemless_menu_return();
            }
            /* Back to the menus from the room without going through its screens: the guest still
             * has to leave the host's party (its Lobby Members row and the host's notice). */
            if (!ancestors) runtime_public_itemless_guest_room(0);
            typedef void *(ABI *GetType)(void *);
            void *meta = (*(GetType **)items[i])[0](items[i]);
            const char *names[] = {"Gui_Placeable_id_gto91nsu",
                "Gui_Placeable_id_rcxu6uoi", "Gui_Placeable_id_bdnprt14"};
            void **slots[3];
            for (unsigned j = 0; j < 3; ++j) {
                unsigned char *field = native_meta_field(meta, names[j]);
                if (!field) {
                    printf("Online focus: missing reflected field %s\n", names[j]);
                    return;
                }
                unsigned short offset;
                memcpy(&offset, field + 0x14, sizeof offset);
                slots[j] = (void **)((char *)items[i] + offset);
            }
            void *target = online_return_button ? return_button_in(node,
                online_return_button == 1 ? "OCTR_RANKED_BUTTON" : online_return_button == 3 ? "OCTR_RANKED_QUEUE_BUTTON" :
                "OCTR_HALL_OF_FAME_BUTTON", 0) :
                resolve_private_target(slots[0]);
            if (!target) {
                printf("Online focus: selection=%d target absent under root=%p\n", online_return_button, node);
                return;
            }
            /* Use reflected native fields: loaded VSC instances do not use the IGZ layout. */
            for (unsigned j = 1; j < 3; ++j) {
                if (resolve_private_target(slots[j]) == target) continue;
                release_handle(slots[j]);
                native_make_handle(slots[j], target);
            }
            printf("Online focus: selection=%d root=%p native target=%p\n",
                   online_return_button, node, target);
            return;
        }
        if (!ancestors) return;
        node = *(void **)((char *)node + 0x40);
    }
    if (ancestors) printf("Online focus: selection=%d no Main_Root ancestor\n", online_return_button);
}

/* Ranked uses a cloned Matchmaking button and VSC state. */
void runtime_public_itemless_new_session(void) {
    runtime_public_itemless_reset();
    selected = ranked_selected = 0;
    background_choice = 0;
    clear_private_pending();
    runtime_public_itemless_party_ready();
}

static int ranked_pause_quit(void *self) {
    if (!self || !runtime_ranked_active()) return 0;
    void *list = *(void **)((char *)self + 0xe8);
    int count = list ? *(int *)((char *)list + 12) : 0;
    void **items = list ? *(void ***)((char *)list + 0x20) : NULL;
    for (int i = 0; items && i < count; ++i) {
        const char *name = vsc_graph_name(items[i]);
        if (name && !strcmp(name, "Scripts.Graph.PauseMenu_Octane_QuitButton")) return 1;
    }
    return 0;
}
/* A screen element whose lists (+0x48 the elements in it, +0xe8 and +0xf8 its scripts) do not point into the game's memory:
 * its own was freed or written over. The game follows them for every event (0x24e510, 0x24de10) and stopped there: 23
 * reports in December, some as the first kart crosses the line. That element gets no event; the others go on. */
static int placeable_broken(const void *self) {
    static const unsigned short LISTS[] = {0x48, 0xe8, 0xf8};
    static unsigned told;
    for (unsigned i = 0; self && i < sizeof LISTS / sizeof *LISTS; ++i) {
        uint64_t list;
        memcpy(&list, (const char *)self + LISTS[i], sizeof list);
        if (!list || (list >= 0x10000 && list < UINT64_C(0xfc00000000) && !(list & 7))) continue;
        if (!(list & 7) && runtime_memory_is_mapped((uintptr_t)list, 0x28)) continue;   /* the port's own: outside the game's memory */
        if (told < 20) {
            ++told;
            printf("Screen element: %p has a broken list at +0x%x (0x%" PRIx64 "): it gets no event\n", self, LISTS[i], list);
            fflush(stdout);
        }
        return 1;
    }
    return 0;
}
static void ABI placeable_event(void *self, void *event) {
    if (placeable_broken(self)) return;
    if (ranked_pause_quit(self)) {
        const char *type = event ? meta_name(event) : NULL;
        if (type && (!strcmp(type, "igGuiEventFocusInputPressed") ||
                     !strcmp(type, "igGuiEventFocusInputRepeated"))) return;
        const int teardown = type && (strstr(type, "Unload") || strstr(type, "Uninitialize") || strstr(type, "LoseFocus"));
        native_placeable_event(self, event);
        if (!teardown) runtime_online_mode_show_placeable(self, 0);
        return;
    }
    char approval[sizeof checked_party] = "";
    int go_to_lobby=0;
    int private_room = runtime_online_mode_in_private();
    const char *feature = private_room ? private_feature() : NULL;
    int private_gate = private_room && (runtime_speed_mode_enabled() || feature);
    const char *tag = self ? *(const char **)((char *)self + 0x28) : NULL;
    int ranked_button = tag && !strcmp(tag, "OCTR_RANKED_BUTTON");
    int hall_of_fame_button = tag && !strcmp(tag, "OCTR_HALL_OF_FAME_BUTTON");
    int queue_button = tag && !strcmp(tag, "OCTR_RANKED_QUEUE_BUTTON");
    int signal = 0;
    if (self && event) {
        const char *type = meta_name(event);
        if (hold_public_root_event(tag,type)) return;
        const int gain = type && (!strcmp(type, "igGuiEventProjectGainFocus") ||
                                  !strcmp(type, "igGuiEventPlaceableGainFocus"));
        if (gain && (ranked_button || hall_of_fame_button || queue_button)) runtime_online_mode_selector_left();
        if (gain) native_return_focus(self, 0);
        /* The Discord announcement's Join (ryunet_ranked.txt): once, where the focus was put on Ranked. */
        if (gain && ranked_button && __atomic_exchange_n(&ranked_request_notice, 0, __ATOMIC_SEQ_CST)) {
            const int mode = __atomic_load_n(&ranked_request_mode, __ATOMIC_SEQ_CST);
            notice(mode == 1 ? "A Ranked Itemless room is waiting for players. Choose Ranked and then Itemless to join it."
                             : "A Ranked Normal room is waiting for players. Choose Ranked and then Normal to join it.");
        }
        /* the content notice's Continue (Confirm 8) or Back (9): leave the refused search */
        if (__atomic_load_n(&content_return, __ATOMIC_SEQ_CST) == 1 && type &&
            (!strcmp(type, "igGuiEventFocusInputPressed") || !strcmp(type, "igGuiEventProjectInputPressed"))) {
            int pressed = 0;
            memcpy(&pressed, (char *)event + 0x18, sizeof pressed);
            if (pressed == 8 || pressed == 9) __atomic_store_n(&content_return, 2, __ATOMIC_SEQ_CST);
        }
        if (type && !strcmp(type, "igGuiEventFocusInputPressed")) {
            memcpy(&signal, (char *)event + 0x18, sizeof signal);
            if (signal != 8) clear_private_pending();
            else if (pending_private.target && resolve_private_target(&pending_private.target)==self) return;
        }
        if (type && pending_private.target &&
            ((!strcmp(type,"igGuiEventPlaceableLoseFocus") && resolve_private_target(&pending_private.target)==self) ||
             !strcmp(type,"igGuiEventProjectLoseFocus"))) clear_private_pending();
        if (type && (!strcmp(type,"igGuiEventProjectInputPressed") ||
                     !strcmp(type,"igGuiEventFocusInputRepeated") ||
                     !strcmp(type,"igGuiEventProjectInputRepeated"))) {
            memcpy(&signal,(char *)event+0x18,sizeof signal);
            if (signal != 8) clear_private_pending();
        }
        /* Confirm (8) is the input filter in both native button graphs. */
        if (signal == 9 && type) {
            const int pressed = !strcmp(type,"igGuiEventFocusInputPressed") ||
                                !strcmp(type,"igGuiEventProjectInputPressed");
            if (lobby_back_input(tag,ptr(self,0x20),pressed)) return;
        }
        const int confirm = type && !strcmp(type, "igGuiEventFocusInputPressed") && signal == 8;
        if (confirm && ranked_button && !ranked_entry_allowed()) return;
        /* The background search: pressed again while it runs, it stops; else on to the mode select. */
        if (confirm && queue_button) {
            if (runtime_ranked_queue_state()) {
                runtime_ranked_queue_leave("cancelled from the Online menu");
                notice("Background Ranked search cancelled.");
                return;
            }
            if (!ranked_entry_allowed()) return;
        }
        /* While it runs: no public matchmaking (a Ranked search now replaces it). */
        if (confirm && runtime_ranked_queue_state() && !queue_button && !hall_of_fame_button) {
            void *blist = *(void **)((char *)self + 0xe8);
            const int bcount = blist ? *(int *)((char *)blist + 0xc) : 0;
            void **bitems = blist ? *(void ***)((char *)blist + 0x20) : NULL;
            for (int i = 0; bitems && i < bcount; ++i) {
                const char *name = vsc_graph_name(bitems[i]);
                if (!name || strcmp(name, "Scripts.Graph.Octane_Lobby_Main_MatchmakingButton")) continue;
                /* Ranked itself: the background search stays until its search starts (runtime_ranked_queue_tick), so a
                 * player who goes back without searching keeps it (27/11). */
                if (!ranked_button) {
                    notice("You are searching Ranked in the background. Cancel it in the menu (Insert / L3+R3) > Ranked to play public matchmaking.");
                    return;
                }
            }
        }
        if (type && (((!strcmp(type, "igGuiEventFocusInputPressed") ||
                      !strcmp(type, "igGuiEventFocusInputRepeated")) && signal != 10) ||
                     (!strcmp(type, "igGuiEventProjectInputPressed") && signal == 10 &&
                      tag && !strcmp(tag, "OCTR_HOF_ROOT"))) &&
            runtime_hof_input(self, (unsigned)signal)) return;
        if (tag && !strcmp(tag, "OCTR_HOF_ROOT") && type && !strcmp(type, "igGuiEventProjectUnload")) runtime_hof_close();
        const int direction = type && (!strcmp(type, "igGuiEventFocusInputPressed") ||
                                       !strcmp(type, "igGuiEventFocusInputRepeated")) && signal < 8;
        if (confirm || gain || direction) {
            if (hall_of_fame_button) {
                if (confirm) { ranked_selected = 0; runtime_hof_open(); }
            }
            void *list = *(void **)((char *)self + 0xe8);
            int count = list ? *(int *)((char *)list + 0xc) : 0;
            void **items = list ? *(void ***)((char *)list + 0x20) : NULL;
            for (int i = 0; items && i < count; ++i) {
                const char *name = vsc_graph_name(items[i]);
                if (gain && !ranked_button && !hall_of_fame_button && !queue_button && name &&
                    !strcmp(name, "Scripts.Graph.Octane_Lobby_Main_MatchmakingButton"))
                    runtime_online_mode_selector_left();
                if (confirm && name && (!strcmp(name, "Scripts.Graph.Octane_Lobby_Main_MatchmakingButton") ||
                    !strcmp(name, "Scripts.Graph.Octane_Lobby_Main_PrivateMatchButton"))) {
                    runtime_online_mode_new_session();
                    runtime_room_mode_hosting();
                }
                if (confirm && name && !strcmp(name, "Scripts.Graph.Octane_Lobby_Main_MatchmakingButton")) {
                    ranked_selected = ranked_button || queue_button;
                    joined_ranked = ranked_selected; /* a fresh user choice wins over a stale snapshot */
                    background_choice = queue_button;
                    online_return_button = hall_of_fame_button ? 2 : queue_button ? 3 : ranked_button;
                    native_return_focus(self, 1);
                }
                if (name && !strcmp(name, "Scripts.Graph.Octane_Lobby_Main_PrivateMatchButton")) {
                    if (confirm) { ranked_selected = 0; joined_ranked = 0; }
                    if (gain) runtime_online_mode_selector_left();
                }
                if (confirm && private_room && name &&
                    !strcmp(name, "Scripts.Graph.Octane_Lobby_ModeSelect_GoToLobbyButton")) {
                    arm_private_room();
                    __atomic_store_n(&private_lobby_open,1,__ATOMIC_SEQ_CST);
                }
                if (confirm && ranked_selected && background_choice && runtime_ranked_queue_available() && !private_room && name &&
                    !strcmp(name, "Scripts.Graph.Octane_Lobby_ModeSelect_GoToLobbyButton")) {
                    /* the background search's mode: into the queue, no search; Back returns to the menu */
                    if (!ranked_entry_allowed() || !ranked_account_allowed()) return;
                    const int mode = runtime_online_mode_mode_select_index() == 1;
                    runtime_ranked_queue_join(mode);
                    notice("Searching Ranked in the background... you will be told when the match is ready.");
                    return;
                }
                if (confirm && ranked_selected && !private_room && name &&
                    !strcmp(name, "Scripts.Graph.Octane_Lobby_ModeSelect_GoToLobbyButton")) {
                    fprintf(stderr, "Ranked Go to lobby: selector %d, search %s\n", runtime_online_mode_mode_select_index(),
                            selected ? "ITEMLESS" : "NORMAL");
                    if (!ranked_entry_allowed()) return;
                    const int state = runtime_ranked_status(1);
                    if (state == -1) {
                        snprintf(checked_party, sizeof checked_party, "ranked-status");
                        defer_private(self, event, NULL);
                        pending_private.ranked = pending_private.target != NULL;
                    }
                    if (state != 1) return;
                    if (!ranked_account_allowed() || !public_content_allowed()) return;
                    /* Refuse before native entry can load the matchmaking scene. */
                    const int compatibility = ranked_lobby_check(1);
                    if (compatibility == -1) {
                        defer_private(self, event, NULL);
                        pending_private.ranked = pending_private.target != NULL;
                    }
                    if (compatibility != 1) return;
                }
                if (confirm && !private_room && name &&
                    !strcmp(name,"Scripts.Graph.Octane_Lobby_ModeSelect_GoToLobbyButton"))
                    go_to_lobby=1;
                if (confirm && private_gate && name && !strcmp(name, "Scripts.Graph.Octane_Lobby_PrivateGame_ButtonReady")) {
                    fprintf(stderr, "ITEMLESS: private ready/start gate reached before native transition\n");
                    int status=early_party_check(feature,1);
                    if (status == -1) { defer_private(self,event,NULL); return; }
                    if (status != 1) return;
                    memcpy(approval, checked_party, sizeof approval);
                    break;
                }
            }
        }
    }
    /* All other inputs and genuine room departures keep their native path. */
    const char *previous = dispatch_approved_party;
    if (approval[0]) dispatch_approved_party = approval;
    dispatch_lobby_event(self,event,go_to_lobby);
    /* The label override touches the shared comp instance through the nav's resolved text
     * reference: safe while the scene is live (focus and input events), but the LoseFocus
     * events also fire while the project is tearing down and the comp may already be gone. */
    if ((ranked_button || hall_of_fame_button || queue_button) && event) {
        const char *event_type = meta_name(event);
        if (!event_type || (strcmp(event_type, "igGuiEventPlaceableLoseFocus") &&
                            strcmp(event_type, "igGuiEventProjectLoseFocus"))) {
            menu_label(self, ranked_button ? "RANKED" : queue_button ? runtime_text("BACKGROUND SEARCH") : "HALL OF FAME");
            if (getenv("BB_GUI_DUMP")) gui_dump(self);
        }
    }
    dispatch_approved_party = previous;
}

static char *extend(const char *raw, unsigned limit, uint64_t token, int mode, int ranked) {
    if (!raw || *raw != '{' || !limit || limit > 65536 || !token) return NULL;
    size_t n = strnlen(raw, limit);
    if (n == limit || runtime_json_field(raw, "octr_itemless") || runtime_json_field(raw, "octr_ranked")) return NULL;
    char *out = malloc(n + 480);
    if (out) {
        size_t used = 0;
        /* Joined from a Discord announcement: that room, once, for a search of its mode in time. */
        uint64_t room = 0;
        if (ranked && __atomic_load_n(&ranked_request_mode, __ATOMIC_SEQ_CST) == mode &&
            check_clock() <= ranked_request_until)
            room = __atomic_exchange_n(&ranked_request_room, 0, __ATOMIC_SEQ_CST);
        if (room) fprintf(stderr, "Ranked join: searching for the announced room %llu\n", (unsigned long long)room);
        if (ranked && room) used = (size_t)snprintf(out, n + 480,
            "{\"octr_ranked\":{\"version\":2,\"mode\":%d,\"nonce\":\"%016" PRIx64 "\",\"room\":%llu},",
            mode, token, (unsigned long long)room);
        else if (ranked) used = (size_t)snprintf(out, n + 480,
            "{\"octr_ranked\":{\"version\":2,\"mode\":%d,\"nonce\":\"%016" PRIx64 "\"},",
            mode, token);
        else { out[0] = '{'; out[1] = 0; used = 1; }
        if (mode || !ranked) used += (size_t)snprintf(out + used, n + 480 - used,
            "\"octr_itemless\":{\"version\":1,\"mode\":%d,\"ranked\":2,\"private_cup\":1,\"private_teams\":1,\"private_difficulty\":1,\"collision_rules\":1,\"release\":\"%s\",\"nonce\":\"%016" PRIx64 "\",\"device\":\"%s\"},",
            mode, SACREDFIRE_RELEASE, token, ranked_device());
        snprintf(out + used, n + 480 - used, "%s", raw + 1);
    }
    return out;
}

static void *ABI register_client(void **result, void *self, const char *raw, unsigned limit) {
    pthread_mutex_lock(&mode_lock);
    if (!requeued_room && !matchmaking_room) reset_locked();
    const uint64_t generation=session_generation, promoting=lobby_promotion.room;
    const uint64_t detached=lobby_guest.detached ? lobby_guest.room : 0, ticket=lobby_guest.host;
    /* Leader searches snapshot the follower's capability before its native lobby reloads. */
    if (!registration_nonce && itemless_client_available()) registration_nonce = nonce();
    uint64_t token = itemless_client_available() ? registration_nonce : 0;
    pthread_mutex_unlock(&mode_lock);
    char *doc = token ? extend(raw, limit, token, 0, 0) : NULL;
    pthread_mutex_lock(&mode_lock);
    registration_nonce = doc ? token : 0;
    allow_party = registration_nonce != 0;
    pthread_mutex_unlock(&mode_lock);
    fprintf(stderr, "Public ITEMLESS: registering compatibility=%d\n", doc != NULL);
    void *r = native_register(result, self, doc ? doc : raw, doc ? (unsigned)strlen(doc)+1 : limit);
    /* This only records that registration was submitted. Native completion
     * and host role on the manager's active session are checked separately. */
    if ((promoting || detached) && result && *result) {
        pthread_mutex_lock(&mode_lock);
        if (detached && generation==session_generation && detached==lobby_guest.room &&
            ticket==lobby_guest.host && lobby_guest.detached &&
            (doc || (!confirmed_itemless && !confirmed_ranked))) lobby_guest.registered=1;
        if (promoting && generation==session_generation && promoting==lobby_promotion.room &&
            (doc || (!confirmed_itemless && !confirmed_ranked))) lobby_promotion.registered=1;
        pthread_mutex_unlock(&mode_lock);
    }
    free(doc);
    return r;
}
/* The native party role and the other member's name (the host, when we are a guest). Used to
 * mirror a queueing party into a server-backed session like private rooms have. */
static int matchmaking_party_host(char host_name[24]) {
    host_name[0] = 0;
    unsigned char *party = party_manager ? *party_manager : NULL;
    unsigned char *session = party ? *(void **)(party + 0x18) : NULL;
    unsigned char *connection = session ? *(void **)(session + 0x10) : NULL;
    int role = 0;
    if (connection) memcpy(&role, connection + 0x118, sizeof role);
    void *roster = party ? *(void **)(party + 0x30) : NULL;
    int count = roster ? *(int *)((char *)roster + 12) : 0;
    void **items = roster ? *(void ***)((char *)roster + 0x20) : NULL;
    if (count < 0 || count > 8 || !items) count = 0;
    for (int i = 0; i < count; ++i) {
        if (!items[i] || *((unsigned char *)items[i] + 0x2c)) continue; /* skip the local player */
        const char *name = *(const char **)((char *)items[i] + 0x10);
        if (name && *name) { snprintf(host_name, 24, "%s", name); break; }
    }
    return role;
}
static void *ABI start_search(void **result, void *self, const char *raw, unsigned limit, void *response) {
    pthread_mutex_lock(&mode_lock);
    int hold=(guest_holding_locked(lobby_guest.room) || transport_close_locked(matchmaking_room,check_clock()) ||
              guest_return_pending_locked(0)) && check_clock()>=vote_back_until;
    pthread_mutex_unlock(&mode_lock);
    if (hold && !runtime_replay_race_active() && !runtime_online_mode_race_running() &&
        !runtime_room_mode_race_frozen()) {
        *result=NULL;
        return result;
    }
    /* The host just left the queue. Native recreates the party and auto-issues start_search with
     * the guest's own (default Casual) mode. Swallow that one automatic search; do_queue_abort
     * handles the return to ModeSelect / Waiting on host. A real Play press later is not suppressed. */
    if (check_clock() < __atomic_load_n(&suppress_search_until, __ATOMIC_SEQ_CST)) {
        __atomic_store_n(&suppress_search_until, 0, __ATOMIC_SEQ_CST); /* swallow just that one */
        fprintf(stderr, "Public matchmaking: suppressed native auto-search after host left queue\n");
        *result = NULL;
        return result;
    }
    if (rejection[0]) { *result = NULL; return result; }
    /* any public search (Normal, Itemless, Ranked): character mods only (private rooms never search).
     * The notice first; its Continue (or Back) stops the search and goes back to the lobby
     * (placeable_event, then runtime_public_itemless_update). */
    if (!strcmp(runtime_online_content(), "modified")) {
        fprintf(stderr, "Public ITEMLESS: search refused: online content is modified (private rooms only)\n");
        notice(public_refusal_notice());
        __atomic_store_n(&content_return, 1, __ATOMIC_SEQ_CST);
        *result = NULL;
        return result;
    }
    /* A matchmaking search is never a private room: the party's room flag must not open the
     * private lobby (map selector) while the host waits for opponents (2026-11-17). */
    clear_room_private(party_manager ? *party_manager : NULL);
    /* Mirror the queueing party into a server session so a host quit is visible immediately,
     * exactly like a private room. No ctrRoom exists yet to carry that information. */
    char mm_host[24];
    const int mm_role = matchmaking_party_host(mm_host);
    runtime_party_server_matchmaking(mm_role == 1, mm_host);
    if (ranked_selected) {
        /* each refusal named in the log (01/12: the background search's direct entry was refused here unseen) */
        if (!ranked_entry_allowed()) {
            fprintf(stderr, "Public matchmaking: Ranked search refused (entry not allowed)\n");
            *result = NULL; return result;
        }
        if (runtime_ranked_status(0) != 1) {
            fprintf(stderr, "Public matchmaking: Ranked search refused (the server's Ranked status is not known/open yet)\n");
            *result = NULL; return result;
        }
        /* A pending check never blocks or pops a notice: the search document carries the party,
         * and the server validates it in its own asynchronous startSearch, like the game does. */
        if (ranked_party_check(raw) == 0) {
            fprintf(stderr, "Public matchmaking: Ranked search refused (party check)\n");
            *result = NULL; return result;
        }
    }
    pthread_mutex_lock(&mode_lock);
    uint64_t previous_mark=public_search_since ? public_search_since : matchmaking_search ? search_mark : 0;
    int previous_elapsed=public_search_since ? 0 : search_elapsed_base;
    reset_locked();
    arm_party_return();
    search_mark=previous_mark ? previous_mark : check_clock();
    search_elapsed_base=previous_mark ? previous_elapsed : 0;
    search_is_ranked=!!ranked_selected;
    if (!selected && !ranked_selected) matchmaking_search=1;
    pthread_mutex_unlock(&mode_lock);
    fprintf(stderr, "Public matchmaking: starting %s %s search\n", ranked_selected ? "RANKED" : "CASUAL", selected ? "ITEMLESS" : "NORMAL");
    if (network_manager && *network_manager) {
        const unsigned char *net = *network_manager;
        int type = 0, playlist = 0;
        memcpy(&type, net + 0x13c, sizeof type);
        memcpy(&playlist, net + 0x140, sizeof playlist);
        fprintf(stderr, "Public matchmaking: game type %d, playlist %d\n", type, playlist);
        if (type != 2 && playlist >= 0 &&   /* 2: Battle */
            (!mm_known || type != mm_game_type || playlist != mm_playlist)) {
            mm_game_type = type; mm_playlist = playlist; mm_known = 1;
            mm_values_save();
        }
    }
    if (!selected && !ranked_selected) {
        void *r = native_search(result, self, raw, limit, response);
        if (!*result) runtime_public_itemless_reset();
        return r;
    }
    if (!itemless_client_available() || (selected && !runtime_public_itemless_available()) ||
        !raw || strnlen(raw, limit) == limit) {
        *result = NULL;
        if (!rejection[0]) reject_search("Cannot verify party compatibility. Please retry before matchmaking.");
        return result;
    }
    /* Public startSearch validates the full party on the server. Let its native
     * async task own waiting/errors; an HTTP preflight can expire mid-transition. */
    uint64_t token = nonce();
    char *doc = extend(raw, limit, token, selected, ranked_selected);
    if (!doc) { *result = NULL; reject_search("Cannot prepare matchmaking search."); return result; }
    pthread_mutex_lock(&mode_lock);
    request_nonce = token;
    searching = 1;
    matchmaking_search = 1;
    pthread_mutex_unlock(&mode_lock);
    void *r = native_search(result, self, doc, (unsigned)strlen(doc)+1, response);
    free(doc);
    if (!*result) runtime_public_itemless_reset();
    return r;
}
static void *ABI cancel_search(void **result, void *self, uint64_t id, void *response) {
    /* Cancelling the old search can follow a successful join. Room departure has its own task. */
    pthread_mutex_lock(&mode_lock);
    if (!matchmaking_room && !requeued_room) reset_locked();
    pthread_mutex_unlock(&mode_lock);
    return native_cancel(result, self, id, response);
}
/* Tell RyuNET the instant a player exits a found matchmaking room. Without this the server
 * only learns on RyuNET connection close ~10s later and keeps a ghost member in the room.
 * The room id is STICKY: native Quit calls cancel_search/reset before menu_return, so
 * matchmaking_room is often already 0 by the time the leave hook runs. Both menu_return and
 * leave_lobby can fire for one exit; report once. */
void runtime_public_itemless_prepare_host_quit(void) {
    const uint64_t room = __atomic_load_n(&left_room_pending, __ATOMIC_SEQ_CST);
    if (!room || room == prepromoted_room || !runtime_replay_race_active()) return;
    void *session = match_session_manager && *match_session_manager ? ptr(*match_session_manager,0x28) : NULL;
    void *connection = session ? ptr(session,0x10) : NULL;
    int role = 0;
    if (connection) memcpy(&role,(unsigned char *)connection+0x118,sizeof role);
    if (role != 1) return;
    const char *me = runtime_np_get_online_name();
    char target[256], body[64];
    snprintf(target,sizeof target,"/ryunet/room-promote?name=%s&room=%" PRIu64 "&auto=1",me ? me : "",room);
    const int status = runtime_ryunet_request("POST",target,body,sizeof body);
    if (status == 200) prepromoted_room = room;
    fprintf(stderr,"Matchmaking: room %" PRIu64 " pre-leave promotion status=%d\n",room,status);
}
void runtime_public_itemless_begin_race_quit(void) {
    __atomic_store_n(&local_race_quitting,1,__ATOMIC_RELEASE);
    runtime_public_itemless_prepare_host_quit();
}
static void notify_room_left(void) { notify_room_left_via("native"); }
static void notify_room_left_via(const char *via) {
    pthread_mutex_lock(&mode_lock);
    if (vote_back_until && check_clock()<vote_back_until) via="back";
    vote_listener_hint=vote_listener_until=0;
    vote_recovery_room=0;
    clear_lobby_promotion_locked();
    clear_lobby_guest_locked();
    pthread_mutex_unlock(&mode_lock);
    const uint64_t room = __atomic_load_n(&left_room_pending, __ATOMIC_SEQ_CST);
    const int keep_party = !entry_private && __atomic_load_n(&party_at_entry,__ATOMIC_SEQ_CST) > 1;
    /* A queue exit can follow an earlier room exit. Keep its premade session
     * alive even when the native leave handler fires twice. */
    if (!room) {
        pthread_mutex_lock(&mode_lock);
        uint64_t previous = matchmaking_search ? requeued_room : 0;
        pthread_mutex_unlock(&mode_lock);
        if (previous) {
            char target[256], body[128];
            const char *me = runtime_np_get_online_name();
            snprintf(target,sizeof target,"/ryunet/room-left?name=%s&room=%" PRIu64 "&cancel_requeue=1",
                     me ? me : "",previous);
            runtime_ryunet_request("POST",target,body,sizeof body);
        }
        runtime_party_server_matchmaking_leave(keep_party);
        return;
    }
    if (__atomic_exchange_n(&room_left_reported, 1, __ATOMIC_SEQ_CST)) return;
    runtime_public_itemless_prepare_host_quit();
    __atomic_store_n(&left_room_pending, 0, __ATOMIC_SEQ_CST);
    const char *me = runtime_np_get_online_name();
    char target[512], body[64];
    snprintf(target, sizeof target, "/ryunet/room-left?name=%s&room=%llu&via=%s",
             me ? me : "", (unsigned long long)room,via);
    const int status = runtime_ryunet_request("POST", target, body, sizeof body);
    if (status == 200) {
        /* The found room ended, not the menu party. Clear queue tracking even for solo entrants. */
        runtime_party_server_matchmaking_leave(1);
        __atomic_store_n(&party_exit_sent,1,__ATOMIC_SEQ_CST);
        send_confirmed_departure(room);
    }
    fprintf(stderr, "Online party: room-left room=%llu status=%d via=%s\n",
            (unsigned long long)room, status,via);
}
static void *ABI leave_lobby(void **result, void *self, uint64_t id) {
    pthread_mutex_lock(&mode_lock);
    const int stale = id && (id == requeued_room || (matchmaking_room && matchmaking_room != id));
    pthread_mutex_unlock(&mode_lock);
    if (stale) return native_leave(result, self, id);
    if (result && !runtime_replay_race_active() && !runtime_online_mode_race_running() &&
        !runtime_room_mode_race_frozen() && retain_vote_guest(id,1)) {
        *result=NULL;
        return result;
    }
    notify_room_left();
    /* This callback decodes the leave reply; scene teardown belongs to menu return. */
    void *value = native_leave(result, self, id);
    runtime_public_itemless_reset();
    return value;
}

/* Validate tokens against the authoritative confirmation document, never the host document. */
static int confirmation_mode(const char *confirmation_doc, const char *key, uint64_t room, uint64_t token, int mode) {
    const char *value = runtime_json_field(confirmation_doc, key);
    char prefix[80], wanted[17];
    snprintf(prefix, sizeof prefix, "\"2/%" PRIu64 "/%d/", room, mode);
    snprintf(wanted, sizeof wanted, "%016" PRIx64, token);
    if (!value || !token || strncmp(value, prefix, strlen(prefix))) return 0;
    value += strlen(prefix);
    int match = 0, count = 0;
    while (*value && *value != '"') {
        if (strnlen(value, 16) < 16) return 0;
        for (int i=0; i<16; ++i) if (!isxdigit((unsigned char)value[i])) return 0;
        if (!memcmp(value, wanted, 16)) match = 1;
        value += 16;
        if (++count > 16) return 0;
        if (*value == '"') break;
        if (*value++ != ',') return 0;
    }
    return *value == '"' && match;
}
static int confirmation(const char *doc, uint64_t room, uint64_t token) {
    return confirmation_mode(doc, "octr_itemless_v1", room, token, 1);
}
static int accept_entry(void *owner, uint64_t room, const char *confirmation_doc, unsigned length, int entry) {
    if (!confirmation_doc || length > 65536 || strnlen(confirmation_doc, (size_t)length + 1) != length) {
        fprintf(stderr, "Public ITEMLESS: invalid confirmation length=%u room=%" PRIu64 "\n", length, room);
        return 0;
    }
    const int party_guest=runtime_room_mode_following();
    pthread_mutex_lock(&mode_lock);
    if (lobby_promotion.room && (room!=lobby_promotion.room || owner!=matchmaking_owner || entry)) {
        pthread_mutex_unlock(&mode_lock);
        return 0;
    }
    if (!searching && !matchmaking_search && !(allow_party && party_guest) &&
        !(matchmaking_room==room && matchmaking_owner==owner)) {
        pthread_mutex_unlock(&mode_lock);
        return 0; /* A cancelled host search must not rejoin through its registration nonce. */
    }
    if (entry && matchmaking_room && (matchmaking_room!=room ||
        (matchmaking_owner==owner && (entry==1 || matchmaking_created)))) {
        pthread_mutex_unlock(&mode_lock);
        return 0;
    }
    uint64_t token = searching ? request_nonce : allow_party && party_guest ? registration_nonce : 0;
    int wants_itemless = searching && selected;
    int wants_ranked = searching && ranked_selected;
    int itemless_advertised = runtime_json_field(confirmation_doc, "octr_itemless_v1") != NULL;
    int ranked_advertised = runtime_json_field(confirmation_doc, "octr_ranked_v1") != NULL;
    int itemless_valid = runtime_public_itemless_available() && confirmation(confirmation_doc, room, token);
    int ranked_valid = itemless_client_available() &&
        (confirmation_mode(confirmation_doc, "octr_ranked_v1", room, token, 0) ||
         confirmation_mode(confirmation_doc, "octr_ranked_v1", room, token, 1));
    int ranked_mode_ok = !wants_ranked || confirmation_mode(confirmation_doc, "octr_ranked_v1", room, token, selected);
    int valid = ((!itemless_advertised && !wants_itemless) || itemless_valid) &&
                ((!ranked_advertised && !wants_ranked) || (ranked_valid && ranked_mode_ok));
    if (room && room==confirmed_room && (entry==2 || lobby_promotion.room || lobby_guest.room ||
        runtime_json_field(confirmation_doc,"octr_listener_pending") ||
        runtime_json_field(confirmation_doc,"octr_listener_ready")))
        valid=valid && (!confirmed_ranked || ranked_advertised) &&
              (!confirmed_itemless || itemless_advertised);
    if (valid && (itemless_advertised || ranked_advertised)) {
        confirmed_room = room; room_owner = owner;
        confirmed_itemless = itemless_advertised;
        confirmed_ranked = ranked_advertised;
        joined_ranked = ranked_advertised; /* sticky: survives reset, for takeover re-search */
        joined_itemless = confirmed_itemless; /* re-queue the same Classic/Ranked variant */
    } else if (confirmed_room == room || (!itemless_advertised && !ranked_advertised)) {
        confirmed_room = 0; room_owner = NULL;
        confirmed_itemless = confirmed_ranked = 0;
    }
    if (valid) {
        if (room!=matchmaking_room) clear_lobby_promotion_locked();
        if (room!=matchmaking_room || entry==2) clear_lobby_guest_locked();
        clear_room_private(party_manager ? *party_manager : NULL);
        const char *waiting = runtime_json_field(confirmation_doc, "octr_waiting_for_opponent");
        int count = 0;
        if (waiting && !strncmp(waiting,"true",4)) {
            const char *players = runtime_json_field(confirmation_doc, "octr_waiting_players");
            count = players ? atoi(players) : 1;
            if (count < 1 || count > 8) count = 1;
        }
        if (entry == 1) prepare_requeue_host = 0;
        int joining = !ranked_advertised && !runtime_replay_race_active() && !runtime_online_mode_race_running() &&
                      runtime_online_mode_room_players() < 2;
        __atomic_store_n(&awaiting_public_peer,joining,__ATOMIC_RELEASE);
        if ((!count && !joining) || ranked_advertised) public_search_since = 0;
        else if (!public_search_since || matchmaking_room != room) {
            uint64_t elapsed_ms = (uint64_t)search_elapsed_base * 1000;
            public_search_since = !matchmaking_room && search_mark > elapsed_ms ? search_mark - elapsed_ms : check_clock();
        }
        __atomic_store_n(&waiting_for_opponent, count, __ATOMIC_RELEASE);
        const char *recovery=runtime_json_field(confirmation_doc,"octr_vote_recover");
        const uint64_t previous_recovery=vote_recovery_room;
        vote_recovery_room=count && ranked_valid && recovery && !strncmp(recovery,"true",4) ? room : 0;
        if (previous_recovery==room && !vote_recovery_room && room &&
            lobby_guest.room==room && lobby_guest.recovering) {
            const uint64_t protect=check_clock()+10000;
            lobby_guest.stable_until=protect;
            if (lobby_guest.until<protect) lobby_guest.until=protect;
        }
        if (vote_recovery_room) {
            vote_grid_committed=0;
            vote_rows_until=0;
            vote_transport_until=0;
            vote_listener_hint=vote_listener_until=0;
            if (room!=previous_recovery || entry==2 ||
                (lobby_guest.room==room && runtime_json_field(confirmation_doc,"octr_listener_pending") &&
                 vote_number(runtime_json_field(confirmation_doc,"octr_listener_pending"),0)!=lobby_guest.host)) {
                vote_paused_at=vote_paused_host=0;
                ++vote_epoch;
                vote_guard_until=check_clock()+VOTE_RENEW_MS;
                pthread_mutex_lock(&ranked_clock_lock);
                ranked_clock_at=0;
                pthread_mutex_unlock(&ranked_clock_lock);
            }
            checked_room=0;
            __atomic_store_n(&short_sent_room,0,__ATOMIC_SEQ_CST);
        } else if (room && room==previous_recovery) {
            /* The release packet and native roster arrive on different
             * connections. Only carry names for this ballot, never seats. */
            vote_rows_until=check_clock()+10000;
            /* Ignore a paused reply from before release. A live heartbeat
             * now has to confirm that the minimum is connected again. */
            ++vote_epoch;
            vote_paused_at=vote_paused_host=0;
            pthread_mutex_lock(&ranked_clock_lock);
            ranked_clock_at=0;
            pthread_mutex_unlock(&ranked_clock_lock);
        }
        arm_party_return();
        if (matchmaking_room != room) {
            __atomic_store_n(&local_race_quitting,0,__ATOMIC_RELEASE);
            __atomic_store_n(&had_public_race,0,__ATOMIC_RELEASE);
        }
        matchmaking_room = room;
        runtime_ranked_vote_accept(room, confirmation_doc, ranked_advertised);
        __atomic_store_n(&left_room_pending, room, __ATOMIC_SEQ_CST); /* sticky across reset */
        __atomic_store_n(&room_left_reported, 0, __ATOMIC_SEQ_CST); /* new room: allow a leave notice */
        matchmaking_owner = owner;
        matchmaking_search = 0;
        if (entry)
            matchmaking_created=entry==2;
        if (entry) lobby_join_search=0;
    }
    pthread_mutex_unlock(&mode_lock);
    if (!valid) {
        reject_search("Matchmaking lobby confirmation failed. Please search again.");
        return 0;
    }
    return 1;
}
static void *ptr(const void *p, size_t offset) { void *v; memcpy(&v,(const char *)p+offset,8); return v; }
static uint64_t lobby_host_pid(const char *host) {
    const char *listen=runtime_json_field(host,"listen_server");
    if (!listen || *listen!='{') return 0;
    const char *end=strchr(listen,'}');
    char object[512];
    if (!end || (size_t)(end-listen+1)>=sizeof object) return 0;
    memcpy(object,listen,(size_t)(end-listen+1));
    object[end-listen+1]=0;
    const char *id=runtime_json_field(object,"host_player_id");
    return id ? strtoull(id,NULL,10) : 0;
}
static int accept(void *owner, uint64_t room, const char *doc, unsigned length) {
    return accept_entry(owner,room,doc,length,0);
}
static void ABI joined(void *self, uint64_t search, uint64_t room, const char *host, unsigned hn, const char *confirmation_doc, unsigned bn) {
    const uint64_t host_pid=lobby_host_pid(host);
    if (!accept_entry(self, room, confirmation_doc, bn,1)) return;
    pthread_mutex_lock(&mode_lock);
    if (room==matchmaking_room && self==matchmaking_owner && !matchmaking_created) {
        lobby_join_search=search;
        if (host_pid) __atomic_store_n(&race_lobby_host_pid,host_pid,__ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&mode_lock);
    void *manager=match_session_manager ? *match_session_manager : NULL;
    if (manager && (ptr(manager,0x18) || ptr(manager,0x20))) {
        /* Join must reuse the session published by the pending native HostSession task. */
        struct PendingLobbyCreate *pending=host && hn<=65536 ? malloc(sizeof *pending+hn+bn+2) : NULL;
        if (!pending) { reject_search("Cannot prepare matchmaking lobby. Please search again."); return; }
        *pending=(struct PendingLobbyCreate){room,search,0,hn,bn};
        memcpy(pending->docs,host,hn);pending->docs[hn]=0;
        memcpy(pending->docs+hn+1,confirmation_doc,bn);pending->docs[hn+1+bn]=0;
        pthread_mutex_lock(&mode_lock);
        free(pending_lobby_join);
        pending_lobby_join=pending;
        pthread_mutex_unlock(&mode_lock);
        fprintf(stderr,"Matchmaking: waiting for native session before join room=%" PRIu64 "\n",room);
        return;
    }
    native_join(self, search, room, host, hn, confirmation_doc, bn);
}
/* Native Back resets the race session. Send its peer message while the session still owns the connection. */
static void send_confirmed_departure(uint64_t departing_room) {
    if (!native_send_departure || !match_session_manager || !*match_session_manager) return;
    pthread_mutex_lock(&mode_lock);
    uint64_t room = 0;
    if (matchmaking_owner) memcpy(&room, matchmaking_owner + 0x958, sizeof room);
    int leaving = room == departing_room && room && room == matchmaking_room && room != departure_sent_room;
    pthread_mutex_unlock(&mode_lock);
    if (!leaving) return;
    void *session = ptr(*match_session_manager, 0x28);
    void *connection = session ? ptr(session, 0x10) : NULL;
    int role = connection ? *(int *)((char *)connection + 0x118) : 0;
    /* Host message 0x34 disbands the survivor's native session during requeue. */
    if (role != 2) return;
    void *list = participants && *participants ? ptr(*participants, 0x10) : NULL;
    int count = list ? *(int *)((char *)list + 12) : 0;
    void **rows = list ? ptr(list, 0x20) : NULL;
    int i = 0;
    for (; rows && count <= 8 && i < count && rows[i]; ++i)
        if (*(unsigned *)((char *)rows[i] + 0x20) <= 7) break;
    if (!rows || count > 8 || i >= count || !rows[i]) return;
    pthread_mutex_lock(&mode_lock);
    int send = room == matchmaking_room && room != departure_sent_room;
    if (send) departure_sent_room = room;
    pthread_mutex_unlock(&mode_lock);
    if (send) {
        native_send_departure();
        fprintf(stderr, "Matchmaking: confirmed departure sent room=%" PRIu64 " role=%d\n", room, role);
    }
}
/* The native peer-leave receiver at a540e2 removes this participant, then disconnects
 * its gameplay peer by account ID. The server confirms the same ID in the room push. */
static void apply_lobby_departure(uint64_t pid) {
    if (!native_remove_player || !native_disconnect_player || runtime_replay_race_active() ||
        runtime_online_mode_race_running()) return;
    void *manager = participants ? *participants : NULL;
    void *list = manager ? ptr(manager, 0x10) : NULL;
    void **rows = list ? ptr(list, 0x20) : NULL;
    int count = list ? *(int *)((char *)list + 12) : 0;
    for (int i = count; rows && i > 0 && count <= 8; --i) {
        unsigned char *player = rows[i - 1];
        uint64_t account = 0;
        if (!player || *(unsigned *)(player + 0x20) <= 7) continue;
        memcpy(&account, player + 0xa8, sizeof account);
        if (account != pid) continue;
        native_remove_player(manager, player);
        void *session = match_session_manager && *match_session_manager ? ptr(*match_session_manager, 0x28) : NULL;
        if (session) {
            __atomic_fetch_add((int *)((char *)session + 8), 1, __ATOMIC_SEQ_CST);
            native_disconnect_player(session, pid);
            native_release_object(session);
        }
        fprintf(stderr, "Matchmaking: applied native departure pid=%" PRIu64 "\n", pid);
        return;
    }
}
static void apply_room_update(uint64_t room, uint64_t version, const char *doc, int requeue) {
    const char *field = runtime_json_field(doc, "octr_departed_pid");
    uint64_t pid = field ? strtoull(field, NULL, 10) : 0;
    const char *name = runtime_json_field(doc, "octr_departed_name");
    size_t length = name && *name == '"' ? strspn(name + 1, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") : 0;
    pthread_mutex_lock(&mode_lock);
    int current = room == matchmaking_room && (room != last_departure_room || version >= last_departure_version);
    if (current && (room != last_departure_room || version > last_departure_version)) {
        last_departure_room = room;
        last_departure_version = version;
        last_departure_pid = 0;
    }
    int fresh = current && pid && pid != last_departure_pid;
    if (fresh) last_departure_pid = pid;
    /* Native disconnect can synchronously cancel the old lobby. Protect the replacement search first. */
    if (current && requeue) resume_room_search(room);
    pthread_mutex_unlock(&mode_lock);
    if (!fresh) return;
    apply_lobby_departure(pid);
    if (!bbgpu_notify) return;
    /* Finishing a race leaves the room, but retained premade members did not leave the party. */
    struct runtime_ranked_result result;
    const int ranked_finished=runtime_ranked_result_copy(&result) && result.room==room;
    if (__atomic_load_n(&had_public_race,__ATOMIC_ACQUIRE) &&
        (ranked_finished || (!runtime_replay_race_active() && !runtime_online_mode_race_running()))) {
        void *party = party_manager ? *party_manager : NULL;
        void *roster = party ? ptr(party,0x30) : NULL;
        int count = roster ? *(int *)((char *)roster+12) : 0;
        void **members = roster ? ptr(roster,0x20) : NULL;
        for (int i=0; members && count<=8 && i<count; ++i) {
            uint64_t member=0;
            if (members[i]) memcpy(&member,(char *)members[i]+0x18,sizeof member);
            if (member==pid) return;
        }
    }
    char message[64];
    if (length >= 3 && length <= 16 && name[length + 1] == '"')
        snprintf(message, sizeof message, "%.*s left", (int)length, name + 1);
    else
        snprintf(message, sizeof message, "Player %" PRIu64 " left", pid);
    bbgpu_notify("Matchmaking", message, "", 7, NULL, 0);
}
/* Save only accepted documents. A newer same-host update replaces the pending
 * roster but must never extend the deadline or restart the native task. */
static void stage_lobby_create_locked(uint64_t search, uint64_t room, uint64_t version, uint64_t host_pid,
                                      const char *host, unsigned hn, const char *doc, unsigned bn) {
    struct LobbyPromotion *p=&lobby_promotion;
    if (!p->room) {
        const uint64_t now=check_clock();
        *p=(struct LobbyPromotion){.room=room,.host=host_pid,.until=now+10000,
            .limit=vote_recovery_room==room ? now+VOTE_TRANSFER_MAX_MS : 0};
        fprintf(stderr,"Matchmaking: room %" PRIu64 " preparing lobby host version=%" PRIu64 "\n",room,version);
    }
    free(p->create);
    p->create=NULL;
    if (!host_pid || !host || !hn || hn>65536 || !doc || bn>65536 ||
        !native_start_match_host || !native_create || !match_session_manager) return;
    struct PendingLobbyCreate *next=malloc(sizeof *next+hn+bn+2);
    if (!next) return;
    *next=(struct PendingLobbyCreate){room,search,version,hn,bn};
    memcpy(next->docs,host,hn);
    next->docs[hn]=0;
    memcpy(next->docs+hn+1,doc,bn+1);
    p->create=next;
    if (last_departure_room!=room || version>last_departure_version) {
        last_departure_room=room;
        last_departure_version=version;
        last_departure_pid=0;
    }
}

/* Lobby callbacks and this tick run on the game thread. Native calls can
 * synchronously retire an owner, start a registration, or report a real exit.
 * Never hold mode_lock across those calls or reuse the previous owner after one. */
static int step_lobby_promotion(uint64_t now) {
    const int racing=runtime_replay_race_active() || runtime_online_mode_race_running();
    pthread_mutex_lock(&mode_lock);
    struct LobbyPromotion *p=&lobby_promotion;
    const uint64_t room=p->room;
    if (!room) {
        pthread_mutex_unlock(&mode_lock);
        return 0;
    }
    if (racing) {
        /* Never send a lobby-state CreateLobby after the race has begun.
         * Leave any subsequent race promotion to the normal racing path. */
        clear_lobby_promotion_locked();
        matchmaking_created=0;
        pthread_mutex_unlock(&mode_lock);
        return 1;
    }
    if (room!=matchmaking_room || !matchmaking_created ||
        __atomic_load_n(&queue_abort_pending,__ATOMIC_ACQUIRE) ||
        __atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE) ||
        __atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE)!=room ||
        __atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE)!=p->host) {
        clear_lobby_promotion_locked();
        pthread_mutex_unlock(&mode_lock);
        return 1;
    }
    if (p->create && p->until<=now+2000 && p->until<p->limit)
        renew_transfer_locked(room,p->host,now,p->limit,&p->until);
    if (!p->create || now>=p->until) {
        fprintf(stderr,"Matchmaking: room %" PRIu64 " lobby host %s\n",room,
                p->create ? "listener timed out" : "preparation failed");
        clear_lobby_promotion_locked();
        pthread_mutex_unlock(&mode_lock);
        runtime_public_itemless_abort_queue();
        notify_room_left_via("host_timeout");
        notice("Could not take over the matchmaking lobby. Please search again.");
        return 1;
    }
    void *manager=match_session_manager ? *match_session_manager : NULL;
    if (!manager || ptr(manager,0x18) || ptr(manager,0x20)) {
        pthread_mutex_unlock(&mode_lock);
        return 1;
    }
    void *session=ptr(manager,0x28);
    void *connection=session ? ptr(session,0x10) : NULL;
    int role=0;
    if (connection) memcpy(&role,(unsigned char *)connection+0x118,sizeof role);
    if (role!=1) {
        int start=(!session || connection) && now>=p->retry_at;
        if (start) p->retry_at=now+1000;
        pthread_mutex_unlock(&mode_lock);
        if (start) native_start_match_host(manager);
        return 1;
    }
    /* Resolve the current owner from the same idle manager as the listener.
     * A destroyed guest must have registered its replacement on this very
     * generation. A task handle by itself is never proof of host readiness. */
    unsigned char *owner=ptr(manager,0x10);
    if (!owner || (p->detached ? !p->registered : owner!=matchmaking_owner)) {
        pthread_mutex_unlock(&mode_lock);
        return 1;
    }
    uint64_t current=0;
    memcpy(&current,owner+0x958,sizeof current);
    if (current && current!=room) {
        pthread_mutex_unlock(&mode_lock);
        return 1;
    }
    matchmaking_owner=owner;
    if (confirmed_room==room) room_owner=owner;
    struct PendingLobbyCreate *ready=p->create;
    p->create=NULL;
    clear_lobby_promotion_locked();
    promoted_room=room;
    promoted_guard_until=now+2000;
    pthread_mutex_unlock(&mode_lock);
    const char *doc=ready->docs+ready->host_len+1;
    fprintf(stderr,"Matchmaking: room %" PRIu64 " native lobby host ready version=%" PRIu64 "\n",room,ready->version);
    native_create(owner,ready->search,room,ready->version,ready->docs,ready->host_len,doc,ready->backend_len);
    apply_room_update(room,ready->version,doc,0);
    free(ready);
    return 1;
}

/* A native guest object can retire even before the election arrives. In
 * that gap no callback pointer is a safe owner. Require the pending/ready
 * listener of this very ballot, then verify the usual admission token. */
static uint64_t listener_pid(const char *value);
static int held_listener(const char *doc,unsigned length,uint64_t seed,uint64_t pid,int promote) {
    if (!seed || !pid || !doc || length>65536 || strnlen(doc,(size_t)length+1)!=length ||
        vote_number(runtime_json_field(doc,"octr_vote_seed"),0)!=seed ||
        runtime_json_field(doc,"octr_departed_pid") || runtime_json_field(doc,"octr_party_return") ||
        runtime_json_field(doc,"octr_requeue")) return 0;
    const char *waiting=runtime_json_field(doc,"octr_waiting_for_opponent");
    const char *hold=runtime_json_field(doc,"octr_vote_recover");
    const char *pending=runtime_json_field(doc,"octr_listener_pending");
    const char *ready=runtime_json_field(doc,"octr_listener_ready");
    return waiting && !strncmp(waiting,"true",4) && hold && !strncmp(hold,"true",4) &&
           !!pending!=!!ready && (!promote || pending) && listener_pid(pending ? pending : ready)==pid;
}
static void ABI created(void *self, uint64_t search, uint64_t room, uint64_t version, const char *host, unsigned hn, const char *confirmation_doc, unsigned bn) {
    if (!host || hn>65536 || strnlen(host,(size_t)hn+1)!=hn) return;
    const uint64_t host_pid=lobby_host_pid(host);
    const int racing=runtime_replay_race_active() || runtime_online_mode_race_running();
    pthread_mutex_lock(&mode_lock);
    const int detached=lobby_guest.detached && !matchmaking_owner;
    const int registered=detached && lobby_guest.registered;
    if (detached) {
        if (racing || runtime_room_mode_race_frozen() || !guest_holding_locked(room) ||
            !seated_ballot_locked(room,check_clock()) || !version || version<lobby_guest.version ||
            host_pid==lobby_guest.host || !held_listener(confirmation_doc,bn,vote_seed,host_pid,1)) {
            pthread_mutex_unlock(&mode_lock);
            return;
        }
        self=NULL;
    }
    const int promoting=!racing && room && matchmaking_room==room && matchmaking_owner==self &&
                        !matchmaking_created && host_pid;
    const int obsolete=promoting && room==last_departure_room && version<last_departure_version;
    pthread_mutex_unlock(&mode_lock);
    if (obsolete) return;
    if (racing) {
        uint64_t current;
        memcpy(&current,(unsigned char *)self+0x958,sizeof current);
        if (!room || current!=room) return;
        pthread_mutex_lock(&mode_lock);
        const int stale=room==last_departure_room && version<last_departure_version;
        pthread_mutex_unlock(&mode_lock);
        if (stale) return;
    }
    if (!accept_entry(self, room, confirmation_doc, bn,2)) return;
    pthread_mutex_lock(&mode_lock);
    /* A guest can itself be promoted before connecting to the previous successor. */
    if (racing && matchmaking_room==room && matchmaking_owner==self) clear_race_join_locked();
    free(pending_lobby_join);
    pending_lobby_join=NULL;
    if (promoting) {
        if (matchmaking_room==room && matchmaking_owner==self && matchmaking_created) {
            prepare_requeue_host=0;
            free(pending_lobby_create);
            pending_lobby_create=NULL;
            __atomic_store_n(&race_lobby_host_pid,host_pid,__ATOMIC_RELEASE);
            stage_lobby_create_locked(search,room,version,host_pid,host,hn,confirmation_doc,bn);
            if (detached) {
                lobby_promotion.detached=1;
                lobby_promotion.registered=registered;
                vote_restore_screen=1;
            }
        }
        pthread_mutex_unlock(&mode_lock);
        return;
    }
    pthread_mutex_unlock(&mode_lock);
    const uint64_t previous=__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE);
    if (racing && host_pid && previous && host_pid!=previous)
        race_handoff_departed_pid=previous;
    if (host_pid) __atomic_store_n(&race_lobby_host_pid,host_pid,__ATOMIC_RELEASE);
    apply_room_update(room, version, confirmation_doc, 0);
    /* A promotion updates the current room. Native create also enters lobby state 8. */
    if (racing) {
        native_update(self,room,version,host,hn,confirmation_doc,bn);
        pthread_mutex_lock(&mode_lock);
        if (native_bind_race_connection && native_start_match_host && matchmaking_room==room && matchmaking_owner==self) {
            pending_host_room=room;
            host_retry_after=0;
            host_attempt_until=check_clock()+20000;
        }
        pthread_mutex_unlock(&mode_lock);
    }
    else {
        /* The first native sync releases the joiner on the server. A requeued solo
         * guest must have finished opening its listener before it sends that sync. */
        pthread_mutex_lock(&mode_lock);
        int defer = requeued_room && !confirmed_ranked && native_start_match_host && match_session_manager &&
                    matchmaking_room == room && matchmaking_owner == self;
        if (defer && host && hn <= 65536) {
            struct PendingLobbyCreate *pending = malloc(sizeof *pending + hn + bn + 2);
            if (pending) {
                *pending = (struct PendingLobbyCreate){room,search,version,hn,bn};
                memcpy(pending->docs,host,hn);
                pending->docs[hn] = 0;
                memcpy(pending->docs + hn + 1,confirmation_doc,bn + 1);
                free(pending_lobby_create);
                pending_lobby_create = pending;
                prepare_requeue_host = 1;
                pthread_mutex_unlock(&mode_lock);
                return;
            }
        }
        pthread_mutex_unlock(&mode_lock);
        native_create(self,search,room,version,host,hn,confirmation_doc,bn);
    }
}
/* 0xa53d70, the game's "start hosting the match session": its config's flag (+0x10 of [config]+0x40), two
 * states of 0x4316d0's object (+0x2b, +0x2d), then 0xa4f2f0(manager, 0). Its addresses are read from its own
 * code at start (USA and EU). */
static unsigned char **start_host_config;
static unsigned char *(ABI *start_host_state)(void);
static void (ABI *start_host_begin)(void *, int);
static void ABI start_match_host_original(void *manager) {
    unsigned char *config=start_host_config && *start_host_config ? *(unsigned char **)(*start_host_config+0x40) : NULL;
    if (!config || !config[0x10]) return;
    unsigned char *state=start_host_state();
    if (state[0x2b] || state[0x2d]) return;
    start_host_begin(manager,0);
}
static void ABI start_match_host_guarded(void *manager) {
    const int lobby=!runtime_replay_race_active() && !runtime_online_mode_race_running() &&
                    !runtime_room_mode_race_frozen();
    pthread_mutex_lock(&mode_lock);
    if (lobby && manager && match_session_manager && *match_session_manager==manager &&
        lobby_guest_current_locked(matchmaking_room) && check_clock()>=vote_back_until &&
        !lobby_guest.room && ptr(manager,0x10)==matchmaking_owner &&
        transfer_locked(matchmaking_room,check_clock()) &&
        (check_clock()<vote_transport_until || check_clock()<vote_listener_until)) {
        pthread_mutex_unlock(&mode_lock);
        return;
    }
    if (lobby && lobby_guest.room && manager && match_session_manager && *match_session_manager==manager &&
        (lobby_guest.detached || ptr(manager,0x10)==lobby_guest.owner) &&
        guest_holding_locked(lobby_guest.room)) {
        if (lobby_guest.attempts) lobby_guest.fallback=1;
        pthread_mutex_unlock(&mode_lock);
        return;
    }
    if (!lobby && handoff_host_lost && handoff_held_since && manager && match_session_manager &&
        *match_session_manager==manager && retry_peer_locked(lap_race_locked(matchmaking_room)) &&
        check_clock()-handoff_held_since<7000) {
        pthread_mutex_unlock(&mode_lock);
        return;
    }
    const int joining=race_join_room && race_join_room==matchmaking_room && check_clock()<race_join_until &&
                      !local_race_quitting;
    int tell=0;
    if (joining) {
        tell=!race_join_blocked;
        race_join_blocked=1;
    }
    const uint64_t room=race_join_room;
    pthread_mutex_unlock(&mode_lock);
    if (joining) {
        if (tell) fprintf(stderr,"Matchmaking: room %" PRIu64 " the game would host a session of its own while joining "
                                 "the promoted host: kept a guest, joining again\n",room);
        return;
    }
    start_match_host_original(manager);
}

/* Only positive, unquoted decimal IDs. Backend fields are independent of the
 * host document and must identify the same listener. */
static uint64_t listener_pid(const char *value) {
    if (!value || *value<'1' || *value>'9') return 0;
    uint64_t pid=0;
    while (*value>='0' && *value<='9') {
        unsigned digit=(unsigned)(*value++-'0');
        if (pid>(UINT64_MAX-digit)/10) return 0;
        pid=pid*10+digit;
    }
    while (isspace((unsigned char)*value)) ++value;
    return *value==',' || *value=='}' ? pid : 0;
}

/* Run only for an admitted update of an already tracked guest. The ready
 * push can arrive first. Consume the pending document here so native code
 * never caches unready listener data under the final version number. */
static int stage_lobby_guest(void *self, uint64_t room, uint64_t version, uint64_t pid,
                             const char *host, unsigned hn, const char *doc, unsigned bn) {
    const char *waiting=runtime_json_field(doc,"octr_listener_pending");
    const char *ready=runtime_json_field(doc,"octr_listener_ready");
    pthread_mutex_lock(&mode_lock);
    struct LobbyGuest *g=&lobby_guest;
    uint64_t previous=__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE);
    const int handover=!self && pid!=g->host && version>g->version &&
        held_listener(doc,bn,vote_seed,pid,0);
    const int detached=!self && !matchmaking_owner && g->detached && g->room==room &&
        ((ready && !waiting && pid==g->host && version>=g->version) || handover) && guest_holding_locked(room);
    const int registered=detached && g->registered;
    if (!self && !detached) {
        pthread_mutex_unlock(&mode_lock);
        return 0;
    }
    if (!pid || !previous || (!native_join_match_host && !(lobby_join_search && native_join)) ||
        (!detached && !lobby_guest_live_locked(self,room)) ||
        (!waiting && !ready) || runtime_json_field(doc,"octr_departed_pid") ||
        (previous==pid && !g->room)) {
        pthread_mutex_unlock(&mode_lock);
        return 0;
    }
    if (g->room && g->host!=pid) clear_lobby_guest_locked();
    if (!g->room) {
        *g=(struct LobbyGuest){.owner=self,.room=room,.host=pid,.version=version,
            .detached=detached,.registered=registered,.menu_returned=detached,
            .until=check_clock()+(vote_recovery_room==room ? 35000 : 12000)};
        if (detached) __atomic_store_n(&race_lobby_host_pid,pid,__ATOMIC_RELEASE);
        if (vote_recovery_room==room)
            fprintf(stderr,"Ranked guest recovery: room %" PRIu64 " waiting for host %" PRIu64 " version=%" PRIu64 "\n",room,pid,version);
    }
    if (vote_recovery_room==room && !g->recovering) {
        g->recovering=1;
        g->until=check_clock()+VOTE_RENEW_MS;
        g->limit=check_clock()+VOTE_TRANSFER_MAX_MS;
    }
    if (ready && (!g->ready || (g->recovering && !g->bound && g->attempts)) &&
        g->owner==self && g->room==room && version>=g->version) {
        struct PendingLobbyCreate *payload=malloc(sizeof *payload+hn+bn+2);
        if (!payload) {
            pthread_mutex_unlock(&mode_lock);
            return 1;
        }
        *payload=(struct PendingLobbyCreate){room,lobby_join_search,version,hn,bn};
        memcpy(payload->docs,host,hn);
        payload->docs[hn]=0;
        memcpy(payload->docs+hn+1,doc,bn+1);
        if (!g->ready) {
            g->until=check_clock()+(g->recovering ? VOTE_RENEW_MS : 20000);
            if (g->limit && g->until>g->limit) g->until=g->limit;
        }
        free(g->ready);
        g->ready=payload;
        g->version=version;
        fprintf(stderr,"Matchmaking: room %" PRIu64 " guest listener ready version=%" PRIu64
                " pid=%" PRIu64 "\n",room,version,pid);
    }
    int consumed=waiting || (g->ready && g->ready->search && native_join);
    pthread_mutex_unlock(&mode_lock);
    return consumed;
}

static void ABI updated(void *self, uint64_t room, uint64_t version, const char *host, unsigned hn, const char *confirmation_doc, unsigned bn) {
    if (!host || hn>65536 || strnlen(host,(size_t)hn+1)!=hn) return;
    uint64_t current = 0;
    pthread_mutex_lock(&mode_lock);
    /* A guest's owner can disappear after the pending notice but before
     * ready. Authorize the same listener against the retained ticket. Never
     * dereference the retired callback owner, or issue native calls until
     * the manager supplies its registered replacement in step_lobby_guest. */
    if (lobby_guest.detached && !matchmaking_owner) {
        const uint64_t expected=lobby_guest.host;
        const uint64_t next=lobby_host_pid(host);
        const int replacing=next && next!=expected && version>lobby_guest.version &&
            seated_ballot_locked(room,check_clock());
        const int electing=lobby_guest.awaiting_election;
        const int releasing=lobby_guest.recovering && lobby_guest.ready && vote_recovery_room==room;
        const uint64_t seed=vote_seed;
        const int pending=(!lobby_guest.ready || releasing || replacing) && lobby_join_search && native_join &&
            version>=lobby_guest.version && guest_holding_locked(room) &&
            (room!=last_departure_room || version>=last_departure_version);
        pthread_mutex_unlock(&mode_lock);
        if (!pending || !confirmation_doc || bn>65536 || strnlen(confirmation_doc,(size_t)bn+1)!=bn ||
            runtime_replay_race_active() || runtime_online_mode_race_running() || runtime_room_mode_race_frozen()) return;
        if (replacing) {
            if (held_listener(confirmation_doc,bn,seed,next,0) && accept(NULL,room,confirmation_doc,bn))
                stage_lobby_guest(NULL,room,version,next,host,hn,confirmation_doc,bn);
            return;
        }
        if (electing || next!=expected || runtime_json_field(confirmation_doc,"octr_listener_pending") ||
            runtime_json_field(confirmation_doc,"octr_departed_pid") || runtime_json_field(confirmation_doc,"octr_requeue") ||
            runtime_json_field(confirmation_doc,"octr_party_return")) return;
        if (releasing) {
            if (seed && !runtime_json_field(confirmation_doc,"octr_listener_ready") &&
                !runtime_json_field(confirmation_doc,"octr_vote_recover") &&
                vote_number(runtime_json_field(confirmation_doc,"octr_vote_seed"),0)==seed)
                accept(NULL,room,confirmation_doc,bn);
            return;
        }
        if (listener_pid(runtime_json_field(confirmation_doc,"octr_listener_ready"))!=expected) return;
        if (accept(NULL,room,confirmation_doc,bn))
            stage_lobby_guest(NULL,room,version,expected,host,hn,confirmation_doc,bn);
        return;
    }
    int requeued = requeued_room && requeued_room == room;
    int tracked = matchmaking_room == room && matchmaking_owner == self;
    const uint64_t pending_listener=tracked && lobby_join_search && native_join &&
        !lobby_guest.ready && guest_holding_locked(room) && version>=lobby_guest.version ?
        lobby_guest.host : 0;
    int stale = (matchmaking_search && !matchmaking_room) ||
        ((lobby_promotion.room || lobby_guest.room) && !tracked) ||
        (promoted_room==room && !tracked && check_clock()<promoted_guard_until) ||
        (room == last_departure_room && version < last_departure_version);
    pthread_mutex_unlock(&mode_lock);
    if (stale) return;
    memcpy(&current, (unsigned char *)self + 0x958, 8);
    const char *party_return = confirmation_doc && bn <= 65536 && strnlen(confirmation_doc,(size_t)bn+1) == bn
        ? runtime_json_field(confirmation_doc,"octr_party_return") : NULL;
    if ((tracked || (room && current == room && !requeued)) && party_return &&
        !strncmp(party_return,"true",4) && !runtime_room_mode_race_frozen() &&
        !runtime_replay_race_active() && !runtime_online_mode_race_running()) {
        return_to_party_menu();
        return;
    }
    if (requeued || (current != room && (current || !tracked))) return; /* A delayed update must not replace a different lobby. */
    if (!confirmation_doc || bn>65536 || strnlen(confirmation_doc,(size_t)bn+1)!=bn) return;
    const char *retry_seed=runtime_json_field(confirmation_doc,"octr_retry_seed");
    if (retry_seed) {
        if (!tracked || !room || !version || !host || !hn || hn>65536 || strnlen(host,(size_t)hn+1)!=hn ||
            !runtime_replay_race_active() || !handoff_setting(&HO.enabled) ||
            !accept(self,room,confirmation_doc,bn)) return;
        const uint64_t leader=lobby_host_pid(host),seed=vote_number(retry_seed,0);
        pthread_mutex_lock(&mode_lock);
        struct LapRace retry=lap_race_locked(room);
        if (retry_peer_locked(retry) && matchmaking_owner==self && leader==retry.host &&
            seed==retry.seed && handoff_held_since && check_clock()-handoff_held_since<7000) {
            queue_guest_join_locked(self,room,host,hn,confirmation_doc,bn,check_clock());
            if (race_join_room==room) {
                guest_binding.serial=0;
                fprintf(stderr,"Matchmaking: room %" PRIu64 " retrying confirmed race host\n",room);
            }
        }
        pthread_mutex_unlock(&mode_lock);
        return;
    }
    const char *waiting=runtime_json_field(confirmation_doc,"octr_listener_pending");
    const char *ready=runtime_json_field(confirmation_doc,"octr_listener_ready");
    if (waiting || ready) {
        /* Some native disconnects clear the old room number in-place
         * before the verified ready message reaches that same owner. */
        if (!current && pending_listener && ready && !waiting &&
            listener_pid(ready)==pending_listener && lobby_host_pid(host)==pending_listener)
            current=room;
        /* The original connection may clear its native id even before
         * pending. Only the same admitted owner, ballot and new listener
         * can recover it. accept() still verifies the registration token. */
        if (!current && tracked && !pending_listener && !!waiting!=!!ready) {
            const uint64_t pid=listener_pid(ready ? ready : waiting);
            const char *recovery=runtime_json_field(confirmation_doc,"octr_vote_recover");
            const char *held=runtime_json_field(confirmation_doc,"octr_waiting_for_opponent");
            const uint64_t seed=vote_number(runtime_json_field(confirmation_doc,"octr_vote_seed"),0);
            if (pid && lobby_host_pid(host)==pid && recovery && !strncmp(recovery,"true",4) &&
                held && !strncmp(held,"true",4) && !runtime_json_field(confirmation_doc,"octr_departed_pid") &&
                !runtime_json_field(confirmation_doc,"octr_requeue") && !party_return &&
                !runtime_replay_race_active() && !runtime_online_mode_race_running() &&
                !runtime_room_mode_race_frozen()) {
                pthread_mutex_lock(&mode_lock);
                const uint64_t previous=__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE);
                if (previous && previous!=pid && seed && same_ballot_locked(seed) &&
                    lobby_join_search && native_join && !lobby_guest.room && check_clock()>=vote_back_until &&
                    lobby_guest_live_locked(self,room)) current=room;
                pthread_mutex_unlock(&mode_lock);
            }
        }
        if (!tracked || !room || current!=room || !version || (waiting && ready) ||
            !host || !hn || hn>65536 || strnlen(host,(size_t)hn+1)!=hn ||
            __atomic_load_n(&left_room_pending,__ATOMIC_ACQUIRE)!=room ||
            __atomic_load_n(&room_left_reported,__ATOMIC_ACQUIRE)) return;
        uint64_t pid=listener_pid(ready ? ready : waiting);
        if (!pid || pid!=lobby_host_pid(host)) return;
        /* A ready push can overtake the first, pre-sync roster. Do not
         * regress native listener data when that older document arrives. */
        pthread_mutex_lock(&mode_lock);
        int obsolete=!matchmaking_created && room==last_departure_room &&
            version==last_departure_version &&
            __atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE)==pid &&
            (!lobby_guest.room || (lobby_guest.ready && (waiting || lobby_guest.bound ||
                (lobby_guest.recovering && !vote_recovery_room))));
        pthread_mutex_unlock(&mode_lock);
        if (obsolete) return;
    }
    if (accept(self, room, confirmation_doc, bn)) {
        const char *field = runtime_json_field(confirmation_doc, "octr_requeue");
        int requeue = field && !strncmp(field, "true", 4);
        pthread_mutex_lock(&mode_lock);
        if (!requeue && room && room==lobby_promotion.room) {
            uint64_t pid=lobby_host_pid(host);
            if (pid==lobby_promotion.host || !pid) {
                if (lobby_promotion.create && pid && version>=lobby_promotion.create->version)
                    stage_lobby_create_locked(lobby_promotion.create->search,room,version,pid,host,hn,confirmation_doc,bn);
                pthread_mutex_unlock(&mode_lock);
                return;
            }
            /* Another successor was selected before our listener became ready. */
            clear_lobby_promotion_locked();
            matchmaking_created=0;
        }
        pthread_mutex_unlock(&mode_lock);
        apply_room_update(room, version, confirmation_doc, requeue);
        if (requeue) return;
        if (current == room) {
            const uint64_t new_host=lobby_host_pid(host);
            const int racing=runtime_replay_race_active() || runtime_online_mode_race_running();
            int consumed=tracked && !racing && !runtime_room_mode_race_frozen() &&
                stage_lobby_guest(self,room,version,new_host,host,hn,confirmation_doc,bn);
            const int enabled=racing && handoff_setting(&HO.enabled);
            pthread_mutex_lock(&mode_lock);
            if (matchmaking_room==room && matchmaking_owner==self) {
                const uint64_t previous=__atomic_load_n(&race_lobby_host_pid,__ATOMIC_ACQUIRE);
                if (room==last_departure_room && version<last_departure_version) {
                    pthread_mutex_unlock(&mode_lock);
                    return;
                }
                if (racing && new_host && previous && new_host!=previous) {
                    race_handoff_departed_pid=previous;
                    if (enabled) queue_guest_join_locked(self,room,host,hn,confirmation_doc,bn,check_clock());
                    else clear_race_join_locked();
                }
                if (new_host) __atomic_store_n(&race_lobby_host_pid,new_host,__ATOMIC_RELEASE);
            }
            pthread_mutex_unlock(&mode_lock);
            if (!consumed) native_update(self, room, version, host, hn, confirmation_doc, bn);
        }
    }
}
static void ABI merged(void *self, uint64_t search, uint64_t from, uint64_t to, const char *host, unsigned hn, const char *confirmation_doc, unsigned bn) {
    uint64_t current = 0;
    memcpy(&current, (unsigned char *)self + 0x958, 8);
    if (current != from) return;
    if (!host || hn>65536 || strnlen(host,(size_t)hn+1)!=hn) return;
    if (!accept(self, to, confirmation_doc, bn)) return;
    pthread_mutex_lock(&mode_lock);
    if (to==matchmaking_room && self==matchmaking_owner && from!=to) {
        matchmaking_created=0;
        lobby_join_search=search;
        __atomic_store_n(&race_lobby_host_pid,lobby_host_pid(host),__ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&mode_lock);
    native_merge(self, search, from, to, host, hn, confirmation_doc, bn);
}

/* A native lobby's lifetime, not map transitions, owns its confirmation. */
static void retire(void *owner, uint64_t room) {
    pthread_mutex_lock(&mode_lock);
    if ((room_owner == owner && (!room || room == confirmed_room)) ||
        (matchmaking_owner == owner && (!room || room == matchmaking_room))) reset_locked();
    pthread_mutex_unlock(&mode_lock);
}
static void ABI destroyed(void *self) {
    const int lobby=!runtime_replay_race_active() && !runtime_online_mode_race_running() &&
                    !runtime_room_mode_race_frozen();
    pthread_mutex_lock(&mode_lock);
    int detach=lobby_promotion.room && lobby_promotion.room==matchmaking_room && self==matchmaking_owner;
    const uint64_t now=check_clock();
    /* Owner retirement can be the FIRST disconnect callback, before a leave,
     * disband, or signed election. Keep the admission only, never the dead
     * owner. The normal same-ballot listener and registration checks below
     * still gate the new peer. A confirmed listener can also precede lock. */
    if (lobby && self && self==matchmaking_owner && !detach && !lobby_guest.room &&
        (vote_locked_pick || (vote_listener_hint && now<vote_listener_until)) &&
        lobby_join_search && native_join && lobby_guest_current_locked(matchmaking_room) &&
        seated_ballot_locked(matchmaking_room,now) && race_lobby_host_pid &&
        transport_close_locked(matchmaking_room,now)) {
        lobby_guest=(struct LobbyGuest){.owner=self,.room=matchmaking_room,
            .host=race_lobby_host_pid,.recovering=1,.awaiting_election=1,
            .until=now+VOTE_RENEW_MS,.limit=now+VOTE_TRANSFER_MAX_MS};
    }
    int guest=lobby_join_search && native_join &&
        self==lobby_guest.owner && self==matchmaking_owner && guest_holding_locked(lobby_guest.room);
    if (guest) {
        fprintf(stderr,"Matchmaking: room %" PRIu64 " retaining guest through owner retirement (ready=%d)\n",
                lobby_guest.room,!!lobby_guest.ready);
        if (lobby_guest.recovering && check_clock()>=vote_back_until) {
            lobby_guest.menu_returned=1;
            vote_restore_screen=1;
        }
        lobby_guest.owner=NULL;
        lobby_guest.bound=0;
        lobby_guest.detached=1;
        lobby_guest.registered=0;
        lobby_guest.fallback=1;
    }
    if (detach) {
        lobby_promotion.detached=1;
        lobby_promotion.registered=0;
    }
    if (detach || guest) {
        matchmaking_owner=NULL;
        if (room_owner==self) room_owner=NULL;
    }
    pthread_mutex_unlock(&mode_lock);
    if (!detach && !guest) retire(self, 0);
    native_destroy(self);
}
static int object_valid(void *obj);
static void ABI disbanded(void *self, uint64_t room) {
    /* Only an old native transport is retired during the handoff. Back/quit,
     * kick and socket loss remain authoritative. A real server dissolution is
     * also reported independently by room-alive. Never pass an obsolete owner
     * into the native callback after the replacement has come up. */
    pthread_mutex_lock(&mode_lock);
    const int stale=room && room==matchmaking_room && check_clock()>=vote_back_until &&
        __atomic_load_n(&room_alive_gone,__ATOMIC_ACQUIRE)!=room &&
        !__atomic_load_n(&queue_abort_pending,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&local_race_quitting,__ATOMIC_ACQUIRE) &&
        (guest_holding_locked(room) || transport_close_locked(room,check_clock()) || lobby_promotion.room==room || (room==promoted_room &&
         (self!=matchmaking_owner || check_clock()<promoted_guard_until)));
    pthread_mutex_unlock(&mode_lock);
    if (stale) return;
    retire(self, room);
    /* Always tell the server the room was disbanded - this is the native lobbyDisbanded
     * task. Skipping it when the object looks stale leaves the server with a ghost member
     * (13:40 log: player left the found room but server only learned on connection close).
     * The probe.c fault handler already contains stale-vtable recovery for this path. */
    native_disbanded(self, room);
}
static void ABI kicked(void *self, uint64_t room) {
    pthread_mutex_lock(&mode_lock);
    if (room && (room==lobby_promotion.room || room==lobby_guest.room)) reset_locked();
    pthread_mutex_unlock(&mode_lock);
    retire(self, room);
    native_kicked(self, room);
}
static void (ABI *native_party_reset_trace)(void *);
static unsigned char (ABI *native_party_return_trace)(void *,void *,void *);
typedef uint32_t (ABI *SessionInit)(void *,void *,void *,int);
static SessionInit native_session_init;
typedef unsigned char (ABI *SessionAdmission)(void *,void *,int *);
static SessionAdmission native_session_admission;
static int trace_session_init;

static unsigned char ABI admit_race_rejoin(void *session,void *peer,int *reason) {
    void *manager=match_session_manager ? *match_session_manager : NULL;
    unsigned char *owner=manager ? ptr(manager,0x10) : NULL;
    void *connection=session ? ptr(session,0x10) : NULL;
    pthread_mutex_lock(&mode_lock);
    const int handoff=matchmaking_room && owner==matchmaking_owner &&
        check_clock()<host_attempt_until && !local_race_quitting;
    const uint64_t vote=vote_recovery_room;
    const int lobby=vote && vote==matchmaking_room && vote==confirmed_room &&
        (!promoted_room || promoted_room==vote) && room_owner==owner &&
        confirmed_ranked && matchmaking_created && !entry_private && owner && owner==matchmaking_owner &&
        !matchmaking_search && !local_race_quitting && !queue_abort_pending && !room_left_reported &&
        left_room_pending==vote && room_alive_gone!=vote;
    pthread_mutex_unlock(&mode_lock);
    const int host=(handoff || lobby) && manager && ptr(manager,0x28)==session && connection &&
        *(int *)((char *)connection+0x118)==1;
    const int racing=host && (runtime_replay_race_active() || runtime_online_mode_race_running());
    uint64_t current=0;
    if (host && lobby) memcpy(&current,owner+0x958,sizeof current);
    /* The ten-second native lock also affects the original listener when
     * a guest leaves. Only relax it during the server-confirmed Ranked
     * hold on this session. Native still validates each peer and slot. */
    const int refill=host && lobby && current==vote && !racing && !runtime_room_mode_race_frozen();
    const int reopen=(host && handoff && racing) || refill;
    unsigned char open=reopen ? owner[0x960] : 0;
    if (reopen) owner[0x960]=1;
    unsigned char accepted=native_session_admission(session,peer,reason);
    if (reopen) {
        owner[0x960]=open;
        const int why=accepted || !reason ? 0 : *reason;
        if (refill) fprintf(stderr,"Matchmaking: room %" PRIu64 " vote rejoin open=%u accepted=%u reason=%d (Ranked refill 1)\n",vote,open,accepted,why);
        else fprintf(stderr,"Matchmaking: race handoff peer admission accepted=%u reason=%d\n",accepted,why);
    }
    return accepted;
}

static uint32_t ABI traced_session_init(void *session,void *second,void *third,int host) {
    uintptr_t caller=(uintptr_t)__builtin_return_address(0)-(uintptr_t)party_trace_image;
    void *connection=ptr(session,0x10);
    unsigned char security[24];
    void *manager=match_session_manager ? *match_session_manager : NULL;
    void *job=manager ? ptr(manager,0x18) : NULL;
    pthread_mutex_lock(&mode_lock);
    const int handoff=host && pending_host_room && pending_host_room==matchmaking_room &&
        matchmaking_owner && manager && ptr(manager,0x10)==matchmaking_owner &&
        job && ptr(job,0xa0)==session;
    if (handoff) memcpy(security,matchmaking_owner+0x900,sizeof security);
    pthread_mutex_unlock(&mode_lock);
    /* RESERVE generated fresh keys; reconnecting guests already have the room's DTLS keys. */
    if (handoff) { second=security; third=security+8; }
    uint32_t result=native_session_init(session,second,third,host);
    if (handoff) fprintf(stderr,"Matchmaking: promoted host initialized with room security success=%u\n",(unsigned char)result);
    if ((unsigned char)result && connection && ptr(connection,0xb0)==(void *)native_session_admission) {
        SessionAdmission admission=admit_race_rejoin;
        memcpy((char *)connection+0xb0,&admission,sizeof admission);
    }
    if (trace_session_init) fprintf(stderr,"Native session init: caller=0x%" PRIxPTR " session=%p connection=%p host_arg=%d result=%u\n",
            caller,session,connection,host,result);
    return result;
}

static void party_trace(const char *action, void *self, void *caller) {
    unsigned char *party=self;
    int state=0,role=0,peers=0;
    if (party) memcpy(&state,party+0x54,4);
    unsigned char *session=party ? *(void **)(party+0x18) : NULL;
    unsigned char *connection=session ? *(void **)(session+0x10) : NULL;
    if (connection) { memcpy(&role,connection+0x118,4);memcpy(&peers,connection+0x30,4); }
    uintptr_t address=(uintptr_t)caller,base=(uintptr_t)party_trace_image;
    fprintf(stderr,"Party lifecycle: %s caller=0x%" PRIxPTR " state=%d role=%d transport_peers=%d roster=%d following=%d menu_returned=%d\n",
            action,address>=base ? address-base : address,state,role,peers,ranked_party_size(),
            runtime_room_mode_following(),__atomic_load_n(&menu_party_returned,__ATOMIC_SEQ_CST));
}
/* Guard against stale party/session objects left over from previous takeovers.
 * Their vtable pointer gets reset to image+0x1490000; native release/quit then
 * calls vtable[0] which jumps outside the image and faults. Skip the native call
 * when the object's vtable or its first method are not inside the image. */
static int object_valid(void *obj) {
    if (!obj) return 1; /* NULL: nothing to validate */
    void *vtable = *(void **)obj;
    if (!vtable) return 1; /* no vtable: let native handle it (tests/mocks) */
    if ((uintptr_t)vtable < (uintptr_t)party_trace_image) return 1; /* outside image: not ours */
    if ((uintptr_t)vtable >= (uintptr_t)party_trace_image + image_bytes) return 1; /* outside image */
    /* vtable is inside the image: its first entry must be a code pointer too.
     * Stale takeover objects point at image+0x1490000 whose vtable[0] is outside. */
    void *vtable0 = *(void **)vtable;
    if (!vtable0) return 0;
    if ((uintptr_t)vtable0 < (uintptr_t)party_trace_image) return 0;
    if ((uintptr_t)vtable0 >= (uintptr_t)party_trace_image + image_bytes) return 0;
    return 1;
}

static void ABI traced_party_reset(void *self) {
    if (!object_valid(self)) return;
    unsigned char *session = *(void **)(self + 0x18);
    if (!object_valid(session)) return;
    unsigned char *connection = session ? *(void **)(session + 0x10) : NULL;
    if (!object_valid(connection)) return;
    party_trace("reset",self,__builtin_return_address(0));
    /* A guest loses the host here. Snapshot whether the active search was Ranked before the
     * native teardown / register_client reset wipes it, so takeover_host restores it. */
    pthread_mutex_lock(&mode_lock);
    if (confirmed_ranked || search_is_ranked) joined_ranked=1;
    pthread_mutex_unlock(&mode_lock);
    const int private_match=runtime_private_match_active();
    const int announced_return=__atomic_load_n(&party_return_received,__ATOMIC_SEQ_CST);
    int role=0;
    if (connection) memcpy(&role,connection+0x118,sizeof role);
    runtime_party_host_lost(role,private_match,announced_return);
    native_party_reset_trace(self);
}
static void ABI traced_party_quit(void *self) {
    if (!object_valid(self)) return;
    unsigned char *session = *(void **)(self + 0x18);
    if (!object_valid(session)) return;
    unsigned char *connection = session ? *(void **)(session + 0x10) : NULL;
    if (!object_valid(connection)) return;
    party_trace("quit",self,__builtin_return_address(0));
    native_party_quit_trace(self);
}

static void return_to_party_menu(void) {
    __atomic_store_n(&party_return_received,1,__ATOMIC_SEQ_CST);
    unsigned char *party=party_manager ? *party_manager : NULL;
    const int already_returned=__atomic_load_n(&menu_party_returned,__ATOMIC_SEQ_CST) &&
        (!party || !party[0x6c]);
    if (party) party[0x6c]=0; /* Same private-lobby cleanup as the native receiver. */
    /* Pin the ModeSelect we come back to. route 2 does not save it, so without this the
     * party returns to Casual Normal even though it was queued Ranked/Itemless. */
    pthread_mutex_lock(&mode_lock);
    const int ret_mode = confirmed_ranked || joined_ranked ? 2 :
                         (confirmed_itemless || joined_itemless ? 1 : 0);
    pthread_mutex_unlock(&mode_lock);
    runtime_online_mode_set_return_mode(ret_mode);
    /* In menus, close to native Waiting for Host; the race handler can load Start Screen. */
    if (runtime_online_mode_matchmaking_cancel(2)) return;
    runtime_public_itemless_menu_return();
    /* A later host exit can reach a guest already in Waiting Room. */
    if (!already_returned) native_return_to_lobby();
}
static unsigned char ABI received_party_return(void *sender,void *message,void *context) {
    if (runtime_ranked_active() && !entry_private && party_at_entry > 1)
        ranked_return_party = 1;
    party_trace("receive-return",party_manager ? *party_manager : NULL,__builtin_return_address(0));
    if (!runtime_room_mode_race_frozen() && !runtime_replay_race_active() &&
        !runtime_online_mode_race_running()) {
        unsigned char *party=party_manager ? *party_manager : NULL;
        int state=0;
        if (party) memcpy(&state,party+0x54,sizeof state);
        const int alone=party && ranked_party_size()==1 && !runtime_room_mode_following();
        pthread_mutex_lock(&mode_lock);
        /* A solo player who started a fresh search has no party leader.
         * A return packet carries no session ID, and the queue can still
         * report idle before the new startSearch reaches the server. */
        if (alone && party_at_entry==1 && matchmaking_search && !entry_private &&
            !matchmaking_room && !requeued_room && !match_found) {
            pthread_mutex_unlock(&mode_lock);
            fputs("Public matchmaking: ignored old party return during solo search\n",stderr);
            return 1;
        }
        const int public_session=matchmaking_search || search_server_active || matchmaking_room || (!entry_private && state==7);
        if (public_session) {
            /* Native return packets carry no room/search ID; corroborate against the current queue. */
            party_return_check=1;
            search_poll_after=check_clock()+250;
            ++search_poll_serial;
            search_poll_running=0;
        }
        pthread_mutex_unlock(&mode_lock);
        if (public_session) return 1;
        return_to_party_menu();
        return 1;
    }
    return native_party_return_trace(sender,message,context);
}

static void jump(unsigned char *at, const void *target) { memcpy(at,"\xff\x25\0\0\0\0",6); memcpy(at+6,&target,8); }
static int ABI in_network_game(void) {
    if (runtime_public_found_room() && runtime_online_mode_race_running()) return 1;
    if (!party_trace_image || !ptr(party_trace_image,0x2acc7b0)) return 0;
    void *state=((void *(ABI *)(void))(party_trace_image+0x3e2430))();
    void *players=state ? ptr(state,0x28) : NULL;
    return players && ((int (ABI *)(void *))(party_trace_image+0x43c650))(players)>0;
}
static int writable(void *p, size_t n) {
#ifdef _WIN32
    DWORD old; return VirtualProtect(p,n,PAGE_EXECUTE_READWRITE,&old)!=0;
#else
    size_t page=(size_t)sysconf(_SC_PAGESIZE); void *start=(void *)((uintptr_t)p & ~(page-1));
    return !mprotect(start,(unsigned char *)p+n-(unsigned char *)start,PROT_READ|PROT_WRITE|PROT_EXEC);
#endif
}
/* The mask's metadata and the function that ends it. EU 1.21 code is
 * 16 bytes earlier here, all but the function that one ends in (0xe3b5d0),
 * which both games have at the same place. */
static int mask_layout(const unsigned char *image,size_t shift) {
    const unsigned char *get=image+0xf17b80-shift, *end=image+0xeb0fc0-shift;
    int32_t meta,next;
    memcpy(&meta,get+3,4);
    memcpy(&next,end+20,4);
    return !memcmp(get,"\x48\x8b\x05",3) && get[7]==0xc3 &&
        meta==(int32_t)(0x2ad72a0-(0xf17b80-shift+7)) &&
        !memcmp(end,"\x83\xbf\xa8\x00\x00\x00\x03\x74\x0f\xc7\x87\xa8\x00\x00\x00\x03\x00\x00\x00\xe9",20) &&
        next==(int32_t)(0xe3b5d0-(0xeb0fc0-shift+24)) && end[24]==0xc3;
}
/* Optional exclusion for the common velocity controller. The boot image
 * size is checked by the caller. Unknown builds keep the normal type check. */
static void *motion_velocity_getter(unsigned char *image,size_t shift) {
    unsigned char *get=image+0xee7750-shift;
    int32_t rel;
    memcpy(&rel,get+3,4);
    if (memcmp(get,"\x48\x8b\x05",3) || get[7]!=0xc3 ||
        rel!=(int32_t)(0x2ade8b8-(0xee7750-shift+7))) return NULL;
    return get;
}

/* 1.21 CSlider elapsed-time evaluator. Validate the caller as well as
 * clamp, direction, easing and value store. Never guess a regional layout. */
static MotionSeek motion_seek_layout(unsigned char *image,size_t shift) {
    if (shift!=0 && shift!=0x10) return NULL;
    unsigned char *seek=image+0xf93b70-shift,*call=image+0xf936e7-shift;
    int32_t rel;
    memcpy(&rel,call+1,4);
    if (call[0]!=0xe8 || rel!=(int32_t)(seek-(call+5)) ||
        memcmp(seek,"\x55\x48\x89\xe5\x53\x50\x48\x89\xfb\xc5\xfa\x10\x4b\x28",14) ||
        memcmp(seek+0x2a,"\xc5\xfa\x11\x53\x48\x80\x7b\x40",8) ||
        seek[0x4a]!=0xe8 || memcmp(seek+0x65,"\xc5\xfa\x11\x43\x44\x48\x83\xc4\x08\x5b\x5d\xc3",12)) return NULL;
    return (MotionSeek)seek;
}

/* The relocated data table must still point at both known methods.
 * Leave variant layouts and other mods intact. Never install by address
 * alone. As with the existing race-event tables this runs before play. */
static int track_bind_path(unsigned char *image,size_t shift) {
    void *type=track_path_layout(image,shift);
    if (!type) return 0;
    /* RELRO is loaded as writable data. Its file offset and mapped
     * address differ from the text segment by 0xc0000. */
    unsigned char *vt=image+0x2566268;
    if (ptr(vt,0)!=type || ptr(vt,0xb8)!=image+0xbf8480) return 0;
    track_path_type=type;
    TrackPathUpdate fn=track_move_path;
    memcpy(&track_path_original,vt+0xb8,sizeof fn);
    memcpy(vt+0xb8,&fn,sizeof fn);
    return 1;
}

/* The movement callback has a 20-byte relocatable prefix. Check the
 * receiver, simulation clock and active-controller dispatch as well as
 * each metadata reference. EU 1.21 code is 16 bytes earlier here, all but
 * the kart's accessor, which both games have at the same place. */
static int motion_layout(const unsigned char *image,size_t shift) {
    static const struct { size_t getter, meta; int same; } types[]={
        {0xe7f740,0x2ac9f88,0}, {0xeccf60,0x2ad7d38,0},
        {0xed0ea0,0x2ad5c88,0}, {0xec9990,0x2ab14a8,0},
        {0xe938d0,0x2ad70d8,0}, {0xe53d30,0x2ac4580,1}
    };
    for (unsigned i=0;i<sizeof types/sizeof *types;++i) {
        const size_t at=types[i].getter-(types[i].same ? 0 : shift);
        const unsigned char *get=image+at;
        int32_t rel;
        memcpy(&rel,get+3,4);
        if (memcmp(get,"\x48\x8b\x05",3) || get[7]!=0xc3 ||
            rel!=(int32_t)(types[i].meta-(at+7))) return 0;
    }
    const unsigned char *tick=image+0xe80810-shift;
    int32_t rel;
    memcpy(&rel,tick+0x59,4);
    return !memcmp(tick,"\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x55\x41\x54\x53\x48\x81\xec\x88\0\0\0",20) &&
        !memcmp(tick+0x1b,"\x49\x89\xf4",3) && !memcmp(tick+0x56,"\x48\x8b\x05",3) &&
        rel==(int32_t)(0x2ab4100-(0xe8086d-shift)) &&
        !memcmp(tick+0x4c8,"\x48\x8b\x40\x20\x4e\x8b\x7c\xf0\xf8\x41\x8b\x47\x18\x85\xc0",15) &&
        !memcmp(tick+0x536,"\xff\x90\xb8\0\0\0",6);
}

int runtime_public_itemless_start(unsigned char *image, size_t size) {
    const char *hook=getenv("BB_ONLINE_MODE_HOOK");
    if (!hook || !*hook) return 1;
    if (strcmp(hook,"1277e00") && strcmp(hook,"1277df0")) return 0;
    if (size<0x2af2608) return 0;
    const size_t shift=!strcmp(hook,"1277df0") ? 0x10 : 0;
    const size_t sites[]={0xda300,0xd8fb0,0xda4f0,0xda7f0,0xa14550,0x24de10};
    const size_t stolen[]={17,17,17,17,14,17};
    const unsigned char destroy_prefix[]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x54,0x53,0x48,0x89,0xfb};
    const unsigned char prefix[]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec};
    const size_t slots[]={0x2549ea8,0x2549ee0,0x2549ee8,0x2549ec0,0x2549eb0,0x2549eb8};
    const size_t targets[]={0xa14890,0xa14910,0xa14e20,0xa148c0,0xa148a0,0xa148b0};
    const unsigned char ui_prefix[]={0x55,0x48,0x89,0xe5,0x53,0x50};
    if (memcmp(image+0xa97a00,ui_prefix,6) || memcmp(image+0xa9cbe0,ui_prefix,6)) return 0;
    const unsigned char return_trace_prefix[]={0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x48,0x83,0xec,0x30,0x4c,0x8b,0x35,0x06,0xba,0xda,0x01};
    if (memcmp(image+0xa5b680,return_trace_prefix,sizeof return_trace_prefix)) return 0;
    const unsigned char reset_trace_prefix[]={0x55,0x48,0x89,0xe5,0x53,0x50,0x48,0x89,0xfb,0x83,0x7b,0x54,0x0a,0x0f,0x84,0x93,0x00,0x00,0x00};
    if (memcmp(image+0xa18210,reset_trace_prefix,sizeof reset_trace_prefix) ||
        memcmp(image+0xa9ffd0,prefix,16) || image[0xa9ffe0]!=0x28) return 0;
    const unsigned char stop_party_call[] = {0xe8,0x52,0xba,0xf8,0xff};
    const unsigned char stop_tail[] = {0x31,0xf6,0x48,0x83,0xc4,0x08,0x5b,0x5d,0xe9,0x9e,0xfd,0xf7,0xff};
    if (memcmp(image+0xa97a19,stop_party_call,sizeof stop_party_call) ||
        memcmp(image+0xa97a25,stop_tail,sizeof stop_tail)) return 0;
    const unsigned char party_return_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x48,0x83,0xec,0x18};
    if (memcmp(image+0xaa06a0,party_return_prefix,sizeof party_return_prefix)) return 0;
    if (memcmp(image+sites[4],destroy_prefix,sizeof destroy_prefix)) return 0;
    if (memcmp(image+sites[5],prefix,16) || image[sites[5]+16]!=0x48) return 0;
    if (memcmp(image+0xa548e0,prefix,16) || image[0xa548f0]!=0x38) return 0;
    for (int i=0;i<4;++i) {
        if (memcmp(image+sites[i],prefix,16) || image[sites[i]+16]!=(i==0?0x68:0x58)) return 0;
    }
    for (int i=0;i<6;++i) if (ptr(image,slots[i])!=image+targets[i]) return 0;
#ifdef _WIN32
    unsigned char *stubs=VirtualAlloc(NULL,800,MEM_RESERVE|MEM_COMMIT,PAGE_EXECUTE_READWRITE);
#else
    unsigned char *stubs=mmap(NULL,800,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if (stubs==MAP_FAILED) stubs=NULL;
#endif
    if (!stubs) return 0;
    const unsigned char rejoin_prefix[]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x18};
    if (memcmp(image+0xbd0ad0,rejoin_prefix,sizeof rejoin_prefix) ||
        !writable(image+0xbd0ad0,sizeof rejoin_prefix)) return 0;
    memcpy(stubs+592,rejoin_prefix,sizeof rejoin_prefix);
    jump(stubs+609,image+0xbd0ae1);
    native_rejoin_players=(void (ABI *)(void *))(stubs+592);
    jump(image+0xbd0ad0,rejoin_players);
    const unsigned char reset_ids_prefix[]={0x48,0x63,0x47,0x0c,0x48,0x85,0xc0,0x7e,0x43,0x48,0x8b,0x4f,0x20,0x48,0x8b,0x11};
    if (memcmp(image+0xc23120,reset_ids_prefix,sizeof reset_ids_prefix) ||
        !writable(image+0xc23120,sizeof reset_ids_prefix)) return 0;
    memcpy(stubs+544,reset_ids_prefix,7);
    memcpy(stubs+551,"\x7f\x0e",2);
    jump(stubs+553,image+0xc2316c);
    memcpy(stubs+567,reset_ids_prefix+9,7);
    jump(stubs+574,image+0xc23130);
    native_reset_local_racer_ids=(void (ABI *)(void *))(stubs+544);
    jump(image+0xc23120,reset_local_racer_ids);
    const unsigned char remove_prefix[]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x54,0x53,0x48,0x83,0xec,0x10};
    if (memcmp(image+0xc22160,remove_prefix,sizeof remove_prefix) ||
        !writable(image+0xc22160,sizeof remove_prefix)) return 0;
    memcpy(stubs+512,remove_prefix,sizeof remove_prefix);
    jump(stubs+512+sizeof remove_prefix,image+0xc22160+sizeof remove_prefix);
    native_remove_player_original=(int (ABI *)(void *,void *))(stubs+512);
    jump(image+0xc22160,remove_race_player);
    if (!writable(image+0xa18210,19) || !writable(image+0xa9ffd0,17) || !writable(image+0xa5b680,18)) return 0;
    if (!memcmp(image+0xa17526,"\xe8\x85\xe8\xff\xff",5) &&
        !memcmp(image+0xa170a8,"\x0f\x84\x86\x01\x00\x00",6) &&
        writable(image+0xa17526,5) && writable(image+0xa170a8,6)) {
        race_join_state_call=image+0xa17526;
        native_join_match_host=(void (ABI *)(void *,uint64_t,const char *,const char *))(image+0xa17070);
        /* The server's host update arrives on the race map, not OnlineLobby. */
        memset(image+0xa170a8,0x90,6);
    }
    for (int i=0;i<6;++i) if (!writable(image+sites[i],stolen[i])) return 0;
    for (int i=0;i<6;++i) if (!writable(image+slots[i],8)) return 0;
    const char *experiment=getenv("BB_HOST_EXPERIMENT");
    const size_t init_slots[]={0x254edc0,0x255e6c8};
    trace_session_init=experiment && !strcmp(experiment,"1");
    for (size_t i=0;i<2;++i)
        if (ptr(image,init_slots[i])!=image+0xa52710 || !writable(image+init_slots[i],8)) return 0;
    /* The reset prologue contains a conditional branch; preserve both native destinations. */
    memcpy(stubs+360,image+0xa18210,13);
    memcpy(stubs+373,"\x75\x0e",2);
    jump(stubs+375,image+0xa182b6);
    jump(stubs+389,stubs+416);
    memcpy(stubs+256,image+0xa9ffd0,17);
    jump(stubs+273,image+0xa9ffe1);
    native_party_reset_trace=(void (ABI *)(void *))(stubs+360);
    native_party_quit_trace=(void (ABI *)(void *))(stubs+256);
    memcpy(stubs+320,image+0xa5b680,11);
    memcpy(stubs+331,"\x49\xbe",2);
    void *guard_slot=image+0x2807098;
    memcpy(stubs+333,&guard_slot,8);
    memcpy(stubs+341,"\x4d\x8b\x36",3);
    jump(stubs+344,image+0xa5b692);
    native_party_return_trace=(unsigned char (ABI *)(void *,void *,void *))(stubs+320);
    /* A guest whose host went away can hold a session with a dead vtable. Skip its virtual stop,
     * but still clear and release the session exactly as the native reset does. */
    {
        unsigned char *guard=stubs+416;
        const uintptr_t code=(uintptr_t)image, end=code+size;
        memcpy(guard,   "\x48\x8b\x7b\x18",4);            /* mov 0x18(%rbx),%rdi */
        memcpy(guard+4, "\x48\x85\xff",3);                /* test %rdi,%rdi */
        memcpy(guard+7, "\x74\x40",2);                    /* je skip */
        memcpy(guard+9, "\x48\x8b\x07",3);                /* mov (%rdi),%rax */
        memcpy(guard+12,"\x48\x85\xc0",3);                /* test %rax,%rax */
        memcpy(guard+15,"\x74\x38",2);                    /* je skip */
        memcpy(guard+17,"\x48\x8b\x80\xb8\x00\x00\x00",7); /* mov 0xb8(%rax),%rax */
        memcpy(guard+24,"\x48\xb9",2); memcpy(guard+26,&code,8);
        memcpy(guard+34,"\x48\x39\xc8",3);                /* cmp %rcx,%rax */
        memcpy(guard+37,"\x72\x22",2);                    /* jb skip */
        memcpy(guard+39,"\x48\xb9",2); memcpy(guard+41,&end,8);
        memcpy(guard+49,"\x48\x39\xc8",3);                /* cmp %rcx,%rax */
        memcpy(guard+52,"\x73\x13",2);                    /* jae skip */
        memcpy(guard+54,"\x90\x90\x90\x90\x90",5);      /* any function inside the image is valid */
        jump(guard+59,image+0xa18223);
        jump(guard+73,image+0xa18235);                    /* skip stop; clear +0x18 and release */
    }
    party_trace_image=image;
    image_bytes=size;
    if (!memcmp(image+0xa90b10,"\x48\x83\x3d\x98\xbc\x03\x02\x00\x74\x19\x55\x48\x89\xe5",14) &&
        writable(image+0xa90b10,14)) jump(image+0xa90b10,(void *)in_network_game);
    /* The native wrapper checks network state before queuing HostSession on this manager. */
    const unsigned char host_wrapper[]={0x55,0x48,0x89,0xe5,0x53,0x50,0x48,0x8b,0x05,0x5b,0x76,0x07,0x02};
    const unsigned char host_tail[]={0xe9,0x3e,0xb5,0xff,0xff};
    const unsigned char bind_prefix[]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x50,0x49,0x89,0xfd,0x49,0x89,0xf6,0x49,0x8b,0x45,0x20};
    if (!memcmp(image+0xa177dd,"\xe8\x8e\x00\x00\x00",5) &&
        !memcmp(image+0xa17890,"\x48\x8b\x05\x19\x52\x0b\x02\x48\x8b\x58\x28",11)) {
        match_session_manager=(void **)(image+0x2accab0);
        native_send_departure=(void (ABI *)(void))(image+0xa17870);
    }
    if (!memcmp(image+0xa540e9,"\xe8\x72\xe0\x1c\x00\x48\x8b\x05\xbb\x89\x07\x02",12) &&
        !memcmp(image+0xa5410a,"\xe8\x71\x00\x00\x00",5)) {
        native_remove_player=(int (ABI *)(void *,void *))(image+0xc22160);
        native_disconnect_player=(void (ABI *)(void *,uint64_t))(image+0xa54180);
        match_session_manager=(void **)(image+0x2accab0);
    }
    if (!memcmp(image+0xa53d70,host_wrapper,sizeof host_wrapper) &&
        !memcmp(image+0xa53dad,host_tail,sizeof host_tail)) {
        match_session_manager=(void **)(image+0x2accab0);
        native_start_match_host=(void (ABI *)(void *))(image+0xa53d70);
        /* the guard: 0xa53d70 re-made (its globals and calls read from its code), our calls to it unguarded */
        int32_t r_config, r_state, r_begin;
        memcpy(&r_config,image+0xa53d76+3,4);
        memcpy(&r_state,image+0xa53d8a+1,4);
        memcpy(&r_begin,image+0xa53dad+1,4);
        if (image[0xa53d8a]==0xe8 && image[0xa53dad]==0xe9 && writable(image+0xa53d70,14)) {
            start_host_config=(unsigned char **)(image+0xa53d76+7+r_config);
            start_host_state=(unsigned char *(ABI *)(void))(image+0xa53d8a+5+r_state);
            start_host_begin=(void (ABI *)(void *,int))(image+0xa53dad+5+r_begin);
            native_start_match_host=start_match_host_original;
            jump(image+0xa53d70,(void *)start_match_host_guarded);
        }
        if (!memcmp(image+0xa44190,bind_prefix,sizeof bind_prefix))
            native_bind_race_connection=(void (ABI *)(void *,void *))(image+0xa44190);
        if (native_bind_race_connection)
            native_set_race_connection=(void (ABI *)(void *,void *))(image+0xa444e0);
    }
    native_session_init=(SessionInit)(image+0xa52710);
    native_session_admission=(SessionAdmission)(image+0xa53100);
    SessionInit trace=traced_session_init;
    for (size_t i=0;i<2;++i) memcpy(image+init_slots[i],&trace,sizeof trace);
    jump(image+0xa18210,(void *)traced_party_reset);
    jump(image+0xa9ffd0,(void *)traced_party_quit);
    jump(image+0xa5b680,(void *)received_party_return);
    void *handlers[]={(void *)start_search,(void *)register_client,(void *)cancel_search,(void *)leave_lobby,(void *)destroyed,(void *)placeable_event};
    void *events[]={(void *)joined,(void *)created,(void *)updated,(void *)merged,(void *)disbanded,(void *)kicked};
    native_destroy=(void (ABI *)(void *))(stubs+128);
    native_disbanded=(void (ABI *)(void *, uint64_t))(image+targets[4]);
    native_kicked=(void (ABI *)(void *, uint64_t))(image+targets[5]);
    native_search=(Search)stubs; native_register=(Register)(stubs+32);
    native_cancel=(Cancel)(stubs+64); native_leave=(Leave)(stubs+96);
    native_join=(Join)(image+targets[0]); native_create=(Create)(image+targets[1]);
    native_update=(Join)(image+targets[2]); native_merge=(Create)(image+targets[3]);
    network_manager=(void **)(image+0x2acb3d8);
    lobby_state=(void **)(image+0x2ab3cd8);
    race_racers=(void **)(image+0x2ad4b70);
    race_object_root=(void **)(image+0x2a30500);
    native_take_racer_ownership=(uint64_t (ABI *)(void *,void *))(image+0x4332f0);
    racer_world_position=(void (ABI *)(float *, void *))(image+0x3dc720);
    participants=(void **)(image+0x2ad1160);
    party_manager=(void **)(image+0x2acf700);
    native_placeable_event=(void (ABI *)(void *, void *))(stubs+160);
    native_cancel_queue=(void (ABI *)(void *))(image+0xab66f0);
    native_leave_race_session=(void (ABI *)(void *,int))(image+0xa177d0);
    native_reset_race_session=(void (ABI *)(void *))(image+0xa18380);
    native_close_party_lobby=(void (ABI *)(int))(image+0xa5d550);
    native_stop_matchmaking=stop_search_keep_party;
    native_party_return=(void (ABI *)(void *))(image+0xaa06a0);
    {   /* startMatchMaking_VSC (the background search's direct entry): push rbp; mov rbp,rsp; call; test al,al */
        const unsigned char *node = image + (0x104ba40 - shift);
        if (!memcmp(node, "\x55\x48\x89\xe5\xe8", 5) && node[9] == 0x84 && node[10] == 0xc0)
            native_start_matchmaking = (void (ABI *)(void))node;
        /* the level load (0x1043dd0): push rbp; mov rbp,rsp; push rbx; push rax; mov rax,rdi */
        const unsigned char *load = image + (0x1043dd0 - shift);
        if (!memcmp(load, "\x55\x48\x89\xe5\x53\x50\x48\x89\xf8", 9))
            native_load_level = (void (ABI *)(const char *, void *))load;
        /* setUseAsyncMatchMaking's setter (0x104bbb0): mov rcx,[rip+network]; mov al,[rcx+0x228]; test al,al */
        const unsigned char *async = image + (0x104bbb0 - shift);
        if (!memcmp(async, "\x48\x8b\x0d", 3) && !memcmp(async + 7, "\x8a\x81\x28\x02\x00\x00\x84\xc0", 8))
            native_use_async_matchmaking = (void (ABI *)(unsigned char))async;
        /* the menus' enter-the-lobby node (0xeb81c0): push rbp; mov rbp,rsp; push r15; push r14; push r12; push rbx;
         * sub rsp,0x50 */
        const unsigned char *enter = image + (0xeb81c0 - shift);
        if (!memcmp(enter, "\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x54\x53\x48\x83\xec\x50", 15))
            native_enter_lobby_node = (void (ABI *)(void *))enter;
        /* the entered-the-lobby notice (0xebb080): the same prologue, sub rsp,0x10 */
        const unsigned char *notice_fn = image + (0xebb080 - shift);
        if (!memcmp(notice_fn, "\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x54\x53\x48\x83\xec\x10", 15))
            native_enter_lobby_notice = (void (ABI *)(unsigned char))notice_fn;
        /* its checks and the lobby object, the same data addresses in both editions (08/12, the two eboots compared:
         * 0xeb81c0 and setIsPrivateGame 0xf505a0 read the same ones; only USA had them, so an EU player's direct entry
         * left the lobby's private flag on); the cast 0x3dbf90: push rbp; mov rbp,rsp */
        if (!memcmp(image + 0x3dbf90, "\x55\x48\x89\xe5", 4)) {
            enter_gate_image = image;
            native_dynamic_cast = (void *(ABI *)(void *, void *, int))(image + 0x3dbf90);
            if (mask_layout(image,shift)) {
                handoff_mask_meta=(void **)(image+0x2ad72a0);
                handoff_entity_table=(void **)(image+0x2a92880);
                handoff_component=native_dynamic_cast;
                handoff_end_mask=(void (ABI *)(void *))(image+0xeb0fc0-shift);
                puts("Matchmaking handoff mask: replica recovery enabled for live world entities");
            } else puts("Matchmaking handoff mask: unsupported native layout, recovery skipped");
        }
    }
    native_return_to_lobby=(void (ABI *)(void))(image+0xa9cbe0);
    native_notice=(Notice)(image+0xa548e0);
    if (native_bind_race_connection &&
        !memcmp(image+0xa44d34,"\xe8\x57\xf4\xff\xff",5) &&
        writable(image+0xa44190,14)) {
        memcpy(stubs+288,image+0xa44190,14);
        jump(stubs+302,image+0xa4419e);
        native_race_switch_original=(void (ABI *)(void *,void *))(stubs+288);
        jump(image+0xa44190,race_connection_switch);
        puts("Matchmaking: race host-loss guard installed");
    }
    /* Take ownership (0x4332f0): push rbp; mov rbp,rsp; push r15,r14,r12,rbx; sub rsp,0x20. */
    const unsigned char take_prefix[]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x54,0x53,0x48,0x83,0xec,0x20};
    if (native_race_switch_original && !memcmp(image+0x4332f0,take_prefix,sizeof take_prefix) &&
        writable(image+0x4332f0,14)) {
        memcpy(stubs+640,take_prefix,sizeof take_prefix);
        jump(stubs+640+sizeof take_prefix,image+0x4332f0+sizeof take_prefix);
        take_ownership_original=(uint64_t (ABI *)(void *,void *))(stubs+640);
        native_take_racer_ownership=take_ownership_original;
        jump(image+0x4332f0,handoff_take_ownership);
        puts("Matchmaking: host handoff keeps racing players' karts with their owners");
        /* Add peer 0x432710 (push rbp..r12,rbx; sub rsp,0x48) and queue record 0x432c40 (pushes + push rax). */
        const unsigned char add_prefix[]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x48};
        const unsigned char queue_prefix[]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x50};
        if (!memcmp(image+0x432710,add_prefix,sizeof add_prefix) && !memcmp(image+0x432c40,queue_prefix,sizeof queue_prefix) &&
            !memcmp(image+0x432960,"\xe8\xdb\x02\x00\x00",5) &&
            writable(image+0x432710,14) && writable(image+0x432c40,14)) {
            memcpy(stubs+672,add_prefix,sizeof add_prefix);
            jump(stubs+672+sizeof add_prefix,image+0x432710+sizeof add_prefix);
            memcpy(stubs+704,queue_prefix,sizeof queue_prefix);
            jump(stubs+704+sizeof queue_prefix,image+0x432c40+sizeof queue_prefix);
            add_peer_original=(void (ABI *)(void *,void *))(stubs+672);
            queue_record_original=(void (ABI *)(void *,void *,int))(stubs+704);
            jump(image+0x432c40,handoff_queue_record);
            jump(image+0x432710,handoff_add_peer);
            unsigned char *tick=image+0xe80810-shift;
            if (native_dynamic_cast && motion_layout(image,shift) && writable(tick,20)) {
                memcpy(stubs+736,tick,20);
                jump(stubs+756,tick+20);
                motion_update_original=(MotionUpdate)(stubs+736);
                motion_clock=(void **)(image+0x2ab4100);
                motion_meta=(void **)(image+0x2ac9f88);
                motion_item_meta=(void **)(image+0x2ad70d8);
                motion_kart_meta=(void **)(image+0x2ac4580);
                motion_types[0]=image+0xeccf60-shift;
                motion_types[1]=image+0xed0ea0-shift;
                motion_types[2]=image+0xec9990-shift;
                motion_velocity_type=motion_velocity_getter(image,shift);
                motion_seek=motion_seek_layout(image,shift);
                puts(track_bind_path(image,shift) ? "Track cycles: native path layout verified" :
                                                  "Track cycles: unsupported path, retaining native speed");
                puts(motion_seek ? "Track cycles: native slider layout verified" :
                                   "Track cycles: unsupported slider, retaining native timing");
                handoff_entity_table=(void **)(image+0x2a92880);
                handoff_component=native_dynamic_cast;
                jump(tick,motion_update);
                puts("Matchmaking track motion: local handoff continuity enabled");
            } else puts("Matchmaking track motion: unsupported layout, leaving native movement unchanged");
            puts("Matchmaking: host handoff sends no stale kart copies to the new peer");
        }
    }
    const unsigned char leave_prefix[]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x18};
    if (!memcmp(image+0xa54060,leave_prefix,sizeof leave_prefix) && writable(image+0xa54060,sizeof leave_prefix)) {
        memcpy(stubs+224,image+0xa54060,sizeof leave_prefix);
        jump(stubs+224+sizeof leave_prefix,image+0xa54060+sizeof leave_prefix);
        native_peer_leave_original=(uint64_t (ABI *)(void *))(stubs+224);
        jump(image+0xa54060,peer_leave_message);
        puts("Matchmaking: lobby peer-leave guard installed");
    }
    for (int i=0;i<6;++i) {
        memcpy(stubs+i*32,image+sites[i],stolen[i]);
        jump(stubs+i*32+stolen[i],image+sites[i]+stolen[i]);
        jump(image+sites[i],handlers[i]);
    }
    for (int i=0;i<6;++i) memcpy(image+slots[i],&events[i],8);
    native_make_handle=(void (ABI *)(void **,void *))(image+0x14bea20-shift);
    native_resolve_handle=(void (ABI *)(void **))(image+0x149fca0-shift);
    native_hof_focus=(void (ABI *)(void *,void *,int))(image+0x24db60);
    native_meta_field=(void *(ABI *)(void *,const char *))(image+0x14a7250-shift);
    native_leaderboard_ready=(void *(ABI *)(void *))(image+0x1104d80-shift);
    native_release_object=(void (ABI *)(void *))(image+0x149d260-shift);
    native_deferred_event_create=(void *(ABI *)(void *,void *,int))(image+0x14a0e30-shift);
    native_deferred_event_release=native_release_object;
    native_destroy_handle=(void (ABI *)(void **))(image+0x149f280-shift);
    installed=1;
    puts("Public ITEMLESS: isolated matchmaking hooks installed (full-party gate, native OK notice)");
    return 1;
}
