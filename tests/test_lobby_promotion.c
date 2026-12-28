/* Exercise the real callbacks and game-thread poll with synthetic native state.
 * Build like test_handoff_retry.c. No game, network or player files are needed. */
#include "../src/runtime_public_itemless.c"
int runtime_crossworld_mode_enabled(void) { return 0; }
int runtime_online_mode_private_newer_track(void) { return 0; }
int runtime_grid_late(char *out,size_t size) { if (size) out[0]=0; return 0; }
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); exit(1); } } while (0)

static unsigned char guest[0x980], replacement[0x980], transport[0x120];
static void *manager[6], *session[3], *root;
static int starts, creates, updates, disbands, destroys, kicks, reports, notices;
static int racing, late_disband;
static uint64_t version_seen;
static const char host[]="{\"listen_server\":{\"host_player_id\":22}}";
static const char other[]="{\"listen_server\":{\"host_player_id\":33}}";
static const char held[]="{\"octr_ranked_v1\":\"2/75/0/0000000000000007\",\"octr_vote_seed\":32,"
    "\"octr_waiting_for_opponent\":true,\"octr_vote_recover\":true,\"octr_listener_pending\":22,\"octr_locked_pick\":2}";
static void ABI unused_join(void *o,uint64_t s,uint64_t r,const char *h,unsigned hn,const char *d,unsigned bn) {
    (void)o;(void)s;(void)r;(void)h;(void)hn;(void)d;(void)bn;CHECK(0);
}
static const char ranked[]="{\"octr_ranked_v1\":\"2/75/0/0000000000000007\",\"octr_waiting_for_opponent\":true}";

int runtime_ryunet_request(const char *m,const char *target,char *body,size_t size) {
    (void)body; (void)size;
    CHECK(!strcmp(m,"POST") && strstr(target,"/ryunet/room-left?"));
    ++reports;
    return 200;
}
const char *runtime_np_get_online_name(void) { return "Fixture"; }
int runtime_ranked_result_copy(struct runtime_ranked_result *out) { (void)out;return 0; }
const char *runtime_text(const char *text) { return text; }
int runtime_online_mode_in_private(void) { return 0; }
int compat_random(void *buffer,size_t size) { memset(buffer,7,size);return 0; }
int runtime_online_mode_race_running(void) { return racing; }
int runtime_replay_race_active(void) { return 0; }
int runtime_room_mode_following(void) { return 0; }
int runtime_room_mode_race_frozen(void) { return 0; }
int runtime_online_mode_room_players(void) { return 2; }
int runtime_online_mode_matchmaking_cancel(int route) { (void)route;return 0; }
void runtime_online_mode_set_return_mode(int index) { (void)index; }
void runtime_party_server_matchmaking_leave(int keep) { (void)keep; }

static void role(int value) { memcpy(transport+0x118,&value,sizeof value); }
static unsigned char ABI admit_mock(void *s,void *p,int *reason) {
    CHECK(s==session && p==transport);
    *reason=guest[0x960] ? 0 : 0x28;
    return guest[0x960] ? 1 : 0;
}
static void ABI start_mock(void *mgr) {
    CHECK(mgr==manager && !manager[3] && !manager[4]);
    ++starts;
}
static void ABI create_mock(void *owner,uint64_t search,uint64_t room,uint64_t version,
                            const char *h,unsigned hn,const char *d,unsigned bn) {
    CHECK(owner==manager[2] && room==75 && search==99 && !strcmp(h,host));
    CHECK(hn==strlen(h) && bn==strlen(d) && (!strcmp(d,ranked) || !strcmp(d,"{}") || !strcmp(d,held)));
    ++creates;
    version_seen=version;
    if (late_disband) disbanded(owner,room);
}
static void ABI update_mock(void *owner,uint64_t room,uint64_t version,const char *h,
                            unsigned hn,const char *d,unsigned bn) {
    (void)owner;(void)room;(void)version;(void)h;(void)hn;(void)d;(void)bn;
    ++updates;
}
static void ABI disband_mock(void *owner,uint64_t room) { (void)owner;(void)room;++disbands; }
static void ABI destroy_mock(void *owner) { (void)owner;++destroys; }
static void ABI kick_mock(void *owner,uint64_t room) { (void)owner;(void)room;++kicks; }
static void ABI notice_mock(const char *message,void *unused) { (void)message;(void)unused;++notices; }
static void *ABI leave_mock(void **result,void *self,uint64_t room) {
    (void)self;(void)room;return result;
}
static void *ABI register_mock(void **result,void *self,const char *raw,unsigned limit) {
    (void)raw;(void)limit;*result=self;return result;
}

