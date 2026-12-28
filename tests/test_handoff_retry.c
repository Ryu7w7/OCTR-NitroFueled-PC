/* Focused, offline tests. Build with GCC -O2 -fwhole-program so unrelated
 * runtime subsystems need not be linked. No game or network is used. */
#include "../src/runtime_public_itemless.c"
int runtime_crossworld_mode_enabled(void) { return 0; }
int runtime_online_mode_private_newer_track(void) { return 0; }
int runtime_grid_late(char *out,size_t size) { if (size) out[0]=0; return 0; }
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#expr); exit(1); } } while (0)

int runtime_ryunet_request(const char *m, const char *t, char *body, size_t size) {
    (void)m; (void)t; (void)body; (void)size;
    return 0;
}
int runtime_ranked_result_copy(struct runtime_ranked_result *out) { (void)out; return 0; }
int runtime_online_mode_race_running(void) { return 1; }
int runtime_replay_race_active(void) { return 0; }
int runtime_room_mode_following(void) { return 0; }
int runtime_room_mode_race_frozen(void) { return 1; }
int runtime_online_mode_room_players(void) { return 4; }
int runtime_online_mode_matchmaking_cancel(int route) { (void)route; return 0; }
void runtime_online_mode_set_return_mode(int index) { (void)index; }
const char *runtime_np_get_online_name(void) { return "Fixture"; }
void runtime_party_server_matchmaking_leave(int keep) { (void)keep; }

static unsigned char owner[0x980], state_call[5], previous[0x120], replacement[0x120];
static void *session[3], *manager[6], *network[19], *race[5];
static void *manager_root=manager, *network_root=network;
static const char *expected;
static int joins, updates;

static void ABI join_mock(void *who, uint64_t room, const char *host, const char *doc) {
    CHECK(who==owner && room==75 && !strcmp(host,expected) && !strcmp(doc,"{}"));
    ++joins;
}
static void ABI bind_mock(void *r, void *c) { (void)r; (void)c; }
static void ABI update_mock(void *who, uint64_t room, uint64_t version, const char *host,
                            unsigned hn, const char *doc, unsigned bn) {
    (void)who; (void)room; (void)version; (void)host; (void)hn; (void)doc; (void)bn;
    ++updates;
}

#ifndef HANDOFF_COMPARE_BASE
static void poll_guest(uint64_t now, void *want) {
    void *r=NULL, *c=NULL;
    struct GuestJoinCall call={0};
    pthread_mutex_lock(&mode_lock);
    poll_guest_join_locked(matchmaking_room,now,&r,&c,&call);
    pthread_mutex_unlock(&mode_lock);
    CHECK(c==want && r==(want ? race : NULL));
    dispatch_guest_join(&call);
}

#endif

