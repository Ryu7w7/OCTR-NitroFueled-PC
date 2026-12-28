/* Public offline fixture. Exercise the actual switch, peer sync and game-thread poll.
 * A tiny movement handler records calls and advances a phase, not a game simulation. */
#include "../src/runtime_public_itemless.c"
int runtime_crossworld_mode_enabled(void) { return 0; }
int runtime_online_mode_private_newer_track(void) { return 0; }
int runtime_grid_late(char *out,size_t size) { if (size) out[0]=0; return 0; }
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
typedef unsigned char Byte;
static int offline,private_game;
volatile unsigned runtime_memory_changes;
static int64_t fake_offset;
static int64_t fake_origin;
int64_t runtime_track_epoch(int private_room,uint64_t since) {
    CHECK(private_room==private_game && since);
    return fake_origin;
}
static uint32_t world_id;
uint32_t rr_world_id(void) { return world_id; }
int64_t runtime_track_offset(int private_room,uint64_t now) {
    CHECK(private_room==private_game && now);
    return fake_offset;
}
int runtime_online_mode_in_private(void) { return private_game; }
int runtime_replay_race_active(void) { return !offline; }
int runtime_online_mode_race_running(void) { return 1; }
int runtime_online_mode_lobby_open(void) { return 0; }
static const char *level;
const char *rr_current_level(void) { return level; }
const char *runtime_np_get_online_name(void) { return "Motion"; }
static unsigned probes, uncached_probes;
static int probe_cache;
int runtime_host_readable(const void *p,size_t size) {
    (void)size;
    ++probes;
    uncached_probes+=!probe_cache;
    return p!=NULL;
}
void runtime_host_readable_cache(int on) { probe_cache=on; }
int runtime_net_peer_stats(char *out,size_t size) { if (size) *out=0; return 0; }

static Byte net[0xa0],race[0x90],replication[0x40],conn[0x140],objects[0x100],peer[0x100];
static Byte table[0x30],keys[0x28],sim[0x38],meta[8],mark[4];
static void *net_root=net,*table_root=table,*clock_root=sim,*meta_root=meta;
static void *item_type=meta+1,*kart_type=meta+2,*item,*kart;
#ifndef TRACK_FIXTURE_COUNT
#define TRACK_FIXTURE_COUNT 10
#endif
enum { N=TRACK_FIXTURE_COUNT };
static struct Mover {
    Byte entity[0x90],component[0x68],list[0x28],controller[0x110];
    void *vt[1],*controllers[12],*handle[6],*object[4];
    Byte record[0xb0],slider[136];
    float phase;
    int calls,native,local;
} movers[N];
static void *live[N];
static uint16_t keys_live[N];
static int sends,takes,expected,retire_other,finish_path;
static int acknowledge_path,completions,component_lookups;
static Byte transforms[N][32];
static int independent_clock;
static unsigned seeks;
static float path_dt;
static void ABI seek(void *slider,float elapsed) {
    Byte *sl=slider;
    float duration=*(float *)(sl+40);
    CHECK(elapsed>=0 && elapsed<=duration);
    ++seeks;
    *(float *)(sl+72)=elapsed;
    *(float *)(sl+68)=(sl[64] ? duration-elapsed : elapsed)/duration*3.14159265f;
}
static int ABI path_move(void *m,void *spline,void *xf,float *d,Byte *reverse,Byte *wrap,float dt,int mode) {
    CHECK(m && spline && xf==mark && d && reverse && wrap && mode==1);
    path_dt=dt;
    return 1;
}
static void apply_pose(int i) {
    float angle=*(float *)(movers[i].slider+68);
    float q[]={0.f,sinf(angle),0.f,cosf(angle)};
    memcpy(transforms[i]+16,q,sizeof q);
}
static void link_at(Byte *p,int off,void *v) { memcpy(p+off,&v,sizeof v); }
static void word(Byte *p,int off,uint32_t v) { memcpy(p+off,&v,4); }
static void step(uint32_t frame,float dt) { word(sim,0x10,frame); memcpy(sim+0x24,&dt,4); }
static void *ABI get_component(void *entity,void *type,int flags) {
    ++component_lookups;
    if (type==item_type) return entity==item ? entity : NULL;
    if (type==kart_type) return entity==kart ? entity : NULL;
    CHECK(type==meta && !flags);
    int i=(int)(((uintptr_t)entity-(uintptr_t)movers)/sizeof *movers);
    if (i>=0 && i<N && entity==movers[i].entity) return movers[i].component;
    CHECK(0); return NULL;
}
static void ABI move(void *message,void *component) {
    int i=(int)(((uintptr_t)component-(uintptr_t)movers)/sizeof *movers);
    if (i>=0 && i<N && component==movers[i].component) {
        struct Mover *m=&movers[i];
        m->phase+=*(float *)(sim+0x24);
        for (int j=0;j<*(int *)(m->list+12);++j) {
            Byte *c=m->controllers[j];
            /* Native dispatch moves state 2 to 3 before notifying a script.
             * A listener can then detach the old path from the shared mover. */
            if (!i && c==m->controller && acknowledge_path && *(int *)(c+24)==2) {
                ++completions;
                word(c,24,3);
            }
            if (*(int *)(c+24)) continue;
            float *phase=NULL;
            switch (controller_kind(c)) {
                case MOVE_PATH:
                    phase=(float *)(c+176);
                    if (track_path_original) {
                        Byte wrapped=0;
                        CHECK(track_move_path(ptr(c,56),ptr(c,48),mark,phase,c+180,&wrapped,
                                              *(float *)(sim+0x24),1)==1);
                    }
                    break;
                case MOVE_SPIN:
                    if (independent_clock && (i<4 || N>10)) apply_pose(i);
                    else phase=(float *)((Byte *)ptr(c,120)+72);
                    break;
                case MOVE_BOB: phase=(float *)(c+96); break;
                case MOVE_OFFSET: phase=(float *)(c+76); break;
                case MOVE_TARGET: phase=(float *)(m->entity+40); break;
            }
            if (phase) *phase+=*(float *)(sim+0x24);
        }
        if (!i && acknowledge_path==2 && *(int *)(m->controller+24)==3 && *(int *)(m->list+12)==2) {
            m->controllers[0]=m->controllers[1];
            word(m->list,12,1);
        }
        ++m->calls;
        if (message) ++m->native;
        else {
            ++m->local;
            if (finish_path && !i && m->local==1) word(m->controller,24,2);
            if (retire_other && i==0) { keys_live[1]=0; live[1]=NULL; }
        }
        return;
    }
    CHECK(0);
}
static uint64_t ABI take(void *manager,void *target) {
    CHECK(manager==objects && target);
    ++takes;
    return 1;  /* game would delete this nontransferable actor */
}
static void ABI send_record(void *p,void *rec,int sender) {
    CHECK(p==peer && rec && sender==11);
    ++sends;
}
static void ABI add(void *manager,void *p) {
    CHECK(manager==objects && p==peer);
    handoff_queue_record(p,movers[0].record,11);
}
static void ABI bind_transport(void *r,void *c) {
    CHECK(r==race && c==conn && handoff_bind_role==expected);
    link_at(movers[0].record,0x48,NULL);
    CHECK(!handoff_take_ownership(objects,movers[0].entity));
    handoff_add_peer(objects,peer);
    link_at(replication,0x10,conn);
}
static void setup(void) {
    track_stop();
    offline=private_game=0;
    world_id=1; fake_offset=fake_origin=0;
    motion_seek=NULL;
    track_path_type=NULL; track_path_original=NULL; path_dt=0;
    seeks=0;
    memset(track_permits,0,sizeof track_permits);
    level=NULL;
    independent_clock=0;
    memset(movers,0,sizeof movers); memset(sim,0,sizeof sim);
    memset(motion_stamp,0,sizeof motion_stamp);
    memset(motion_sets,0,sizeof motion_sets);
    memset(&motion_watch,0,sizeof motion_watch);
    network_manager=&net_root; handoff_entity_table=&table_root; motion_clock=&clock_root;
    motion_update_original=move; motion_meta=&meta_root; handoff_component=get_component;
    motion_item_meta=&item_type; motion_kart_meta=&kart_type; item=kart=NULL;
    native_race_switch_original=bind_transport; add_peer_original=add;
    take_ownership_original=take; queue_record_original=send_record;
    for (int i=0;i<3;++i) motion_types[i]=mark+i;
    link_at(net,0x78,race); link_at(race,0x20,replication); link_at(replication,0x10,conn);
    link_at(table,0x28,keys); link_at(table,0x20,live);
    link_at(keys,0x20,keys_live); word(keys,12,N);
    left_room_pending=matchmaking_room=confirmed_room=31;
    confirmed_ranked=1; race_lobby_host_pid=71; race_handoff_departed_pid=70;
    HO.enabled=HO.bind_keep=HO.host_sync=1; HO.guest_sync=3; HO.sync_ms=15000;
    HO.diag_ms=HO.watch_ms=0; handoff_held_race=NULL; handoff_given_up=0;
    sends=takes=retire_other=finish_path=0;
    acknowledge_path=completions=component_lookups=0;
    for (int i=0;i<N;++i) {
        struct Mover *m=&movers[i];
        live[i]=m->entity; keys_live[i]=(uint16_t)(0x8000+i);
        link_at(m->entity,0x18,m->list); word(m->entity,0x38,0x101); word(m->entity,0x88,i+0x6000);
        link_at(m->component,0x18,m->entity); word(m->component,0x20,0x8043);
        link_at(m->component,0x28,m->list); word(m->list,12,1); link_at(m->list,32,m->controllers);
        m->controllers[0]=m->controller; link_at(m->controller,0,m->vt); m->vt[0]=motion_types[i%3];
        if (i%3==0) {
            link_at(m->controller,48,m->handle); link_at(m->controller,56,m->slider);
            word(m->controller,92,1);
        } else if (i%3==1) {
            link_at(m->controller,120,m->slider); word(m->controller,92,1);
            *(float *)(m->controller+100)=*(float *)(m->slider+40)=3.f;
            word(m->slider,56,1); word(m->slider,60,1);
            *(float *)(m->controller+48)=1.f;
        } else {
            *(float *)(m->controller+68)=-1.f;
            *(float *)(m->controller+108)=*(float *)(m->controller+112)=1.f;
        }
        m->phase=7.0f;
        m->handle[5]=m->entity; m->object[3]=m->handle; link_at(m->record,0x10,m->object);
    }
}
static void lost(void) {
    race_connection_switch(race,NULL);
    CHECK(handoff_host_lost && handoff_held_race==race);
}
static void rebind(int role) {
    expected=role;
    word(conn,0x118,role);
    race_connection_switch(race,conn);
    CHECK(!handoff_held_race && !handoff_host_lost && !handoff_bind_role);
}
static void tick(int i) { motion_update(mark,movers[i].component); }