static void setup(int is_ranked) {
    runtime_public_itemless_reset();
    starts=creates=updates=disbands=destroys=kicks=reports=notices=0;
    racing=late_disband=0;
    queue_abort_pending=local_race_quitting=room_left_reported=0;
    rejection[0]=0;
    memset(manager,0,sizeof manager);
    root=manager;
    manager[2]=guest;
    manager[5]=session;
    session[2]=transport;
    role(2);
    memcpy(guest+0x958,&(uint64_t){75},8);
    match_session_manager=&root;
    native_start_match_host=start_mock;
    native_create=create_mock;
    native_update=update_mock;
    native_disbanded=disband_mock;
    native_destroy=destroy_mock;
    native_kicked=kick_mock;
    native_notice=notice_mock;
    native_leave=leave_mock;
    native_register=register_mock;
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=is_ranked;
    capability_supported=1;
    request_nonce=7;
    matchmaking_room=left_room_pending=75;
    matchmaking_owner=guest;
    if (is_ranked) { confirmed_room=75; room_owner=guest; }
    race_lobby_host_pid=11;
    last_departure_room=75;
    last_departure_version=2;
}

static uint64_t promote(void) {
    const char *doc=confirmed_ranked ? ranked : "{}";
    char local[sizeof host];
    memcpy(local,host,sizeof host);
    created(guest,99,75,3,local,sizeof local-1,doc,(unsigned)strlen(doc));
    memset(local,0,sizeof local);
    CHECK(lobby_promotion.room==75 && !creates);
    return lobby_promotion.until-10000;
}

/* The lobby checks the current roster every frame. A previous search must
 * never evict the active check, even after a mode or party change. */
static void ranked_preflight_after_search(void) {
    runtime_public_itemless_reset();
    installed=ranked_selected=1;
    void *player[22]={0}, *rows[]={player}, *list[5]={0}, *manager_data[3]={0};
    void *manager_ptr=manager_data, *party_data[7]={0}, *roster[5]={0}, *party_ptr=party_data;
    memcpy((char *)player+0xa8,&(uint64_t){22},8);
    memcpy((char *)list+0xc,&(int){1},4);
    list[4]=rows;
    manager_data[2]=list;
    party_data[6]=roster;
    participants=&manager_ptr;
    party_manager=&party_ptr;
    check_running=1; /* Simulate an in-flight request without starting a worker. */
    for (int mode=0;mode<=1;++mode) {
        selected=0;
        CHECK(ranked_party_check(mode ? "{\"members\":[22]}" : "{\"members\":[22,33]}")==-1);
        selected=mode;
        ranked_preflight();
        CHECK(ranked_lobby_check(0)==-1 && !strcmp(check_key,checked_party));
        check_status=200;
        strcpy(check_body,"ok");
        check_until=check_clock()+5000;
        check_done=1;
        ranked_preflight();
        CHECK(ranked_lobby_check(0)==1);
        check_status=409;
        ranked_preflight();
        CHECK(ranked_lobby_check(0)==0);
        check_done=0;
    }
    check_running=selected=0;
    participants=party_manager=NULL;
    puts("PASS Ranked entry keeps the current party and mode checks across lobby frames");
}

static int retry_expected;
static void ABI retry_event(void *target,void *event) {
    CHECK(target==guest && event==transport);
    CHECK((suppress_search_until==0)==retry_expected);
}
static void explicit_retry(void) {
    native_placeable_event=retry_event;
    for (ranked_selected=0;ranked_selected<=1;++ranked_selected) {
        runtime_public_itemless_abort_queue();
        CHECK(queue_abort_pending && suppress_search_until);
        retry_expected=0;
        dispatch_lobby_event(guest,transport,1); /* still aborting */
        do_queue_abort();
        CHECK(!queue_abort_pending && suppress_search_until);
        dispatch_lobby_event(guest,transport,0); /* focus, other input */
        retry_expected=1;
        dispatch_lobby_event(guest,transport,1); /* approved Go to Lobby */
    }
    ranked_selected=0;
    puts("PASS Normal and Ranked explicit retry clears automatic search suppression before dispatch");
}

