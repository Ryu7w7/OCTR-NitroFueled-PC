/* Public offline fixture. Exercise the actual switch, peer sync and game-thread poll.
 * A tiny movement handler records calls and advances a phase, not a game simulation. */
#include "../src/runtime_public_itemless.c"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
typedef unsigned char Byte;
int runtime_replay_race_active(void) { return 1; }
int runtime_online_mode_race_running(void) { return 1; }
int runtime_online_mode_lobby_open(void) { return 0; }
const char *runtime_np_get_online_name(void) { return "Motion"; }
int runtime_host_readable(const void *p,size_t size) { (void)size; return p!=NULL; }
void runtime_host_readable_cache(int on) { (void)on; }
int runtime_net_peer_stats(char *out,size_t size) { if (size) *out=0; return 0; }

static Byte net[0xa0],race[0x90],replication[0x40],conn[0x140],objects[0x100],peer[0x100];
static Byte table[0x30],keys[0x28],sim[0x38],meta[8],mark[4];
static void *net_root=net,*table_root=table,*clock_root=sim,*meta_root=meta;
static void *item_type=meta+1,*kart_type=meta+2,*item,*kart;
enum { N=10 };
static struct Mover {
    Byte entity[0x90],component[0x68],list[0x28],controller[0x100];
    void *vt[1],*controllers[1],*handle[6],*object[4];
    Byte record[0xb0];
    float phase;
    int calls,native,local;
} movers[N];
static void *live[N];
static uint16_t keys_live[N];
static int sends,takes,expected,retire_other;
static void link_at(Byte *p,int off,void *v) { memcpy(p+off,&v,sizeof v); }
static void word(Byte *p,int off,uint32_t v) { memcpy(p+off,&v,4); }
static void step(uint32_t frame,float dt) { word(sim,0x10,frame); memcpy(sim+0x24,&dt,4); }
static void *ABI get_component(void *entity,void *type,int flags) {
    if (type==item_type) return entity==item ? entity : NULL;
    if (type==kart_type) return entity==kart ? entity : NULL;
    CHECK(type==meta && !flags);
    for (int i=0;i<N;i++) if (entity==movers[i].entity) return movers[i].component;
    CHECK(0); return NULL;
}
static void ABI move(void *message,void *component) {
    for (int i=0;i<N;i++) if (component==movers[i].component) {
        struct Mover *m=&movers[i];
        m->phase+=*(float *)(sim+0x24);
        ++m->calls;
        if (message) ++m->native;
        else {
            ++m->local;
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
    memset(movers,0,sizeof movers); memset(sim,0,sizeof sim);
    memset(motion_stamp,0,sizeof motion_stamp);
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
    sends=takes=retire_other=0;
    for (int i=0;i<N;++i) {
        struct Mover *m=&movers[i];
        live[i]=m->entity; keys_live[i]=(uint16_t)(0x8000+i);
        link_at(m->entity,0x18,m->list); word(m->entity,0x38,0x101); word(m->entity,0x88,i+0x6000);
        link_at(m->component,0x18,m->entity); word(m->component,0x20,0x8043);
        link_at(m->component,0x28,m->list); word(m->list,12,1); link_at(m->list,32,m->controllers);
        m->controllers[0]=m->controller; link_at(m->controller,0,m->vt); m->vt[0]=motion_types[i%3];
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
int main(int argc,char **argv) {
    if (argc==2) {
        FILE *fp=fopen(argv[1],"rb");
        Byte *image=malloc(0xf20000);
        CHECK(fp && image && !fseek(fp,0x4000,SEEK_SET));
        CHECK(fread(image,1,0xf20000,fp)==0xf20000); fclose(fp);
        const size_t edition=motion_layout(image,0) ? 0 : 0x10;   /* the USA 1.21 game or the European one */
        CHECK(motion_layout(image,edition) && mask_layout(image,edition));
        image[0xe80810-edition]^=1; CHECK(!motion_layout(image,edition));
        image[0xeb0fc0-edition]^=1; CHECK(!mask_layout(image,edition)); free(image);
    }
    continuity(30); continuity(60); continuity(144);
    guards(); timeout_before_notice(); lifetime();
    puts("PASS local track motion, native recovery, peer sync and lifetime guards");
    return 0;
}