static void continuity(int hz) {
    setup();
    float dt=1.f/hz;
    step(40,dt);
    tick(0); tick(1); tick(2);
    poll_track_motion(31); CHECK(!motion_watch.count);
    lost(); CHECK(motion_watch.count==3);
    for (int i=41;i<=40+hz*3;i++) {
        step(i,dt);
        if (i==45) rebind(2);  /* synchronous full sync on guest */
        if (i==40+hz) { lost(); rebind(1); }  /* same track, another handoff */
        tick(0);   /* normal native dispatch throughout */
        poll_track_motion(31); poll_track_motion(31);
        if (i>=48) tick(1);   /* normal message returns after fallback */
    }
    CHECK(takes==1 && sends==1);
    CHECK(movers[0].calls==1+3*hz && !movers[0].local);
    CHECK(movers[1].local && movers[1].native>hz);
    CHECK(movers[2].local && movers[2].native==1);
    CHECK(movers[1].calls==movers[2].calls && movers[2].calls>=3*hz);
    CHECK(fabsf(movers[2].phase-10.f)<.001f && fabsf(movers[2].phase-movers[1].phase)<.0001f);
}
static void guards(void) {
    setup();
    step(100,.01f);
    for (int i=0;i<N-1;++i) tick(i);
    movers[3].vt[0]=mark+3;                 /* unknown type */
    word(movers[4].controller,0x18,1);     /* paused */
    word(movers[5].controller,0x18,3);     /* inactive */
    word(movers[6].component,0x20,0x8083); /* counted disable */
    keys_live[7]=7;                         /* freed */
    link_at(movers[8].component,0x18,movers[0].entity);
    lost(); CHECK(motion_watch.count==3);
    step(101,.01f); lost(); CHECK(motion_watch.polled==99);
    rebind(2); CHECK(!sends && !takes && ptr(movers[0].record,0x48)==peer);
    step(102,0.f); poll_track_motion(31);
    step(103,.01f); sim[0x28]=1; poll_track_motion(31);
    CHECK(!movers[0].local);
    sim[0x28]=0; step(104,.01f);
    word(movers[2].entity,0x88,0x7002);   /* slot reused */
    retire_other=1; poll_track_motion(31);
    CHECK(movers[0].local==1 && motion_watch.count==1);
    for (int i=1;i<N;++i) CHECK(!movers[i].local);
    tick(0); CHECK(movers[0].calls==2);
    step(105,.01f); tick(0); poll_track_motion(31); CHECK(movers[0].calls==3);
    word(movers[0].controller,0x18,1);
    step(107,.01f); poll_track_motion(31); CHECK(motion_watch.count==1);
    CHECK(movers[0].calls==3);
    word(movers[0].controller,0x18,2);
    step(108,.01f); poll_track_motion(31); CHECK(movers[0].calls==4);
    word(movers[0].controller,0x18,3);
    step(109,.01f); poll_track_motion(31); CHECK(movers[0].calls==4);
    word(movers[0].controller,0x18,0);
    step(110,.01f); poll_track_motion(31); CHECK(movers[0].calls==5);
    handoff_bind_role=2;
    CHECK(handoff_take_ownership(objects,mark)==1); /* non-entity */
    CHECK(handoff_take_ownership(objects,movers[3].entity)==1);
    CHECK(handoff_take_ownership(objects,movers[7].entity)==1);
    CHECK(takes==3);
    item=movers[2].entity; kart=movers[5].entity;
    CHECK(!motion_record(item) && !motion_record(kart));
    link_at(movers[8].entity,0x18,(void *)(uintptr_t)3);
    CHECK(!motion_record(movers[8].entity));
    word(movers[4].list,12,65535); CHECK(!motion_record(movers[4].entity));
    handoff_bind_role=0;
    CHECK(handoff_take_ownership(objects,movers[0].entity)==1);
    handoff_queue_record(peer,movers[0].record,11); CHECK(sends==1);
}
static void timeout_before_notice(void) {
    setup();
    step(5,.02f); tick(1);
    ++session_generation; /* same addresses reused from a previous session */
    step(10,.02f); tick(0); tick(2);
    word(movers[2].entity,0x88,0xa002); /* same low twelve ID bits */
    step(210,.02f); lost();
    CHECK(motion_watch.count==1);
    poll_track_motion(31); CHECK(movers[0].local==1 && movers[1].local==0);
    tick(0); tick(0); CHECK(movers[0].calls==2);
    step(211,.02f); rebind(2); tick(0); poll_track_motion(31);
    CHECK(movers[0].calls==3 && movers[0].native==2);
    /* An ordinary pause must never be turned into a catch-up jump. */
    step(212,.02f); sim[0x28]=1; poll_track_motion(31);
    step(213,1.f); sim[0x28]=0; poll_track_motion(31);
    CHECK(movers[0].calls==3 && fabsf(movers[0].phase-7.06f)<.0001f);
}
static void lifetime(void) {
    for (int k=0;k<5;k++) {
        setup(); step(UINT32_MAX-1,.01f); tick(0); lost(); rebind(1);
        step(0,.01f); poll_track_motion(31); CHECK(movers[0].local==1);
        if (k==0) ++session_generation;
        if (k==1) left_room_pending=0;
        if (k==2) local_race_quitting=1;
        if (k==3) handoff_given_up=1;
        step(1,.01f); poll_track_motion(k==4 ? 32 : 31);
        CHECK(!motion_watch.count && movers[0].calls==2);
        local_race_quitting=0;
    }
}
/* Four independent looping rigs in the 1.21 tunnel, two per direction. */
static const char tunnel[]="octane/t255_hyper_spaceway/t255_hyper_spaceway";
static void rig(int i,int sign) {
    struct Mover *m=&movers[i];
    m->vt[0]=motion_types[1];
    Byte *c=m->controller;
    memset(c+48,0,sizeof m->controller-48);
    link_at(m->entity,0x40,meta);
    c[12]=c[88]=c[89]=1;
    *(float *)(c+52)=sign;
    *(float *)(c+84)=360.f;
    word(c,92,1);
    *(float *)(c+100)=7.f;
    link_at(c,120,m->slider);
    word(m->slider,56,1);
    word(m->slider,60,1);
    *(float *)(m->slider+40)=7.f;
}
static void tunnel_handoff(int hz,int first) {
    setup();
    level=tunnel;
    step(100,1.f/hz);
    for (int i=0;i<4;++i) rig(i,(i==1 || i==2)?-1:1);
    /* All four were peer-driven. There are no local delivery stamps at loss.
     * Two receive native movement again, two continue missing updates. */
    lost();
    for (int f=1;f<=hz*7;++f) {
        step(100+f,1.f/hz);
        if (f==3) rebind(2);
        if (f==hz) { lost(); rebind(1); }
        tick(first); tick(first+1);
        poll_track_motion(31); poll_track_motion(31);
        if (f==1) for (int i=0;i<4;++i) CHECK(!movers[i].local);
    }
    for (int i=0;i<4;++i) {
        int normal=i==first || i==first+1;
        CHECK(movers[i].calls==hz*7-!normal);
        CHECK(normal ? !movers[i].local : !movers[i].native);
        CHECK(fabsf(movers[i].phase-14.f)<=1.01f/hz);
    }
}
static void late_activity(void) {
    setup(); step(10,.01f); tick(0); tick(1); tick(2);
    word(movers[0].controller,0x18,1);  /* crossing between cycles */
    word(movers[1].list,12,0);
    word(movers[2].component,0x20,0x8083);
    word(keys,12,0);                    /* no world at first scan */
    lost(); CHECK(!motion_watch.count);
    word(keys,12,N);
    for (int f=11;f<=90;++f) { step(f,.01f); poll_track_motion(31); }
    for (int i=0;i<N;++i) CHECK(!movers[i].local);
    word(movers[0].controller,0x18,0);
    word(movers[1].list,12,1);
    word(movers[2].component,0x20,0x8043);
    tick(3);                            /* first dispatch after migration */
    for (int f=91;f<=180;++f) { step(f,.01f); poll_track_motion(31); }
    for (int i=0;i<4;++i) CHECK(movers[i].local>0 && movers[i].calls<=91);
    for (int i=4;i<N;++i) CHECK(!movers[i].local);
    int prior=movers[0].calls;
    poll_track_motion(32);
    for (int f=181;f<=250;++f) { step(f,.01f); poll_track_motion(31); }
    CHECK(!motion_watch.count && prior==movers[0].calls);
}
static void tunnel_guards(void) {
    setup(); step(30,.01f);
    for (int i=0;i<N;++i) rig(i,1);
    lost();
    for (int f=31;f<=95;++f) { step(f,.01f); poll_track_motion(31); }
    for (int i=0;i<N;++i) CHECK(movers[i].calls==64); /* no level name needed */
    rebind(1); setup(); step(95,.01f);
    for (int i=0;i<N;++i) rig(i,1);
    level=tunnel; item=movers[0].entity; kart=movers[1].entity;
    movers[2].vt[0]=mark+3;
    word(movers[3].controller,0x18,1);
    word(movers[4].controller,92,0);
    word(movers[5].controller,100,0);
    word(movers[6].slider,60,9);
    word(movers[7].component,0x20,0x8083);
    link_at(movers[8].controller,120,NULL);
    lost();
    for (int f=96;f<=166;++f) { step(f,.01f); poll_track_motion(31); }
    for (int i=0;i<N-1;++i) CHECK(!movers[i].calls);
    CHECK(movers[9].local);
    /* If native service comes back later this frame, never double step. */
    int calls=movers[9].calls;
    tick(9); CHECK(movers[9].calls==calls);
    step(167,.01f); tick(9); poll_track_motion(31); CHECK(movers[9].calls==calls+1);
}
static void tunnel_replace(void) {
    setup(); step(100,.01f); level=tunnel;
    rig(1,1); rig(2,-1); rig(3,1); rig(4,-1); rig(5,1);
    word(movers[3].slider,56,0);
    *(float *)(movers[4].slider+72)=NAN;
    word(movers[5].entity,0x88,0x6006);
    lost(); CHECK(motion_watch.count==2);
    step(102,.01f); poll_track_motion(31);
    CHECK(movers[1].local==1 && movers[2].local==1);
    /* Lose the laser profile with a supported type still attached. */
    *(float *)(movers[1].controller+100)=0.f;
    link_at(movers[2].controller,120,movers[1].slider);
    motion_watch.until_scan=0;
    step(103,.01f); poll_track_motion(31);
    step(104,.01f); poll_track_motion(31);
    CHECK(movers[1].local==1 && movers[2].local==1);
    step(105,.01f); poll_track_motion(31);
    CHECK(movers[2].local==2);
    for (int f=106;f<=202;++f) { step(f,.01f); poll_track_motion(31); }
    CHECK(movers[1].local==1 && !movers[3].calls && !movers[4].calls && !movers[5].calls);
    step(203,.01f); tick(1); poll_track_motion(31);
    CHECK(movers[1].calls==2 && movers[1].native==1);
}
/* All seven populated list shapes in the 1.21 stock layer catalogue.
 * The secondary member can advance separately. Never step a component twice. */
