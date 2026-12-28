/* Build together with ranked_vote_fixture.c (GCC -O2 -flto -fwhole-program). */
#include "../src/runtime_online_mode.c"
#include <assert.h>

extern void vote_test_document(uint64_t, const char *, int);
extern void vote_test_reset(void);
extern void vote_test_waiting(int);

struct test_map { unsigned char pad[16]; const char *name; int weight; };
struct test_list { unsigned char pad[12]; int count; unsigned char pad2[16]; unsigned char **items; };
_Static_assert(offsetof(struct test_list, items) == 0x20 && offsetof(struct test_map, weight) == 0x18, "fixture layout");
static int allocations, releases, fail_at;
static char *ABI test_intern(void *pool, const char *name) {
    assert(pool && name && *name);
    if (++allocations == fail_at) return NULL;
    char *s = malloc(0x10 + strlen(name) + 1);
    assert(s);
    return strcpy(s + 0x10, name);
}
static void ABI test_drop(void *pool, void *base) {
    assert(pool && base);
    ++releases;
    free(base);
}

static void retained_lobby(void) {
    struct ranked_ballot snapshot = {0};
    unsigned char lobby[0xa0] = {0}, manager[0x18] = {0}, *mgr = manager;
    struct test_list names = {.count = 3}, modes = {.count = 3}, roster = {.count = 2};
    char *labels[3] = {"inferno_island","cortex_castle","july_world_tour"};
    int values[3] = {1,2,3};
    void *pool = &snapshot;
    *(void **)(lobby+0x48) = &names;
    *(void **)(lobby+0x50) = &modes;
    *(void **)(manager+0x10) = &roster;
    *(int *)(names.pad2) = *(int *)(modes.pad2) = 3;
    names.items = (unsigned char **)labels;
    modes.items = (unsigned char **)values;
    player_manager = &mgr;
    intern_string = test_intern;
    drop_string = test_drop;
    string_pool = &pool;
    vote_test_waiting(0);
    assert(ranked_waiting_players() == 2);
    assert(retain_ranked_ballot(&snapshot, lobby, 5, 771, 0) == 1);
    names.count = modes.count = 0;
    memset(labels, 0, sizeof labels);
    memset(values, 0, sizeof values);
    vote_test_waiting(1);
    roster.count = 1;
    assert(ranked_waiting_players() == 1);
    assert(!retain_ranked_ballot(&snapshot, lobby, 5, 771, 0));
    assert(!retain_ranked_ballot(&snapshot, lobby, 6, 771, 1));
    assert(!retain_ranked_ballot(&snapshot, lobby, 5, 772, 1));
    lobby[0x44] = 1;
    assert(!retain_ranked_ballot(&snapshot, lobby, 5, 771, 1));
    lobby[0x44] = 0;
    lobby[0x42] = 1;
    assert(!retain_ranked_ballot(&snapshot, lobby, 5, 771, 1));
    lobby[0x42] = 0;
    *(const char **)(lobby + 0x60) = "winner";
    assert(!retain_ranked_ballot(&snapshot, lobby, 5, 771, 1));
    *(const char **)(lobby + 0x60) = NULL;
    modes.count = 1;
    assert(!retain_ranked_ballot(&snapshot, lobby, 5, 771, 1));
    modes.count = 0;
    assert(!allocations);
    fail_at = 3;
    assert(!retain_ranked_ballot(&snapshot, lobby, 5, 771, 1));
    assert(!names.count && !modes.count && !labels[0] && releases == 2);
    assert(retain_ranked_ballot(&snapshot, lobby, 5, 771, 1) == 2);
    assert(names.count == 3 && modes.count == 3 && !strcmp(labels[0],"inferno_island") &&
        !strcmp(labels[1],"cortex_castle") && !strcmp(labels[2],"july_world_tour"));
    assert(values[0] == 1 && values[1] == 2 && values[2] == 3);
    for (int i = 0; i < 600; ++i) assert(!retain_ranked_ballot(&snapshot, lobby, 5, 771, 1));
    assert(allocations == 6);
    roster.count = 2; /* Tacho still has the old promotion notice */
    assert(ranked_waiting_players() == 2 && runtime_public_waiting_for_opponent() == 1);
    vote_test_waiting(2);
    roster.count = 1;
    assert(ranked_waiting_players() == 1);
    roster.count = 0;
    assert(ranked_waiting_players() == 2);
    for (int i = 0; i < 3; ++i) test_drop(pool, labels[i]-0x10);
    assert(releases == 5);
    player_manager = NULL;
    string_pool = NULL;
    intern_string = NULL;
    drop_string = NULL;
    vote_test_waiting(0);
    puts("PASS roster 2 -> 1 -> 2 under stale hold; exact choices restored once, no partial or cross-room writes");
}

static int local_row, result_events, broadcasts;
static int ABI test_controller(int controller) { assert(controller==1); return local_row; }
static unsigned char *ABI test_player(void *list,int id) {
    struct test_list *roster=list;
    return id>=0 && id<roster->count ? roster->items[id] : NULL;
}
static void ABI test_result(unsigned char *lobby,char **id,int mode,int votes) {
    assert(id && *id);
    /* The engine owns its result independently of any temporary string. */
    static char retained[256];
    assert(strlen(*id)<sizeof retained);
    if (*id!=retained) strcpy(retained,*id);
    *(char **)(lobby+0x60)=retained;
    *(int *)(lobby+0x68)=mode;
    *(int *)(lobby+0x6c)=votes;
    ++result_events;
}
static void ABI test_select(unsigned char *lobby) {
    char **names;
    int *modes;
    assert(ranked_ballot_lists(lobby,&names,&modes));
    /* Native counts the current roster and can resolve Random to any slot. */
    struct test_list *list=pointer_at(*player_manager,0x10);
    int counts[4]={0}, winner=0;
    for (int i=0;i<list->count;++i) {
        int vote=*(int *)(list->items[i]+0x70);
        if (vote>=0 && vote<=3) ++counts[vote];
    }
    for (int i=1;i<4;++i) if (counts[i]>counts[winner]) winner=i;
    const int slot=winner==3 ? 0 : winner;
    test_result(lobby,&names[slot],modes[slot],counts[winner]);
    ++broadcasts;
}