int main(void) {
#ifdef _WIN32
    CHECK(!_putenv_s("BB_PRIVATE_ARCHIVE_PATCHES","fixture"));
#else
    CHECK(!setenv("BB_PRIVATE_ARCHIVE_PATCHES","fixture",1));
#endif
    setup(1);
    vote_room=ranked_clock_room=75;
    grid_sample_seed=vote_seed=123;
    ranked_clock_at=check_clock();
    ranked_clock_players=4;
    ranked_clock_ready=59515;
    CHECK(!runtime_public_grid_ready(123,4,4));
    ranked_clock_ready=60000;
    CHECK(runtime_public_grid_ready(123,4,4));
    CHECK(!runtime_public_grid_ready(123,3,4));
    CHECK(!runtime_public_grid_ready(123,5,4));
    CHECK(!runtime_public_grid_ready(124,4,4));
    ranked_clock_at-=4000;
    CHECK(!runtime_public_grid_ready(123,4,4));
    ranked_clock_at=0;
    vote_room=vote_seed=grid_sample_seed=0;
    uint64_t now=promote();
    CHECK(runtime_public_room()==75 && runtime_ranked_session(NULL,NULL));
    manager[3]=guest;
    step_lobby_promotion(now);
    manager[3]=NULL;manager[4]=guest;
    step_lobby_promotion(now+10);
    CHECK(!starts && !creates);
    manager[4]=NULL;
    step_lobby_promotion(now+20);
    CHECK(starts==1 && !creates);
    step_lobby_promotion(now+1019);
    CHECK(starts==1);
    step_lobby_promotion(now+1020);
    CHECK(starts==2 && !creates);
    updated(guest,75,4,host,sizeof host-1,ranked,sizeof ranked-1);
    updated(guest,75,3,other,sizeof other-1,ranked,sizeof ranked-1);
    CHECK(!updates && lobby_promotion.create->version==4 && lobby_promotion.until==now+10000);
    disbanded(guest,75);
    CHECK(!disbands && runtime_public_room()==75);
    late_disband=1;
    role(1);
    step_lobby_promotion(now+1021);
    step_lobby_promotion(now+1022);
    created(guest,99,75,4,host,sizeof host-1,ranked,sizeof ranked-1);
    CHECK(creates==1 && version_seen==4 && !reports && !lobby_promotion.room);
    CHECK(runtime_public_room()==75 && runtime_ranked_session(NULL,NULL));
    CHECK(!disbands);
    promoted_guard_until=0;
    disbanded(guest,75);
    CHECK(disbands==1 && !runtime_public_room());
    puts("PASS Ranked promotion waits for idle host, paces retries and applies latest roster once");

    setup(0); now=promote();
    destroyed(guest);
    CHECK(destroys==1 && !matchmaking_owner && runtime_public_room()==75);
    manager[2]=replacement;
    role(1);
    step_lobby_promotion(now);
    CHECK(!creates);
    void *ticket=NULL;
    register_client(&ticket,replacement,"{}",3);
    manager[3]=guest;
    step_lobby_promotion(now+1);
    CHECK(!creates);
    manager[3]=NULL;
    step_lobby_promotion(now+2);
    CHECK(creates==1 && matchmaking_owner==replacement);
    disbanded(guest,75);
    CHECK(!disbands && runtime_public_room()==75);
    puts("PASS retired guest pointer is dropped, replacement requires registration and host role");

    setup(1); now=promote();
    root=NULL;
    step_lobby_promotion(now+9999);
    CHECK(!notices && !reports);
    step_lobby_promotion(now+10000);
    step_lobby_promotion(now+20000);
    CHECK(notices==1 && reports==1 && !creates && queue_abort_pending);
    do_queue_abort();
    CHECK(!runtime_public_room());
    setup(0);
    native_start_match_host=NULL;
    now=promote();
    step_lobby_promotion(now);
    CHECK(!creates && notices==1 && reports==1);
    puts("PASS missing manager times out and unsupported host setup fails without a blind create");

    setup(1); now=promote();
    leave_lobby(&ticket,guest,75);
    role(1);step_lobby_promotion(now+1);
    CHECK(!creates && reports==1 && !runtime_public_room());
    setup(1); now=promote();
    kicked(guest,75);
    role(1);step_lobby_promotion(now+1);
    CHECK(kicks==1 && !creates && !runtime_public_room());
    setup(1); now=promote();
    runtime_public_itemless_abort_queue();
    role(1);step_lobby_promotion(now+1);
    CHECK(!creates && !lobby_promotion.create);
    setup(1); now=promote();
    runtime_public_itemless_reset();
    role(1);step_lobby_promotion(now+1);
    CHECK(!creates && !runtime_public_room());
    puts("PASS Back, kick, queue abort and connection reset cancel pending promotion");

    setup(1);
    created(guest,99,75,1,host,sizeof host-1,ranked,sizeof ranked-1);
    CHECK(!creates && !matchmaking_created);
    request_nonce=8;
    created(guest,99,75,3,host,sizeof host-1,ranked,sizeof ranked-1);
    CHECK(!creates && !lobby_promotion.room && rejection[0]);
    setup(1);
    created(guest,99,75,3,host,sizeof host-1,"{}",2);
    CHECK(!creates && !lobby_promotion.room && rejection[0]);
    setup(0); now=promote();
    updated(guest,75,4,other,sizeof other-1,"{}",2);
    role(1);step_lobby_promotion(now+1);
    CHECK(!creates && updates==1 && !lobby_promotion.room && race_lobby_host_pid==33);
    setup(1); now=promote();
    racing=1;role(1);step_lobby_promotion(now);
    CHECK(!creates && !lobby_promotion.room && !matchmaking_created);
    setup(1);
    matchmaking_room=confirmed_room=0;
    matchmaking_owner=room_owner=NULL;
    matchmaking_search=1;
    created(guest,99,75,3,host,sizeof host-1,ranked,sizeof ranked-1);
    CHECK(creates==1 && !lobby_promotion.room);
    puts("PASS stale notice, invalid nonce, mode downgrade, supersession and fresh Ranked create");
    setup(1); now=promote();
    CHECK(runtime_public_vote_recovering());
    role(1);step_lobby_promotion(now);
    native_session_admission=admit_mock;
    int reason=0;
    guest[0x960]=0;
    CHECK(!admit_race_rejoin(session,transport,&reason) && reason==0x28);
    const char refill[]="{\"octr_ranked_v1\":\"2/75/0/0000000000000007\",\"octr_vote_seed\":32,"
                        "\"octr_waiting_for_opponent\":true,\"octr_vote_recover\":true,"
                        "\"players\":{\"9\":\"expected\",\"22\":\"expected\"}}";
    updated(guest,75,4,host,sizeof host-1,refill,sizeof refill-1);
    CHECK(runtime_public_vote_recovering());
    uint64_t members[8]={0}, leader=0;
    CHECK(runtime_public_vote_members(members,&leader)==2 && leader==22 &&
          members[0]==22 && members[1]==9 && !members[2]);
    CHECK(!starts && creates==1 && !reports);
    vote_guard_until=0;
    ranked_clock_room=75; ranked_clock_at=check_clock(); ranked_clock_players=2; ranked_clock_ready=-1;
    CHECK(runtime_public_vote_keep_screen() && !vote_guard_locked(75));
    CHECK(runtime_public_vote_members(members,&leader)==2);
    ranked_clock_at-=4000;
    CHECK(!runtime_public_vote_keep_screen() && !runtime_public_vote_members(members,&leader));
    ranked_clock_at=check_clock(); ranked_clock_room=99;
    CHECK(!runtime_public_vote_keep_screen());
    vote_guard_until=check_clock()+35000;
    ranked_clock_at=0;
    puts("PASS same-room paused heartbeats retain the display beyond the handshake without faking peers");
    receive_vote_members_locked("{\"22\":\"expected\",\"22\":\"expected\"}}");
    CHECK(!runtime_public_vote_members(members,&leader) && !leader && !members[0]);
    receive_vote_members_locked("{\"22\":\"expected\",\"42\":\"other\"}}");
    CHECK(!runtime_public_vote_members(members,&leader));
    receive_vote_members_locked("{\"11\":\"expected\"}}");
    CHECK(!runtime_public_vote_members(members,&leader));
    receive_vote_members_locked("{\"11\":\"expected\", \"22\":\"expected\", \"33\":\"expected\","
                                  "\"44\":\"expected\",\"55\":\"expected\",\"66\":\"expected\","
                                  "\"77\":\"expected\",\"88\":\"expected\"}}");
    CHECK(runtime_public_vote_members(members,&leader)==8 && members[0]==22 && members[7]==88);
    queue_abort_pending=1;
    CHECK(!runtime_public_vote_members(members,&leader));
    queue_abort_pending=0;
    CHECK(runtime_public_vote_members(members,&leader)==8);
    puts("PASS retained Ranked seats use only the current backend roster and successor");
    CHECK(admit_race_rejoin(session,transport,&reason) && !reason && !guest[0x960]);
    promoted_room=0; /* the original listener lost a guest at ten seconds */
    CHECK(admit_race_rejoin(session,transport,&reason) && !reason && !guest[0x960]);
    queue_abort_pending=1;
    CHECK(!admit_race_rejoin(session,transport,&reason) && !guest[0x960]);
    queue_abort_pending=0;
    matchmaking_created=0;
    CHECK(!admit_race_rejoin(session,transport,&reason));
    matchmaking_created=1;
    promoted_room=74;
    CHECK(!admit_race_rejoin(session,transport,&reason));
    promoted_room=0;
    racing=1;
    CHECK(!admit_race_rejoin(session,transport,&reason) && !guest[0x960]);
    racing=0; role(2);
    CHECK(!admit_race_rejoin(session,transport,&reason));
    role(1);
    updated(guest,75,5,host,sizeof host-1,ranked,sizeof ranked-1);
    CHECK(!runtime_public_vote_members(members,&leader) && !leader);
    CHECK(!runtime_public_vote_recovering() && !admit_race_rejoin(session,transport,&reason));
    puts("PASS original and promoted hosts admit replacements only during confirmed Ranked recovery");
    /* Old guest callbacks can arrive on the promoted owner's UI too.
     * Keep the accepted room after the guest transport has gone. */
    setup(1);
    created(guest,99,75,3,host,sizeof host-1,refill,sizeof refill-1);
    CHECK(lobby_promotion.room==75 && runtime_public_vote_recovering());
    const char *paused="{\"alive\":true,\"vote_seed\":32,\"vote_elapsed_ms\":55000,\"ready_ms\":-1}";
    const uint64_t deadline=lobby_promotion.until;
    observe_paused_host_locked(75,vote_epoch,22,paused,deadline);
    manager[3]=transport;
    step_lobby_promotion(deadline);
    CHECK(lobby_promotion.until>deadline && !reports && !queue_abort_pending);
    manager[3]=NULL;
    ticket=guest;
    CHECK(leave_lobby(&ticket,guest,75)==&ticket && !ticket);
    CHECK(!reports && !matchmaking_search && matchmaking_created);
    CHECK(runtime_public_vote_guest_hold());
    vote_guard_until=promoted_guard_until=0;
    ranked_clock_room=75; ranked_clock_at=check_clock(); ranked_clock_players=3; ranked_clock_ready=-1;
    disbanded(guest,75);
    CHECK(!disbands && runtime_public_vote_keep_screen() && !matchmaking_search);
    ranked_guest_back_pressed();
    CHECK(!runtime_public_vote_guest_hold());
    leave_lobby(&ticket,guest,75);
    CHECK(reports==1 && !runtime_public_room());
    puts("PASS promoted host retains the public screen and ticket until deliberate Back");
    setup(1);
    lobby_join_search=99;native_join=unused_join;
    runtime_ranked_vote_accept(75,held,1);
    /* No leave or disband arrives before native retires the owner. */
    destroyed(guest);
    CHECK(!matchmaking_owner && lobby_guest.awaiting_election);
    created(guest,99,75,3,host,sizeof host-1,held,sizeof held-1);
    CHECK(!matchmaking_owner && !lobby_guest.room && lobby_promotion.detached && !creates);
    CHECK(runtime_ranked_active() && runtime_public_match_active() && runtime_public_vote_keep_screen());
    manager[2]=replacement;role(1);
    step_lobby_promotion(check_clock());
    CHECK(!creates && !matchmaking_owner);
    register_client(&ticket,replacement,"{}",3);
    step_lobby_promotion(check_clock());
    CHECK(creates==1 && matchmaking_owner==replacement && runtime_public_locked_pick(32,0)==2);
    CHECK(!reports && !matchmaking_search && runtime_public_vote_keep_screen());
    puts("PASS elected after owner retirement, only a registered new owner can host");
    ranked_preflight_after_search();
    explicit_retry();
    return 0;
}

/* Inert services for the isolated, offline fixture. */
int runtime_party_server_enabled(void) { return 0; }
