/* cc -std=c11 -O2 -Wall -Wextra -Werror -ffunction-sections -fdata-sections
 * -Isrc tests/test_online_race_transition.c -Wl,--gc-sections -lm -o out/online-race-transition-test */
#define _GNU_SOURCE
#include <assert.h>
#include "../src/runtime_online_mode.c"
int runtime_time_thousandths = 1;
int runtime_crossworld_sheltered(void *kart) { (void)kart; return 0; }
int runtime_host_readable(const void *p, size_t n) { return p && n; }
void runtime_ttrun_focus(unsigned long long pid, const char *name, float seconds) { (void)pid; (void)name; (void)seconds; }
void runtime_ranked_speed_set(int on) { (void)on; }
int runtime_ttrun_legend(const char **cross, const char **triangle, unsigned *turn) { (void)cross; (void)triangle; (void)turn; return 0; }

static int public_match;
static int hits, clocks;
static int ABI live_hit(unsigned char *c,unsigned k,void **s,unsigned char flags) { (void)c; (void)k; (void)s; (void)flags; ++hits; return 0; }
static void ABI live_clock(unsigned char *c,unsigned char *t,void *e) { (void)c; (void)t; (void)e; ++clocks; }
int runtime_public_match_active(void) { return public_match; }
static int driving;
int runtime_replay_race_active(void) { return driving; }
static int ranked_match;
int runtime_ranked_active(void) { return ranked_match; }
static int ranked_itemless;
int runtime_public_itemless_active(void) { return ranked_itemless; }
static int found_room;
int runtime_public_found_room(void) { return found_room; }
int runtime_speed_race_active(void) { return 0; }
static const char *test_level;
const char *rr_current_level(void) { return test_level; }
static unsigned char test_state[0x148];
static void *ABI race_state(void) { return test_state; }
static int ABI race_state_kind(int state) { return state == 16; }

static int choice_calls, choice_clears;
static void ABI clear_choices(unsigned char *names) { *(int *)(names+12)=0; ++choice_clears; }
static void ABI append_choices(void *lobby, void *event) {
    assert(event==(void *)1);
    unsigned char *names=pointer_at(lobby,0x48), *modes=pointer_at(lobby,0x50);
    assert(!*(int *)(names+12) && !*(int *)(modes+12));
    *(int *)(names+12)+=3;*(int *)(modes+12)+=3;++choice_calls;
}
static void test_map_choices_replace_previous_room(void) {
    unsigned char lobby[0x58]={0},names[0x28]={0},modes[0x28]={0};
    *(void **)(lobby+0x48)=names;*(void **)(lobby+0x50)=modes;
    original_map_choices=append_choices;clear_map_choice_names=clear_choices;
    found_room=1;
    for(int i=0;i<3;++i) {
        receive_map_choices(lobby,(void *)1);
        assert(*(int *)(names+12)==3 && *(int *)(modes+12)==3);
    }
    assert(choice_calls==3 && choice_clears==3);
    found_room=0;
    receive_map_choices(lobby,(void *)1);
    assert(choice_calls==3 && choice_clears==3);
}

static void test_menu_is_not_race(void) {
    network_state= race_state;network_race=race_state_kind;
    *(int *)(test_state+0x144)=16;
    test_level="octane\\Octane_StartScreen\\Octane_StartScreen";
    assert(!runtime_online_mode_race_running());
    test_level="octane/octane_onlinelobby/octane_onlinelobby";
    assert(!runtime_online_mode_race_running());
    test_level="octane/t232_clockwork_wumpa/t232_clockwork_wumpa";
    assert(runtime_online_mode_race_running());
    *(int *)(test_state+0x144)=8;
    assert(!runtime_online_mode_race_running());
    network_state=NULL;network_race=NULL;test_level=NULL;
}

/* Room 63: the new host had the winner behind the last finisher, whose time had not arrived here. */
static void test_unknown_time_is_no_barrier(void) {
    enum { N=7 };
    unsigned char manager[0x40]={0},list[0x28]={0},settings[0x30]={0},event[0x40]={0};
    unsigned char racers[N][0x170]={{0}},players[N][0xd0]={{0}},handles[N][0x30]={{0}},laps[N][0x28]={{0}};
    void *items[N],*manager_ptr=manager;
    unsigned char *settings_ptr=settings;
    const int last[N]={1600863,1617472,1638049,1707191,0,1534517,0};
    int times[N][3];
    *(void **)(manager+0x10)=list;*(int *)(list+12)=N;*(void ***)(list+0x20)=items;
    *(int *)(settings+12)=3;racer_manager=&manager_ptr;race_settings=&settings_ptr;
    for(int i=0;i<N;++i) {
        items[i]=racers[i];times[i][0]=300000;times[i][1]=600000;times[i][2]=last[i];
        *(void **)(racers[i]+0x10)=handles[i];*(void **)(handles[i]+0x28)=players[i];
        *(int *)(players[i]+0xc8)=i+10;*(uint64_t *)(players[i]+0xa8)=i+100;
        *(void **)(racers[i]+0x90)=laps[i];*(int *)(laps[i]+12)=3;
        *(void **)(laps[i]+0x20)=times[i];*(int *)(event+0x20+i*4)=i+10;
    }
    public_match=ranked_match=1;
    const int wanted[2][N]={{15,10,11,12,13,14,16},{15,10,11,12,13,14,16}};
    for(int known=0;known<2;++known) {
        times[4][2]=known ? 1778346 : 0;    /* with or without the last finisher's time: the same places */
        assert(capture_finish_order(event));
        for(int i=0;i<N;++i) assert(finish_order[i].id==wanted[known][i]);
    }
    racer_manager=NULL;race_settings=NULL;finish_order_count=0;public_match=ranked_match=0;
    puts("a finish time still on its way does not hold back a faster racer: OK");
}