static void recovered_ballot(void) {
    unsigned char manager[0x18]={0}, *mgr=manager, players[5][0xb8]={{0}}, lobby[0xa0]={0};
    unsigned char *rows[]={players[0],players[1],players[2],players[3]};
    struct test_list roster={.count=4,.items=rows};
    char *tracks[]={"inferno_island","cortex_castle","prehistoric_playground"};
    int types[]={3,4,5};
    struct test_list names={.count=3,.items=(unsigned char **)tracks};
    struct test_list modes={.count=3,.items=(unsigned char **)types};
    *(void **)(manager+0x10)=&roster;
    *(void **)(lobby+0x48)=&names;
    *(void **)(lobby+0x50)=&modes;
    *(int *)names.pad2=*(int *)modes.pad2=3;
    lobby[0x42]=1; /* native sets this at timer start */
    player_manager=&mgr;
    controller_player=test_controller;
    find_player=test_player;
    original_map_vote_finished=test_select;
    show_vote_result=test_result;
    for (int i=0;i<5;i++) {
        *(uint64_t *)(players[i]+0xa8)=101+i;
        *(int *)(players[i]+0x70)=-1;
    }
    vote_test_document(6,"{\"octr_vote_seed\":701}",1);
    assert(runtime_public_vote_elapsed(701)==-1);
    local_row=1;
    *(int *)(players[1]+0x70)=2;
    update_ranked_ballot(lobby,6,701,0,0);
    assert(saved_ballot.room==6 && saved_ballot.seed==701);
    assert(!runtime_public_locked_pick(701,0));
    roster.count=0;
    sync_ranked_votes(6,701,1);
    /* Old host 101 is gone. The same local account (102) returns on a
     * different CPlayer. The replacement player inherits no vote. */
    vote_test_document(6,"{\"octr_vote_seed\":701,\"octr_vote_elapsed_ms\":17500,"
                         "\"octr_vote_choices\":\"101=0;102=0;103=2;104=3\"}",1);
    assert(runtime_public_vote_elapsed(701)==17500);
    roster.count=4;
    local_row=0;
    *(uint64_t *)(players[0]+0xa8)=102;
    rows[1]=players[4];
    sync_ranked_votes(6,701,0);
    assert(*(int *)(rows[0]+0x70)==2 && *(int *)(rows[1]+0x70)==-1);
    assert(*(int *)(rows[2]+0x70)==2 && *(int *)(rows[3]+0x70)==3);
    *(int *)(rows[0]+0x70)=1; /* a later real choice wins */
    *(int *)(rows[2]+0x70)=0;
    sync_ranked_votes(6,701,0);
    assert(runtime_public_ranked_vote(701,102,-1)==1 && *(int *)(rows[2]+0x70)==0);
    *(int *)(rows[0]+0x70)=2;
    *(int *)(rows[2]+0x70)=-1;
    rows[1]=rows[2]; /* old and new peer coexist during rebind */
    sync_ranked_votes(6,701,0);
    assert(*(int *)(rows[2]+0x70)==-1);
    rows[1]=players[4];
    complete_ranked_ballot(lobby,6,701); /* empty remote row at the cutoff */
    update_ranked_ballot(lobby,6,701,0,1);
    assert(*(int *)(rows[2]+0x70)==2 && ranked_winner_slot(lobby)==3);
    assert(runtime_public_locked_pick(701,0)==3 && broadcasts==1 && result_events==1);
    assert(*(int *)(lobby+0x6c)==2);

    /* Host loss after the result. Show it locally even during the wait,
     * then let native send the exact same map, regardless of later votes. */
    vote_test_document(6,"{\"octr_vote_seed\":701,\"octr_vote_elapsed_ms\":39800,\"octr_locked_pick\":3}",1);
    *(char **)(lobby+0x60)=NULL;
    *(int *)(lobby+0x6c)=0;
    modes.count=2;
    assert(!restore_ranked_result(lobby,3,2));
    complete_ranked_ballot(lobby,6,701);
    assert(broadcasts==1 && result_events==1);
    /* The last peer disappearing clears both lists even if the timer
     * component survives. The result must return before any new join. */
    void *pool=&saved_ballot;
    string_pool=&pool;
    intern_string=test_intern;
    drop_string=test_drop;
    modes.count=names.count=0;
    memset(tracks,0,sizeof tracks);
    memset(types,0,sizeof types);
    update_ranked_ballot(lobby,6,701,1,1);
    assert(ranked_winner_slot(lobby)==3 && types[2]==5);
    assert(!restore_ranked_result(lobby,3,2) && *(int *)(lobby+0x6c)==2);
    assert(result_events==2 && broadcasts==1);
    for (int i=0;i<4;i++) *(int *)(rows[i]+0x70)=3;
    complete_ranked_ballot(lobby,6,701);
    assert(broadcasts==2 && ranked_winner_slot(lobby)==3);
    assert(!strcmp(pointer_at(lobby,0x60),"prehistoric_playground"));
    assert(pointer_at(&names,0x20)==tracks && pointer_at(&modes,0x20)==types);
    for (int i=0;i<3;++i) test_drop(pool,tracks[i]-0x10);

    /* A new arrival's third slot names a different track. The authenticated
     * map must replace the stale panel AND be the one sent at completion. */
    const char *winner="octane/t151_ngin_labs/T151_ngin_labs";
    tracks[0]="inferno_island";
    tracks[1]="cortex_castle";
    tracks[2]="gingerbread_joyride";
    types[0]=types[1]=types[2]=1;
    *(char **)(lobby+0x60)=tracks[2];
    *(int *)(lobby+0x68)=1;
    struct ranked_result result;
    vote_test_document(6,"{\"octr_vote_seed\":703,\"octr_locked_pick\":3,"
                         "\"octr_vote_map\":\"../bad_id\",\"octr_vote_mode\":1}",1);
    assert(!confirmed_ranked_result(703,&result));
    vote_test_document(6,"{\"octr_vote_seed\":703,\"octr_locked_pick\":3,"
                         "\"octr_vote_map\":\"other_track\",\"octr_vote_mode\":9}",1);
    assert(!confirmed_ranked_result(703,&result));
    vote_test_document(6,"{\"octr_vote_seed\":703,\"octr_locked_pick\":3,"
                         "\"octr_vote_map\":\"octane/t151_ngin_labs/T151_ngin_labs\",\"octr_vote_mode\":1}",1);
    assert(confirmed_ranked_result(703,&result) && !strcmp(result.name,winner) && result.mode==1);
    assert(!confirmed_ranked_result(701,&result));
    assert(ranked_winner_slot(lobby)==3);
    const int before=releases, events=result_events;
    fail_at=allocations+1;
    complete_ranked_ballot(lobby,6,703); /* an unavailable string cannot trigger a different draw */
    assert(broadcasts==2 && result_events==events);
    for (int i=0;i<60;i++) update_ranked_ballot(lobby,6,703,1,1);
    assert(releases==before+1 && result_events==events+1 && !ranked_winner_slot(lobby));
    assert(!strcmp(pointer_at(lobby,0x60),winner) && *(int *)(lobby+0x68)==1);
    complete_ranked_ballot(lobby,6,703);
    assert(broadcasts==3 && !strcmp(pointer_at(lobby,0x60),winner));
    assert(pointer_at(&names,0x20)==tracks && !strcmp(tracks[2],"gingerbread_joyride"));
    /* A late guest receives only the result. They may become the next host
     * despite both original list buffers having been cleared. */
    names.count=modes.count=0;
    names.items=modes.items=NULL;
    *(char **)(lobby+0x60)=NULL;
    update_ranked_ballot(lobby,6,703,1,1);
    assert(releases==before+2 && !strcmp(pointer_at(lobby,0x60),winner));
    complete_ranked_ballot(lobby,6,703);
    assert(broadcasts==4 && !strcmp(pointer_at(lobby,0x60),winner));
    assert(!names.count && !modes.count && !names.items && !modes.items);
    /* Detaching can unload only the GUI. Even when the game retained the
     * name, its replacement project still needs a single result message. */
    const int before_reopen=result_events;
    ++matchmaking_project_generation;
    *(int *)(lobby+0x6c)=2;
    for (int i=0;i<60;++i) update_ranked_ballot(lobby,6,703,1,1);
    assert(result_events==before_reopen+1 && releases==before+3 && broadcasts==4);
    assert(*(int *)(lobby+0x6c)==2 && !strcmp(pointer_at(lobby,0x60),winner));
    /* During room 6 promotion the project survived. The native timer and
     * its list returned only on the first actual peer spawn, 24s later. */
    for (int i=0;i<24*144;++i) update_ranked_ballot(lobby,6,703,1,1);
    assert(result_events==before_reopen+1 && broadcasts==4);
    names.items=(unsigned char **)tracks;
    modes.items=(unsigned char **)types;
    names.count=modes.count=3;
    ++lobby_timer_generation;
    for (int i=0;i<144;++i) update_ranked_ballot(lobby,6,703,1,1);
    assert(result_events==before_reopen+2 && releases==before+4 && broadcasts==4);
    assert(*(int *)(lobby+0x6c)==2 && !strcmp(pointer_at(lobby,0x60),winner));
    assert(ranked_panel_reset("CGuiEventLobbyDisbanded",1));
    assert(!ranked_panel_reset("CGuiEventLobbyDisbanded",0));
    assert(ranked_panel_reset("CGuiEventCloseMatchMakingLobby",1));
    assert(!ranked_panel_reset("CGuiEventCloseMatchMakingLobby",0));
    assert(!ranked_panel_reset("igGuiEventProjectInputPressed",1));
    assert(!ranked_panel_reset("igGuiEventProjectUnload",1));
    puts("PASS promoted host kept result through timer gap and refreshed once on first spawn");
    puts("PASS confirmed track restored across mismatched and empty ballots, with no redraw or dangling string");
    string_pool=NULL;
    intern_string=NULL;
    drop_string=NULL;
    vote_test_document(6,"{\"octr_vote_seed\":702,\"octr_vote_elapsed_ms\":0}",1);
    assert(!confirmed_ranked_result(702,&result));
    for (int i=0;i<4;i++) *(int *)(rows[i]+0x70)=-1;
    sync_ranked_votes(6,702,1);
    for (int i=0;i<4;i++) assert(*(int *)(rows[i]+0x70)==-1);
    assert(!runtime_public_locked_pick(702,0));
    vote_test_reset();
    controller_player=NULL;
    find_player=NULL;
    player_manager=NULL;
    original_map_vote_finished=NULL;
    show_vote_result=NULL;
    puts("PASS account votes across rebind, replacement, Random and cutoff; locked result restored before start");
}