static void generic_handoff(int hz,int a,int b) {
    setup(); level="octane/unlisted/track"; step(200,1.f/hz);
    for (int i=0;i<3;++i) {
        struct Mover *m=&movers[i];
        if (i==1) word(m->entity,0x8c,0x40);
        else link_at(m->entity,0x40,meta);
        m->controllers[0]=movers[3+a].controller;
        if (b>=0) {
            m->controllers[1]=movers[6+b].controller;
            word(m->list,12,2);
        }
    }
    /* Only one live actor references this set. A native mover in another
     * slot and a mover updated outside the hook share the same scene. */
    for (int i=1;i<=2;++i) {
        movers[i].controllers[0]=movers[i].controller;
        word(movers[i].list,12,1);
    }
    lost(); CHECK(motion_watch.count==3);
    for (int f=1;f<=hz*2;++f) {
        step(200+f,1.f/hz);
        if (f==4) rebind(2);
        if (f==hz) { lost(); rebind(1); }
        tick(1);
        *(float *)(movers[2].controller+96)+=1.f/hz;
        poll_track_motion(31); poll_track_motion(31);
    }
    CHECK(movers[0].local==hz*2-1 && !movers[0].native);
    CHECK(movers[1].native==hz*2 && !movers[1].local && !movers[2].calls);
    struct MotionSet state={0};
    CHECK(motion_parts(movers[0].component,&state,NULL) && state.count==(b<0?1:2));
    for (unsigned j=0;j<state.count;++j)
        CHECK(fabsf(state.parts[j].phase-(2.f-1.f/hz))<.001f);
    if (b>=0) {
        Byte *c=movers[6+b].controller;
        float *phase=b==0?(float *)(c+176):b==1?(float *)(movers[6+b].slider+72):(float *)(c+96);
        *phase+=1.f/hz;
        step(201+hz*2,1.f/hz); poll_track_motion(31);
        CHECK(movers[0].local==hz*2-1);
    }
}
static void generic_guards(void) {
    setup(); step(10,.01f);
    for (int i=0;i<N;++i) link_at(movers[i].entity,0x40,meta);
    movers[0].controller[128]=1; /* held spline */
    movers[1].slider[60]=9;
    *(float *)(movers[2].controller+112)=0;
    movers[3].controller[242]=1; /* pending pause */
    movers[4].entity[0x3a]=1; movers[4].entity[0x39]=0; /* actually culled */
    movers[5].entity[0x38]|=2;
    movers[6].entity[0x38]|=8;
    word(movers[7].controller,24,2);
    *(float *)(movers[8].controller+68)=0;
    link_at(movers[9].controller,56,NULL);
    lost(); CHECK(!motion_watch.count);
    for (int i=11;i<66;++i) { step(i,.01f); poll_track_motion(31); }
    for (int i=0;i<N;++i) CHECK(!movers[i].calls);
    movers[0].controller[128]=0; movers[1].slider[60]=1;
    *(float *)(movers[2].controller+112)=2;
    for (int i=66;i<126;++i) { step(i,.01f); poll_track_motion(31); }
    for (int i=0;i<3;++i) CHECK(movers[i].local);
    for (int i=3;i<N;++i) CHECK(!movers[i].calls);
    rebind(1);
}