static void test_partial_finish_times(void) {
    unsigned char manager[0x40]={0},list[0x28]={0},settings[0x30]={0},event[0x40]={0};
    unsigned char racers[2][0x170]={{0}},players[2][0xd0]={{0}},handles[2][0x30]={{0}},laps[2][0x28]={{0}};
    void *items[]={racers[0],racers[1]},*manager_ptr=manager;
    unsigned char *settings_ptr=settings;
    int times[2][3]={{100,200,0},{110,210,310}};
    *(void **)(manager+0x10)=list;*(int *)(list+12)=2;*(void ***)(list+0x20)=items;
    *(int *)(settings+12)=3;racer_manager=&manager_ptr;race_settings=&settings_ptr;
    for(int i=0;i<2;++i) {
        *(void **)(racers[i]+0x10)=handles[i];*(void **)(handles[i]+0x28)=players[i];
        *(int *)(players[i]+0xc8)=i+10;*(uint64_t *)(players[i]+0xa8)=i+100;
        *(void **)(racers[i]+0x90)=laps[i];*(int *)(laps[i]+12)=3;
        *(void **)(laps[i]+0x20)=times[i];*(int *)(event+0x20+i*4)=i+10;
    }
    for(int mode=0;mode<2;++mode) {
        public_match=1;ranked_match=mode;
        /* Missing winner timestamp must not promote second place on this client. */
        assert(capture_finish_order(event));
        assert(finish_order[0].id==10 && finish_order[1].id==11);
        racers[1][0x8c]=1;
        *(int *)(racers[1]+0x6c)=0;
        synchronize_finish_time(racers[1]);
        assert(*(int *)(racers[1]+0x6c)==310);
        racers[0][0x8c]=1;
        synchronize_finish_time(racers[0]);
        assert(*(int *)(racers[0]+0x6c)==0); /* An incomplete lap record stays unknown. */
    }
    times[0][2]=300;
    synchronize_finish_time(racers[0]);
    assert(*(int *)(racers[0]+0x6c)==300); /* Late remote lap repairs the displayed time. */
    times[0][2]=400;
    assert(capture_finish_order(event));
    assert(finish_order[0].id==11); /* Complete timestamps still correct late finish messages. */
    private_cup_race_active=1;
    assert(capture_finish_order(event));
    assert(finish_order[0].id==10); /* CUP awards retain the host permutation. */
    private_cup_race_active=0;
    racers[1][0x8c]=0;*(int *)(racers[1]+0x6c)=0;
    synchronize_finish_time(racers[1]);
    assert(*(int *)(racers[1]+0x6c)==0 && !racers[1][0x8c]);
    racer_manager=NULL;race_settings=NULL;finish_order_count=0;public_match=ranked_match=0;
}

static void test_ranked_intro(void) {
    unsigned char manager[0xa8] = {0}, replacement[0xa8] = {0};
    unsigned char *current = manager;
    cutscene_manager = &current;
    ranked_track_active = 1;
    ranked_match = 0;
    ranked_intro_skip();
    assert(manager[0x7a] == 0);
    ranked_match = 1;
    ranked_intro_skip();
    assert(manager[0x7a] == 1);
    ranked_intro_skip();
    ranked_track_active = 0;
    ranked_intro_skip();
    assert(manager[0x7a] == 0 && !ranked_cutscene_owner);
    /* Preserve an existing skip request; restore on cancellation too. */
    manager[0x7a] = 1;ranked_track_active = 1;
    ranked_intro_skip();
    ranked_match = 0;ranked_intro_skip();
    assert(manager[0x7a] == 1 && !ranked_cutscene_owner);
    ranked_match = 1;ranked_intro_skip();
    current = replacement;ranked_intro_skip();
    assert(replacement[0x7a] == 1);
    ranked_track_active = 0;ranked_intro_skip();
    assert(replacement[0x7a] == 0);
    current = NULL;ranked_track_active = 1;ranked_intro_skip();
    assert(!ranked_cutscene_owner);
    cutscene_manager = NULL;ranked_track_active = ranked_match = 0;
}

