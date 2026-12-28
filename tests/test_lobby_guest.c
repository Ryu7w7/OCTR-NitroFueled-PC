/* Real lobby callbacks, mocked native session and no network. */
#include "../src/runtime_public_itemless.c"
int runtime_crossworld_mode_enabled(void) { return 0; }
int runtime_online_mode_private_newer_track(void) { return 0; }
int runtime_grid_late(char *out,size_t size) { if (size) out[0]=0; return 0; }
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); exit(1); } } while (0)

static unsigned char fixture[0x980], retired[0x980], old[0x120], fresh[0x120];
static void *manager[6], *session[3], *root;
static int joins, updates, exits, racing, frozen, reenter;
static int open_calls, manual_leaves, prepared;
static char last_via[40];
static void *ABI leave_mock(void **result,void *self,uint64_t id) {
    CHECK(self==fixture && id==75);
    *result=self; ++manual_leaves;
    return result;
}
static uint64_t expected;
static const char host_b[]="{\"listen_server\":{\"host_player_id\":22}}";
static const char host_c[]="{\"listen_server\":{\"host_player_id\":33}}";
static const char pending[]="{\"octr_listener_pending\":22}";
static const char ready[]="{\"octr_listener_ready\":22}";
static const char next_ready[]="{\"octr_listener_ready\":33}";
static const char ranked[]="{\"octr_listener_ready\":22,\"octr_ranked_v1\":\"2/75/0/0000000000000007\"}";

static int following;
static const char *poll_body;
int runtime_ryunet_request(const char *method,const char *target,char *body,size_t size) {
    if (!strcmp(method,"GET") && !strcmp(target,"/ryunet/matchmaking-status?name=Fixture")) {
        CHECK(poll_body && strlen(poll_body)<size);
        strcpy(body,poll_body);
        return 200;
    }
    CHECK(!strcmp(method,"POST") && strstr(target,"/ryunet/room-left?"));
    const char *via=strstr(target,"&via=");
    snprintf(last_via,sizeof last_via,"%s",via ? via+5 : "");
    ++exits;
    return 200;
}
const char *runtime_np_get_online_name(void) { return "Fixture"; }
int runtime_ranked_result_copy(struct runtime_ranked_result *out) { (void)out;return 0; }
const char *runtime_text(const char *text) { return text; }
int runtime_online_mode_in_private(void) { return 0; }
int runtime_party_server_enabled(void) { return 0; }
int runtime_online_mode_race_running(void) { return racing; }
int runtime_replay_race_active(void) { return 0; }
int runtime_room_mode_following(void) { return following; }
int runtime_party_server_promote(const char *who) { (void)who;return 0; }
void runtime_party_server_defer_promote(const char *who) { (void)who; }
int runtime_room_mode_race_frozen(void) { return frozen; }
static int visible_players=3;
int runtime_online_mode_room_players(void) { return visible_players; }
int runtime_online_mode_matchmaking_screen(void) { return 0; }
static int exit_locked;
int runtime_online_mode_ranked_exit_locked(void) { return exit_locked; }
int runtime_online_mode_public_input(const void *project) { return project==fixture; }
int runtime_online_mode_open_matchmaking_room(void) { ++open_calls;return 1; }
int runtime_online_mode_matchmaking_cancel(int route) { (void)route;return 0; }
void runtime_online_mode_set_return_mode(int index) { (void)index; }
void runtime_party_server_matchmaking_leave(int keep) { (void)keep; }

static void ABI join_mock(void *owner,uint64_t room,const char *host,const char *doc) {
    CHECK(owner==fixture && room==75 && manager[2]==owner && !manager[3] && !manager[4]);
    CHECK(!pthread_mutex_trylock(&mode_lock));
    pthread_mutex_unlock(&mode_lock);
    ++joins;
    if (reenter) runtime_public_itemless_reset();
    CHECK(lobby_host_pid(host)==expected && listener_pid(runtime_json_field(doc,"octr_listener_ready"))==expected);
}
static void ABI prepare_mock(void *m) {
    CHECK(m==manager && !manager[3] && !manager[4]);
    CHECK(!pthread_mutex_trylock(&mode_lock));
    pthread_mutex_unlock(&mode_lock);
    CHECK(matchmaking_owner==fixture && !matchmaking_created && !matchmaking_search);
    CHECK(lobby_guest.recovering && lobby_guest.host==expected && lobby_guest.ready);
    ++prepared;
    if (reenter) runtime_public_itemless_reset();
}
static void ABI update_mock(void *owner,uint64_t room,uint64_t v,const char *h,
                            unsigned hn,const char *d,unsigned bn) {
    (void)owner;(void)room;(void)v;(void)h;(void)hn;(void)d;(void)bn;
    ++updates;
}
static int full_joins, destroyed_calls, kicked_calls, disbands;
static void ABI full_join_mock(void *owner,uint64_t search,uint64_t room,const char *host,
                               unsigned hn,const char *doc,unsigned bn) {
    CHECK(search==318 && owner==manager[2] && room==75 && !manager[3] && !manager[4]);
    CHECK(!pthread_mutex_trylock(&mode_lock));
    pthread_mutex_unlock(&mode_lock);
    CHECK(hn==strlen(host) && bn==strlen(doc) && lobby_host_pid(host)==expected);
    if (full_joins) CHECK(listener_pid(runtime_json_field(doc,"octr_listener_ready"))==expected);
    ++full_joins;
    if (reenter) runtime_public_itemless_reset();
}
static void ABI destroy_mock(void *o) { CHECK(o==fixture); ++destroyed_calls; }
static void ABI kick_mock(void *o,uint64_t id) { CHECK(o && id==75); ++kicked_calls; }
static void ABI disband_mock(void *o,uint64_t id) { CHECK(o && id==75); ++disbands; }
static void setup(void) {
    runtime_public_itemless_reset();
    joins=updates=exits=racing=frozen=reenter=0;
    expected=22;
    last_departure_version=last_departure_room=last_departure_pid=0;
    party_exit_sent=party_return_received=queue_abort_pending=local_race_quitting=room_left_reported=0;
    memset(manager,0,sizeof manager);
    root=manager;
    manager[2]=fixture;
    manager[5]=session;
    session[2]=old;
    memcpy(old+0x118,&(int){2},4);
    memcpy(fresh+0x118,&(int){2},4);
    old[0x110]=fresh[0x110]=1;
    memcpy(fixture+0x958,&(uint64_t){75},8);
    memcpy(retired+0x958,&(uint64_t){75},8);
    match_session_manager=&root;
    native_join_match_host=join_mock;
    native_start_match_host=NULL;
    prepared=0;
    participants=NULL;
    native_leave=leave_mock;
    open_calls=manual_leaves=0;
    native_join=NULL;
    native_destroy=destroy_mock;
    native_kicked=kick_mock;
    native_disbanded=disband_mock;
    full_joins=destroyed_calls=kicked_calls=disbands=0;
    room_alive_gone=0;
    native_update=update_mock;
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=0;
    capability_supported=1;
    matchmaking_room=left_room_pending=75;
    matchmaking_owner=fixture;
    race_lobby_host_pid=11;
}
static void push(uint64_t version,const char *host,const char *doc) {
    updated(fixture,75,version,host,(unsigned)strlen(host),doc,(unsigned)strlen(doc));
}
static void tick(void) { step_lobby_guest(check_clock()); }