static void completion(void) {
    for (int mixed=0;mixed<2;++mixed) {
        setup(); step(1,.01f);
        struct Mover *m=&movers[0];
        link_at(m->entity,0x40,meta);
        if (mixed) { m->controllers[1]=movers[1].controller; word(m->list,12,2); }
        finish_path=1; lost(); step(3,.01f); poll_track_motion(31);
        CHECK(m->local==1);
        if (mixed) movers[1].slider[60]=9;
        motion_watch.until_scan=0;
        for (int f=4;f<66;++f) { step(f,.01f); poll_track_motion(31); }
        CHECK(m->local==(mixed?1:2));
        rebind(1);
    }
}
/* The path ends during fallback, but its sibling should still rotate every
 * step. Exercise both the inactive state and an actual list compaction. */
static void continuing_rotation(int hz,int role,int remove) {
    setup(); step(1,1.f/hz);
    struct Mover *m=&movers[0];
    link_at(m->entity,0x40,meta);
    m->controllers[1]=movers[1].controller;
    word(m->list,12,2);
    finish_path=1;
    acknowledge_path=remove ? 2 : 1;
    lost(); rebind(role);
    for (int f=2;f<=3*hz+1;++f) {
        step(f,1.f/hz);
        if (f==hz) { lost(); rebind(3-role); }
        poll_track_motion(31); poll_track_motion(31);
        CHECK(m->local==f-2 && !m->native);
        CHECK(completions==(f>=4));
        CHECK(fabsf(*(float *)(movers[1].slider+72)-(f-2)/(float)hz)<.0001f);
    }
    CHECK(*(int *)(m->list+12)==2-remove);
}

/* Two peers get the same activation at exactly the same simulation frame
 * but learn about host loss one frame apart. The chosen frames straddle
 * the former half-second rescan boundary at each tested rate. */
