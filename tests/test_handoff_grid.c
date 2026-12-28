/* Offline native peer/replication fixture. GCC -O2 -fwhole-program -pthread -Isrc. */
#include "../src/runtime_public_itemless.c"
int runtime_crossworld_mode_enabled(void) { return 0; }
int runtime_online_mode_private_newer_track(void) { return 0; }
int runtime_grid_late(char *out,size_t size) { if (size) out[0]=0; return 0; }
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s (n=%d host=%d joining=%d)\n", \
    __LINE__, #x, starters, promoted, joining); exit(1); } } while (0)

int runtime_replay_race_active(void) { return 1; }
int runtime_online_mode_race_running(void) { return 1; }
int runtime_online_mode_lobby_open(void) { return 0; }
static int measuring, vector_checks, record_checks, object_checks;
static void *buckets[4];
static const void *unreadable;
int runtime_host_readable(const void *p,size_t n) {
    if (measuring) {
        vector_checks+=n==4096*sizeof(void *);
        record_checks+=n==0x50;
        object_checks+=n==0x20 && p!=buckets;
    }
    return p!=NULL && p!=unreadable;
}
void runtime_host_readable_cache(int on) { (void)on; }
int runtime_net_peer_stats(char *out, size_t cap) { if (cap) *out=0; return 0; }
const char *runtime_np_get_online_name(void) { return "Grid"; }

typedef unsigned char Byte;
static struct {
    Byte session[0x80], node[0x20], net[0x80], owner[0x80];
    Byte racer[0x50], player[0x100], entity[0x80], object[0x40], rec[0x80];
    void *ph[6], *eh[6];
} car[8];
static Byte network[0xa0], race[0x30], replication[0x30], conn[0x140], manager[0x100], list[0x28];
static void *network_root=network, *racer_manager[3]={NULL,NULL,list}, *racer_root=racer_manager;
static void *rows[8], *records[8];
static int starters, promoted, joining, sent[8][8], arrived[8];
static uint64_t pid_for(int i) { return 1811000137u+((i*5+3)%8)*777u; }
static int repaired;
static unsigned expected_mask, repaired_mask;
int runtime_online_mode_racer_rejoined(uint64_t pid,void *racer) {
    if (measuring) {
        int i=0;
        while (i<8 && racer!=car[i].racer) ++i;
        CHECK(i<8 && pid==pid_for(i) && (expected_mask&(1u<<i)) && !(repaired_mask&(1u<<i)));
        repaired_mask|=1u<<i;
        return 1;
    }
    CHECK(racer==car[2].racer && pid==pid_for(2));
    ++repaired;
    return 1;
}
static uint64_t ABI no_take(void *root,void *entity) {
    (void)root; (void)entity;
    CHECK(0);
    return 0;
}
static void link_at(Byte *p,int at,void *target) { memcpy(p+at,&target,sizeof target); }
static void word(Byte *p,int at,uint32_t value) { memcpy(p+at,&value,sizeof value); }
static void id_at(Byte *p,int at,uint64_t value) { memcpy(p+at,&value,sizeof value); }