static void recovered_countdown(void) {
    struct ranked_pause pause={0};
    assert(ranked_resume_time(&pause,701,55,-1,5000,0,0)<0);
    assert(ranked_resume_time(&pause,701,20,-1,39900,1,1)==20.f);
    for (int i=0;i<600;++i)
        assert(ranked_resume_time(&pause,701,60,40000,99000,1,1)==20.f);
    /* Recreated native timer and a late copy of the old timer. */
    assert(ranked_resume_time(&pause,701,60,40000,-1,1,0)==20.f);
    assert(ranked_resume_time(&pause,701,60,40000,42000,1,0)==18.f);
    assert(ranked_resume_time(&pause,701,0,40000,43000,1,0)==17.f);
    assert(ranked_resume_time(&pause,701,17,59000,-1,1,1)==5.f);
    assert(ranked_resume_time(&pause,701,60,55000,60000,1,1)==5.f);
    assert(ranked_resume_time(&pause,701,5,55000,55000,1,0)==5.f);
    assert(ranked_resume_time(&pause,701,5,55000,58000,1,0)==2.f);
    assert(ranked_resume_time(&pause,701,2,55000,60000,1,0)==0.f);
    /* The old host can still be in the native roster, or no peer objects
     * may have returned yet. Both panels rely on authenticated seats. */
    struct ranked_hold_display display=ranked_hold_display(3,4,4,54940,60.f);
    assert(display.waiting && display.players==3 && display.minimum==4);
    display=ranked_hold_display(4,1,4,54940,60.f);
    assert(!display.waiting && display.players==4 && display.seconds==6);
    display=ranked_hold_display(5,0,4,55000,-1.f);
    assert(!display.waiting && display.players==5 && display.seconds==5);
    display=ranked_hold_display(0,4,4,-1,2.f);
    assert(!display.waiting && display.seconds==5);
    display=ranked_hold_display(0,3,4,40000,60.f);
    assert(display.waiting && display.players==3);
    display=ranked_hold_display(3,1,4,38400,-1.f);
    assert(display.waiting && display.players==3 && display.seconds==22);
    display=ranked_hold_display(4,2,4,38400,60.f);
    assert(!display.waiting && display.seconds==22);
    assert(ranked_clock_held(1,1,4,4,1,55000,4)); /* rebinding */
    assert(ranked_clock_held(0,1,3,4,1,55000,4)); /* local roster incomplete */
    assert(ranked_clock_held(0,1,4,4,1,55000,3)); /* server roster incomplete */
    assert(ranked_clock_held(0,1,4,4,0,55000,4)); /* no fresh clock */
    assert(ranked_clock_held(0,1,4,4,1,-1,4));    /* server paused */
    assert(!ranked_clock_held(0,1,4,4,1,55000,4));
    assert(!ranked_clock_held(0,0,4,4,0,-1,0));  /* ordinary initial draw */
    assert(ranked_resume_time(&pause,702,60,-1,0,0,0)<0);
    assert(ranked_resume_time(&pause,702,60,10000,-1,0,1)==50.f);
    assert(ranked_resume_time(&pause,702,60,10000,13000,0,0)==47.f);
    assert(ranked_resume_time(&pause,0,60,-1,-1,0,0)<0);
    puts("PASS held and resumed clocks, stale native timer, final seconds and next ballot");
}

