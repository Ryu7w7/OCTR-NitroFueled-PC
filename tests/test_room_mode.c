#include "../src/runtime_room_mode.c"
#include <assert.h>
#include <unistd.h>

void (*runtime_online_mode_chosen)(int, int);
static int active_speed;
void runtime_speed_mode_set(int enabled) { active_speed = enabled; }
int runtime_speed_mode_enabled(void) { return active_speed; }
int runtime_online_mode_private_speed(void) { return 0; }
/* N.Sane Mode: the room mode RyuNET calls "nsane" (2). */
static int active_nsane;
void runtime_nsane_mode_set(int enabled) { active_nsane = enabled; }
int runtime_nsane_mode_enabled(void) { return active_nsane; }
int runtime_online_mode_private_nsane(void) { return 0; }
static int in_private;
int runtime_online_mode_in_private(void) { return in_private; }
static int active_elimination;
void runtime_elimination_mode_set(int enabled) { active_elimination = enabled; }
int runtime_elimination_mode_enabled(void) { return active_elimination; }
int runtime_online_mode_private_elimination(void) { return 0; }
/* Crossworld (4): the mode and the order of its tracks */
static int active_crossworld, draws;
static char room_deck[80];
void runtime_crossworld_mode_set(int enabled) { active_crossworld = enabled; }
int runtime_crossworld_mode_enabled(void) { return active_crossworld; }
int runtime_online_mode_private_crossworld(void) { return 0; }
void runtime_crossworld_draw(char *deck, size_t size) { snprintf(deck, size, "xAB%d", ++draws); }
int runtime_crossworld_deck_set(const char *deck) { snprintf(room_deck, sizeof room_deck, "%s", deck); return 1; }
void runtime_race_options_leave_room(void) {}
static int kept_mode = -1;
void runtime_online_mode_private_keep(int mode) { kept_mode = mode; }
static const char *party_host;          /* the game says: a guest of this one */
int runtime_party_follow_host(void) { if (party_host) runtime_room_mode_follow(party_host); return party_host != NULL; }
static int requested_leave, requested_fresh;
void runtime_online_mode_request_leave(int fresh) { ++requested_leave; requested_fresh += fresh; }
void runtime_online_mode_adopt(int speed) { active_speed = speed == 1; active_crossworld = speed == 4; }
int runtime_public_itemless_announce(void) { return 1; }
void runtime_public_itemless_party_ready(void) {}
const char *runtime_np_get_online_name(void) { return "TestHost"; }

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t condition = PTHREAD_COND_INITIALIZER;
static int requests, release_first, last_speed;
static char last_target[256];
static int get_status = 200;
static const char *get_body = "mode speed\n";
static int leave_during_get, block_get, entered_get;
int runtime_ryunet_request(const char *method, const char *target, char *body, size_t size) {
    if (!strcmp(method, "GET")) {
        pthread_mutex_lock(&lock);
        entered_get = 1;
        pthread_cond_broadcast(&condition);
        while (block_get) pthread_cond_wait(&condition, &lock);
        pthread_mutex_unlock(&lock);
        assert(strstr(target, "/ryunet/room-mode?host=TestGuestRoom&format=text") ||
               strstr(target, "/ryunet/room-mode?host=TestHost&format=text"));
        if (leave_during_get) runtime_room_mode_left();
        snprintf(body, size, "%s", get_body);
        return get_status;
    }
    assert(!strcmp(method, "POST"));
    pthread_mutex_lock(&lock);
    ++requests;
    pthread_cond_broadcast(&condition);
    while (requests == 1 && !release_first) pthread_cond_wait(&condition, &lock);
    last_speed = strstr(target, "mode=speed") != NULL;
    snprintf(last_target, sizeof last_target, "%s", target);
    pthread_mutex_unlock(&lock);
    snprintf(body, size, "status ok\n");
    return 200;
}