static void ABI queue_mock(void *peer,void *record,int sender) {
    (void)sender;
    int p=0,k=0;
    while (p<starters && car[p].owner!=peer) ++p;
    while (k<starters && car[k].rec!=record) ++k;
    CHECK(p<starters && k<starters && p!=k);
    CHECK(k<=promoted || arrived[k]);
    ++sent[p][k];
}
static void ABI add_mock(void *m,void *net) {
    CHECK(m==manager && net==car[joining].net);
    for (int i=0;i<starters;++i)
        handoff_queue_record(car[joining].owner,records[i],0);
}
static void prepare(int n,int host) {
    starters=n; promoted=host; joining=-1;
    memset(car,0,sizeof car); memset(buckets,0,sizeof buckets);
    memset(sent,0,sizeof sent); memset(arrived,0,sizeof arrived);
    network_manager=&network_root; race_racers=&racer_root;
    link_at(network,0x78,race); link_at(race,0x20,replication); link_at(replication,0x10,conn);
    word(conn,0x118,1); word(conn,0x30,0); word(conn,0x34,4); link_at(conn,0x40,buckets);
    word(list,12,n); link_at(list,0x20,rows);
    word(manager,0x28,n); link_at(manager,0x38,records);
    for (int i=0;i<n;++i) {
        rows[n-1-i]=car[i].racer; records[(i+1)%n]=car[i].rec;
        car[i].ph[5]=car[i].player; car[i].eh[5]=car[i].entity;
        link_at(car[i].racer,0x10,car[i].ph); link_at(car[i].racer,0x20,car[i].eh);
        link_at(car[i].object,0x18,car[i].eh); link_at(car[i].rec,0x10,car[i].object);
        word(car[i].player,0x20,i==host ? 0 : 8); id_at(car[i].player,0xa8,pid_for(i));
        if (i<=host) { link_at(car[i].rec,0x48,manager); car[i].entity[0x3b]=1; }
        link_at(car[i].node,0,car[i].session); id_at(car[i].session,0x20,pid_for(i));
        link_at(car[i].net,0x10,car[i].session); link_at(car[i].owner,0x10,car[i].net);
    }
    left_room_pending=matchmaking_room=21; had_public_race=1;
    race_handoff_departed_pid=pid_for(host-1); race_lobby_host_pid=pid_for(host);
    HO.enabled=HO.bind_keep=HO.host_sync=1; HO.guest_sync=3; HO.diag_ms=0;
    handoff_sync_role=1; handoff_sync_until=1; /* host filter also covers late arrivals */
    host_attempt_until=check_clock()+20000;
    queue_record_original=queue_mock; add_peer_original=add_mock;
}
static void admit(int p) {
    int bin=(p%2)+1; /* collisions, empty buckets and non-arrival traversal order */
    link_at(car[p].node,0x10,buckets[bin]); buckets[bin]=car[p].node;
    uint32_t count; memcpy(&count,conn+0x30,sizeof count);
    word(conn,0x30,count+1);
}
static void add(int p) {
    joining=p;
    handoff_add_peer(manager,car[p].net);
}
static void grid(int n,int host,int order) {
    prepare(n,host);
    void *root[6]={NULL,NULL,NULL,NULL,NULL,manager}, *obj=root;
    race_object_root=&obj;
    for (int step=0;step<n-host-1;++step) {
        int p=order ? n-step-1 : host+1+step;
        if (order==2) p=(step&1) ? host+1+step/2 : n-1-step/2;
        admit(p); arrived[p]=1; add(p);
        for (int i=0;i<n;++i) {
            void *want=i<=host ? manager : arrived[i] ? car[i].owner : NULL;
            CHECK(stale_host_roster_removal(car[i].player,pid_for(i),0xa3bd51)==arrived[i]);
            CHECK(!stale_host_roster_removal(car[i].player,pid_for(i),0xa540ee));
            CHECK(ptr(car[i].rec,0x48)==want);
            CHECK((car[i].entity[0x3b]&1)==(i<=host));
            for (int k=host+1;k<n;++k)
                CHECK(sent[k][i]==(arrived[k] && k!=i && (i<=host || arrived[i])));
        }
    }
    CHECK(ptr(car[host].rec,0x48)==manager && ptr(car[host-1].rec,0x48)==manager);
    race_object_root=NULL;
}
static void check_stale_roster(void) {
    prepare(7,1);
    void *root[6]={NULL,NULL,NULL,NULL,NULL,manager}, *obj=root;
    race_object_root=&obj;
    const int order[]={3,5,4,2,6};
    for (int i=0;i<5;++i) {
        int p=order[i];
        admit(p); arrived[p]=1; add(p);
    }
    /* The old slot scan retained the first arrival but tried the other
     * four repeatedly, even though all five had already bound. */
    for (int pass=0;pass<100;++pass) for (int i=1;i<5;++i) {
        int p=order[i];
        CHECK(stale_host_roster_removal(car[p].player,pid_for(p),0xa3bd51));
    }
    const uint64_t id=pid_for(2);
    CHECK(!stale_host_roster_removal(car[2].player,id,0xa69a1c));
    CHECK(!stale_host_roster_removal(car[3].player,id,0xa3bd51));
    last_departure_room=21; last_departure_pid=id;
    CHECK(!stale_host_roster_removal(car[2].player,id,0xa3bd51));
    last_departure_pid=0;
    id_at(car[3].session,0x20,id);
    CHECK(!stale_host_roster_removal(car[2].player,id,0xa3bd51));
    id_at(car[3].session,0x20,pid_for(3));
    word(conn,0x118,2);
    CHECK(!stale_host_roster_removal(car[2].player,id,0xa3bd51));
    word(conn,0x118,1);
    link_at(car[2].rec,0x48,car[3].owner);
    CHECK(!stale_host_roster_removal(car[2].player,id,0xa3bd51));
    link_at(car[2].rec,0x48,car[2].owner);
    local_race_quitting=1;
    CHECK(!stale_host_roster_removal(car[2].player,id,0xa3bd51));
    local_race_quitting=0;
    left_room_pending=22;
    CHECK(!stale_host_roster_removal(car[2].player,id,0xa3bd51));
    left_room_pending=21;
    CHECK(stale_host_roster_removal(car[2].player,id,0xa3bd51));
    host_attempt_until=check_clock();
    CHECK(!stale_host_roster_removal(car[2].player,id,0xa3bd51));
    race_object_root=NULL;
    puts("PASS promoted host retains verified drivers through stale scans and honours real leaves");
}
static void reject_mismatch(int scenario) {
    prepare(4,1);
    if (scenario!=0) admit(2);
    switch (scenario) {
    case 0: break; /* Peer already gone from this connection. */
    case 1: id_at(car[2].session,0x20,123); break;
    case 2: left_room_pending=22; break;
    case 3: word(conn,0x118,2); break;
    case 4: id_at(car[3].player,0xa8,pid_for(2)); break;
    case 5: id_at(car[3].session,0x20,pid_for(2)); admit(3); break;
    case 6: id_at(car[2].session,0x20,pid_for(0)); break;
    case 7: link_at(car[2].owner,0x10,car[3].net); break;
    }
    add(2);
    CHECK(!ptr(car[2].rec,0x48) && !ptr(car[3].rec,0x48));
    CHECK(ptr(car[0].rec,0x48)==manager && ptr(car[1].rec,0x48)==manager);
}
static void check_recovery(void) {
    prepare(4,1);
    void *root[6]={NULL,NULL,NULL,NULL,NULL,manager}, *obj=root;
    race_object_root=&obj; native_take_racer_ownership=no_take;
    admit(2); arrived[2]=1; add(2);
    const uint64_t now=handoff_verify_next;
    CHECK(now && !repaired);
    restore_host_racers(21,now);
    restore_host_racers(21,now+100); /* a late stale native drop */
    CHECK(repaired==2);
    last_departure_room=21; last_departure_pid=pid_for(2);
    restore_host_racers(21,now+200);
    last_departure_pid=0;
    link_at(car[2].owner,0x10,car[3].net);
    restore_host_racers(21,now+300);
    link_at(car[2].owner,0x10,car[2].net);
    restore_host_racers(21,now+2100);
    CHECK(repaired==2);
    race_object_root=NULL;
    puts("PASS repair requires current ownership, live membership and an active handoff");
}
static void check_guest_proof(void) {
    prepare(5,1);
    void *root[6]={NULL,NULL,NULL,NULL,NULL,manager}, *obj=root;
    race_object_root=&obj;
    diag_manager=manager;
    word(conn,0x118,2);
    for (int i=0;i<5;++i) {
        word(car[i].player,0x20,i==3 ? 0 : 8);
        car[i].entity[0x3b]=i==3;
        link_at(car[i].rec,0x48,car[1].owner);
    }
    confirmed_ranked=1; confirmed_room=21; repaired=0;
    guest_binding=(struct GuestBinding){.room=21,.host=pid_for(1),.connection=conn,.serial=11,.until=21000};
    char body[256];
    snprintf(body,sizeof body,"{\"alive\":true,\"ranked\":true,\"bound_peers\":\"v1;%" PRIu64
        ";%" PRIu64 ";%" PRIu64 "\"}",pid_for(0),pid_for(2),pid_for(3));
    CHECK(!parse_bound_peers("\"v1;1;1\"",guest_binding.peers));
    CHECK(!parse_bound_peers("\"v1;1;2;3;4;5;6;7;8;9\"",guest_binding.peers));
    CHECK(!parse_bound_peers("\"v1;1;18446744073709551616\"",guest_binding.peers));
    CHECK(!parse_bound_peers("\"v1;1;-3\"",guest_binding.peers));
    CHECK(!parse_bound_peers("\"v1;1;0\"",guest_binding.peers));
    CHECK(!parse_bound_peers("\"v1;1;\"",guest_binding.peers));
    receive_bound_peers_locked(21,10,pid_for(1),1000,1250,body);
    receive_bound_peers_locked(21,11,pid_for(0),1000,1250,body);
    receive_bound_peers_locked(21,11,pid_for(1),1000,4500,body);
    receive_bound_peers_locked(22,11,pid_for(1),1000,1250,body);
    CHECK(!guest_binding.count);
    for (int i=0;i<10;++i) {
        const uint64_t now=5000+i*1000;
        receive_bound_peers_locked(21,11,pid_for(1),now-250,now,body);
        CHECK(guest_binding.count==3);
        if (i==0) link_at(car[2].rec,0x48,car[2].owner);
        if (i==1) last_departure_pid=pid_for(2);
        if (i==2) race_lobby_host_pid=pid_for(3);
        if (i==3) car[2].entity[0x3b]=1;
        if (i==4) word(conn,0x118,1);
        if (i==5) guest_binding.connection=manager;
        if (i==6) handoff_host_lost=1;
        if (i==7) confirmed_ranked=0;
        restore_guest_racers(21,i==8 ? now+1001 : now);
        if (i!=9) CHECK(!repaired);
        link_at(car[2].rec,0x48,car[1].owner);
        last_departure_pid=0; race_lobby_host_pid=pid_for(1);
        car[2].entity[0x3b]=0; word(conn,0x118,2); guest_binding.connection=conn;
        handoff_host_lost=0; confirmed_ranked=1;
    }
    CHECK(repaired==1);
    restore_guest_racers(21,14001);
    receive_bound_peers_locked(21,11,pid_for(1),20999,21001,body);
    restore_guest_racers(21,21002);
    CHECK(!guest_binding.count && repaired==1);
    race_object_root=NULL;
    puts("PASS verified guest recovery, stale or foreign host, departed, local and unconfirmed peers excluded");
}

