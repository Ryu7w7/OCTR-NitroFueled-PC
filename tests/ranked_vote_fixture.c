/* Supply the result of a lobby confirmation without a live game or network. */
#include "../src/runtime_public_itemless.c"
int runtime_crossworld_mode_enabled(void) { return 0; }
int runtime_grid_late(char *out,size_t size) { if (size) out[0]=0; return 0; }

void vote_test_waiting(int count) {
    __atomic_store_n(&waiting_for_opponent, count, __ATOMIC_RELEASE);
}

void vote_test_document(uint64_t room, const char *doc, int ranked) {
    static unsigned char owner[0x960];
    pthread_mutex_lock(&mode_lock);
    room_owner = owner;
    memcpy(owner + 0x958, &room, sizeof room);
    confirmed_room = matchmaking_room = room;
    left_room_pending = room;
    room_left_reported = 0;
    confirmed_ranked = ranked;
    runtime_ranked_vote_accept(room, doc, ranked);
    pthread_mutex_unlock(&mode_lock);
}

void vote_test_reset(void) {
    pthread_mutex_lock(&mode_lock);
    matchmaking_room = confirmed_room = 0;
    left_room_pending = 0;
    confirmed_ranked = 0;
    room_owner = NULL;
    pthread_mutex_unlock(&mode_lock);
}

/* Deliver server documents through the normal admission path. The roster,
 * timer, ballot and grid gates all read the same production state. */
#include <assert.h>
int runtime_replay_race_active(void) { return 0; }
int runtime_room_mode_following(void) { return 0; }
int runtime_room_mode_race_frozen(void) { return 0; }
const char *runtime_text(const char *s) { return s; }
int runtime_text_is(const char *a,const char *b) { return !strcmp(a,b); }
const char *runtime_clan_identity(const char *s,char account[17]) { (void)account; return s; }

static uint64_t screen_vote_seed;
static int screen_initial,screen_minimum;
void screen_config(int initial,int minimum) {
    assert(minimum>=4 && initial>=minimum && initial<=8);
    screen_initial=initial;
    screen_minimum=minimum;
}
static unsigned char screen_owner[0x960];
static void ABI screen_join(void *owner,uint64_t search,uint64_t room,const char *host,
                            unsigned hn,const char *doc,unsigned dn) {
    assert(owner==screen_owner && search==11 && room==75 && hn==strlen(host) && dn==strlen(doc));
}

void screen_admit(int first,int waiting,int fresh,int host) {
    if (first) {
#ifdef _WIN32
        assert(!_putenv_s("BB_PRIVATE_ARCHIVE_PATCHES","fixture"));
#else
        assert(!setenv("BB_PRIVATE_ARCHIVE_PATCHES","fixture",1));
#endif
        runtime_public_itemless_reset();
        installed=searching=ranked_selected=capability_supported=1;
        screen_vote_seed=7719+first+screen_initial*10;
        request_nonce=7;
        ranked_min_seen=screen_minimum;
        memcpy(screen_owner+0x958,&(uint64_t){75},8);
    }
    char doc[768],held[128],members[256]={0};
    snprintf(held,sizeof held,"\"octr_waiting_for_opponent\":true,\"octr_vote_recover\":true,"
             "\"octr_waiting_players\":%d,",screen_initial-1);
    for (int i=first && !fresh ? 0 : 1;i<screen_initial+fresh;++i) {
        size_t used=strlen(members);
        snprintf(members+used,sizeof members-used,"%s\"%d\":\"expected\"",used ? "," : "",11+i);
    }
    snprintf(doc,sizeof doc,"{\"octr_ranked_v1\":\"2/75/0/0000000000000007\","
             "\"octr_vote_seed\":%" PRIu64 ",\"octr_locked_pick\":2,"
             "\"octr_vote_map\":\"octane/t151_ngin_labs/t151_ngin_labs\",\"octr_vote_mode\":1,"
             "%s%s\"players\":{%s}}",
             screen_vote_seed,waiting ? held : "",first && !fresh ? "" : "\"octr_vote_elapsed_ms\":55000,",
             members);
    if (first) {
        const char *leader=fresh ? "{\"listen_server\":{\"host_player_id\":12}}" :
                                   "{\"listen_server\":{\"host_player_id\":11}}";
        native_join=screen_join;
        joined(screen_owner,11,75,leader,(unsigned)strlen(leader),doc,(unsigned)strlen(doc));
        assert(lobby_join_search==11 && race_lobby_host_pid==(fresh ? 12 : 11));
    } else {
        assert(accept_entry(screen_owner,75,doc,(unsigned)strlen(doc),host ? 2 : 0));
        race_lobby_host_pid=12;
    }
    int elapsed,timeout,range,ranked;
    assert(!runtime_matchmaking_view(&elapsed,&timeout,&range,&ranked));
    /* An old casual stopwatch must not steal the Ranked panel, even
     * between a native owner retiring and the next clock sample. */
    public_search_since=check_clock();
    assert(!runtime_matchmaking_view(&elapsed,&timeout,&range,&ranked));
    public_search_since=0;
}

void screen_root_close(int expected) {
    assert(!hold_public_root_event("OCTR_PRIVATE_LOBBY","CGuiEventLobbyDisbanded"));
    assert(!hold_public_root_event("OCTR_PUBLIC_LOBBY","igGuiEventProjectUnload"));
    assert(hold_public_root_event("OCTR_PUBLIC_LOBBY","CGuiEventCloseMatchMakingLobby")==expected);
    assert(hold_public_root_event("OCTR_PUBLIC_LOBBY","CGuiEventLobbyDisbanded")==expected);
}

/* Inject a completed room-alive sample, bypassing HTTP only. */
void screen_clock(int seated,int ms) {
    ranked_clock_room=75;
    ranked_clock_at=check_clock();
    ranked_clock_ready=ms;
    ranked_clock_players=seated;
    ranked_clock_synced=0;
    grid_sample_seed=vote_seed;
}

int runtime_ryunet_request(const char *method,const char *target,char *body,size_t size) {
    (void)method; (void)target; (void)body; (void)size;
    abort(); /* No network calls are allowed by this fixture. */
}
const char *rr_current_level(void) { return "octane_onlinelobby"; }

/* Unrelated UI branches of cup_project_event are not taken in this test. */
int runtime_speed_race_active(void) { abort(); }
void runtime_hof_close(void) { abort(); }
int runtime_hof_active(void) { abort(); }
int runtime_name_color(const char *nick,float rgb[3]) { (void)nick; (void)rgb; abort(); }
int runtime_ranked_profile(const char *name,int mode,int *tier,int *mmr,int *placements,int *position) {
    (void)name; (void)mode; (void)tier; (void)mmr; (void)placements; (void)position;
    abort();
}
void runtime_ttrun_focus(unsigned long long pid, const char *name, float seconds) { (void)pid; (void)name; (void)seconds; }