static float late_rotation(int hz,int role,int first,int empty) {
    const int active=hz*157/60;
    setup(); step(first,1.f/hz);
    struct Mover *m=&movers[1];
    link_at(m->entity,0x40,meta);
    word(m->controller,24,1);
    if (empty) word(keys,12,0);
    lost();
    if (!empty) rebind(role);
    for (int f=first+1;f<=hz*5;++f) {
        step(f,1.f/hz);
        if (f==active) {
            word(m->controller,24,0);
            word(keys,12,N);
            if (empty) rebind(role);
        }
        poll_track_motion(31);
        CHECK(m->local==(f>active ? f-active-1 : 0));
    }
    return *(float *)(m->slider+72);
}

static void late_motion(int hz,int first) {
    for (int empty=0;empty<=1;++empty) {
        float host=late_rotation(hz,1,first,empty);
        float guest=late_rotation(hz,2,first+1,empty);
        CHECK(host==guest && host>2.f);
        for (int role=1;role<=2;++role) continuing_rotation(hz,role,empty);
    }
}

static void paused_rotation(int scan_during_pause) {
    setup(); step(1,.01f); rig(1,1); lost(); rebind(2);
    for (int frame=2;frame<=10;++frame) {
        step(frame,.01f);
        if (frame==5) word(movers[1].controller,24,1);
        if (frame==6 && scan_during_pause) motion_watch.until_scan=0;
        if (frame==8) word(movers[1].controller,24,0);
        poll_track_motion(31);
        CHECK(movers[1].local==(frame<5 ? frame-2 : frame<8 ? 2 : frame-5));
    }
}

static void sparse_slots(void) {
    setup(); step(1,.01f);
    /* A change in a single slot should not rediscover the entire world. */
    for (int i=1;i<N;++i) { keys_live[i]=0; live[i]=NULL; }
    link_at(movers[0].entity,0x40,meta);
    lost(); rebind(1);
    motion_watch.until_scan=10.f;
    unsigned scans=motion_watch.scans;
    for (int f=2;f<100;++f) {
        if (f==5) { keys_live[1]=0x8001; live[1]=movers[1].entity; link_at(live[1],0x40,meta); }
        if (f==8) { keys_live[1]=0; live[1]=NULL; }
        if (f==9) { keys_live[1]=0x9001; live[1]=movers[1].entity; word(live[1],0x88,0x7001); }
        step(f,.01f); component_lookups=0;
        poll_track_motion(31);
        CHECK(component_lookups<=15 && motion_watch.scans==scans);
        CHECK(motion_watch.candidates==(f<5 || f==8 ? 1 : 2));
        if (f==10) CHECK(movers[1].local==1);
    }
    CHECK(movers[1].local==90 && movers[0].local==97);
}
static Byte class_meta[32],class_image[128];
static void class_fixture(int offset) {
    link_at(class_image,0,class_image+offset);
    memcpy(class_image+offset,"\x48\x8b\x05",3);
    word(class_image+offset,3,96-offset-7);
    class_image[offset+7]=0xc3;
    link_at(class_image,96,class_meta);
}
/* Match the Test 8 failure shape. Nine otherwise live candidates, all
 * outside the fallback's supported types. Count validations, not elapsed
 * time. The fixture deliberately does not use a real graphics driver. */
static void unsupported_cost(int hz,int missing,int fast) {
    setup();
    static char name[96]="CVelocityController";
    party_trace_image=class_image; image_bytes=sizeof class_image;
    class_fixture(64);
    motion_velocity_type=fast ? class_image+64 : NULL;
    link_at(class_meta,16,missing ? NULL : name);
    word(keys,12,9);
    for (int i=0;i<9;++i) {
        link_at(movers[i].controller,0,class_image);
        link_at(movers[i].entity,0x40,meta);
    }
    const float dt=1.f/hz;
    step(1,dt);
    probes=uncached_probes=0;
    watch_track_motion(31,race);
    CHECK(motion_watch.candidates==9 && !motion_watch.count);
    for (int f=2;f<=hz*10+1;++f) {
        step(f,dt);
        poll_track_motion(31);
        CHECK(!motion_watch.count && !probe_cache);
    }
    printf("Dormant class, %d Hz, 10 s, missing=%d, fast=%d, scans=%u, validation calls=%u, outside cache=%u\n",
           hz,missing,fast,motion_watch.scans,probes,uncached_probes);
    for (int i=0;i<9;++i) CHECK(!movers[i].calls);
    CHECK(probes<=(fast ? 0 : missing ? 6*motion_watch.scans : 6) && uncached_probes==0);
    /* A different getter on this slot must not inherit its rejection. */
    link_at(movers[0].controller,0,movers[0].vt);
    rig(0,1);
    for (int f=hz*10+2;f<=hz*10+4;++f) { step(f,dt); poll_track_motion(31); }
    CHECK(movers[0].local==1 && motion_watch.count==1);
    /* A late registration becomes eligible on the next bounded scan. */
    if (missing) {
        static char offset[96]="CMoveToOffsetController";
        link_at(class_meta,16,offset);
        for (int i=1;i<9;++i) {
            *(float *)(movers[i].controller+64)=10.f;
            *(float *)(movers[i].controller+76)=0.f;
        }
        motion_watch.until_scan=0.f;
        step(hz*10+5,dt); poll_track_motion(31);
        CHECK(motion_watch.count==9);
    }
    motion_velocity_type=NULL; party_trace_image=NULL; image_bytes=0;
}
static void ownership_probes(void) {
    setup();
    handoff_bind_role=2;
    probes=uncached_probes=0;
    CHECK(!handoff_take_ownership(objects,movers[0].entity));
    CHECK(probes && !uncached_probes && !probe_cache);
    sync_read_cache=1;
    runtime_host_readable_cache(1);
    CHECK(!handoff_take_ownership(objects,movers[0].entity));
    CHECK(probe_cache && !uncached_probes);
    runtime_host_readable_cache(0);
    sync_read_cache=0;
    handoff_bind_role=0;
}
static void mixed_cost(int hz) {
    setup();
    for (int i=0;i<4;++i) rig(i,i%2 ? 1 : -1);
    motion_velocity_type=mark+3;
    for (int i=4;i<N;++i) {
        link_at(movers[i].entity,0x40,meta);
        movers[i].vt[0]=motion_velocity_type;
    }
    step(1,1.f/hz);
    watch_track_motion(31,race);
    CHECK(motion_watch.count==4);
    probes=uncached_probes=0;
    for (int f=2;f<=10*hz+1;++f) {
        step(f,1.f/hz);
        tick(0); tick(1);
        poll_track_motion(31);
    }
    CHECK(motion_watch.count==4 && !probes);
    for (int i=0;i<N;++i) {
        CHECK(movers[i].native==(i<2 ? 10*hz : 0));
        CHECK(movers[i].local==(i==2 || i==3 ? 10*hz-1 : 0));
    }
    motion_velocity_type=NULL;
}
static void script_records(void) {
    setup();
    static char name[96];
    party_trace_image=class_image;
    image_bytes=sizeof class_image;
    class_fixture(16);
    link_at(class_meta,16,name);
    Byte *node=movers[0].controller,*entity=movers[0].entity;
    link_at(node,0,class_image); link_at(node,24,entity);
    strcpy(name,"CRaceNetworkedTriggerComponent");
    CHECK(motion_script_record(entity));
    handoff_bind_role=2;
    CHECK(!handoff_take_ownership(objects,entity) && takes==0);
    handoff_bind_role=1;
    CHECK(!handoff_take_ownership(objects,entity) && takes==1);
    handoff_bind_role=0;
    strcpy(name,"Scripts.Graph.T213_Tiny_Temple_FireStatueManager");
    CHECK(motion_script_record(entity));
    item=entity; CHECK(!motion_script_record(entity)); item=NULL;
    strcpy(name,"UnrelatedRaceManager");
    CHECK(!motion_script_record(entity));
    CHECK(!movers[0].calls);
    word(node,24,0); link_at(entity,0x40,meta); class_fixture(32);
    strcpy(name,"CMoveToOffsetController"); *(float *)(node+64)=5.f;
    step(1,.01f); lost(); step(3,.01f); poll_track_motion(31);
    CHECK(movers[0].local==1); rebind(2);
    class_fixture(48); strcpy(name,"CTrackTargetController"); *(float *)(node+56)=3.f;
    link_at(node,72,meta); step(5,.01f); lost();
    for (int f=6;f<30;++f) {
        *(float *)(entity+36)+=.01f;
        step(f,.01f); poll_track_motion(31);
        CHECK(movers[0].local==1);
    }
    step(30,.01f); poll_track_motion(31); CHECK(movers[0].local==2);
    rebind(1);
    party_trace_image=NULL; image_bytes=0;
}
/* A separate clock can keep running after native pose delivery stops.
 * Rig 0 receives messages. Rig 1 gets a direct transform update. Rigs
 * 2 and 3 lose only the pose assignment, then regain native dispatch. */