static void measure_recovery(int guest,uint64_t now,unsigned expected,int scan) {
    expected_mask=expected;
    repaired_mask=0;
    vector_checks=record_checks=object_checks=0;
    measuring=1;
    if (guest) {
        guest_binding.count=8;
        guest_binding.received=now;
        restore_guest_racers(21,now);
    } else restore_host_racers(21,now);
    measuring=0;
    CHECK(repaired_mask==expected);
    CHECK(vector_checks==scan && record_checks==4096*scan && object_checks==4096*scan);
    if (scan) printf("PASS %s 8 racers: %d vector, %d record, %d object checks, repaired=0x%x\n",
                     guest ? "guest" : "host",vector_checks,record_checks,object_checks,repaired_mask);
}

static void check_large_recovery(void) {
    prepare(8,1);
    void *root[6]={NULL,NULL,NULL,NULL,NULL,manager}, *obj=root;
    race_object_root=&obj;
    native_take_racer_ownership=no_take;
    diag_manager=manager;
    const uint64_t now=check_clock();
    handoff_verify_next=now;
    handoff_verify_until=now+2000;
    static Byte filler[4088][0x50], other[0x20];
    static void *large[4096];
    void *other_handle[6]={NULL,NULL,NULL,NULL,NULL,other};
    link_at(other,0x18,other_handle);
    for (int i=0;i<4088;++i) {
        link_at(filler[i],0x10,other);
        large[i]=filler[i];
    }
    /* The last matching kart must force a worst-case full sweep on both roles. */
    for (int i=0;i<8;++i) {
        large[4088+(i+5)%8]=car[i].rec;
        if (i>=2) {
            admit(i);
            link_at(car[i].rec,0x48,car[i].owner);
        }
    }
    link_at(manager,0x38,large);
    word(manager,0x28,4096);
    measure_recovery(0,now,0xfc,1); /* All six guests. */
    measure_recovery(0,now+99,0,0); /* Existing verification throttle. */
    link_at(car[7].rec,0x48,car[6].owner);
    measure_recovery(0,now+100,0x7c,1); /* Peer changed since the first sweep. */
    word(manager,0x28,4097);
    measure_recovery(0,now+200,0,0);
    word(manager,0x28,4096);
    word(conn,0x118,2);
    confirmed_ranked=1;
    confirmed_room=21;
    guest_binding=(struct GuestBinding){.room=21,.host=pid_for(1),.connection=conn,.serial=22,.until=now+2000};
    for (int i=0;i<8;++i) {
        guest_binding.peers[i]=pid_for(i);
        word(car[i].player,0x20,i==3 ? 0 : 8);
        car[i].entity[0x3b]=i==3;
        link_at(car[i].rec,0x48,car[1].owner);
    }
    measure_recovery(1,now+300,0xf4,1); /* No local, relay host or departed driver. */
    link_at(car[5].rec,0x48,car[5].owner);
    measure_recovery(1,now+400,0xd4,1);
    word(manager,0x28,4097);
    measure_recovery(1,now+500,0,0);
    race_object_root=NULL;
}
static Byte mask_entity[0x80], mask_data[0x40], mask_component[0xb0], mask_obj[0x30], mask_rec[0x60];
static void *mask_handle[6], *mask_meta_ptr=mask_data;
static int mask_ended,mask_sent,mask_first,other_taken,mask_lookups;
static void *ABI mask_lookup(void *ent,void *meta,int flags) {
    CHECK(meta==mask_data && flags==0);
    ++mask_lookups;
    return ent==mask_entity ? mask_component : NULL;
}
static void ABI mask_finish(void *m) {
    CHECK(m==mask_component && !ptr(m,0x50) && !(mask_entity[0x3b]&1));
    ++mask_ended;
    word(m,0xa8,3);
}
static uint64_t ABI mask_native_take(void *m,void *entity) {
    CHECK(m==manager && entity==mask_entity);
    ++other_taken;
    return 1;
}
static void ABI mask_queue(void *peer,void *rec,int sender) {
    if (rec!=mask_rec) { queue_mock(peer,rec,sender); return; }
    CHECK(peer==car[2].owner && sender==7);
    ++mask_sent;
}
static void ABI mask_add(void *m,void *net) {
    if (mask_first) handoff_queue_record(car[joining].owner,mask_rec,7);
    add_mock(m,net);
    if (!mask_first) handoff_queue_record(car[joining].owner,mask_rec,7);
}
/* The first peer sync in a five-player race included a replication handle
 * whose target had 3 at +0x18. Native component lookup followed it to 0x23.
 * Unknown records must still travel through the ordinary native path. */
