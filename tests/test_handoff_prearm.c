/* Offline regression test. Compile with GCC -O2 -fwhole-program -pthread -Isrc.
 * A native connection switch can add a replication peer before it returns. */
#include "../src/runtime_public_itemless.c"
int runtime_crossworld_mode_enabled(void) { return 0; }
int runtime_online_mode_private_newer_track(void) { return 0; }
int runtime_grid_late(char *out,size_t size) { if (size) out[0]=0; return 0; }
volatile unsigned runtime_memory_changes; /* mock guest mapping generation */
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

int runtime_replay_race_active(void) { return 1; }
int runtime_online_mode_lobby_open(void) { return 0; }
const char *runtime_np_get_online_name(void) { return "Fixture"; }
int runtime_host_readable(const void *p, size_t size) { (void)size; return p != NULL; }
void runtime_host_readable_cache(int on) { (void)on; }
int runtime_net_peer_stats(char *out, size_t size) { if (size) *out=0; return 0; }

static void *network[16], *network_root=network, *race[5], *other_race[5], *replication[3];
static unsigned char connection[0x120], manager[0x100], peer[0x80], record[0x50];
static int expected_role, inline_add, peer_calls, sent;

static uint64_t ABI take_mock(void *objects, void *entity) {
    (void)objects; (void)entity;
    CHECK(0);
    return 0;
}
static void ABI queue_mock(void *to, void *rec, int sender) {
    (void)sender;
    CHECK(to==peer && rec==record);
    ++sent;
}
static void ABI add_mock(void *m, void *to) {
    CHECK(m==manager && to==peer);
    CHECK(sync_manager==manager && handoff_sync_role==expected_role);
    CHECK(sync_guest_level==(expected_role==2 ? 3 : 0));
    CHECK(sync_host_level==(expected_role==1 ? 1 : 0));
    ++peer_calls;
    handoff_queue_record(to,record,0);
}
static void ABI switch_mock(void *r, void *c) {
    CHECK(c==connection && (r==race || r==other_race));
    CHECK(handoff_sync_role==expected_role);
    CHECK(expected_role ? handoff_sync_until>check_clock() : !handoff_sync_until);
    if (inline_add) handoff_add_peer(manager,peer);
    memcpy((unsigned char *)ptr(r,0x20)+0x10,&c,sizeof c);
}
static void bind_role(void *r, int role, int want, int synchronous) {
    memcpy(connection+0x118,&role,sizeof role);
    expected_role=want;
    inline_add=synchronous;
    race_connection_switch(r,connection);
    CHECK(!handoff_bind_role);
}
static void lose_host(void) {
    race_connection_switch(race,NULL);
    CHECK(handoff_host_lost && handoff_held_race==race);
}

int main(void) {
    /* A stale remote kart must never be sent by either role. */
    unsigned char racer[0x30]={0}, player[0xb0]={0}, entity[0x40]={0}, list[0x28]={0};
    void *rows[]={racer}, *root[3]={NULL,NULL,list}, *race_root=root;
    void *player_handle[6]={0}, *entity_handle[6]={0}, *object[4]={0};
    void *p=player_handle;
    player_handle[5]=player; entity_handle[5]=entity;
    memcpy(racer+0x10,&p,sizeof p);
    p=entity_handle; memcpy(racer+0x20,&p,sizeof p);
    object[3]=entity_handle; p=object; memcpy(record+0x10,&p,sizeof p);
    p=rows; memcpy(list+0x20,&p,sizeof p);
    *(int *)(list+12)=1;
    *(unsigned *)(player+0x20)=8;
    *(uint64_t *)(player+0xa8)=11;
    race_racers=&race_root;
    race_lobby_host_pid=11;
    network_manager=&network_root; network[15]=race;
    race[4]=other_race[4]=replication;
    left_room_pending=matchmaking_room=21;
    confirmed_ranked=1; confirmed_room=21; race_handoff_departed_pid=22;
    native_race_switch_original=switch_mock;
    add_peer_original=add_mock; queue_record_original=queue_mock;
    take_ownership_original=take_mock;
    HO.enabled=HO.bind_keep=HO.host_sync=1;
    HO.guest_sync=3; HO.sync_ms=15000; HO.watch_ms=HO.diag_ms=0;

    lose_host();
    bind_role(race,2,2,1);
    CHECK(binding_current_locked(21,check_clock()) && guest_binding.host==11);
    const uint64_t previous_serial=guest_binding.serial;
    CHECK(peer_calls==1 && !sent && ptr(record,0x48)==peer);
    CHECK(!handoff_sync_until && !handoff_host_lost);
    puts("PASS inline guest sync consumed once");

    memset(record+0x48,0,sizeof(void *));
    lose_host();
    bind_role(race,1,1,1);
    CHECK(!binding_current_locked(21,check_clock()));
    CHECK(peer_calls==2 && !sent && !ptr(record,0x48));
    handoff_add_peer(manager,peer);
    CHECK(peer_calls==3 && !sent && handoff_sync_role==1 && handoff_sync_until);
    puts("PASS host sync covers inline and later guests");

    lose_host();
    CHECK(!handoff_sync_role && !handoff_sync_until);
    bind_role(other_race,1,0,0);
    bind_role(race,0,0,0);
    CHECK(handoff_host_lost && handoff_held_race==race);
    bind_role(race,2,2,0);
    CHECK(binding_current_locked(21,check_clock()) && guest_binding.serial!=previous_serial);
    CHECK(handoff_sync_until);
    handoff_add_peer(manager,peer);
    CHECK(peer_calls==4 && !sent && !handoff_sync_until);
    puts("PASS stale role retired, unrelated bind ignored, delayed guest sync preserved");

    lose_host(); HO.sync_ms=0;
    bind_role(race,1,0,0);
    HO.sync_ms=15000;
    bind_role(race,1,0,0);
    lose_host(); HO.bind_keep=0;
    bind_role(race,2,0,0);
    CHECK(!binding_current_locked(21,check_clock()));
    CHECK(peer_calls==4 && !sent);
    puts("PASS disabled and ordinary switches do not arm filters");
    return 0;
}