static void recovered_members(void) {
    struct ranked_members m={0};
    struct ranked_label slots[MEMBER_ROWS]={{0}};
    unsigned char players[8][0xb8]={{0}}, *rows[8], labels[8]={0};
    const char *names[]={"OldHost","NextHost","Guest","Four","Five","Six","Seven","Eight"};
    const char *waiting="Esperando a jugador...";
    const uint64_t seats[8]={12,13,14,15,16,17,18};
    for (int i=0;i<8;++i) {
        rows[i]=players[i];
        *(const char **)(players[i]+0x68)=names[i];
        *(uint64_t *)(players[i]+0xa8)=11+i;
    }
    /* Room 3. Peers disappear before a surviving client's admission arrives.
     * The local host and guest must each still see the other account. */
    ranked_members_refresh(&m,3,205,100,rows,3,NULL,0,0);
    ranked_members_refresh(&m,3,205,120,rows+1,1,NULL,0,0);
    assert(!m.count && !m.at);
    ranked_members_refresh(&m,3,205,130,rows+1,1,seats,2,12);
    assert(m.count==1 && !strcmp(m.missing[0],"Guest") && !strcmp(m.host,"NextHost"));
    assert(!ranked_label_for(slots,labels,"NextHost",waiting,0,1,&m,131));
    assert(!ranked_label_for(slots,labels+1,waiting,waiting,1,0,&m,131)); /* hidden list */
    assert(!strcmp(ranked_label_for(slots,labels+1,waiting,waiting,1,1,&m,131),"Guest"));
    assert(!ranked_label_for(slots,labels+2,waiting,waiting,1,1,&m,131)); /* no duplicate */
    for (int frame=0;frame<40*144;++frame) {
        const uint64_t now=140+frame*7;
        ranked_members_refresh(&m,3,205,now,rows+1,1,seats,2,12);
        assert(!ranked_label_for(slots,labels+1,"Guest",waiting,0,1,&m,now));
    }
    /* Unwind before the native join event, then leave its identical text alone. */
    assert(ranked_label_for(slots,labels+1,"Guest",waiting,0,0,&m,41000)==waiting);
    ranked_members_refresh(&m,3,205,41001,rows+1,2,seats,2,12);
    assert(!m.count && !ranked_label_for(slots,labels+1,"Guest",waiting,0,1,&m,41002));
    ranked_members_refresh(&m,3,205,41003,rows+2,1,seats,2,12);
    assert(m.count==1 && !strcmp(m.missing[0],"NextHost") && !strcmp(m.host,"NextHost"));
    assert(!strcmp(ranked_label_for(slots,labels+1,waiting,waiting,1,1,&m,41004),"NextHost"));
    assert(ranked_label_for(slots,labels+1,"NextHost",waiting,0,1,&m,41500)==waiting);
    /* Never leak a previous roster into a different ballot, fill in an
     * unknown account or disturb a real row following a native rebind. */
    ranked_members_refresh(&m,3,206,42000,rows+1,1,seats,2,12);
    assert(!m.count);
    ranked_members_refresh(&m,3,206,42001,rows,8,NULL,0,0);
    ranked_members_refresh(&m,3,206,42002,rows+1,1,seats,7,12);
    assert(m.count==6);
    for (int i=0;i<6;++i)
        assert(!strcmp(ranked_label_for(slots,labels+i,waiting,waiting,1,1,&m,42003),names[i+2]));
    assert(!ranked_label_for(slots,labels+6,waiting,waiting,1,1,&m,42004));
    ranked_members_refresh(&m,3,206,42005,rows+1,1,seats,1,12);
    assert(!ranked_label_for(slots,labels,"Rejoined",waiting,0,1,&m,42006));
    assert(ranked_label_for(slots,labels+1,names[3],waiting,0,1,&m,42006)==waiting);
    ranked_members_refresh(&m,4,206,42007,rows+1,1,seats,7,12);
    assert(!m.count);
    puts("PASS public roster holds verified nicknames and host through 3-to-2 and 8-to-7 rebinds");
}