static void test_departed_race_identity(void) {
    unsigned char manager[0x40]={0},list[0x28]={0},settings[0x30]={0},event[0x40]={0};
    unsigned char racers[8][0x170]={{0}},players[8][0xd0]={{0}},handles[8][0x30]={{0}},laps[8][0x28]={{0}};
    void *items[8],*manager_ptr=manager;
    unsigned char *settings_ptr=settings;
    char names[8][32];int times[8][3];
    *(void **)(manager+0x10)=list;*(void ***)(list+0x20)=items;
    *(int *)(settings+12)=3;racer_manager=&manager_ptr;race_settings=&settings_ptr;
    public_match=ranked_match=1;
    for (int count=2;count<=8;++count) for (int departed=0;departed<count;++departed) {
        race_identity_count=ranked_report_count=finish_order_count=0;
        *(int *)(list+12)=count;
        for (int i=0;i<count;++i) {
            memset(racers[i],0,sizeof racers[i]);memset(players[i],0,sizeof players[i]);
            items[i]=racers[i];snprintf(names[i],sizeof names[i],"Player%d",i);
            *(void **)(racers[i]+0x10)=handles[i];*(void **)(handles[i]+0x28)=players[i];
            *(void **)(players[i]+0x68)=names[i];
            *(int *)(players[i]+0xc8)=i;*(uint64_t *)(players[i]+0xa8)=100+i;
            *(void **)(racers[i]+0x90)=laps[i];*(int *)(laps[i]+12)=3;
            *(void **)(laps[i]+0x20)=times[i];
            times[i][0]=100+i;times[i][1]=200+i;times[i][2]=300+i;
            *(int *)(event+0x20+i*4)=i;
            racers[i][0xb0]=i==(departed+1)%count;
        }
        /* Native placement initially exposes only the local racer; remote racers arrive later. */
        *(int *)(list+12)=1;snapshot_race_identity();assert(race_identity_count==1);
        for (int arrived=2;arrived<=count;++arrived) {
            *(int *)(list+12)=arrived;snapshot_race_identity();
            assert(race_identity_count==arrived);
        }
        snapshot_race_identity();assert(race_identity_count==count);
        for(int i=0;i<count;++i) racers[i][0xb0]=1; /* Rehost grants simulation ownership, not local identity. */
        /* Any slot may be a departing host or guest. Its AI later finishes, but the human did not. */
        times[departed][2]=0;
        runtime_online_mode_racer_left(100+departed);
        unsigned char entity[0x40]={0}, entity_handle[0x30]={0};
        *(void **)(entity_handle+0x28)=entity;*(void **)(racers[departed]+0x20)=entity_handle;
        assert(runtime_online_mode_departed_kart(entity));
        unsigned char damage[0x40]={0};
        original_kart_damage=live_hit;original_clock_target=live_clock;
        hits=clocks=0;
        *(void **)(damage+0x18)=entity;
        assert(kart_damage(damage,1,NULL,0)==1);
        clock_target(damage,entity,NULL);
        assert(!hits && !clocks);
        *(void **)(damage+0x18)=players[departed];
        assert(kart_damage(damage,1,NULL,0)==0);
        clock_target(damage,players[departed],NULL);
        assert(hits==1 && clocks==1);
        assert(!runtime_online_mode_departed_kart(players[departed]));
        public_match=0;assert(!runtime_online_mode_departed_kart(entity));public_match=1;
        *(void **)(racers[departed]+0x10)=NULL;
        times[departed][2]=600;racers[departed][0x8c]=1;
        runtime_online_mode_racer_left(100+departed);
        assert(capture_finish_order(event));
        assert(ranked_report_count==count && finish_order[count-1].online_id==(uint64_t)(100+departed));
        int selves=0;
        for (int i=0;i<count;++i) {
            struct runtime_ranked_racer *r=&ranked_report[i];selves+=r->self;
            if (!strcmp(r->name,names[departed])) {
                assert(r->dc && !r->finished && !r->time && r->pos==count);
            } else assert(!r->dc && r->finished && r->time>0);
        }
        assert(selves==1);
        /* Multiple departures keep every original participant and completed human lap evidence. */
        for (int i=0;i<count;++i) if (i!=departed && !race_identity[i].report.self) {
            runtime_online_mode_racer_left(100+i);
            *(void **)(racers[i]+0x10)=NULL;
        }
        assert(capture_finish_order(event) && ranked_report_count==count);
        for(int i=0;i<count;++i) if (ranked_report[i].dc && ranked_report[i].finished)
            assert(ranked_report[i].time>=300 && ranked_report[i].time<308);
        /* A malformed host permutation still cannot masquerade as a validated result. */
        *(int *)(event+0x24)=*(int *)(event+0x20);
        assert(!capture_finish_order(event));
    }
    race_identity_count=0;
    assert(!saved_race_identity(racers[0]));
    public_match=ranked_match=0;ranked_report_count=finish_order_count=0;
    racer_manager=NULL;race_settings=NULL;
}

