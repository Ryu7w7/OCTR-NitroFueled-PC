/* Offline reproduction of pre-GO stalls. Same transport worker as the game.
 * No native game or real network connection is needed. */
#include "../src/runtime_public_itemless.c"
int runtime_crossworld_mode_enabled(void) { return 0; }
int runtime_online_mode_private_newer_track(void) { return 0; }
int runtime_grid_late(char *out,size_t size) { if (size) out[0]=0; return 0; }
#include <assert.h>
static pthread_t game;
static char target_sent[768];
static const char *reply;
static int switched;
const char *runtime_np_get_online_name(void) { return "Test"; }
uint64_t runtime_ryunet_last_sent_ms(void) { return 0; }
int runtime_ryunet_request(const char *method,const char *target,char *out,size_t n) {
    assert(!pthread_equal(game,pthread_self()) && !strcmp(method,"GET"));
    assert(strlen(target)<sizeof target_sent && strlen(reply)<n);
    strcpy(target_sent,target); strcpy(out,reply);
    return 200;
}
static void ABI back(void) { assert(pthread_equal(game,pthread_self())); ++switched; }
static void beat(int phase) {
    grid_phase=phase;
    room_alive_busy=1;
    pthread_t th;
    assert(!pthread_create(&th,NULL,room_alive_worker,(void *)(uintptr_t)41));
    assert(!pthread_join(th,NULL));
    assert(!switched);
}
int main(void) {
    game=pthread_self();
    confirmed_room=matchmaking_room=vote_room=left_room_pending=41;
    race_lobby_host_pid=42;
    vote_seed=91;
    native_return_to_lobby=back;
    room_alive_racing=had_public_race=confirmed_ranked=1;
    const uint64_t now=check_clock();
    reply="{\"alive\":true,\"ranked\":true,\"host_pid\":42,\"grid_retry\":91}";
    assert(grid_sample_locked(41,now-38000,1,1,0)==GRID_NONE);
    assert(grid_sample_locked(41,now-35000,1,0,0)==GRID_WAIT);
    assert(grid_sample_locked(41,now-1,1,0,0)==GRID_WAIT);
    race_join_room=41;
    assert(grid_sample_locked(41,now,1,0,0)==GRID_WAIT);
    race_join_room=0;
    beat(grid_sample_locked(41,now,1,0,0));
    assert(strstr(target_sent,"&grid=stuck") && grid_progress.pending);
    race_lobby_host_pid=12;
    assert(!grid_retry_locked(41,check_clock(),0));
    race_lobby_host_pid=42;
    beat(grid_sample_locked(41,now,1,0,0));
    assert(!grid_retry_locked(41,check_clock(),0.1f));
    beat(grid_sample_locked(41,now,1,0,0));
    assert(!grid_retry_locked(41,check_clock()+1600,0));
    beat(grid_sample_locked(41,now,1,0,0));
    assert(grid_retry_locked(41,check_clock(),0));
    assert(!grid_retry_locked(41,check_clock(),0));
    room_alive_racing=0;
    beat(grid_sample_locked(41,now+2000,0,0,0));
    assert(strstr(target_sent,"&race=0") && strstr(target_sent,"&grid_back=91"));
    forget_ballot_locked();
    room_alive_racing=1;
    assert(grid_sample_locked(41,now,1,0,0.001f)==GRID_GO);
    beat(grid_sample_locked(41,now+50000,1,0,0));
    assert(strstr(target_sent,"&grid=go") && !grid_progress.pending);
    race_handoff_departed_pid=12;
    handoff_host_lost=1;
    guest_binding=(struct GuestBinding){.room=41,.host=42,.serial=1,.connection=&switched};
    beat(GRID_GO);
    assert(strstr(target_sent,"&rejoin_host=42"));
    race_join_room=41;
    beat(GRID_GO);
    assert(!strstr(target_sent,"rejoin_host"));
    race_join_room=handoff_host_lost=0;
    matchmaking_created=1;
    reply="{\"alive\":true,\"ranked\":true,\"host_pid\":42,\"rejoin_window\":91}";
    beat(GRID_GO);
    assert(host_attempt_until>now+7000);
    beat(GRID_GO);
    assert(strstr(target_sent,"&rejoin_ready=91"));
    assert(grid_sample_locked(9,now,1,0,0)==GRID_NONE);
    confirmed_ranked=0;
    assert(grid_sample_locked(41,now,1,0,0)==GRID_NONE);
    puts("PASS stalled grid, host switch, retry acknowledgement, movement and stale reply guards");
    return 0;
}