static void full_room_refill(void) {
    struct ranked_members m={0};
    unsigned char players[10][0xb8]={{0}}, *rows[10];
    const char *names[]={"Retired","Guest","Three","Four","Five","Six","Seven","NextHost","New","Last"};
    for (int i=0;i<10;++i) {
        rows[i]=players[i];
        *(const char **)(players[i]+0x68)=names[i];
        *(uint64_t *)(players[i]+0xa8)=11+i;
    }
    const uint64_t first[8]={18,12,13,14,15,16,17,19}, second[8]={18,13,14,15,16,17,19,20};
    unsigned char *partial[]={rows[1],rows[8]};
    unsigned char *stale[]={rows[0],rows[1],rows[2],rows[3],rows[4],rows[5],rows[8],rows[9]};
    /* The promoted host was last in a full roster. A replacement is
     * already visible when the seven surviving peers start to rebind. */
    ranked_members_refresh(&m,75,71,100,rows,8,NULL,0,0);
    ranked_members_refresh(&m,75,71,101,partial,2,first,8,18);
    assert(m.count==6 && m.at==101 && !strcmp(m.host,"NextHost"));
    assert(!strcmp(m.missing[0],"NextHost"));
    for (int i=1;i<6;++i) assert(!strcmp(m.missing[i],names[i+1]));
    /* Two old peers still have native rows. Neither can displace an
     * admitted nickname, even with the next update one frame late. */
    ranked_members_refresh(&m,75,71,102,stale,8,NULL,0,0);
    assert(!m.count && !m.at);
    const uint64_t duplicate[8]={18,13,14,15,16,17,19,19};
    ranked_members_refresh(&m,75,71,102,stale,8,duplicate,8,18);
    assert(!m.count && !m.at && !m.host[0]);
    ranked_members_refresh(&m,75,71,102,stale,8,second,8,11);
    assert(!m.count && !m.at && !m.host[0]);
    ranked_members_refresh(&m,75,71,103,stale,8,second,8,18);
    assert(m.count==2 && !strcmp(m.host,"NextHost"));
    assert(!strcmp(m.missing[0],"NextHost") && !strcmp(m.missing[1],"Seven"));
    ranked_members_refresh(&m,75,71,104,NULL,0,second,8,18);
    assert(m.count==8 && !strcmp(m.host,"NextHost"));
    for (int i=0;i<8;++i) assert(!strcmp(m.missing[i],names[second[i]-11]));
    ranked_members_refresh(&m,75,71,105,rows+2,8,second,8,18);
    assert(!m.count && !strcmp(m.host,"NextHost"));
    ranked_members_refresh(&m,76,71,106,NULL,0,second,8,18);
    assert(!m.count && !m.at && !m.host[0]);
    puts("PASS eight-seat refill preserves admitted names through partial and stale native rosters");
}

static char ids[42][24];
static struct test_map maps[42];

static void draw(int reverse, int result[3]) {
    unsigned char *items[42];
    struct test_list list = {.count = 42, .items = items};
    for (int i = 0; i < 42; ++i) items[i] = (unsigned char *)&maps[reverse ? 41-i : i];
    for (int i = 0; i < 3; ++i) {
        const unsigned ix = vote_pick_map((unsigned char *)&list);
        assert(ix < (unsigned)list.count);
        result[i] = (int)((struct test_map *)items[ix] - maps);
        assert(result[i] > 0); /* weight zero */
        for (int j = 0; j < i; ++j) assert(result[j] != result[i]);
        items[ix] = items[--list.count];
    }
}

static int screen_returning;
static uint64_t screen_seed;
extern void screen_admit(int first,int waiting,int fresh,int host);
extern void screen_config(int initial,int minimum);
extern void screen_clock(int seated,int ms);
extern void screen_root_close(int expected);
static int ticked,started;
static void ABI screen_tick(unsigned char *timer) {
    float left;
    memcpy(&left,timer+0x28,4);
    ++ticked;
    if (left<=0) ++started;
}
static void screen_label(unsigned char *desc,unsigned char *value,const char *title,const char *time) {
    ranked_waiting_timer();
    assert(runtime_public_found_room() && runtime_public_room()==75);
    assert(!strcmp(pointer_at(desc,0x30),title));
    assert(!strcmp(pointer_at(value,0x30),time));
    const int locked = !strcmp(title,"WAITING") ? screen_returning :
                       !strcmp(title,"Match Begins In") && atoi(time)<=12;
    assert(runtime_online_mode_ranked_exit_locked()==locked);
    struct ranked_result result;
    assert(confirmed_ranked_result(screen_seed,&result));
    assert(!strcmp(result.name,"octane/t151_ngin_labs/t151_ngin_labs"));
}
static void screen_ptr(unsigned char *at,int offset,const void *ptr) { memcpy(at+offset,&ptr,sizeof ptr); }

static void *ABI screen_kind(void *event) { return event; }
static void ABI screen_closed(void *self,void *event) { (void)self; (void)event; abort(); }
static void panel_close(void *timer,int close_first) {
    unsigned char projects[3][0x18]={{0}}, handles[3][0x30]={{0}},event[0x18]={0};
    void **panels[]={&matchmaking_project,&lobby_members_project,&lobby_main_project};
    GetType event_fn=screen_kind;
    screen_ptr(event,0,&event_fn);
    for (int i=0;i<3;++i) {
        screen_ptr(handles[i],0x28,projects[i]);
        *panels[i]=handles[i];
    }
    original_project_event=screen_closed;
    /* A child can receive the first close while the old root handle
     * has already gone. The replacement must inherit this ballot. */
    if (close_first) {
        matchmaking_project=NULL;
        screen_ptr(event,0x10,"CGuiEventCloseMatchMakingLobby");
        cup_project_event(timer,event);
        cup_project_event(projects[1],event);
        matchmaking_project=handles[0];
    }
    for (int i=0;i<4;++i) {
        void *project=i<3 ? projects[i] : timer;
        screen_ptr(event,0x10,"CGuiEventLobbyDisbanded");
        cup_project_event(project,event);
        screen_ptr(event,0x10,"CGuiEventCloseMatchMakingLobby");
        cup_project_event(project,event);
    }
    for (int i=0;i<3;++i) *panels[i]=NULL;
    original_project_event=NULL;
}

static void ABI screen_visibility(void *self,int hidden) {
    unsigned *flags=(unsigned *)((char *)self+12);
    if (!hidden && !strcmp(pointer_at(self,0x28),"OCTR_SEARCH_PANEL")) {
        struct test_list *children=pointer_at(self,0x48);
        assert(strcmp(pointer_at(children->items[0],0x30),"SEARCHING"));
        assert(strcmp(pointer_at(children->items[1],0x30),"00:01"));
    }
    if (hidden) *flags|=0x400;
    else *flags&=~0x400u;
}