static void test_verified_guest_returns(void) {
    unsigned char manager[0x20]={0},list[0x28]={0},settings[0x30]={0},event[0x40]={0};
    unsigned char racers[3][0x170]={{0}},players[3][0xf8]={{0}},entities[3][0x40]={{0}},laps[3][0x28]={{0}};
    void *ph[3][6]={{0}},*eh[3][6]={{0}},*items[]={racers[0],racers[1],racers[2]},*root=manager;
    int times[3][3]={{100,200,0},{110,210,0},{90,190,290}};
    unsigned char *settings_ptr=settings;
    const char *names[]={"Departed","Returning","Local"};
    racer_manager=&root; race_settings=&settings_ptr;
    public_match=ranked_match=driving=1;
    race_identity_count=ranked_report_count=finish_order_count=0;
    *(void **)(manager+0x10)=list; *(int *)(list+12)=3; *(void ***)(list+0x20)=items;
    *(int *)(settings+12)=3;
    for (int i=0;i<3;++i) {
        ph[i][5]=players[i]; eh[i][5]=entities[i];
        *(void **)(racers[i]+0x10)=ph[i]; *(void **)(racers[i]+0x20)=eh[i];
        *(const char **)(players[i]+0x68)=names[i];
        *(uint64_t *)(players[i]+0xa8)=100+i; *(int *)(players[i]+0xc8)=i;
        *(unsigned *)(players[i]+0x20)=i==2 ? 0 : 8; racers[i][0xb0]=i==2;
        *(void **)(racers[i]+0x90)=laps[i]; *(int *)(laps[i]+12)=3;
        *(void **)(laps[i]+0x20)=times[i]; *(int *)(event+0x20+i*4)=i;
    }
    snapshot_race_identity();
    runtime_online_mode_racer_left(100);
    runtime_online_mode_racer_left(101);
    players[0][0xe8]=players[1][0xe8]=players[1][0xe9]=1;
    racers[0][0xb0]=racers[1][0xb0]=1; /* native takeover while rebinding */
    assert(runtime_online_mode_departed_kart(entities[1]) && race_identity[1].report.stamps[1]==210);
    assert(!runtime_online_mode_racer_rejoined(101,racers[0]));
    assert(!runtime_online_mode_racer_rejoined(100,racers[1]));
    assert(!runtime_online_mode_racer_rejoined(0,racers[1]));
    assert(!runtime_online_mode_racer_rejoined(101,NULL));
    public_match=0; assert(!runtime_online_mode_racer_rejoined(101,racers[1])); public_match=1;
    driving=0; assert(!runtime_online_mode_racer_rejoined(101,racers[1])); driving=1;
    items[1]=NULL; assert(!runtime_online_mode_racer_rejoined(101,racers[1])); items[1]=racers[1];
    ph[1][5]=NULL; assert(!runtime_online_mode_racer_rejoined(101,racers[1])); ph[1][5]=players[1];
    ph[1][5]=players[0]; assert(!runtime_online_mode_racer_rejoined(101,racers[1])); ph[1][5]=players[1];
    *(unsigned *)(players[1]+0x20)=0;
    assert(!runtime_online_mode_racer_rejoined(101,racers[1]));
    *(unsigned *)(players[1]+0x20)=8;
    players[2][0xe8]=1; *(unsigned *)(players[2]+0x20)=8;
    assert(!runtime_online_mode_racer_rejoined(102,racers[2]) && players[2][0xe8]);
    players[2][0xe8]=0; *(unsigned *)(players[2]+0x20)=0;
    assert(players[1][0xe8] && race_identity[1].report.dc);
    assert(racers[0][0xb0] && racers[1][0xb0] && racers[2][0xb0]);
    assert(runtime_online_mode_racer_rejoined(101,racers[1]));
    assert(racers[0][0xb0] && !racers[1][0xb0] && racers[2][0xb0]);
    assert(!players[1][0xe8] && players[1][0xe9] && !runtime_online_mode_departed_kart(entities[1]));
    struct runtime_ranked_racer *r=&race_identity[1].report;
    assert(!r->dc && !r->laps && !r->time && !r->finished && !r->self && !strcmp(r->name,"Returning"));
    for (int i=0;i<7;++i) assert(!r->stamps[i]);
    assert(!runtime_online_mode_racer_rejoined(101,racers[1]));
    /* Late native ownership change alone. No drop, no replacement of lap evidence. */
    racers[1][0xb0]=1;
    items[0]=racers[1];
    assert(!runtime_online_mode_racer_rejoined(101,racers[1]) && racers[1][0xb0]);
    items[0]=racers[0];
    assert(runtime_online_mode_racer_rejoined(101,racers[1]));
    assert(!racers[1][0xb0] && !r->self && !r->dc && !players[1][0xe8] && players[1][0xe9]);
    assert(*(void **)(racers[1]+0x90)==laps[1] && *(int *)(laps[1]+12)==3 &&
           *(void **)(laps[1]+0x20)==times[1] && times[1][0]==110 && times[1][1]==210 && !times[1][2]);
    assert(!runtime_online_mode_racer_rejoined(101,racers[1]));
    /* A late native drop, a client-only DC and a complete second drop are repairable. */
    players[1][0xe8]=1; assert(runtime_online_mode_racer_rejoined(101,racers[1]));
    runtime_online_mode_racer_left(101); assert(runtime_online_mode_racer_rejoined(101,racers[1]));
    times[1][2]=310; runtime_online_mode_racer_left(101); players[1][0xe8]=1;
    assert(r->finished && r->time==310 && runtime_online_mode_racer_rejoined(101,racers[1]));
    assert(!r->time && !r->finished && !r->dc);
    assert(players[0][0xe8] && runtime_online_mode_departed_kart(entities[0]));
    times[1][2]=315;
    assert(capture_finish_order(event) && ranked_report_count==3);
    assert(!strcmp(ranked_report[1].name,"Returning") && ranked_report[1].time==315 &&
        !ranked_report[1].dc && !ranked_report[1].self && ranked_report[1].finished);
    assert(ranked_report[2].dc && !runtime_online_mode_racer_rejoined(100,racers[0]));
    assert(ranked_report[2].dc && players[0][0xe8] && race_identity[0].report.dc && racers[0][0xb0]);
    racers[1][0xb0]=1;
    assert(!runtime_online_mode_racer_rejoined(101,racers[1]) && racers[1][0xb0]);
    race_identity_count=ranked_report_count=finish_order_count=0;
    racer_manager=NULL; race_settings=NULL; public_match=ranked_match=driving=0;
    puts("verified race rejoin repairs remote ownership and stale DC only for the returning human: OK");
}