int main(void) {
    const uint64_t room=75;
    const char b[]="{\"listen_server\":{\"host_player_id\":22}}";
    const char c[]="{\"listen_server\":{\"host_player_id\":33}}";
    const char d[]="{\"listen_server\":{\"host_player_id\":44}}";
    memcpy(owner+0x958,&room,sizeof room);
    native_join_match_host=join_mock;
    native_bind_race_connection=bind_mock;
    native_update=update_mock;
    network_manager=&network_root;
    match_session_manager=&manager_root;
    race_join_state_call=state_call;
    manager[5]=session;
    network[18]=manager;
    network[15]=race;
    race[3]=manager;
    race[4]=session;
    int role=2;
    memcpy(previous+0x118,&role,sizeof role);
    memcpy(replacement+0x118,&role,sizeof role);
    previous[0x110]=replacement[0x110]=1;
    HO.enabled=1;
    matchmaking_room=room;
    matchmaking_owner=owner;
    race_lobby_host_pid=11;
    expected=b;
    updated(owner,room,2,b,sizeof b-1,"{}",2);
    CHECK(updates==1 && race_join_room==room && race_lobby_host_pid==22);
#ifdef HANDOFF_COMPARE_BASE
    /* Can also be compiled against the unmodified base to reproduce both regressions. */
    (void)d;
    expected=c;
    updated(owner,room,3,c,sizeof c-1,"{}",2);
    CHECK(updates==2 && race_lobby_host_pid==33);
    const int wrong_target=!race_join_host || strcmp(race_join_host,c);
    handoff_held_race=race;
    handoff_held_since=42;
    handoff_given_up=1;
    runtime_public_itemless_reset();
    const int stale_hold=handoff_held_race || handoff_held_since || handoff_given_up;
    printf("Superseded join still targets old host: %d\nHeld state survived reset: %d\n",wrong_target,stale_hold);
    return wrong_target || stale_hold;
#else
    poll_guest(100,NULL);
    CHECK(joins==1);
    manager[3]=owner;
    race_join_blocked=1;
    updated(owner,room,3,c,sizeof c-1,"{}",2);
    CHECK(updates==2 && race_lobby_host_pid==33 && race_handoff_departed_pid==22);
    CHECK(!strcmp(race_join_host,c) && !race_join_blocked && !race_join_attempts);
    updated(owner,room,2,b,sizeof b-1,"{}",2);
    CHECK(updates==2 && !strcmp(race_join_host,c));
    expected=c;
    poll_guest(101,NULL);
    manager[3]=NULL;
    manager[4]=owner;
    session[2]=previous;
    poll_guest(102,NULL);
    CHECK(joins==1);
    manager[4]=NULL;
    poll_guest(103,NULL);
    CHECK(joins==2 && race_join_old_connection==previous);
    race_join_blocked=1;
    poll_guest(2102,NULL);
    CHECK(joins==2);
    poll_guest(2103,NULL);
    CHECK(joins==3);
    session[2]=replacement;
    poll_guest(2104,replacement);
    poll_guest(2105,NULL);
    CHECK(!race_join_room && !race_join_doc && !race_join_host && !race_join_old_connection);
    CHECK(!memcmp(state_call,"\xe8\x85\xe8\xff\xff",5));
    puts("PASS sequential host notices, busy manager, stale completion, retry pacing, single bind");

    updated(owner,room,4,d,sizeof d-1,"{}",2);
    CHECK(race_join_room==room);
    created(owner,1,room,3,c,sizeof c-1,"{}",2);
    CHECK(race_join_room==room && !matchmaking_created);
    created(owner,1,room,5,b,sizeof b-1,"{}",2);
    CHECK(matchmaking_created && !race_join_room && !race_join_host && !race_join_doc);
    puts("PASS guest promotion cancels obsolete join and rejects older notice");

    queue_guest_join_locked(owner,room,b,sizeof b-1,"{}",2,3000);
    manager_root=NULL;
    poll_guest(23000,NULL);
    CHECK(!race_join_room && !race_join_host && !race_join_doc);
    puts("PASS missing manager does not prevent join timeout");

    queue_guest_join_locked(owner,room,b,sizeof b-1,"{}",2,24000);
    handoff_host_lost=handoff_given_up=1;
    handoff_held_race=race;
    handoff_held_since=42;
    race_join_old_connection=previous;
    race_join_attempts=3;
    race_join_blocked=1;
    race_join_retry_at=25000;
    runtime_public_itemless_reset();
    runtime_public_itemless_reset();
    CHECK(!handoff_host_lost && !handoff_held_race && !handoff_held_since && !handoff_given_up);
    CHECK(!race_lobby_host_pid && !race_join_self && !race_join_room && !race_join_until);
    CHECK(!race_join_blocked && !race_join_wait_idle && !race_join_attempts && !race_join_retry_at);
    CHECK(!race_join_old_connection && !race_join_host && !race_join_doc && !pending_host_room);
    CHECK(!memcmp(state_call,"\xe8\x85\xe8\xff\xff",5));
    puts("PASS repeated room reset clears held race, timer, host and join state");

    matchmaking_owner=owner;
    matchmaking_room=room;
    manager_root=manager;
    queue_guest_join_locked(owner,room,b,sizeof b-1,"{}",2,30000);
    struct GuestJoinCall old={0};
    void *r=NULL, *con=NULL;
    poll_guest_join_locked(room,30001,&r,&con,&old);
    CHECK(old.owner==owner);
    queue_guest_join_locked(owner,room,c,sizeof c-1,"{}",2,30002);
    dispatch_guest_join(&old);
    CHECK(joins==3);
    poll_guest(30003,NULL);
    CHECK(joins==4);
    runtime_public_itemless_reset();
    puts("PASS superseded dispatch is discarded after another promotion");

    matchmaking_owner=owner;
    matchmaking_room=room;
    session[2]=previous;
    queue_guest_join_locked(owner,room,c,sizeof c-1,"{}",2,40000);
    poll_guest(40001,NULL);
    poll_guest(40002,NULL);
    CHECK(race_join_room && race_join_old_connection==previous && race_join_old_peer);
    previous[0x110]=2;
    race[4]=NULL;race_join_blocked=1;
    poll_guest(43000,NULL);
    CHECK(joins==5 && race_join_room==room);
    race[4]=session;
    poll_guest(43001,previous);
    CHECK(!race_join_room && !race_join_old_peer && !race_join_drained);
    puts("PASS new upstream on reused connection waits for replication without replaying join");

    queue_guest_join_locked(owner,room,c,sizeof c-1,"{}",2,50000);
    poll_guest(50001,NULL);
    previous[0x110]=0;
    poll_guest(50002,NULL);
    CHECK(race_join_drained);
    previous[0x110]=2;
    poll_guest(50003,previous);
    CHECK(!race_join_room && !race_join_drained && joins==6);
    puts("PASS observed peer drain permits both addresses to be reused during the race");

    queue_guest_join_locked(owner,room,c,sizeof c-1,"{}",2,60000);
    poll_guest(60001,NULL);
    previous[0x110]=0;
    poll_guest(69000,NULL);
    CHECK(joins==7);
    manager[4]=owner;
    poll_guest(69001,NULL);
    CHECK(joins==7);
    manager[4]=NULL;
    poll_guest(69002,NULL);
    poll_guest(79000,NULL);
    CHECK(joins==8 && race_join_attempts==2);
    poll_guest(80000,NULL);
    CHECK(!race_join_room && !race_join_old_peer && !race_join_drained);
    puts("PASS silent idle failure retries once within original deadline, never over a busy task");
    session[2]=previous;
    previous[0x110]=2; /* previous test cleared the upstream */
    queue_guest_join_locked(owner,room,c,sizeof c-1,"{}",2,91000);
    poll_guest(91000,NULL);
    handoff_host_lost=1;
    handoff_held_race=race;
    handoff_held_since=91001;
    poll_guest(100000,NULL);
    CHECK(joins==9);
    poll_guest(100001,NULL);
    poll_guest(110000,NULL);
    CHECK(joins==10);
    handoff_host_lost=0;
    session[2]=replacement;
    race_lobby_host_pid=33;
    guest_binding=(struct GuestBinding){.room=room,.host=33,.connection=replacement,.until=120000};
    poll_guest(110001,NULL);
    CHECK(!race_join_room && joins==10);
    puts("PASS stranded old peer retried once and callback's successful bind retained");
    return 0;
#endif
}