/* Exercise the clone actually drawn while the native timer project is
 * absent. Start it with the old Search label and its prewarm requested. */
static void screen_copy(void *pool,const char *expected,const char *number) {
    unsigned char panel[0x100]={0},title[0x100]={0},value[0x100]={0},range[0x100]={0};
    unsigned char *nodes[]={title,value,range};
    struct test_list children={.count=3,.items=nodes};
    screen_ptr(panel,0x28,"OCTR_SEARCH_PANEL");
    screen_ptr(panel,0x48,&children);
    screen_ptr(title,0x28,"OCTR_SEARCH_TITLE");
    screen_ptr(value,0x28,"OCTR_SEARCH_TIME");
    screen_ptr(range,0x28,"OCTR_SEARCH_RANGE");
    set_text(title,"SEARCHING");
    set_text(value,"00:01");
    hide_placeable=screen_visibility;
    void *native=lobby_timer_project;
    lobby_timer_project=NULL;
    search_panel_prewarm=1;
    for (int frame=0;frame<5;++frame) {
        runtime_online_mode_matchmaking_update(panel);
        assert(!search_panel_prewarm && !search_panel_shrunk && placeable_shown(panel,NULL));
        assert(!placeable_shown(range,NULL));
        assert(!strcmp(pointer_at(title,0x30),expected));
        assert(!strcmp(pointer_at(value,0x30),number));
    }
    lobby_timer_project=native;
    search_panel_prewarm=1;
    runtime_online_mode_matchmaking_update(panel);
    assert(!placeable_shown(panel,NULL));
    hide_placeable=NULL;
    test_drop(pool,(char *)pointer_at(title,0x30)-16);
    test_drop(pool,(char *)pointer_at(value,0x30)-16);
}

/* One simulation for every screen. Seat 1 takes over. Simulate a fresh
 * arrival only when the other seats need a replacement to start. */