static void split_rotation(int hz) {
    setup();
    step(1,1.f/hz);
    word(keys,12,4);
    independent_clock=1;
    for (int i=0;i<4;++i) {
        rig(i,i%2 ? 1 : -1);
        link_at(movers[i].entity,0x30,transforms[i]);
        apply_pose(i);
    }
    watch_track_motion(31,race);
    CHECK(motion_watch.count==4);
    probes=uncached_probes=0;
    for (int f=2;f<=2*hz;++f) {
        step(f,1.f/hz);
        for (int i=0;i<4;++i) {
            *(float *)(movers[i].slider+72)=f/(float)hz;
            *(float *)(movers[i].slider+68)=(i%2 ? 1.f : -1.f)*f/hz;
        }
        tick(0); apply_pose(1);
        if (f>hz) { tick(2); tick(3); }
        poll_track_motion(31);
        poll_track_motion(31);
        for (int i=0;i<4;++i) {
            CHECK(*(float *)(movers[i].slider+72)==f/(float)hz);
            if (f>=3) CHECK(*(float *)(transforms[i]+20)==sinf(*(float *)(movers[i].slider+68)));
        }
    }
    CHECK(!movers[0].local && !movers[1].calls && !probes);
    for (int i=2;i<4;++i) CHECK(movers[i].local==hz-2 && movers[i].native==hz);
}
static void rotation_guards(void) {
    setup(); step(1,.01f);
    word(keys,12,2); rig(0,1); rig(1,-1);
    /* Only the supported active sibling may run. */
    motion_velocity_type=mark+3;
    movers[3].vt[0]=motion_velocity_type;
    word(movers[3].controller,24,3);
    movers[0].controllers[1]=movers[3].controller;
    word(movers[0].list,12,2);
    /* A non-unit quaternion cannot be used as evidence of a stall. */
    link_at(movers[1].entity,0x30,transforms[1]);
    memset(transforms[1],0,sizeof transforms[1]);
    watch_track_motion(31,race);
    CHECK(motion_watch.count==2 && motion_record(movers[0].entity));
    probes=0;
    for (int f=2;f<=6;++f) {
        *(float *)(movers[1].slider+72)=.01f*f;
        step(f,.01f); poll_track_motion(31);
    }
    CHECK(movers[0].local==4 && !movers[1].calls && !probes);
    word(movers[3].controller,24,0);
    CHECK(!motion_record(movers[0].entity));
    /* At rest between two cycles: kept when every controller is a stock one. */
    word(movers[0].controller,24,3); word(movers[3].controller,24,3);
    CHECK(!motion_record(movers[0].entity));
    word(movers[0].list,12,1);
    CHECK(motion_record(movers[0].entity));
    word(movers[0].list,12,2);
    word(movers[0].controller,24,0); word(movers[3].controller,24,0);
    apply_pose(1);
    motion_watch.until_scan=0;
    step(7,.01f); poll_track_motion(31);
    CHECK(movers[0].local==4 && motion_sets[1].transform==(uintptr_t)transforms[1]);
    motion_velocity_type=NULL;
}
static void clock_checks(void) {
    struct TrackSample a={0},b={0};
    CHECK(track_poll_kind("GET","/v1/sessions/race/members?name=a&race=1")==2);
    CHECK(track_poll_kind("GET","/ryunet/room-alive?name=a&room=1")==1);
    CHECK(!track_poll_kind("POST","/ryunet/room-alive?name=a&room=1"));
    CHECK(!track_poll_kind("GET","/unrelated?x=/members?"));
    const char *msg="{\"now_ms\":1800000000000,\"cycle_epoch_ms\":1799999999500}";
    CHECK(track_epoch_ms(msg)==INT64_C(1799999999500));
    CHECK(!track_epoch_ms("{\"cycle_epoch_ms\":1800000000000.5}"));
    CHECK(!track_sample(&a,100,107,"{\"nested\":{\"now_ms\":1800000000000}}"));
    CHECK(!track_sample(&a,100,107,"{\"now_ms\":1800000000000,\"now_ms\":1}"));
    CHECK(!track_sample(&a,100,107,"{\"now_ms\":1800000000000.5}"));
    CHECK(!track_sample(&a,100,701,msg));
    CHECK(track_sample(&a,900,1100,msg));
    CHECK(track_sample(&b,57980,58020,msg));
    CHECK(!track_sample(&a,901,1102,msg));
    CHECK(!track_sample(&b,57200,57300,msg));
    struct TrackTime one={0},two={0};
    CHECK(!track_advance(&one,1400,0,.01f));
    CHECK(track_advance(&one,1500,a.offset,.01f)==track_advance(&two,58500,b.offset,.01f));
    const double initial=one.ms;
    for (int i=1;i<=500;++i) {
        double prior=one.ms;
        double ms=track_advance(&one,1500+i*10,i<100 ? 0 : a.offset+25,.01f);
        CHECK(ms-prior>9.79 && ms-prior<10.21);
    }
    CHECK(fabs(one.ms-initial-5025.)<.01);
    CHECK(!track_advance(&one,6501,a.offset,0));
    CHECK(!track_advance(&one,6501,a.offset,NAN));
}

