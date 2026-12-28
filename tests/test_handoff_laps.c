/* Offline heartbeat fixture. The HTTP worker runs on a separate thread with a stub transport. */
#include "../src/runtime_public_itemless.c"
int runtime_crossworld_mode_enabled(void) { return 0; }
int runtime_online_mode_private_newer_track(void) { return 0; }
int runtime_grid_late(char *out,size_t size) { if (size) out[0]=0; return 0; }
#include <assert.h>

static pthread_t game_thread;
static int racing=1, dispatches, switch_on_callback;
static char sent_target[512], response[1536];
static struct LapRow delivered[8];

const char *runtime_np_get_online_name(void) { return "Player"; }
uint64_t runtime_ryunet_last_sent_ms(void) { return 0; }
int runtime_ryunet_request(const char *method,const char *target,char *body,size_t size) {
    assert(!pthread_equal(game_thread,pthread_self()) && !strcmp(method,"GET"));
    assert(strlen(target)<sizeof sent_target && strlen(response)<size);
    strcpy(sent_target,target);
    strcpy(body,response);
    return 200;
}
int runtime_replay_race_active(void) {
    assert(pthread_equal(game_thread,pthread_self()));
    return racing;
}
void runtime_online_lap_sync(uint64_t room,uint64_t seed,uint64_t pid,const int *ticks,int count) {
    assert(pthread_equal(game_thread,pthread_self()));
    assert(!pthread_mutex_trylock(&mode_lock));
    assert(room==confirmed_room && seed==vote_seed && count>=1 && count<=(confirmed_itemless ? 3 : 5));
    assert(dispatches<8);
    struct LapRow *r=&delivered[dispatches++];
    r->pid=pid;
    r->count=count;
    memcpy(r->ticks,ticks,(size_t)count*sizeof *ticks);
    if (switch_on_callback) ++race_lobby_host_pid;
    pthread_mutex_unlock(&mode_lock);
}

static void heartbeat(void) {
    dispatches=0;
    room_alive_busy=1;
    pthread_t thread;
    assert(!pthread_create(&thread,NULL,room_alive_worker,(void *)(uintptr_t)34));
    assert(!pthread_join(thread,NULL));
    assert(!room_alive_busy && !dispatches);
}

static void respond(const char *text) {
    int n=snprintf(response,sizeof response,
        "{\"alive\":true,\"ranked\":true,\"host_pid\":42,\"lap_sync\":\"%s\"}\n",text);
    assert(n>0 && (size_t)n<sizeof response);
}