static void exercise_screen(int seat,int initial,int minimum) {
    const int promoted=seat==1, newcomer=seat==initial;
    const int survivors=initial-1, refill=survivors<minimum, total=survivors+refill;
    char waiting[16];
    snprintf(waiting,sizeof waiting,"%d/%d",survivors,minimum);
    const char *title=refill ? "WAITING" : "Match Begins In";
    const char *label=refill ? waiting : "05";
    screen_config(initial,minimum);
    screen_returning=!newcomer;
    screen_seed=7719+seat+initial*10;
    ticked=started=0;
    void *connected=&seat;
    online_session=&connected;
    unsigned char handle[0x30]={0},project[0x18]={0},root[0x100]={0};
    unsigned char desc[0x100]={0},value[0x100]={0},timer[0x40]={0};
    unsigned char *nodes[]={desc,value};
    struct test_list children={.count=2,.items=nodes};
    unsigned char manager[0x18]={0},*mgr=manager,players[8][0xb8]={{0}},*rows[8];
    struct test_list roster={.count=initial,.items=rows};
    const char *names[]={"Retired","NextHost","Guest","Other","Gold","Silver","Green","Blue"};
    for (int i=0;i<8;++i) {
        rows[i]=players[i];
        screen_ptr(rows[i],0x68,names[i]);
        memcpy(rows[i]+0xa8,&(uint64_t){11+i},8);
    }
    screen_ptr(manager,0x10,&roster);
    player_manager=&mgr;
    void *pool=manager;
    intern_string=test_intern; drop_string=test_drop; string_pool=&pool;
    screen_ptr(handle,0x28,project); screen_ptr(project,0x10,root);
    screen_ptr(root,0x48,&children); screen_ptr(desc,0x40,root); screen_ptr(desc,0x28,"TimerDesc");
    set_text(desc,newcomer ? "SEARCHING" : "Match Begins In");
    lobby_timer_project=handle;
    original_lobby_countdown=screen_tick;
    memcpy(timer+0x28,&(float){4.f},4);
    if (!newcomer) {
        screen_admit(seat,0,0,0);
        screen_clock(initial,47000);
        ranked_component_seed=screen_seed;
        ranked_component_room=75;
        ranked_component_at=monotonic_ms();
        ranked_component_held=0;
        ranked_component_left=12.01f;
        screen_label(desc,value,"Match Begins In","13");
        ranked_component_at-=1001;
        assert(!runtime_online_mode_ranked_exit_locked()); /* last shown value was 13 */
        ranked_component_at=monotonic_ms();
        ranked_component_left=12.f;
        ranked_component_seed=screen_seed+1;
        assert(!runtime_online_mode_ranked_exit_locked());
        ranked_component_seed=screen_seed;
        ranked_component_room=74; /* another room's timer with the same seed */
        assert(!runtime_online_mode_ranked_exit_locked());
        ranked_component_room=75;
        ranked_component_at-=1001;
        assert(runtime_online_mode_ranked_exit_locked()); /* first input after a stalled tick */
        ranked_component_at=monotonic_ms();
        screen_label(desc,value,"Match Begins In","12");
        ranked_component_at-=1001;
        assert(runtime_online_mode_ranked_exit_locked()); /* stalled native timer */
        ranked_component_at-=15000;
        assert(runtime_online_mode_ranked_exit_locked());
        ranked_component_at=monotonic_ms();
        matchmaking_private_project=1;
        assert(!runtime_online_mode_ranked_exit_locked());
        matchmaking_private_project=0;
        ranked_track_active=1;
        assert(!runtime_online_mode_ranked_exit_locked());
        ranked_track_active=0;
        screen_clock(initial,56000);
        ranked_members_tick();
        lobby_countdown(timer);
        screen_label(desc,value,"Match Begins In","04");
        assert(ticked==1 && !started);
        /* A close can beat the election. Another can arrive after it. */
        if (seat==1) panel_close(project,0);
        if (seat==2) panel_close(project,1);
        if (seat>=3) screen_root_close(1);
        assert(runtime_public_vote_recovering());
        assert(runtime_public_vote_guest_holding());
        screen_copy(pool,"Match Begins In","05");
        if (promoted) connected=NULL;
        screen_admit(0,1,0,promoted);
        assert(runtime_public_vote_keep_screen());
        panel_close(project,seat!=1);
        lobby_countdown(timer);
        screen_label(desc,value,title,label);
        screen_copy(pool,title,label);
        /* Native teardown drops everyone but self. Repeated stale ticks
         * cannot trigger a redraw, erase a survivor or start the race. */
        roster.items=rows+seat; roster.count=1;
        screen_clock(survivors,-1);
        ranked_component_at-=16000; /* no native tick during a long refill */
        screen_copy(pool,title,label);
        ranked_members_tick();
        assert(ranked_members.count==survivors-1 && !strcmp(ranked_members.host,"NextHost"));
        unsigned char row[7][0x30]={{0}},labels[7][0x100]={{0}};
        for (int j=0;j<survivors-1;++j) {
            screen_ptr(row[j],0x10,labels[j]);
            screen_ptr(row[j],0x28,"Waiting on player...");
            set_text(labels[j],"Waiting on player...");
        }
        for (int i=0;i<100;++i) {
            ranked_members_tick();
            for (int j=0;j<survivors-1;++j) {
                ranked_member_label(row[j],1);
                const int id=j+1+(seat<=j+1);
                assert(!strcmp(pointer_at(labels[j],0x30),names[id]));
            }
            memcpy(timer+0x28,&(float){0.f},4);
            lobby_countdown(timer);
            screen_label(desc,value,title,label);
        }
        assert(ticked==1 && !started);
        /* A new row list is allowed to reuse the names immediately,
         * even when no 250 ms expiry interval has elapsed. */
        ranked_rows_replaced();
        for (int j=0;j<survivors-1;++j) {
            set_text(labels[j],"Waiting on player...");
            ranked_member_label(row[j],1);
            const int id=j+1+(seat<=j+1);
            assert(!strcmp(pointer_at(labels[j],0x30),names[id]));
        }
        roster.items=rows+1; roster.count=survivors;
        /* When needed, the newcomer has a reservation but no peer yet. */
        screen_admit(0,1,refill,0);
        ranked_members_tick();
        assert(!ranked_members.count);
        for (int j=0;j<survivors-1;++j) {
            ranked_member_label(row[j],1);
            assert(!strcmp(pointer_at(labels[j],0x30),"Waiting on player..."));
            test_drop(pool,(char *)pointer_at(labels[j],0x30)-16);
        }
    } else {
        screen_admit(seat,1,1,0);
        roster.items=rows+initial;
        roster.count=1;
    }
    lobby_countdown(timer);
    screen_label(desc,value,title,label);
    /* A release invalidates the stale clock. It is still unsafe to start. */
    screen_admit(0,0,refill,0);
    if (!newcomer) {
        roster.items=rows+seat; roster.count=1;
        ranked_members_tick();
        assert(ranked_members.count==survivors-1);
    }
    lobby_countdown(timer);
    assert(!started);
    screen_clock(total,55000);
    roster.items=rows+1;
    roster.count=total;
    lobby_countdown(timer);
    screen_label(desc,value,"Match Begins In","05");
    screen_clock(total,57000);
    lobby_countdown(timer);
    screen_label(desc,value,"Match Begins In","03");
    screen_clock(total,59500);
    lobby_countdown(timer);
    screen_label(desc,value,"Match Begins In","01");
    assert(!started);
    /* A fresh count mismatch must still prevent a solo start. */
    screen_clock(total+1,61600);
    lobby_countdown(timer);
    assert(!started);
    screen_clock(total,61600);
    lobby_countdown(timer);
    screen_label(desc,value,"Match Begins In","00");
    assert(started==1);
    screen_root_close(0);
    assert(!runtime_public_vote_transport_close());
    assert(!runtime_public_vote_recovering());
    test_drop(pool,(char *)pointer_at(desc,0x30)-16);
    test_drop(pool,(char *)pointer_at(value,0x30)-16);
    player_manager=NULL; lobby_timer_project=NULL; string_pool=NULL;
    intern_string=NULL; drop_string=NULL; original_lobby_countdown=NULL;
    online_session=NULL;
    forget_lobby_timer();
    vote_test_reset();
    ranked_members_tick();
}
static int back_removes, back_adds;
static void ABI remove_back_legend(void *project, void *event) {
    int button = -1;
    memcpy(&button,(char *)event+0x18,4);
    assert(project && button==2);
    ++back_removes;
}
static void ABI add_back_legend(void *project,int button,char **label,unsigned char force) {
    assert(project && button==2 && label && !*label && force);
    ++back_adds;
}
static void back_timing(void) {
    struct ranked_back_policy gate={0};
    unsigned char manager[0x100]={0},event[0x20]={0},vtable[0xc0]={0};
    void *mgr=manager,*project=vtable;
    screen_ptr(manager,0xf0,event);
    ProjectEvent dispatch=remove_back_legend;
    memcpy(vtable+0xb0,&dispatch,sizeof dispatch);
    gui_manager=&mgr;
    add_legend=add_back_legend;
    assert(!ranked_back_step(&gate,75,71,1,-1,10)); /* initial wait */
    assert(!ranked_back_step(&gate,75,71,0,13,30));
    ranked_back_legend(&project,ranked_back_step(&gate,75,71,0,12,100));
    assert(back_removes==1 && !back_adds);
    assert(ranked_back_step(&gate,75,71,0,-1,899));
    for (int i=0;i<10000;++i) {
        const int blocked=i==200 ? ranked_back_step(&gate,75,71,0,-1,1100) :
                                   ranked_back_step(&gate,75,71,1,5,900+i);
        assert(blocked);
        ranked_back_legend(&project,blocked);
    }
    assert(back_removes==1 && !back_adds);
    assert(!ranked_back_step(&gate,75,71,1,5,10900));
    assert(!ranked_back_step(&gate,75,71,0,-1,10901));
    ranked_back_legend(&project,0);
    ranked_back_legend(&project,0);
    assert(back_removes==1 && back_adds==1);
    assert(ranked_back_step(&gate,75,71,0,5,11000));
    assert(ranked_back_step(&gate,75,71,1,-1,12000));
    assert(ranked_back_step(&gate,75,71,0,5,13000)); /* early refill */
    assert(ranked_back_step(&gate,75,71,0,1,23000));
    assert(ranked_back_step(&gate,75,71,1,-1,24000)); /* another loss */
    assert(!ranked_back_step(&gate,75,72,1,-1,24001)); /* new ballot */
    assert(ranked_back_step(&gate,75,72,0,12,25000));
    assert(!ranked_back_step(&gate,77,72,1,-1,25001)); /* different room */
    assert(!ranked_back_step(&gate,0,0,0,0,26000));
    assert(ranked_back_step(&gate,80,72,0,12,27000));
    assert(!ranked_back_step(&gate,81,72,0,-1,28000));
    assert(ranked_back_step(&gate,81,72,0,4,29000));
    assert(!ranked_back_step(&gate,81,73,0,-1,30000));
    assert(ranked_back_step(&gate,81,73,0,3,31000));
    assert(ranked_back_step(&gate,81,73,0,-1,45000));
    assert(ranked_back_step(&gate,81,73,1,-1,46000));
    assert(ranked_back_step(&gate,81,73,1,-1,55999));
    assert(!ranked_back_step(&gate,81,73,1,-1,56000));
    puts("PASS Ranked Back stays locked through missing ticks, resets per ballot, returns after 10s waiting");
    add_legend=NULL;
    gui_manager=NULL;
}
static void recovered_screen(void) {
    back_timing();
    for (int seat=1;seat<=4;++seat) exercise_screen(seat,4,4);
    for (int initial=6;initial<=8;++initial)
        for (int seat=1;seat<initial+(initial==6);++seat) exercise_screen(seat,initial,6);
    puts("PASS 5/6 waiting and refill, 7 to 6 and 8 to 7 ready after host change on every seat");
    puts("PASS actual lobby timer, authenticated seats, same track, no Search, five-second resume and gated start");
}