/* Same authored rig in a pool of inactive classes. Two normal dispatches,
 * two missing, independent slider traffic, late peers and repeated loss.
 * Each client starts at a different monotonic time. Compare to the same
 * server phase, including at the seven-second wrap. */
static void timed_rigs(int hz,int priv) {
    setup();
    private_game=priv; independent_clock=1;
    const uint64_t room=priv ? 0 : 31;
    if (priv) left_room_pending=matchmaking_room=0;
    const uint64_t base=100000u+hz*300u;
    fake_offset=INT64_C(1800000000000)-base;
    fake_origin=INT64_C(1800000000000);
    motion_seek=seek;
    word(keys,12,4);
    Byte manager[64]={0},mods[32]={0};
    link_at(manager,40,mods);
    motion_velocity_type=mark+3;
    for (int j=4;j<10;++j) {
        movers[j].vt[0]=motion_velocity_type;
        word(movers[j].controller,24,j==5 ? UINT32_MAX : (j%2 ? 1 : 3));
    }
    for (int i=0;i<4;++i) {
        struct Mover *m=movers+i;
        rig(i,i%2 ? -1 : 1);
        link_at(m->entity,0x30,transforms[i]);
        link_at(m->component,0x48,manager);
        word(m->entity,0x38,0x1013981);
        word(m->list,12,7);
        m->slider[64]=i%2;
        for (int j=0;j<6;++j) m->controllers[j]=movers[4+j].controller;
        m->controllers[6]=m->controller;
        apply_pose(i);
        CHECK(motion_record(m->entity));
    }
    const float dt=1.f/hz;
    step(1,dt);
    uint64_t watched=track_frame(room,base);
    CHECK(watched==(priv ? PRIVATE_TRACK_ROOM : 31));
    CHECK(motion_watch.count==4 && track_instant && track_session.running);
    for (int i=0;i<4;++i) CHECK(motion_sets[i].count==1 && motion_sets[i].transform);
    probes=uncached_probes=0;
    unsigned ownership=0,uncached_ownership=0;
    for (int f=0;f<=8*hz;++f) {
        uint64_t now=base+(uint64_t)llround(1000.*f/hz);
        step(f+1,dt);
        if (f==hz) fake_offset=0; /* polling temporarily unavailable */
        if (!priv && (f==hz || f==4*hz)) {
            lost();
            unsigned before=probes,cold=uncached_probes;
            rebind(f==hz ? 2 : 1);
            ownership+=probes-before;
            uncached_ownership+=uncached_probes-cold;
        }
        watched=track_frame(room,now);
        const uint64_t us=track_instant;
        CHECK(track_frame(room,now)==watched && track_instant==us);
        for (int j=0;j<4;++j) {
            *(float *)(movers[j].slider+72)=.033f*f;
            *(float *)(movers[j].slider+68)=.4f; /* stale peer */
        }
        tick(0); tick(1);
        if (f>=2) {
            /* Peer pose arriving without the local movement callback. */
            *(float *)(movers[3].slider+68)=.003f*f;
            apply_pose(3);
        }
        poll_track_motion(watched); poll_track_motion(watched);
        if (f>=2) for (int i=0;i<4;++i) {
            const double t=fmod(1800000000.+(double)f/hz,7.);
            float *q=(float *)(transforms[i]+16);
            const double dot=q[1]*sin(t*3.14159265/7.)+q[3]*cos(t*3.14159265/7.);
            CHECK(fabs(dot)>.999999);
        }
    }
    printf("Cycle fixture %d Hz private=%d, queries: ticks=%u, binding=%u, cold binding=%u\n",
           hz,priv,probes-ownership,ownership,uncached_ownership);
    CHECK(probes==ownership && uncached_probes==uncached_ownership);
    for (int i=0;i<4;++i) CHECK(movers[i].calls==8*hz+1-(i>=2 ? 2 : 0));
    CHECK(seeks==(unsigned)(4*(8*hz+1)-4));
    const unsigned before=seeks;
    sim[0x28]=1;
    step(9*hz,dt); track_frame(room,base+9000); tick(0);
    CHECK(!track_instant && seeks==before);
    sim[0x28]=0;
    ++world_id;
    step(9*hz+1,dt); track_frame(room,base+9010);
    CHECK(!track_instant && !track_path_us);
    offline=1;
    step(9*hz+2,dt); track_frame(room,base+9020);
    CHECK(!track_session.running);
    motion_velocity_type=NULL;
}

static void timed_guards(void) {
    setup(); independent_clock=1;
    fake_offset=INT64_C(1800000000000);
    step(42,.02f); word(keys,12,3);
    motion_seek=seek;
    rig(0,1); rig(1,-1);
    struct Mover *m=movers+1;
    word(m->slider,56,2); word(m->controller,92,2);
    *(float *)(m->controller+84)=20;
    m->slider[64]=1;
    Byte *b=movers[2].controller;
    b[12]=1;
    *(float *)(b+48)=*(float *)(b+56)=1;
    *(float *)(b+72)=1;
    for (int i=0;i<3;++i) tick(i);
    CHECK(!seeks);
    track_frame(31,1234);
    tick(0); tick(1); tick(2);
    CHECK(seeks==2 && fabsf(*(float *)(b+96)-.234f)<.0001f);
    double ping=7.-fabs(7.-fmod(1800000001.234,14.));
    CHECK(fabs(*(float *)(m->slider+68)-ping*3.14159265/7.)<.0001);
    *(float *)(b+52)=1.f;
    *(float *)(b+96)=.7f; tick(2);
    CHECK(fabsf(*(float *)(b+96)-.72f)<.0001f);
    Byte manager[64]={0},mods[32]={0};
    link_at(manager,40,mods);
    link_at(m->component,72,manager); word(mods,12,1); tick(1);
    word(mods,12,0);
    for (int j=112;j<=128;j+=8) {
        link_at(m->slider,j,mark); tick(1); link_at(m->slider,j,NULL);
    }
    m->slider[60]=9; tick(1); m->slider[60]=1;
    m->entity[0x39]=0; tick(1); m->entity[0x39]=1;
    m->controller[12]=0; tick(1); m->controller[12]=1;
    CHECK(seeks==2);
    tick(1); CHECK(seeks==3);
    for (int j=0;j<5;++j) m->controllers[j]=m->controller;
    word(m->list,12,5); tick(1);
    struct MotionSet sample={0};
    CHECK(seeks==3 && !motion_parts(m->component,&sample,NULL));
    word(m->list,12,1);
    local_race_quitting=1; track_frame(31,1254); tick(1);
    CHECK(!track_instant && seeks==3); local_race_quitting=0;
}