static void test_native_ai_survives_rehost(void) {
    unsigned char manager[0x20]={0},list[0x28]={0};
    unsigned char racers[3][0x170]={{0}},players[3][0xd0]={{0}};
    unsigned char player_handles[3][0x30]={{0}},entity_handles[3][0x30]={{0}},entities[3][0x40]={{0}};
    void *items[]={racers[0],racers[1],racers[2]},*manager_ptr=manager;
    racer_manager=&manager_ptr;public_match=1;race_identity_count=0;
    *(void **)(manager+0x10)=list;*(void ***)(list+0x20)=items;*(int *)(list+12)=3;
    for(int i=0;i<3;++i) {
        *(void **)(racers[i]+0x20)=entity_handles[i];*(void **)(entity_handles[i]+0x28)=entities[i];
        if(i==1) continue; /* Matchmaking AI has no human player handle. */
        *(void **)(racers[i]+0x10)=player_handles[i];*(void **)(player_handles[i]+0x28)=players[i];
        *(void **)(players[i]+0x68)=i==0 ? "Departed" : "Survivor";
        *(uint64_t *)(players[i]+0xa8)=100+i;*(int *)(players[i]+0xc8)=i;
    }
    snapshot_race_identity();assert(race_identity_count==2);
    runtime_online_mode_racer_left(100);
    *(void **)(racers[0]+0x10)=NULL; /* Former human now driven by AI. */
    driving=1;
    racers[0][0xb0]=racers[1][0xb0]=1;
    assert(!runtime_online_mode_racer_rejoined(100,racers[0]) && racers[0][0xb0]);
    assert(!runtime_online_mode_racer_rejoined(101,racers[1]) && racers[1][0xb0]);
    driving=0;
    for(int rehost=0;rehost<3;++rehost) {
        snapshot_race_identity();runtime_online_mode_racer_left(100);
        assert(runtime_online_mode_departed_kart(entities[0]));
        assert(!runtime_online_mode_departed_kart(entities[1])); /* Even with the same AI slot 0. */
        assert(!runtime_online_mode_departed_kart(entities[2]));
    }
    race_identity_count=0;
    assert(!runtime_online_mode_departed_kart(entities[0])); /* Next race clears the departure. */
    racer_manager=NULL;public_match=0;
}

static uintptr_t ABI apply_grid_map(unsigned char *settings) { return (uintptr_t)settings; }
static uintptr_t ABI apply_grid_laps(void *context, void *pins) { (void)pins; return (uintptr_t)context; }
static void ABI apply_grid_settings(unsigned char *event) { (void)event; }

static void test_ranked_grid_before_load(void) {
    unsigned char settings[0x40]={0},event[0x50]={0}, *current=settings;
    race_settings=&current;
    original_map_race_settings=apply_grid_map;
    original_set_laps=apply_grid_laps;
    receive_race_settings=apply_grid_settings;
    ranked_match=1;
    for (int mode=0;mode<2;++mode) for (int humans=2;humans<=8;++humans) {
        ranked_itemless=mode;
        settings[0x10]=1;
        *(int *)(settings+12)=7;
        int reserved=0;
        for (int slot=humans;slot<8;++slot) {
            /* Re-entering customization can run setters between grid packets. */
            map_ranked_race_settings(settings);
            set_ranked_laps(settings,NULL);
            collision_settings_received(event);
            int capacity=settings[0x10] ? 8-humans : 0;
            if (reserved>=capacity) reserved=0;
            ++reserved;
        }
        assert(reserved==8-humans && settings[0x10]==1 && !ranked_settings_owner);
        ranked_race_rules(1);
        assert(!settings[0x10] && *(int *)(settings+12)==(mode ? 3 : 5));
        settings[0x10]=1;
        collision_settings_received(event);
        assert(!settings[0x10]);
        ranked_race_rules(0);
        map_ranked_race_settings(settings);
        assert(settings[0x10] && *(int *)(settings+12)==7);
    }
    ranked_match=ranked_itemless=0;
    race_settings=NULL;
}

static void test_missing_time_display(void) {
    unsigned char racer[0x170]={0}, list[0x28]={0}, settings[0x40]={0}, *current=settings;
    int stamps[]={331854,650000,960000,1295000,1607113,1607114};
    struct RaceIdentity s={.key={.human=1,.online_id=1844186030},.racer=racer};
    struct runtime_ranked_result r={.finish_count=2,.finishes={{1826982285,1734278},{1844186030,1607113}}};
    race_settings=&current;
    *(int *)(settings+12)=5;
    *(void **)(racer+0x90)=list;
    *(void **)(list+0x20)=stamps;
    *(int *)(list+12)=1;
    char text[16];
    assert(ranked_finish_text(&s,&r,text) && !strcmp(text,"3:16:180"));
    assert(*(int *)(list+12)==1 && !s.report.finished && !s.report.time);
    s.key.online_id=1826982285;
    assert(ranked_finish_text(&s,&r,text) && !strcmp(text,"3:31:703"));
    s.report.self=1;
    assert(!ranked_finish_text(&s,&r,text));
    s.report.self=0; s.report.dc=1;
    assert(!ranked_finish_text(&s,&r,text));
    s.report.dc=0; s.key.online_id=12345;
    assert(!ranked_finish_text(&s,&r,text));
    s.key.online_id=1844186030; *(int *)(list+12)=5;
    assert(!ranked_finish_text(&s,&r,text));
    ranked_track_active=1;
    assert(lap_finish_stamp(racer,NULL,NULL)==1607113);
    *(int *)(list+12)=6;
    assert(!lap_finish_stamp(racer,NULL,NULL));
    *(int *)(list+12)=5; stamps[3]=stamps[2];
    assert(!lap_finish_stamp(racer,NULL,NULL));
    ranked_track_active=0;
    race_settings=NULL;
}