/* The private room's track against BB_NEWER_TRACKS. */
static void newer_track(void) {
    static unsigned char manager[0xe00], settings[0x28];
    void *slot = manager, **was = race_manager;
    const char *map = "octane/t905_custom_map/t905_custom_map", *old = "octane/t906_custom_map/t906_custom_map";
    race_manager = &slot;
    unsetenv("BB_NEWER_TRACKS");
    void *data = settings;
    memcpy(manager + 0xde8, &data, sizeof data);
    memcpy(settings + 0x10, &map, sizeof map);
    assert(!runtime_online_mode_private_newer_track());
    setenv("BB_NEWER_TRACKS", "t904_other,t905_custom_map", 1);
    assert(runtime_online_mode_private_newer_track());
    memcpy(settings + 0x10, &old, sizeof old);
    assert(!runtime_online_mode_private_newer_track());
    setenv("BB_NEWER_TRACKS", "t905_custom_map2,t905_custom", 1);
    memcpy(settings + 0x10, &map, sizeof map);
    assert(!runtime_online_mode_private_newer_track());
    memset(settings, 0, sizeof settings);
    assert(!runtime_online_mode_private_newer_track());
    memset(manager, 0, sizeof manager);
    assert(!runtime_online_mode_private_newer_track());
    unsetenv("BB_NEWER_TRACKS");
    race_manager = was;
}

int main(void) {
    newer_track();
    retained_lobby();
    recovered_ballot();
    recovered_countdown();
    recovered_members();
    full_room_refill();
    recovered_screen();
    const char *doc = "{\"octr_vote_seed\":18446744073709551615,\"update_id\":1}";
    const char *other = "{\"octr_vote_seed\": 12345 }";
    const char *bad[] = {"{}", "{\"octr_vote_seed\":0}", "{\"octr_vote_seed\":-1}",
        "{\"octr_vote_seed\":\"12\"}", "{\"octr_vote_seed\":18446744073709551616}",
        "{\"octr_vote_seed\":4.5}", "{\"octr_vote_seed\":1,\"octr_vote_seed\":2}",
        "{\"other\":{\"octr_vote_seed\":72}}"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        vote_test_document(3, bad[i], 1);
        assert(!runtime_ranked_vote_seed());
    }
    vote_test_document(3, doc, 0);
    assert(!runtime_ranked_vote_seed());
    for (int i = 0; i < 42; ++i) {
        snprintf(ids[i], sizeof ids[i], "test_map_%02d", i);
        maps[i].name = ids[i];
        maps[i].weight = i == 0 ? 0 : i >= 40 ? 3 : 1;
    }
    int host[3], promoted[3], rebound[3], fresh[3];
    vote_test_document(3, doc, 1);
    assert(runtime_ranked_vote_seed() == UINT64_MAX);
    draw(0, host);
    vote_test_reset();
    assert(!runtime_ranked_vote_seed());
    vote_test_document(3, doc, 1); /* guest sees the document, no local pick */
    vote_test_document(3, "{\"update_id\":2,\"octr_vote_seed\":18446744073709551615}", 1);
    draw(1, promoted);
    assert(!memcmp(host, promoted, sizeof host));
    vote_test_reset();
    vote_test_document(3, doc, 1);
    draw(0, rebound);
    assert(!memcmp(host, rebound, sizeof host));
    finish_ranked_vote();
    vote_test_document(3, doc, 1);
    unsigned char *one[] = {(unsigned char *)&maps[1]};
    assert(ranked_shared_pick(one, 1, runtime_ranked_vote_seed()) < 0);
    vote_test_document(3, other, 1); /* same lobby, next race */
    assert(runtime_ranked_vote_seed() == 12345);
    draw(1, fresh);
    assert(memcmp(host, fresh, sizeof host));
    vote_test_document(77, "{}", 1);
    assert(!runtime_ranked_vote_seed());
    assert(ranked_shared_pick(one, 1, 0) < 0);
    assert(ranked_shared_pick(one, 257, 99) < 0);
    unsigned char *pair[] = {(unsigned char *)&maps[1], (unsigned char *)&maps[40]};
    int weighted = 0;
    for (uint64_t s = 1; s <= 10000; ++s) weighted += ranked_shared_pick(pair, 2, s);
    assert(weighted > 7200 && weighted < 7800);
    printf("PASS shared Ranked draw, reordered host, rebind, new race, legacy fallback, 3:1 weights (%d/10000)\n", weighted);
    return 0;
}