static void timed_path(void) {
    setup(); word(keys,12,1); step(1,.02f);
    Byte *c=movers[0].controller,*m=movers[0].slider,spline[112]={0};
    void *type=mark+3;
    link_at(c,48,spline); link_at(m,0,&type);
    link_at(movers[0].entity,64,meta);
    track_path_type=type; track_path_original=path_move;
    c[12]=m[16]=1;
    *(float *)(spline+104)=1000;
    *(float *)(m+24)=*(float *)(m+36)=200;
    *(float *)(m+28)=1;
    fake_offset=INT64_C(1800000000000);
    fake_origin=fake_offset;
    track_frame(31,1000); tick(0);
    CHECK(path_dt>.02f && path_dt<=.022501f && !track_current_path);
    c[128]=1; tick(0);
    CHECK(path_dt==.02f);
    c[128]=0; fake_origin+=500;
    step(2,.02f); track_frame(31,1020);
    CHECK(track_path_us==1020000 || track_path_us==1019999);
    track_stop(); tick(0);
    CHECK(path_dt==.02f && !track_current_path);
}

static void dormant_cycle_cost(void) {
    setup(); word(keys,12,1); step(1,.01f);
    rig(0,1); movers[0].slider[60]=9;
    fake_offset=INT64_C(1800000000000);
    motion_seek=seek;
    track_frame(31,1000);
    CHECK(motion_watch.count==0);
    probes=uncached_probes=0;
    for (int f=2;f<=500;++f) {
        step(f,.01f);
        poll_track_motion(track_frame(31,990+f*10));
    }
    CHECK(!probes && !movers[0].calls);
    ++runtime_memory_changes;
    step(501,.01f); poll_track_motion(track_frame(31,6000));
    CHECK(probes==2 && !movers[0].calls);
    movers[0].slider[60]=1;
    step(502,.01f); poll_track_motion(track_frame(31,6010));
    CHECK(motion_watch.count==1 && probes==2);
}

int main(int argc,char **argv) {
    if (argc==2) {
        FILE *fp=fopen(argv[1],"rb");
        Byte *image=calloc(1,0x2600000);
        CHECK(fp && image && !fseek(fp,0x4000,SEEK_SET));
        CHECK(fread(image,1,0x1000000,fp)==0x1000000);
        /* Map the real constant speed data table separately from text,
         * relocate only two pointers in the fixture, never execute image code. */
        CHECK(!fseek(fp,0x2344000+(0x2566268-0x2400000),SEEK_SET));
        Byte *vt=image+0x2566268;
        CHECK(fread(vt,1,192,fp)==192); fclose(fp);
        const size_t edition=motion_layout(image,0) ? 0 : 0x10;   /* the USA 1.21 game or the European one */
        CHECK(motion_layout(image,edition) && mask_layout(image,edition));
        CHECK((uintptr_t)ptr(vt,0)==0xbf83b0 && (uintptr_t)ptr(vt,0xb8)==0xbf8480);
        CHECK(!track_bind_path(image,edition));
        link_at(vt,0,image+(uintptr_t)ptr(vt,0));
        link_at(vt,0xb8,image+(uintptr_t)ptr(vt,0xb8));
        CHECK(!track_bind_path(image,edition ^ 0x10));
        CHECK(track_bind_path(image,edition) && !track_bind_path(image,edition));
        CHECK(track_path_original==(TrackPathUpdate)(image+0xbf8480));
        track_path_type=NULL; track_path_original=NULL;
        CHECK(motion_seek_layout(image,edition)==(MotionSeek)(image+0xf93b70-edition));
        CHECK(!motion_seek_layout(image,edition ^ 0x10));
        image[0xf93b70-edition]^=1; CHECK(!motion_seek_layout(image,edition));
        CHECK(motion_velocity_getter(image,edition)==image+0xee7750-edition);
        image[0xee7753-edition]^=1;
        CHECK(!motion_velocity_getter(image,edition) && motion_layout(image,edition));
        image[0xe80810-edition]^=1; CHECK(!motion_layout(image,edition));
        image[0xeb0fc0-edition]^=1; CHECK(!mask_layout(image,edition)); free(image);
    }
    continuity(30); continuity(60); continuity(144);
    guards(); timeout_before_notice(); lifetime();
    late_activity();
    tunnel_handoff(30,0); tunnel_handoff(60,1); tunnel_handoff(144,2);
    tunnel_guards(); tunnel_replace();
    const int rates[]={30,60,144};
    clock_checks(); timed_guards(); timed_path(); dormant_cycle_cost();
    for (int i=0;i<3;++i) { timed_rigs(rates[i],0); timed_rigs(rates[i],1); }
    puts("PASS four pooled rigs from grid, shared phase, two losses, private and public, zero repeat probes, 30/60/144 Hz");
    puts("PASS sample and lifetime filters, native path dispatch, fixed bob, reversing slider and scripted exclusions");
    const int pairs[][2]={{0,-1},{1,-1},{2,-1},{0,0},{0,1},{0,2},{1,2}};
    for (int i=0;i<3;++i) for (int j=0;j<7;++j)
        generic_handoff(rates[i],pairs[j][0],pairs[j][1]);
    generic_guards(); completion(); script_records();
    late_motion(30,10); late_motion(60,23); late_motion(144,72);
    paused_rotation(0); paused_rotation(1);
    sparse_slots();
    for (int i=0;i<3;++i) unsupported_cost(rates[i],0,1);
    unsupported_cost(60,0,0);
    unsupported_cost(60,1,0);
    ownership_probes();
    for (int i=0;i<3;++i) split_rotation(rates[i]);
    rotation_guards();
    puts("PASS independent slider, missing pose, native and external movement, 30/60/144 Hz");
    for (int i=0;i<3;++i) mixed_cost(rates[i]);
    puts("PASS 4 live rotors and 6 ignored controllers, zero repeat validation calls, 30/60/144 Hz");
    puts("PASS paired late activation after host loss, empty slot table, compound completion and reactivation");
    puts("PASS all seven stock controller combinations at 30/60/144 Hz, delayed starts, trigger ownership and scripted controllers");
    puts("PASS empty handoff, late movement, four tunnel rigs, two missing dispatches, native return");
    puts("PASS local track motion, native recovery, peer sync and lifetime guards");
    return 0;
}