int main(void) {
    game_thread=pthread_self();
    confirmed_room=matchmaking_room=vote_room=left_room_pending=34;
    race_lobby_host_pid=42;
    vote_seed=91;
    room_alive_racing=had_public_race=confirmed_ranked=1;
    const int local[]={100,200,300,400,INT32_MAX};
    const int bad[]={100,201,300};
    respond("v1;91;4=100,200;6=120");
    heartbeat();
    assert(!strcmp(sent_target,"/ryunet/room-alive?name=Player&room=34&race=1&lap_seed=91&lap_ticks=0"));
    dispatch_laps(check_clock());
    dispatch_laps(check_clock());
    assert(dispatches==2 && delivered[0].pid==4 && delivered[0].count==2 && delivered[0].ticks[1]==200);
    assert(delivered[1].pid==6 && delivered[1].count==1 && delivered[1].ticks[0]==120);
    guest_binding=(struct GuestBinding){.room=34,.host=42,.serial=1,.until=UINT64_MAX,.connection=&racing};
    strcpy(response,"{\"alive\":true,\"bound_peers\":\"v1;4;6\",\"host_pid\":42,"
                    "\"lap_sync\":\"v1;91;4=121\",\"min_players\":3,\"now_ms\":1797314451034,"
                    "\"players\":3,\"ranked\":true,\"ready_at_ms\":0,\"ready_ms\":-2,\"requeued\":false}\n");
    heartbeat();
    dispatch_laps(check_clock());
    assert(strstr(sent_target,"&bound_host=42&lap_seed=91&lap_ticks=0"));
    assert(guest_binding.count==2 && dispatches==1 && delivered[0].ticks[0]==121);
    guest_binding=(struct GuestBinding){0};

    runtime_public_lap_submit(35,91,bad,3);
    runtime_public_lap_submit(34,92,bad,3);
    runtime_public_lap_submit(34,91,NULL,2);
    runtime_public_lap_submit(34,91,(int[]){0},1);
    runtime_public_lap_submit(34,91,(int[]){3,3},2);
    runtime_public_lap_submit(34,91,local,6);
    assert(!local_laps.count);
    runtime_public_lap_submit(34,91,local,2);
    runtime_public_lap_submit(34,91,bad,3);
    runtime_public_lap_submit(34,91,local,1);
    assert(local_laps.count==2 && local_laps.ticks[1]==200);
    handoff_host_lost=1;
    runtime_public_lap_submit(34,91,local,5);
    heartbeat();
    assert(strstr(sent_target,"&host_lost=1&lap_seed=91&lap_ticks=100,200,300,400,2147483647"));
    assert(!pending_laps.count);
    handoff_host_lost=0;
    race_lobby_host_pid=43;
    heartbeat();
    assert(strstr(sent_target,"&lap_ticks=100,200,300,400,2147483647") && !pending_laps.count);
    race_lobby_host_pid=42;

    const char *invalid[]={"v1;91", "v2;91;4=10","v1;92;4=10","v1;91;0=10","v1;91;01=10",
        "v1;91;4=10;4=20","v1;91;4=10;6=","v1;91;4=10;6=10,","v1;91;4=10;6=10;",
        "v1;91;4=10;6=+1","v1;91;4=10;6=-1","v1;91;4=10;6=0","v1;91;4=10;6=001",
        "v1;91;4=10;6=3,3","v1;91;4=10;6=3,2","v1;91;4=10;6=2147483648",
        "v1;91;4=10;18446744073709551616=1","v1;91;4=10;6=1,2,3,4,5,6",
        "v1;91;1=1;2=1;3=1;4=1;5=1;6=1;7=1;8=1;9=1","v1;91;4=10x","v1;91;4=10\"x"};
    const struct LapRace key=lap_race_locked(34);
    for (size_t i=0;i<sizeof invalid/sizeof *invalid;++i) {
        respond(invalid[i]);
        receive_laps_locked(key,100,200,response);
        assert(!pending_laps.count);
    }
    const char *bad_json[]={
        "{\"ranked\":true,\"host_pid\":42,\"lap_sync\":\"v1;91;4=10\"}",
        "{\"ranked\":true,\"alive\":false,\"host_pid\":42,\"lap_sync\":\"v1;91;4=10\"}",
        "{\"ranked\":false,\"alive\":true,\"host_pid\":42,\"lap_sync\":\"v1;91;4=10\"}",
        "{\"ranked\":true,\"alive\":true,\"host_pid\":42x,\"lap_sync\":\"v1;91;4=10\"}",
        "{\"ranked\":true,\"alive\":true,\"host_pid\":42,\"lap_sync\":\"v1;91;4=10\"",
        "{\"ranked\":true,\"alive\":true,\"host_pid\":42,\"lap_sync\":\"v1;91;4=10\"}garbage",
        "{\"ranked\":true,\"alive\":true,\"host_pid\":42,\"lap_sync\":\"v1;91;4=10\",}",
        "{\"ranked\":true,\"alive\":true,\"host_pid\":42,\"lap_sync\":\"v1;91;4=10\",\"lap_sync\":\"v1;91;4=20\"}"};
    for (size_t i=0;i<sizeof bad_json/sizeof *bad_json;++i) {
        receive_laps_locked(key,100,200,bad_json[i]);
        assert(!pending_laps.count);
    }
    respond("v1;91;4=10;6=20");
    receive_laps_locked(key,100,2601,response);
    receive_laps_locked(key,100,99,response);
    assert(!pending_laps.count);
    heartbeat();
    dispatch_laps(pending_laps.sent+2501);
    assert(!dispatches);
    heartbeat();
    ++vote_seed;
    dispatch_laps(check_clock());
    assert(!dispatches);
    --vote_seed;
    heartbeat();
    ++race_lobby_host_pid;
    dispatch_laps(check_clock());
    assert(!dispatches);
    --race_lobby_host_pid;
    heartbeat();
    racing=0;
    dispatch_laps(check_clock());
    assert(!dispatches);
    racing=1;
    heartbeat();
    switch_on_callback=1;
    dispatch_laps(check_clock());
    assert(dispatches==1);
    switch_on_callback=0;
    --race_lobby_host_pid;
    heartbeat();
    ++session_generation;
    dispatch_laps(check_clock());
    assert(!dispatches);
    confirmed_itemless=1;
    respond("v1;91;4=10;6=1,2,3,4");
    runtime_public_lap_submit(34,91,local,4);
    heartbeat();
    assert(strstr(sent_target,"&lap_ticks=0") && !pending_laps.count);
    respond("v1;91;4=1,2,3");
    runtime_public_lap_submit(34,91,local,3);
    heartbeat();
    dispatch_laps(check_clock());
    assert(strstr(sent_target,"&lap_ticks=100,200,300") && dispatches==1);
    confirmed_itemless=0;
    vote_seed=UINT64_MAX;
    char large[800]="v1;18446744073709551615";
    for (int i=0;i<8;++i)
        snprintf(large+strlen(large),sizeof large-strlen(large),
            ";%" PRIu64 "=1000000001,1000000002,1000000003,1000000004,2147483647",UINT64_MAX-i);
    respond(large);
    heartbeat();
    dispatch_laps(check_clock());
    assert(dispatches==8 && delivered[7].ticks[4]==INT32_MAX);
    for (int i=0;i<8;++i) assert(delivered[i].pid==UINT64_MAX-i);
    confirmed_ranked=0;
    heartbeat();
    assert(!strstr(sent_target,"&lap_") && !pending_laps.count);
    confirmed_ranked=1;
    local_race_quitting=1;
    heartbeat();
    assert(!strstr(sent_target,"&lap_") && !pending_laps.count);
    local_race_quitting=0;
    room_alive_racing=0;
    heartbeat();
    assert(!strstr(sent_target,"&lap_") && !pending_laps.count);
    puts("Ranked lap heartbeat tests passed");
    return 0;
}