static struct runtime_ranked_result ui_result;
int runtime_ranked_result_copy(struct runtime_ranked_result *out) {
    *out=ui_result; return out->ready;
}
const char *runtime_text(const char *text) { return text; }
static char *ABI fixture_intern(void *pool,const char *text) {
    (void)pool;
    char *mem=calloc(1,16+strlen(text)+1);
    assert(mem);
    return strcpy(mem+16,text);
}
static void ABI fixture_release(void *pool,void *mem) { (void)pool; free(mem); }

static void check_result_row(struct RaceIdentity *s,int tick) {
    unsigned char row[0x100]={0},label[0x60]={0};
    void *pool=label;
    string_pool=&pool;
    intern_string=fixture_intern;
    drop_string=fixture_release;
    *(void **)(row+0xb0)=label;
    ranked_report_count=3;
    set_text(label,"-:--:--");
    ui_result=(struct runtime_ranked_result){0};
    refresh_ranked_finish(row,s);
    assert(!strcmp(pointer_at(label,0x30),"-:--:--"));
    ui_result.finish_count=1;
    ui_result.finishes[0].pid=s->key.online_id;
    ui_result.finishes[0].ticks=tick;
    refresh_ranked_finish(row,s);
    char expected[16];
    format_split_time(tick,expected);
    assert(!strcmp(pointer_at(label,0x30),expected));
    assert(!split_finish(s,NULL,NULL));
    ui_result.finish_count=0;
    refresh_ranked_finish(row,s);
    assert(!strcmp(pointer_at(label,0x30),"-:--:--"));
    fixture_release(pool,(unsigned char *)pointer_at(label,0x30)-16);
    string_pool=NULL; ranked_report_count=0;
}

static int sent_laps, continued, last_tick;
static float test_clock;
float rr_race_clock(void) { return test_clock; }
int runtime_ranked_session(uint64_t *room,int *mode) {
    *room=34; *mode=ranked_itemless; return ranked_match;
}
uint64_t runtime_ranked_vote_seed(void) { return 982; }
int runtime_public_vote_result(uint64_t seed,const char *observed,int type,char name[256],int *mode) {
    (void)seed;(void)observed;(void)type;(void)name;(void)mode;
    return 0;
}
int runtime_public_lap_submit(uint64_t room,uint64_t seed,const int *ticks,int count) {
    assert(room==34 && seed==982 && count==sent_laps+1);
    sent_laps=count; last_tick=ticks[count-1];
    return 1;
}
int runtime_elimination_confirm_remote(unsigned char *racer) {
    assert(!racer[0xb0] && !racer[0x8c]);
    racer[0x8c]=1; ++continued; return 1;
}