static void test_publish_order(void) {
    active_speed = 1;
    publish_mode(0);
    pthread_mutex_lock(&lock);
    while (!requests) pthread_cond_wait(&condition, &lock);
    pthread_mutex_unlock(&lock);
    for (int i=0; i<20; ++i) publish_mode(i % 2);
    pthread_mutex_lock(&lock);
    release_first = 1;
    pthread_cond_broadcast(&condition);
    pthread_mutex_unlock(&lock);
    for (int i=0; i<1000; ++i) {
        pthread_mutex_lock(&publish_lock);
        int running = publish_running;
        pthread_mutex_unlock(&publish_lock);
        if (!running) {
            assert(requests == 2 && last_speed == 1);
            puts("Room mode: delayed writes preserve latest selection");
            assert(runtime_room_mode_ready());
            return;
        }
        const struct timespec delay = {0, 1000000};
        nanosleep(&delay, NULL);
    }
    assert(!"publisher did not finish");
}

static void await_publish(void) {
    for (int i=0;i<2000;++i) {
        pthread_mutex_lock(&publish_lock);
        const int running=publish_running;
        pthread_mutex_unlock(&publish_lock);
        if (!running) return;
        const struct timespec delay={0,1000000}; nanosleep(&delay,NULL);
    }
    assert(!"publisher did not finish");
}
static int await_mode(void) {
    int result=runtime_room_mode_begin_race();
    for (int i=0;result<0 && i<2000;++i) {
        const struct timespec delay={0,1000000}; nanosleep(&delay,NULL);
        result=runtime_room_mode_begin_race();
    }
    assert(result>=0); return result;
}
int main(void) {
    test_publish_order();
    active_speed = 1;
    alarm(5);
    block_get = 1;
    assert(runtime_room_mode_begin_race() == -1);
    pthread_mutex_lock(&lock);
    while (!entered_get) pthread_cond_wait(&condition, &lock);
    pthread_mutex_unlock(&lock);
    for (int i=0; i<100; ++i) assert(runtime_room_mode_begin_race() == -1);
    pthread_mutex_lock(&lock);
    block_get = 0;
    pthread_cond_broadcast(&condition);
    pthread_mutex_unlock(&lock);
    assert(await_mode());
    assert(runtime_room_mode_race_frozen());
    runtime_room_mode_end_race();
    assert(!runtime_room_mode_race_frozen());
    alarm(0);
    get_body = "mode normal\n";
    int told = requests;
    assert(!await_mode()); /* Server forgot a host's Itemless publication. */
    await_publish();
    assert(requests == told + 1 && last_speed); /* told again: the next try begins */
    get_body = "mode speed\n";
    assert(await_mode());
    runtime_room_mode_end_race();
    strcpy(followed_host, "TestGuestRoom");
    Follow peer = {.generation = follow_generation};
    assert(runtime_room_mode_following());
    follow_update(&peer, 1);
    assert(active_speed == 1);
    active_speed = 0; /* A local UI reset must be repaired even without a host change. */
    follow_update(&peer, 1);
    assert(active_speed == 1);

    get_status = 503;
    assert(!await_mode() && !race_frozen);
    get_status = 200; get_body = "mode speed stale";
    assert(!await_mode() && !race_frozen);
    get_body = "mode normal\n";
    assert(await_mode() && race_frozen && active_speed == 0);
    follow_update(&peer, 1); /* Response from before the final snapshot arrives late. */
    assert(active_speed == 0);
    get_status = 503;
    assert(await_mode()); /* CUP track two retains the frozen rules. */
    runtime_room_mode_joined("cusa13795-session-TestGuestRoom");
    assert(race_frozen && following(&peer)); /* Repeated session info isn't a new room. */
    runtime_room_mode_end_race();
    follow_update(&peer, 1);
    assert(active_speed == 1);
    get_status = 200; leave_during_get = 1;
    assert(!await_mode()); /* Leaving during verification invalidates its reply. */
    leave_during_get = 0;
    runtime_room_mode_left();
    follow_update(&peer, 1); /* A response from the old room cannot alter the new one. */
    assert(active_speed == 0 && !runtime_room_mode_following() && !race_frozen);
    assert(requested_leave>0 && requested_fresh==0); /* Native cleanup is queued, not run on the worker. */
    strcpy(followed_host, "TestGuestRoom");
    const int leaves = requested_leave;
    runtime_room_mode_takeover();
    assert(!runtime_room_mode_following() && requested_leave == leaves);
    /* A guest whose following ended by itself (its own old session deleted) races with the host's mode all the same */
    runtime_room_mode_left();
    get_status = 200; get_body = "mode speed\n";
    runtime_room_mode_joined("cusa13795-session-TestGuestRoom");
    runtime_room_mode_left();
    char last[24];
    runtime_room_mode_last_host(last);
    assert(!strcmp(last, "TestGuestRoom") && !runtime_room_mode_following());
    party_host = last; active_speed = 0;
    const int fresh = requested_fresh;
    assert(await_mode() && active_speed == 1 && runtime_room_mode_following() && requested_fresh == fresh);
    runtime_room_mode_end_race();
    /* and who takes the room over keeps its mode */
    party_host = NULL; in_private = 1; active_speed = 1;
    runtime_room_mode_takeover();
    assert(kept_mode == 1 && !runtime_room_mode_following());
    runtime_room_mode_last_host(last);
    assert(!last[0]);
    in_private = 0;
    /* Crossworld, the host: the order goes with the mode, the race begins only with its own, and the next one has another */
    runtime_room_mode_left();
    in_private = 1; active_speed = 0; active_crossworld = 1;
    publish_mode(4);
    await_publish();
    assert(strstr(last_target, "mode=crossworld&deck=xAB1&format=text") && !strcmp(room_deck, "xAB1"));
    get_body = "mode crossworld xAB9\n";
    assert(!await_mode());                    /* another race's */
    await_publish();
    get_body = "mode crossworld\n";
    assert(!await_mode());
    await_publish();
    assert(strstr(last_target, "deck=xAB3") && !strcmp(room_deck, "xAB3"));
    get_body = "mode crossworld xAB3\n";
    assert(await_mode());
    runtime_room_mode_end_race();
    await_publish();
    assert(strstr(last_target, "deck=xAB4") && !strcmp(room_deck, "xAB4"));
    /* a new room: RyuNET has Normal from the menus, and the selector opens on Crossworld (2026-12-26) */
    active_crossworld = 0;
    runtime_room_mode_hosting();
    await_publish();
    assert(strstr(last_target, "mode=normal"));
    active_crossworld = 1;
    assert(!runtime_room_mode_ready());       /* never a start with another mode told */
    await_publish();
    assert(strstr(last_target, "deck=xAB5") && runtime_room_mode_ready());
    runtime_room_mode_hosting();
    await_publish();
    active_crossworld = 1;
    runtime_room_mode_shown(4);
    await_publish();
    assert(strstr(last_target, "deck=xAB6") && runtime_room_mode_ready());
    told = requests;
    runtime_room_mode_shown(4);
    await_publish();
    assert(requests == told);
    /* and a guest: the host's order */
    strcpy(followed_host, "TestGuestRoom");
    get_body = "mode crossworld yCDE\n";
    assert(await_mode() && active_crossworld && !strcmp(room_deck, "yCDE"));
    runtime_room_mode_end_race();
    await_publish();
    assert(draws == 6);
    told = requests;
    runtime_room_mode_shown(0);               /* a guest tells nothing */
    await_publish();
    assert(requests == told);
    get_body = "mode speed\n";
    assert(await_mode() && active_speed && !active_crossworld);
    puts("Room mode: Crossworld's order is the host's, and a new one each race");
    puts("Room mode: verified loading, frozen CUP rules, stale responses and room leave passed");
}