static void check_non_entities(void **entities,uint16_t *ids,Byte *components) {
    prepare(5,1);
    queue_record_original=mask_queue;
    sync_manager=manager;
    sync_host_pid=pid_for(1);
    for (int i=0;i<8;++i) {
        entities[1]=i==0 || i==1 ? NULL : mask_entity;
        ids[1]=i==2 ? 1 : 0x8001;
        link_at(mask_entity,0x18,i==0 || i==3 ? (void *)(uintptr_t)3 : components);
        word(components,12,i==5 ? 0 : i==6 ? UINT32_MAX : 1);
        unreadable=i==4 ? components : i==7 ? ptr(components,0x20) : NULL;
        const int calls=mask_lookups, queued=mask_sent, taken=other_taken;
        for (int role=1;role<=2;++role) {
            sync_host_level=role==1;
            sync_guest_level=role==2 ? 3 : 0;
            handoff_bind_role=role;
            handoff_queue_record(car[2].owner,mask_rec,7);
            CHECK(mask_lookups==calls && mask_sent==queued+role && !ptr(mask_rec,0x48));
            CHECK(handoff_take_ownership(manager,mask_entity)==1 && other_taken==taken+role);
            CHECK(mask_lookups==calls);
        }
    }
    unreadable=NULL;
    sync_manager=NULL;
    sync_host_level=sync_guest_level=handoff_bind_role=0;
    sync_host_pid=0;
    mask_sent=other_taken=0;
    puts("PASS non-entity sync, inactive slot and malformed component lists bypass mask lookup on both roles");
}
static void check_masks(void) {
    Byte table[0x40]={0},keys[0x40]={0},components[0x28]={0};
    void *items[]={mask_component};
    void *world=table,*entities[2]={NULL,mask_entity};
    uint16_t ids[2]={0,0x8001};
    word(keys,12,2); link_at(keys,0x20,ids);
    link_at(table,0x20,entities); link_at(table,0x28,keys);
    handoff_mask_meta=&mask_meta_ptr; handoff_entity_table=&world;
    handoff_component=mask_lookup; handoff_end_mask=mask_finish;
    mask_handle[5]=mask_entity;
    word(components,12,1); link_at(components,0x20,items);
    link_at(mask_entity,0x18,components);
    link_at(mask_rec,0x10,mask_obj); link_at(mask_obj,0x18,mask_handle);
    link_at(mask_component,0x18,mask_entity); link_at(mask_component,0x10,mask_data);
    link_at(mask_component,0x28,car[3].eh); word(mask_component,0x34,4);
    link_at(mask_component,0x48,mask_handle); link_at(mask_component,0x68,mask_data);
    take_ownership_original=mask_native_take;
    check_non_entities(entities,ids,components);
    for (mask_first=0;mask_first<2;++mask_first) {
        prepare(4,1);
        mask_sent=0; link_at(mask_rec,0x48,NULL);
        queue_record_original=mask_queue; add_peer_original=mask_add;
        handoff_bind_role=1;
        CHECK(!handoff_take_ownership(manager,mask_entity));
        handoff_bind_role=0;
        admit(2); arrived[2]=1; add(2);
        CHECK(!mask_sent && !ptr(mask_rec,0x48));
        admit(3); arrived[3]=1; add(3);
        CHECK(mask_sent==1 && ptr(mask_rec,0x48)==car[3].owner);
    }
    handoff_bind_role=2;
    CHECK(!handoff_take_ownership(manager,mask_entity));
    link_at(mask_rec,0x48,NULL);
    sync_manager=manager;sync_host_pid=pid_for(1);sync_guest_level=3;sync_other_count=0;
    handoff_queue_record(car[1].owner,mask_rec,7);
    CHECK(sync_other_count==0 && ptr(mask_rec,0x48)==car[1].owner && mask_sent==1);
    sync_guest_level=sync_other_count=0;sync_manager=NULL;
    for (int i=0;i<5;i++) {
        if (i==0) mask_entity[0x3b]=1;
        else if (i<4) link_at(mask_component,0x48+8*i,mask_data);
        else word(mask_component,0x34,8);
        CHECK(handoff_take_ownership(manager,mask_entity)==1);
        mask_entity[0x3b]=0; word(mask_component,0x34,4);
        if (i>0 && i<4) link_at(mask_component,0x48+8*i,NULL);
    }
    handoff_bind_role=0;
    CHECK(handoff_take_ownership(manager,mask_entity)==1 && other_taken==6);
    puts("PASS mask host and guest ownership, relay order, ordinary and timed items");
    for (int n=4;n<=8;++n) {
        prepare(n,1);
        const float seconds=(n%2 ? 8.5f : 12.5f);
        memcpy(mask_data+0x14,&seconds,4);
        const uint64_t t=100000*n, expiry=t+(uint64_t)(1000*seconds)+1200;
        memset(&mask_watch,0,sizeof mask_watch);
        word(mask_component,0xa8,n%3); mask_ended=0;
        poll_handoff_masks(21,t-1);
        CHECK(!mask_ended && !mask_watch.room);
        watch_handoff_masks(21,race,t);poll_handoff_masks(21,t);
        watch_handoff_masks(21,race,t+2000);poll_handoff_masks(21,t+2000);
        poll_handoff_masks(21,expiry-250);CHECK(!mask_ended);
        poll_handoff_masks(21,expiry);CHECK(mask_ended==1);
        poll_handoff_masks(21,expiry+1000);CHECK(mask_ended==1);
        word(mask_component,0xa8,1);
        watch_handoff_masks(21,race,t+20000);poll_handoff_masks(21,t+20000);
        link_at(mask_component,0x68,table);
        poll_handoff_masks(21,expiry+20000);CHECK(mask_ended==1);
        link_at(mask_component,0x50,table);
        poll_handoff_masks(21,expiry+40000);CHECK(mask_ended==1);
        link_at(mask_component,0x50,NULL);link_at(mask_component,0x68,mask_data);
        watch_handoff_masks(21,race,t+60000);poll_handoff_masks(21,t+60000);
        ++session_generation;
        poll_handoff_masks(21,expiry+60000);CHECK(!mask_watch.room && mask_ended==1);
    }
    handoff_component=NULL;handoff_end_mask=NULL;handoff_entity_table=NULL;
    puts("PASS mask expiry for 4-8 racers, stock durations, renewed pickup, multiple migrations and reset");
}
int main(void) {
    for (int n=2;n<=8;++n) {
        grid(n,1,0); grid(n,1,1); grid(n,1,2);
        printf("PASS %d starters, %d returning guests\n",n,n-2);
    }
    for (int h=1;h<8;++h) grid(8,h,h%2);
    puts("PASS successive host changes with reused peer storage");
    for (int i=0;i<8;++i) reject_mismatch(i);
    puts("PASS inactive, unrelated, stale and ambiguous peers rejected");
    check_stale_roster();
    check_recovery();
    check_guest_proof();
    check_large_recovery();
    check_masks();
    return 0;
}