static void test_migrated_splits(void) {
    /* Room 34, three independent observations at the same fourth crossing.
     * The fifth value here is synthetic and tests a later, real finish. */
    const int ticks[5]={425799,832394,1222465,1562298,1945723};
    for (int size=4;size<=8;++size) for (int mode=0;mode<=1;++mode) {
        unsigned char manager[0x20]={0},list[0x28]={0},settings[0x30]={0};
        unsigned char kart[8][0x170]={{0}},player[8][0xf8]={{0}},laps[8][0x28]={{0}};
        int t[8][8]={{0}};
        void *ph[8][6]={{0}},*items[8]={0},*root=manager;
        unsigned char *settings_ptr=settings;
        const int required=mode?3:5, before=required-1;
        racer_manager=&root; race_settings=&settings_ptr;
        public_match=ranked_match=driving=ranked_track_active=1;
        ranked_itemless=mode;
        migrated_seed=0;
        race_identity_count=ranked_report_count=finish_order_count=sent_laps=continued=0;
        *(void **)(manager+0x10)=list; *(int *)(list+12)=size; *(void ***)(list+0x20)=items;
        *(int *)(settings+12)=required;
        for (int i=0;i<size;++i) {
            items[i]=kart[i]; ph[i][5]=player[i];
            *(void **)(kart[i]+0x10)=ph[i]; *(const char **)(player[i]+0x68)="test";
            *(uint64_t *)(player[i]+0xa8)=100+i; *(int *)(player[i]+0xc8)=i;
            *(unsigned *)(player[i]+0x20)=i ? 8 : 0; kart[i][0xb0]=!i;
            *(void **)(kart[i]+0x90)=laps[i]; *(void **)(laps[i]+0x20)=t[i];
            *(int *)(kart[i]+0x4c)=1;
        }
        snapshot_race_identity();
        assert(race_identity_count==size);
        struct RaceIdentity *me=race_identity, *other=race_identity+1;
        test_clock=(float)ticks[before-1]/8192.0f+1;
        runtime_online_lap_sync(34,983,101,ticks,2);
        runtime_online_lap_sync(33,982,101,ticks,2);
        runtime_online_lap_sync(34,982,200,ticks,2);
        runtime_online_lap_sync(34,982,101,(int[]){12345,12345},2);
        runtime_online_lap_sync(34,982,101,(int[]){3000000},1);
        assert(!migrated_seed);
        for (int i=0;i<before;++i) {
            *(int *)(kart[0]+0x4c)=i+2;
            *(int *)(kart[0]+0x98)=ticks[i];
            capture_local_split(me,i+1);
            capture_local_split(me,i+1);
            ranked_match=0;
            publish_pending_split();
            assert(pending_driver==me && sent_laps==i);
            ranked_match=1;
            publish_pending_split();
            assert(last_tick==ticks[i] && sent_laps==i+1);
        }
        runtime_online_lap_sync(34,982,100,ticks,before);
        runtime_online_lap_sync(34,982,101,ticks,before);
        assert(migrated_seed==982 && *(int *)(kart[1]+0x4c)==required);
        /* The native receive handler already incremented the counter. */
        memcpy(t[1],ticks,sizeof(int)*before);
        t[1][before]=ticks[before-1]+932;
        *(int *)(laps[1]+12)=required;
        *(int *)(kart[1]+0x4c)=required+1;
        assert(runtime_online_hold_crossing(kart[1],required+1,1));
        assert(*(int *)(laps[1]+12)==before && *(int *)(kart[1]+0x4c)==required);
        assert(!continued && !split_finish(other,NULL,NULL));
        t[1][before]=ticks[before-1]+20000;
        *(int *)(laps[1]+12)=required;
        *(int *)(kart[1]+0x4c)=required+1;
        assert(runtime_online_hold_crossing(kart[1],required+1,1));
        assert(!split_finish(other,NULL,NULL) && !continued);
        kart[1][0x8c]=1;
        synchronize_finish_time(kart[1]);
        assert(!*(int *)(kart[1]+0x6c));
        kart[1][0x8c]=0;
        runtime_online_lap_sync(34,982,101,ticks,required);
        assert(!continued); /* Future timestamp. */
        test_clock=250;
        int changed[5]; memcpy(changed,ticks,sizeof ticks); ++changed[0];
        runtime_online_lap_sync(34,982,101,changed,required);
        assert(!continued);
        /* Actual final stamp seen here before the confirming heartbeat. */
        t[1][required]=ticks[required-1]; *(int *)(laps[1]+12)=required+1;
        *(int *)(kart[1]+0x4c)=required+2;
        assert(runtime_online_hold_crossing(kart[1],required+2,1));
        runtime_online_lap_sync(34,982,101,ticks,required);
        runtime_online_lap_sync(34,982,101,ticks,required);
        assert(continued==1 && split_finish(other,NULL,NULL)==ticks[required-1]);
        synchronize_finish_time(kart[1]);
        assert(*(int *)(kart[1]+0x6c)==ticks[required-1]);
        /* Guest lost the last native packet. Recovery must not vote its echo. */
        runtime_online_lap_sync(34,982,102,ticks,required);
        assert(continued==2 && !split_finish(race_identity+2,NULL,NULL));
        check_result_row(race_identity+2,ticks[required-1]);
        assert(!*(int *)(laps[2]+12));
        t[2][0]=ticks[required-1]; *(int *)(laps[2]+12)=1;
        *(int *)(kart[2]+0x4c)=required+2;
        assert(runtime_online_hold_crossing(kart[2],required+2,1));
        assert(split_finish(race_identity+2,NULL,NULL)==ticks[required-1]);
        /* Ownership and roster changes fail closed. */
        race_identity[3].report.dc=1;
        runtime_online_lap_sync(34,982,103,ticks,required);
        race_identity[3].report.dc=0;
        *(uint64_t *)(player[3]+0xa8)=404;
        runtime_online_lap_sync(34,982,103,ticks,required);
        *(uint64_t *)(player[3]+0xa8)=103;
        items[3]=NULL;
        runtime_online_lap_sync(34,982,103,ticks,required);
        items[3]=kart[3];
        assert(continued==2);
        /* A valid driver sequence survives a missing native list. */
        *(int *)(kart[0]+0x4c)=required+1;
        *(int *)(kart[0]+0x98)=ticks[required-1];
        capture_local_split(me,required);
        publish_pending_split();
        int n=0, recovered[7]={0};
        assert(split_finish(me,&n,recovered)==ticks[required-1] && n==required);
        assert(!memcmp(recovered,ticks,(size_t)required*sizeof(int)));
        assert(sent_laps==required && !runtime_online_hold_crossing(kart[0],required+1,0));
        finish_order_count=size;
        runtime_online_lap_sync(34,982,103,ticks,required);
        assert(continued==2);
    }
    public_match=ranked_match=ranked_itemless=driving=ranked_track_active=0;
    migrated_seed=0; race_identity_count=finish_order_count=ranked_report_count=0;
    racer_manager=NULL; race_settings=NULL;
}