static void admitted(void) {
    setup();
    native_join=full_join_mock;
    const char host_a[]="{\"listen_server\":{\"host_player_id\":11}}";
    expected=11;
    matchmaking_room=0;
    matchmaking_owner=NULL;
    matchmaking_search=1;
    searching=1;
    joined(fixture,318,75,host_a,(unsigned)strlen(host_a),"{}",2);
    CHECK(full_joins==1 && lobby_join_search==318 && !matchmaking_created);
    expected=22;
}
static void reply_to_search(const char *body) {
    struct SearchPoll *job=calloc(1,sizeof *job);
    CHECK(job);
    job->generation=session_generation;
    job->serial=search_poll_serial;
    strcpy(job->target,"/ryunet/matchmaking-status?name=Fixture");
    poll_body=body;
    search_poll(job);
    poll_body=NULL;
}
static void test_guest_to_ranked(void) {
    unsigned char party[0x80]={0}, roster[0x28]={0}, peer[0x30]={0};
    void *party_ptr=party,*rows[]={peer};
    party_manager=&party_ptr;
    *(void **)(party+0x18)=session;
    *(void **)(party+0x30)=roster;
    *(void ***)(roster+0x20)=rows;
    *(int *)(roster+12)=1;
    session[2]=old;
    memcpy(old+0x118,&(int){2},4);
    installed=following=menu_party_returned=party[0x6c]=1;
    arm_private_room();
    CHECK(entry_private && party_guest());
    runtime_public_itemless_menu_return();
    CHECK(menu_party_returned && !party[0x6c]);
    *(int *)(roster+12)=0;
    following=0;
    const char *idle="{\"state\":\"idle\",\"elapsed\":0,\"timeout\":180,\"range\":0}";
    for (int role=0;role<=2;++role) {
        /* The native party can still be tearing down when the solo search
         * starts. An idle sample may precede processing of startSearch. */
        memcpy(old+0x118,&role,4);
        runtime_public_itemless_reset();
        arm_party_return();
        searching=matchmaking_search=search_is_ranked=ranked_selected=1;
        CHECK(party_at_entry==1 && !entry_private);
        CHECK(received_party_return(NULL,NULL,NULL)==1);
        reply_to_search(idle);
        CHECK(matchmaking_search && !party_return_check && !party_return_received);
    }
    /* A current party leader still cancels a follower's queue after
     * confirmation, but never on a still-searching status. */
    runtime_public_itemless_reset();
    *(int *)(roster+12)=1;
    *(int *)(party+0x54)=7;
    following=menu_party_returned=1;
    arm_party_return();
    CHECK(party_at_entry==2 && party_guest());
    CHECK(received_party_return(NULL,NULL,NULL)==1 && party_return_check==1);
    reply_to_search("{\"state\":\"searching\",\"elapsed\":1,\"timeout\":180,\"range\":0,\"ranked\":true}");
    CHECK(!party_return_check && search_server_active);
    CHECK(received_party_return(NULL,NULL,NULL)==1 && party_return_check==1);
    reply_to_search(idle);
    CHECK(party_return_check==2);
    /* The premade search owner still observes a cancellation while
     * a departure briefly reduces the visible roster to one. */
    runtime_public_itemless_reset();
    following=0;
    *(int *)(roster+12)=0;
    memcpy(old+0x118,&(int){1},4);
    matchmaking_search=1;
    CHECK(party_at_entry==2 && ranked_party_size()==1);
    CHECK(received_party_return(NULL,NULL,NULL)==1 && party_return_check==1);
    reply_to_search(idle);
    CHECK(party_return_check==2);
    party_manager=NULL;
    menu_party_returned=party_at_entry=1;
    guest_quit_at=0;
    runtime_public_itemless_reset();
    puts("PASS private guest to solo Ranked, stale party return, real leader cancellation");
}
int main(void) {
    test_guest_to_ranked();
    CHECK(listener_pid("18446744073709551615}")==UINT64_MAX);
    CHECK(!listener_pid("18446744073709551616}") && !listener_pid("0}") && !listener_pid("-1}"));
    setup();
    push(2,host_b,pending);
    tick();
    CHECK(!joins && lobby_guest.room==75 && !lobby_guest.ready);
    manager[3]=old;
    char temporary[256];
    strcpy(temporary,ready);
    push(2,host_b,temporary);
    memset(temporary,'?',sizeof temporary);
    tick();
    CHECK(!joins);
    manager[3]=NULL;
    manager[4]=old;
    tick();
    CHECK(!joins);
    manager[4]=NULL;
    tick();
    tick();
    CHECK(joins==1 && lobby_guest.room==75 && !race_join_room && !pending_host_room);
    session[2]=fresh;
    fresh[0x110]=0;
    tick();
    CHECK(lobby_guest.room);
    fresh[0x110]=1;
    tick();
    CHECK(!lobby_guest.room && !exits && matchmaking_room==75);
    push(2,host_b,ready);
    tick();
    CHECK(joins==1 && !lobby_guest.room);
    puts("PASS admitted same-room guest, busy slots, owned docs, fresh peer, single join");

    setup();
    push(2,host_b,ready);
    uint64_t deadline=lobby_guest.until;
    push(2,host_b,pending);
    CHECK(lobby_guest.until==deadline && lobby_guest.ready && updates==1);
    push(3,host_c,next_ready);
    push(2,host_b,ready);
    expected=33;
    tick();
    CHECK(joins==1 && lobby_guest.host==33 && race_lobby_host_pid==33);
    start_match_host_guarded(manager);
    step_lobby_guest(lobby_guest.retry_at-1);
    CHECK(joins==1);
    step_lobby_guest(lobby_guest.retry_at);
    CHECK(joins==2);
    start_match_host_guarded(manager);
    step_lobby_guest(lobby_guest.retry_at);
    CHECK(joins==3);
    start_match_host_guarded(manager);
    step_lobby_guest(lobby_guest.retry_at);
    CHECK(joins==3);
    root=NULL;
    step_lobby_guest(lobby_guest.until);
    CHECK(!lobby_guest.room && !lobby_guest.ready && !exits);
    puts("PASS reversed delivery, supersession, stale update, paced retries, bounded timeout");

    setup();
    push(2,host_b,ready);
    notify_room_left();
    push(2,host_b,ready);
    tick();
    CHECK(!joins && exits==1 && !lobby_guest.room && !left_room_pending);
    setup();
    push(2,host_b,ready);
    push(3,host_b,"{\"octr_requeue\":true}");
    tick();
    CHECK(!joins && !lobby_guest.room && requeued_room==75);
    setup();
    push(2,host_b,ready);
    retire(fixture,75);
    tick();
    CHECK(!lobby_guest.room && !joins);
    setup();
    push(2,host_b,ready);
    manager[2]=retired;
    tick();
    CHECK(!joins);
    matchmaking_owner=retired;
    tick();
    CHECK(!lobby_guest.room && !joins);
    setup();
    push(2,host_b,ready);
    reenter=1;
    tick();
    CHECK(joins==1 && !lobby_guest.room && !matchmaking_room);
    puts("PASS Back, requeue, owner retirement, manager mismatch, reentrant reset");

    setup();
    push(2,host_b,ready);
    racing=1;
    tick();
    CHECK(!lobby_guest.room && !joins && !race_join_room);
    setup();
    frozen=1;
    push(2,host_b,ready);
    tick();
    CHECK(!lobby_guest.room && !joins);
    setup();
    push(2,host_b,"{}");
    tick();
    CHECK(!lobby_guest.room && !joins && updates==1);
    setup();
    push(2,host_b,next_ready);
    tick();
    CHECK(!lobby_guest.room && !joins && race_lobby_host_pid==11 && !updates);
    push(2,host_b,ready);
    tick();
    CHECK(joins==1 && lobby_guest.host==22);
    setup();
    push(2,host_b,"{\"octr_listener_ready\":\"22\"}");
    tick();
    CHECK(!lobby_guest.room && !joins);
    setup();
    push(2,host_b,ready);
    matchmaking_created=1;
    tick();
    CHECK(!lobby_guest.room && !joins);
    puts("PASS no lobby job in race, frozen, legacy, PID mismatch, malformed and host cases");

    admitted();
    push(2,host_b,pending);
    CHECK(!updates && lobby_guest.room && !lobby_guest.ready);
    lobby_guest.until=check_clock()+6000;
    uint64_t short_until=lobby_guest.until;
    disbanded(fixture,75);
    CHECK(!disbands && matchmaking_room==75);
    push(2,host_b,ready);
    CHECK(!updates && lobby_guest.until>=short_until+13900);
    uint64_t ready_until=lobby_guest.until;
    push(2,host_b,ready);
    push(2,host_b,pending);
    CHECK(lobby_guest.until==ready_until);
    tick();
    CHECK(full_joins==2 && !joins);
    uint64_t retry=lobby_guest.idle_retry_at;
    step_lobby_guest(retry-1);
    CHECK(full_joins==2 && retry>short_until);
    manager[4]=old;
    step_lobby_guest(retry);
    CHECK(full_joins==2 && !exits);
    manager[4]=NULL;
    memcpy(old+0x118,&(int){1},4);
    step_lobby_guest(retry+1);
    CHECK(full_joins==3 && !joins && !exits);
    memcpy(old+0x118,&(int){2},4);
    step_lobby_guest(ready_until);
    CHECK(!lobby_guest.room && matchmaking_room==75 && !exits && !queue_abort_pending);
    puts("PASS late relay, unready listener hidden, full guest retry, same-address peer, final-frame success");

    admitted();
    push(2,host_b,ready);
    tick();
    destroyed(fixture);
    CHECK(destroyed_calls==1 && !matchmaking_owner && !lobby_guest.owner);
    manager[2]=retired;
    step_lobby_guest(lobby_guest.retry_at);
    CHECK(full_joins==2 && !matchmaking_owner);
    lobby_guest.registered=1;
    step_lobby_guest(lobby_guest.retry_at+1);
    CHECK(full_joins==3 && matchmaking_owner==retired && lobby_guest.owner==retired);
    kicked(retired,75);
    CHECK(kicked_calls==1 && !matchmaking_room && !lobby_guest.room);
    admitted();
    push(2,host_b,ready);
    room_alive_gone=75;
    disbanded(fixture,75);
    CHECK(disbands==1 && !matchmaking_room && !lobby_guest.room);
    admitted();
    push(2,host_b,ready);
    reenter=1;
    tick();
    CHECK(!lobby_guest.room && !matchmaking_room && !lobby_join_search);
    admitted();
    push(2,host_b,ready);
    tick();
    step_lobby_guest(lobby_guest.until);
    CHECK(exits==1 && !lobby_guest.room && queue_abort_pending && !left_room_pending);
    puts("PASS registration before owner reuse, kick, server dissolution, synchronous reset, clean timeout");

    setup();
#ifdef _WIN32
    CHECK(!_putenv_s("BB_PRIVATE_ARCHIVE_PATCHES","fixture"));
#else
    CHECK(!setenv("BB_PRIVATE_ARCHIVE_PATCHES","fixture",1));
#endif
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7;
    confirmed_room=75;
    room_owner=fixture;
    push(2,host_b,ranked);
    tick();
    CHECK(joins==1 && confirmed_ranked && confirmed_room==75 && !exits);
    setup();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=8;
    confirmed_room=75;
    room_owner=fixture;
    push(2,host_b,ranked);
    tick();
    CHECK(!joins && !updates && !lobby_guest.room);
    puts("PASS Ranked admission retained, invalid token rejected");
    /* Server sends pending, native destroys its old guest, then ready
     * arrives before replacement registration. No auto-search or stale owner. */
    admitted();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7; confirmed_room=75; room_owner=fixture;
    const char held[]="{\"octr_listener_pending\":22,\"octr_waiting_players\":3,\"octr_ranked_v1\":\"2/75/0/0000000000000007\","
                      "\"octr_vote_choices\":\"102=1;103=3;104=0\",\"octr_vote_elapsed_ms\":38250,"
                      "\"octr_vote_seed\":77,\"octr_waiting_for_opponent\":true,\"octr_vote_recover\":true}";
    const char locked[]="{\"octr_listener_ready\":22,\"octr_ranked_v1\":\"2/75/0/0000000000000007\","
                        "\"octr_vote_seed\":77,\"octr_waiting_for_opponent\":true,\"octr_vote_recover\":true,\"octr_locked_pick\":2}";
    ranked_clock_at=check_clock();
    push(3,host_b,held);
    CHECK(!ranked_clock_at && runtime_public_vote_elapsed(77)==38250 && runtime_public_vote_elapsed(78)==-1);
    CHECK(runtime_public_vote_players()==3);
    ranked_clock_room=74;ranked_clock_players=4;ranked_clock_at=check_clock();
    CHECK(runtime_public_vote_players()==3);
    ranked_clock_room=75;
    CHECK(runtime_public_vote_players()==4);
    ranked_clock_at=0;
    receive_ballot_locked(NULL,"58234}");
    CHECK(runtime_public_vote_elapsed(77)==55000);
    receive_ballot_locked(NULL,"59700}");
    CHECK(runtime_public_vote_elapsed(77)==55000);
    receive_ballot_locked(NULL,"60000}");
    CHECK(runtime_public_vote_elapsed(77)==55000);
    CHECK(runtime_public_ranked_vote(77,103,-1)==3 && runtime_public_ranked_vote(77,104,-1)==0);
    CHECK(runtime_public_ranked_vote(77,102,2)==2 && runtime_public_ranked_vote(78,102,0)==-1);
    receive_ballot_locked("\"102=0;103=0;103=2\"",NULL);
    CHECK(runtime_public_ranked_vote(77,102,-1)==2 && runtime_public_ranked_vote(77,103,-1)==3);
    CHECK(runtime_public_vote_recovering());
    CHECK(runtime_public_vote_guest_holding() && !lobby_guest.menu_returned);
    void *task=fixture;
    CHECK(leave_lobby(&task,fixture,75)==&task && !task && !manual_leaves && !exits);
    CHECK(runtime_public_vote_guest_hold() && lobby_guest.menu_returned);
    step_lobby_guest(check_clock()+13000);
    char request[256]="?race=0";
    append_ballot_locked(75,request,sizeof request);
    CHECK(strstr(request,"&need_listener=22") && !exits && !queue_abort_pending);
    destroyed(fixture);
    CHECK(matchmaking_room==75 && !matchmaking_owner && !lobby_guest.ready && lobby_guest.detached);
    CHECK(runtime_ranked_active() && runtime_public_match_active() && runtime_public_vote_guest_holding());
    push(2,host_b,locked);
    push(3,host_c,next_ready);
    CHECK(!lobby_guest.ready && !queue_abort_pending);
    push(3,host_b,locked);
    CHECK(lobby_guest.ready && !lobby_guest.owner && runtime_public_locked_pick(77,1)==2);
    CHECK(!runtime_public_locked_pick(78,1));
    manager[2]=retired;
    tick();
    CHECK(full_joins==1 && !matchmaking_owner);
    lobby_guest.registered=1;
    tick();
    CHECK(full_joins==2 && matchmaking_owner==retired && room_owner==retired);
    session[2]=fresh;
    tick();
    CHECK(lobby_guest.bound && runtime_public_vote_recovering() && !exits);
    task=fixture;
    CHECK(leave_lobby(&task,fixture,75)==&task && !task && !manual_leaves && !exits);
    tick();tick();
    CHECK(open_calls==1 && !runtime_public_vote_guest_holding());
    char target[160]="?race=0";
    append_ballot_locked(75,target,sizeof target);
    CHECK(!strcmp(target,"?race=0&vote_seed=77&vote_choice=2&bound_host=22"));
    const char release[]="{\"octr_ranked_v1\":\"2/75/0/0000000000000007\",\"octr_vote_seed\":77}";
    updated(retired,75,3,host_b,sizeof host_b-1,release,sizeof release-1);
    CHECK(!runtime_public_vote_recovering() && runtime_public_locked_pick(77,0)==2);
    task=fixture;
    CHECK(leave_lobby(&task,fixture,75)==&task && !task && !manual_leaves && !exits);
    CHECK(runtime_public_vote_keep_screen());
    fresh[0x110]=0;
    start_match_host_guarded(manager);
    disbanded(retired,75);
    tick();
    CHECK(!disbands && !exits && lobby_guest.ready && !lobby_guest.bound && runtime_public_vote_recovering());
    step_lobby_guest(lobby_guest.retry_at-1);
    CHECK(full_joins==2);
    step_lobby_guest(lobby_guest.retry_at);
    CHECK(full_joins==3);
    fresh[0x110]=1;
    tick();
    CHECK(lobby_guest.bound && !runtime_public_vote_recovering());
    step_lobby_guest(lobby_guest.stable_until);
    CHECK(!lobby_guest.room && matchmaking_room==75 && runtime_public_locked_pick(77,0)==2);
    CHECK(!runtime_public_vote_players());
    matchmaking_created=1;
    strcpy(target,"?race=0");
    append_ballot_locked(75,target,sizeof target);
    CHECK(!strcmp(target,"?race=0&vote_seed=77&vote_choice=2&vote_locked=1"));
    const char *track="octane/t151_ngin_labs/t151_ngin_labs";
    char actual[256];int mode=0;
    CHECK(!runtime_public_vote_result(78,track,1,actual,&mode));
    CHECK(!runtime_public_vote_result(77,track,2,actual,&mode));
    CHECK(!runtime_public_vote_result(77,"a&vote_choice=0",1,actual,&mode));
    CHECK(!vote_observed.name[0]);
    CHECK(!runtime_public_vote_result(77,track,1,actual,&mode));
    strcpy(target,"?race=0");
    append_ballot_locked(75,target,sizeof target);
    CHECK(strstr(target,"&vote_locked=1&vote_map=octane/t151_ngin_labs/t151_ngin_labs&vote_mode=1"));
    runtime_ranked_vote_accept(75,"{\"octr_vote_seed\":77,\"octr_locked_pick\":2,"
        "\"octr_vote_map\":\"octane/t151_ngin_labs/t151_ngin_labs\",\"octr_vote_mode\":1}",1);
    CHECK(runtime_public_vote_result(77,NULL,0,actual,&mode) && mode==1 && !strcmp(track,actual));
    runtime_ranked_vote_accept(75,"{\"octr_vote_seed\":78}",1);
    CHECK(!runtime_public_vote_result(78,NULL,0,actual,&mode));
    CHECK(!runtime_public_locked_pick(78,0));
    CHECK(runtime_public_ranked_vote(78,103,-1)==-1 && runtime_public_vote_elapsed(78)==-1);
    puts("PASS pending retirement, late signed ready, roster release, locked slot and next ballot");
    admitted();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7; confirmed_room=75; room_owner=fixture;
    push(3,host_b,held);
    CHECK(runtime_public_vote_guest_holding());
    ranked_guest_back_pressed();
    CHECK(!runtime_public_vote_guest_hold());
    CHECK(leave_lobby(&task,fixture,75)==&task && task==fixture && manual_leaves==1);
    CHECK(!lobby_guest.room && !left_room_pending && exits==1);
    CHECK(!strcmp(last_via,"back") && !runtime_public_vote_keep_screen());
    puts("PASS native leave suppressed only for guest recovery, deliberate Back wins");
    admitted();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7; confirmed_room=75; room_owner=fixture;
    push(3,host_b,held);
    push(3,host_b,locked); tick();
    CHECK(joins==1 && full_joins==1 && runtime_public_vote_keep_screen());
    session[2]=fresh;
    visible_players=1;
    /* Room 6: the live socket still had no remote CPlayer at 6.5s.
     * The old retry tore down the owner's lobby and landed in ModeSelect. */
    for (int delay=0; delay<=24000;delay+=100) {
        step_lobby_guest(lobby_guest.retry_at+delay);
        CHECK(full_joins==1 && joins==1 && !lobby_guest.bound && !exits);
    }
    CHECK(lobby_guest.awaiting_roster && runtime_public_vote_guest_hold());
    visible_players=3;
    tick();
    CHECK(lobby_guest.bound && full_joins==1 && !exits);
    room_alive_gone=75;
    CHECK(!runtime_public_vote_keep_screen());
    puts("PASS attached guest reconnects without replaying JoinLobby or starting Search");

    /* Deep Sea Driving: manager still has the old role-2 guest. Neither
     * spelling of JoinLobby may reuse that transport for the initial join.
     * Keep the public ticket and screen while the local session is rebuilt. */
    admitted();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7; confirmed_room=75; room_owner=fixture;
    native_start_match_host=prepare_mock;
    push(3,host_b,held);tick();
    CHECK(!prepared && !joins && full_joins==1);
    manager[3]=old;
    push(3,host_b,locked);tick();
    CHECK(!prepared && !joins && full_joins==1);
    manager[3]=NULL;
    tick();tick();
    CHECK(prepared==1 && !joins && full_joins==1 && runtime_public_vote_keep_screen());
    manager[4]=fresh;
    session[2]=fresh;
    memcpy(fresh+0x118,&(int){1},4);
    step_lobby_guest(lobby_guest.prepare_retry_at);
    CHECK(prepared==1 && !joins && full_joins==1 && !exits);
    manager[4]=NULL;
    tick();
    CHECK(prepared==1 && !joins && full_joins==2 && !matchmaking_search && !matchmaking_created);
    step_lobby_guest(lobby_guest.retry_at-1);
    CHECK(full_joins==2 && !lobby_guest.drained);
    /* New peer may reuse either address. Do not count the sole remaining
     * old remote player as the promoted host. */
    unsigned char other[0xb0]={0}, list[0x28]={0};
    void *rows[]={other}, *participant_manager[]={NULL,NULL,list};
    void *list_ptr=rows, *player_root=participant_manager;
    participants=&player_root;
    memcpy(list+0x20,&list_ptr,sizeof list_ptr);
    memcpy(list+0xc,&(int){1},4);
    memcpy(other+0xa8,&(uint64_t){11},8);
    memcpy(fresh+0x118,&(int){2},4);
    start_match_host_guarded(manager);
    tick();
    CHECK(lobby_guest.awaiting_roster && !lobby_guest.bound);
    step_lobby_guest(lobby_guest.idle_retry_at+1);
    CHECK(prepared==1 && !joins && full_joins==2 && !exits);
    memcpy(other+0xa8,&(uint64_t){22},8);
    tick();
    CHECK(lobby_guest.bound && runtime_public_vote_keep_screen());
    step_lobby_guest(lobby_guest.idle_retry_at+25000);
    CHECK(prepared==1 && !joins && full_joins==2 && !exits && lobby_guest.bound);
    CHECK(matchmaking_room==75 && !matchmaking_created && !matchmaking_search);
    puts("PASS ranked stale guest rebuilt once before join, fresh roster and original ticket retained");

    /* Guest 010036 briefly spawned the successor twice. The old manager
     * then reported role zero between retries 4 and 5. Nothing may join
     * an inactive session, even after a previous live peer disappeared. */
    admitted();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7; confirmed_room=75; room_owner=fixture;
    native_start_match_host=prepare_mock;
    push(3,host_b,held);push(3,host_b,locked);tick();
    CHECK(prepared==1 && !joins && full_joins==1);
    session[2]=fresh;
    memcpy(fresh+0x118,&(int){1},4);
    tick();
    retry=lobby_guest.retry_at;
    CHECK(retry>=check_clock()+8000 && full_joins==2 && !joins);
    memcpy(fresh+0x118,&(int){2},4);
    tick();
    CHECK(lobby_guest.bound);
    visible_players=1;
    tick();
    CHECK(!lobby_guest.bound && lobby_guest.awaiting_roster);
    visible_players=2;
    tick();
    CHECK(lobby_guest.bound && full_joins==2);
    memcpy(fresh+0x118,&(int){0},4);
    start_match_host_guarded(manager);
    tick();step_lobby_guest(retry-1);
    CHECK(!lobby_guest.bound && prepared==1 && !joins && full_joins==2);
    step_lobby_guest(retry);step_lobby_guest(retry+3000);
    CHECK(prepared==2 && !joins && full_joins==2 && !exits);
    memcpy(fresh+0x118,&(int){1},4);
    step_lobby_guest(retry+3100);step_lobby_guest(retry+5500);
    CHECK(prepared==2 && !joins && full_joins==3 && !exits);
    memcpy(fresh+0x118,&(int){2},4);
    step_lobby_guest(retry+6500);
    CHECK(lobby_guest.bound && matchmaking_room==75 && !matchmaking_search);
    puts("PASS no overlapping ranked joins, no inactive-session join or replay on brief roster loss");

    admitted();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7; confirmed_room=75; room_owner=fixture;
    native_start_match_host=prepare_mock;
    push(3,host_b,held);push(3,host_b,locked);
    tick();step_lobby_guest(lobby_guest.prepare_retry_at);
    CHECK(prepared==2 && !joins && full_joins==1);
    step_lobby_guest(lobby_guest.prepare_retry_at);
    CHECK(prepared==2 && joins==1 && full_joins==1 && !exits);
    admitted();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7; confirmed_room=75; room_owner=fixture;
    native_start_match_host=prepare_mock;
    push(3,host_b,held);push(3,host_b,locked);
    reenter=1;
    tick();tick();
    CHECK(prepared==1 && !joins && full_joins==1 && !lobby_guest.room && !matchmaking_room);
    puts("PASS refused local preparation is bounded, callbacks can retire the ticket safely");

    admitted();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7; confirmed_room=75; room_owner=fixture;
    push(3,host_b,held);push(3,host_b,locked);tick();
    old[0x110]=0;
    step_lobby_guest(lobby_guest.retry_at-1);
    CHECK(joins==1 && full_joins==1);
    manager[3]=fixture;
    step_lobby_guest(lobby_guest.retry_at);
    CHECK(full_joins==1);
    manager[3]=NULL;
    step_lobby_guest(lobby_guest.retry_at);
    CHECK(joins==1 && full_joins==2 && !exits && !matchmaking_search);
    puts("PASS drained socket falls back to the same room only once the manager is idle");

    for(int pending_first=0;pending_first<=1;++pending_first) {
        admitted();
        installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
        request_nonce=7; confirmed_room=75; room_owner=fixture;
        runtime_ranked_vote_accept(75,"{\"octr_vote_seed\":77}",1);
        const char *paused="{\"alive\":true,\"vote_seed\":77,\"vote_elapsed_ms\":38400,\"ready_ms\":-1}";
        observe_paused_host_locked(75,vote_epoch-1,22,paused,check_clock());
        observe_paused_host_locked(74,vote_epoch,22,paused,check_clock());
        observe_paused_host_locked(75,vote_epoch,11,paused,check_clock());
        CHECK(!vote_listener_hint);
        memset(fixture+0x958,0,8);
        push(3,host_b,ready);
        CHECK(!lobby_guest.room);
        observe_paused_host_locked(75,vote_epoch,22,paused,check_clock());
        CHECK(vote_listener_hint==22 && runtime_public_vote_keep_screen());
        char ask[160]="?race=0";
        append_ballot_locked(75,ask,sizeof ask);
        CHECK(strstr(ask,"&need_listener=22") && !lobby_guest.room && race_lobby_host_pid==11);
        if (pending_first) push(3,host_b,held);
        push(3,host_b,locked);tick();
        CHECK(lobby_guest.ready && !vote_listener_hint && !joins && full_joins==2 && !exits);
        CHECK(runtime_public_vote_keep_screen());
        ranked_guest_back_pressed();
        CHECK(!runtime_public_vote_keep_screen());
    }
    puts("PASS missed notice recovered after native room id clears, pending-first or ready-first");

    admitted();
    push(2,host_b,pending);
    memset(fixture+0x958,0,8);
    push(2,host_b,ready);tick();
    CHECK(full_joins==2 && !exits);
    admitted();
    push(2,host_b,pending);destroyed(fixture);
    notify_room_left();
    push(2,host_b,ready);tick();
    CHECK(full_joins==1 && !lobby_guest.room && exits==1);
    puts("PASS native number cleared in place, explicit leave during pending wins");

    /* Socket first, election second. No replacement room or Search, even
     * if the GUI requests a close before the listener notice arrives. */
    admitted();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7; confirmed_room=75; room_owner=fixture;
    runtime_ranked_vote_accept(75,"{\"octr_vote_seed\":77}",1);
    CHECK(!runtime_public_vote_transport_close());
    CHECK(!runtime_public_locked_pick(77,2));
    CHECK(!runtime_public_vote_result(77,track,1,NULL,NULL));
    CHECK(vote_observed_pick==2 && !strcmp(vote_observed.name,track));
    strcpy(target,"?race=0");
    append_ballot_locked(75,target,sizeof target);
    CHECK(!strstr(target,"vote_map=")); /* no guest may elect a track */
    CHECK(runtime_public_vote_transport_close() && runtime_public_vote_recovering());
    disbanded(fixture,75);
    task=fixture;
    CHECK(leave_lobby(&task,fixture,75)==&task && !task && !manual_leaves);
    CHECK(!disbands && runtime_public_vote_keep_screen() && !exits && !matchmaking_search);
    push(3,host_b,held);
    CHECK(!vote_transport_until && vote_recovery_room==75);
    push(3,host_b,locked);
    tick();
    const uint64_t before=lobby_guest.until;
    const char *status="{\"alive\":true,\"vote_seed\":77,\"vote_elapsed_ms\":51000,\"ready_ms\":-1}";
    observe_paused_host_locked(75,vote_epoch-1,22,status,before);
    observe_paused_host_locked(75,vote_epoch,11,status,before);
    CHECK(!vote_paused_at);
    /* Five old attempts, then a delayed host on an otherwise healthy
     * same-room heartbeat. The original join ticket must still work. */
    lobby_guest.attempts=5;
    memcpy(old+0x118,&(int){1},4);
    lobby_guest.drained=1;
    strcpy(target,"?race=0");
    append_ballot_locked(75,target,sizeof target);
    CHECK(strstr(target,"&need_listener=22"));
    observe_paused_host_locked(75,vote_epoch,22,status,before);
    step_lobby_guest(before);
    CHECK(lobby_guest.until>before && lobby_guest.attempts==6 && full_joins==2);
    CHECK(!exits && !queue_abort_pending && !matchmaking_search && matchmaking_room==75);
    session[2]=fresh;
    step_lobby_guest(before+500);
    CHECK(lobby_guest.bound && runtime_public_vote_keep_screen());
    strcpy(target,"?race=0");
    append_ballot_locked(75,target,sizeof target);
    CHECK(strstr(target,"&bound_host=22") && !strstr(target,"need_listener"));
    push(4,host_b,release);
    CHECK(!runtime_public_vote_recovering() && !vote_paused_at && !ranked_clock_at);
    CHECK(runtime_public_locked_pick(77,0)==2);
    CHECK(!disbands && !exits && !manual_leaves && !matchmaking_search);
    puts("PASS socket-before-election, delayed sixth join, confirmed release and same ballot");

    /* Retire the native object before election, on a second ballot in
     * the same room. Only a new registration may own the resumed seat. */
    admitted();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7; confirmed_room=75; room_owner=fixture;
    runtime_ranked_vote_accept(75,"{\"octr_vote_seed\":76,\"octr_locked_pick\":1}",1);
    had_public_race=vote_raced=1;
    CHECK(!runtime_public_vote_transport_close());
    runtime_ranked_vote_accept(75,"{\"octr_vote_seed\":77,\"octr_locked_pick\":2}",1);
    CHECK(had_public_race && !vote_raced && runtime_public_vote_transport_close());
    destroyed(fixture);
    CHECK(lobby_guest.awaiting_election && lobby_guest.detached && !matchmaking_owner);
    CHECK(runtime_public_vote_keep_screen() && !matchmaking_search);
    push(2,host_c,next_ready);
    CHECK(lobby_guest.awaiting_election && !lobby_guest.ready && !queue_abort_pending);
    observe_paused_host_locked(75,vote_epoch,22,status,check_clock());
    strcpy(target,"?race=0"); append_ballot_locked(75,target,sizeof target);
    CHECK(strstr(target,"&need_listener=22"));
    push(3,host_b,held);
    CHECK(!lobby_guest.awaiting_election && lobby_guest.detached && lobby_guest.host==22);
    push(3,host_b,locked);
    manager[2]=retired;tick();
    CHECK(lobby_guest.ready && !matchmaking_owner && full_joins==1);
    lobby_guest.registered=1;tick();
    CHECK(full_joins==2 && matchmaking_owner==retired && !exits && !matchmaking_search);
    session[2]=fresh;tick();
    CHECK(lobby_guest.bound && runtime_public_locked_pick(77,0)==2);
    had_public_race=0;
    puts("PASS second round, old owner retired before election, same locked guest seat");

    /* No disband event, leave, or heartbeat before the old owner retires.
     * A menu Back outside matchmaking cannot opt this player out. */
    admitted();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7; confirmed_room=75; room_owner=fixture;
    runtime_ranked_vote_accept(75,"{\"octr_vote_seed\":77,\"octr_locked_pick\":2,"
        "\"players\":{\"11\":\"expected\",\"22\":\"expected\",\"33\":\"expected\"}}",1);
    grid_sample_seed=77;ranked_clock_room=75;ranked_clock_players=3;
    ranked_clock_at=check_clock();ranked_clock_ready=60000;
    CHECK(runtime_public_grid_ready(77,3,3));
    exit_locked=1;
    CHECK(!lobby_back_input("Customization",retired,1));
    CHECK(lobby_back_input(NULL,fixture,1));
    CHECK(lobby_back_input("OCTR_PUBLIC_LOBBY",NULL,0));
    CHECK(!vote_back_until && !lobby_guest.back_until);
    exit_locked=0;
    CHECK(!lobby_back_input(NULL,fixture,0));
    CHECK(!vote_back_until);
    destroyed(fixture);
    CHECK(lobby_guest.awaiting_election && lobby_guest.detached && !matchmaking_owner);
    CHECK(runtime_ranked_active() && runtime_public_match_active() && runtime_public_vote_recovering());
    CHECK(!runtime_public_grid_ready(77,3,3));
    ranked_clock_at=0;
    uint64_t peers[8],leader;
    CHECK(runtime_public_vote_members(peers,&leader)==3 && leader==11);
    observe_paused_host_locked(75,vote_epoch,22,status,check_clock());
    vote_transport_until=0; /* the listener hint outlives the initial grace */
    CHECK(runtime_public_vote_members(peers,&leader)==2 && leader==22 && peers[1]==33);
    CHECK(race_lobby_host_pid==11 && runtime_public_vote_players()==2 && !lobby_guest.ready);
    disbanded(fixture,75);
    task=fixture;
    CHECK(leave_lobby(&task,fixture,75)==&task && !task && !manual_leaves && !disbands);
    push(3,host_b,locked);
    manager[2]=retired;lobby_guest.registered=1;tick();
    session[2]=fresh;tick();
    CHECK(lobby_guest.bound && runtime_public_locked_pick(77,0)==2);
    CHECK(!matchmaking_search && !exits && matchmaking_room==75 && full_joins==2);
    puts("PASS owner-first guest, paused roster, no stale GO or search, ready-first rebind");

    for (int stop=0;stop<5;++stop) {
        admitted();
        installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
        request_nonce=7; confirmed_room=75; room_owner=fixture;
        runtime_ranked_vote_accept(75,"{\"octr_vote_seed\":77,\"octr_locked_pick\":2}",1);
        if (stop==0) CHECK(!lobby_back_input(NULL,fixture,1));
        if (stop==1) racing=1;
        if (stop==2) frozen=1;
        if (stop==3) room_alive_gone=75;
        if (stop==4) queue_abort_pending=1;
        destroyed(fixture);
        CHECK(!lobby_guest.room && !matchmaking_room && !matchmaking_owner);
    }
    puts("PASS deliberate Back, race, frozen grid, dissolution and queue abort retire the old seat");

    /* A fresh socket with no roster cannot pin the guest for five minutes. */
    admitted();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7; confirmed_room=75; room_owner=fixture;
    push(3,host_b,held);push(3,host_b,locked);tick();
    session[2]=fresh;visible_players=1;tick();
    CHECK(lobby_guest.awaiting_roster && joins==1);
    const uint64_t silent=lobby_guest.roster_deadline;
    observe_paused_host_locked(75,vote_epoch,22,status,silent);
    step_lobby_guest(silent);
    CHECK(lobby_guest.until>silent && joins==2 && !exits && !matchmaking_search);
    visible_players=3;
    puts("PASS retry silent peer independently of active room lifetime");

    admitted();
    installed=searching=ranked_selected=confirmed_ranked=joined_ranked=1;
    request_nonce=7; confirmed_room=75; room_owner=fixture;
    push(3,host_b,held);push(3,host_b,locked);
    const uint64_t end=lobby_guest.limit;
    observe_paused_host_locked(75,vote_epoch,22,status,end);
    step_lobby_guest(end);
    CHECK(exits==1 && queue_abort_pending && !lobby_guest.room);
    CHECK(!strcmp(last_via,"guest_timeout"));
    puts("PASS no indefinite retry when the five minute handoff limit is reached");
    return 0;
}