static int replay_choice, replay_calls;
static void ABI native_select(unsigned char *self) {
    unsigned char *lobby=self;
    char **ids=pointer_at(pointer_at(lobby,0x48),0x20);
    int *types=pointer_at(pointer_at(lobby,0x50),0x20);
    *(char **)(lobby+0x60)=ids[replay_choice];
    *(int *)(lobby+0x68)=types[replay_choice];
    ++replay_calls;
}
static void test_recovered_vote(void) {
    unsigned char lobby[0xa0]={0}, names[0x28]={0}, modes[0x28]={0},timer[0x40]={0},me[0xb8]={0};
    char *ids[3]={"inferno","castle","tour"};
    int types[3]={1,2,3};
    *(void **)(lobby+0x48)=names;
    *(void **)(lobby+0x50)=modes;
    *(int *)(names+12)=*(int *)(modes+12)=3;
    *(void **)(names+0x20)=ids;
    *(void **)(modes+0x20)=types;
    original_map_vote_finished=native_select;
    assert(!ranked_winner_slot(lobby));
    assert(!replay_ranked_winner(lobby,0) && !replay_ranked_winner(lobby,4));
    for (int pick=1;pick<=3;pick++) for (replay_choice=0;replay_choice<3;replay_choice++) {
        assert(replay_ranked_winner(lobby,pick));
        assert(ranked_winner_slot(lobby)==pick);
        assert(pointer_at(names,0x20)==ids && pointer_at(modes,0x20)==types);
    }
    assert(replay_calls==9 && !strcmp(ids[1],"castle") && types[2]==3);
    *(int *)(lobby+0x68)=99;
    assert(!ranked_winner_slot(lobby));
    lobby[0x44]=1;
    assert(!replay_ranked_winner(lobby,2));
    struct carried_vote v={0};
    *(uint64_t *)(me+0xa8)=17;
    *(int *)(me+0x70)=3;
    carry_ranked_vote(&v,99,6,me,0);
    *(int *)(me+0x70)=-1;
    carry_ranked_vote(&v,99,6,NULL,1);
    carry_ranked_vote(&v,99,6,me,0);
    assert(*(int *)(me+0x70)==3);
    *(int *)(me+0x70)=-1;
    *(uint64_t *)(me+0xa8)=18;
    carry_ranked_vote(&v,99,6,me,1);
    assert(*(int *)(me+0x70)==-1);
    countdown_started_timer=timer;
    for (int i=0;i<3;++i) {
        countdown_cutoffs[i]=10.f-i;
        *(float *)(timer+0x30+i*4)=-1.f;
    }
    *(float *)(timer+0x28)=6.45f;
    rewind_ranked_vote(timer,2);
    assert(*(float *)(timer+0x28)==60 && *(float *)(timer+0x30)==-1.f &&
           *(float *)(timer+0x34)==9.f && *(float *)(timer+0x38)==8.f);
    rewind_ranked_vote(timer,0);
    assert(*(float *)(timer+0x30)==10.f);
    countdown_started_timer=NULL;
    unsigned char grid[32]={0};
    grid[0x10]=1;
    assert(ranked_final_wait(4,4,0) && ranked_final_wait(3,4,1));
    for (int n=4;n<=8;n++) {
        assert(!ranked_final_wait(n,4,1));
        ranked_grid_ai(grid,n,8-n,1);
        assert(grid[0x10]==1);
    }
    ranked_grid_ai(grid,6,3,1); /* room 41 */
    assert(!grid[0x10]);
    ranked_grid_ai(grid,3,4,0); /* room 49 paused */
    assert(grid[0x10] && !ranked_grid_owner);
    ranked_grid_ai(grid,5,4,1);
    assert(!grid[0x10]);
    ranked_grid_ai(grid,4,4,1);
    assert(grid[0x10]==1 && !ranked_grid_owner);
    puts("PASS countdown recovery, AI guard, same player only and all locked vote outcomes");
}
int main(void) {
    test_recovered_vote();
    test_migrated_splits();
    test_missing_time_display();
    test_ranked_grid_before_load();
    test_map_choices_replace_previous_room();
    test_menu_is_not_race();
    test_ranked_intro();
    test_partial_finish_times();
    test_unknown_time_is_no_barrier();
    test_departed_race_identity();
    test_verified_guest_returns();
    test_native_ai_survives_rehost();
    unsigned char racers[3][0x170] = {{0}};
    for (int i = 0; i < 3; ++i) {
        const int id = 10 + i;
        memcpy(racers[i] + 0x164, &id, sizeof id);
    }
    for (int i = 0; i < 3; ++i) finish_order[i] = racer_identity(racers[2 - i]);
    finish_order_count = 3;
    public_match = 1;
    /* The promoted host's native path can supply an uninitialized rank. */
    assert(podium_position(racers[0], 8) == 3);
    assert(podium_position(racers[1], 8) == 2);
    assert(podium_position(racers[2], 8) == 1);
    unsigned char unknown[0x170] = {0};
    assert(podium_position(unknown, 8) == 8);
    /* CUP's aggregate order keeps precedence over individual race results. */
    podium_order[0] = racers[0]; podium_count = 1;
    assert(podium_position(racers[0], 8) == 1);
    podium_count = 0;
    finish_order_count = 0;
    assert(podium_position(racers[0], 8) == 8);
    finish_order_count = 3; public_match = 0;
    assert(podium_position(racers[0], 8) == 8);
    puts("online race transitions: OK");
}
