/* cc -D_GNU_SOURCE -std=c11 -O2 -ffunction-sections -fdata-sections -Isrc
 * tests/test_item_lead_timestep.c -Wl,--gc-sections -lm -o /tmp/test-item-lead */
#include <assert.h>
#include <time.h>
static double test_time;
#ifdef _WIN32
#include <windows.h>
static BOOL WINAPI test_frequency(LARGE_INTEGER *p) { p->QuadPart=1000000000; return TRUE; }
static BOOL WINAPI counter(LARGE_INTEGER *p) { p->QuadPart=(long long)(test_time*1e9+0.5); return TRUE; }
#define QueryPerformanceCounter counter
#define QueryPerformanceFrequency test_frequency
#define setenv(k,v,o) _putenv_s(k,v)
#define unsetenv(k) _putenv_s(k,"")
#else
static int test_clock_gettime(clockid_t clock, struct timespec *ts) {
    (void)clock;
    ts->tv_sec = (time_t)test_time;
    ts->tv_nsec = (long)((test_time - ts->tv_sec) * 1e9 + 0.5);
    return 0;
}
#define clock_gettime test_clock_gettime
#endif
#include "../src/runtime_item_lead.c"
#undef clock_gettime

void *rr_ptr(size_t offset) { (void)offset; return NULL; }
void *rr_handle_object(void **slot) { (void)slot; return NULL; }
void *rr_racer_of(void *kart) { (void)kart; return NULL; }
int runtime_public_match_active(void) { return 0; }
void rr_release_departed_missile(void *c) { (void)c; }
void *rr_component(void *e, int m) { (void)e; (void)m; return NULL; }
int runtime_replay_playing(void) { return 0; }
int runtime_net_ping_view(PingPeer *out, int max) { (void)out; (void)max; return 0; }
unsigned char *rr_game(size_t off) {
    switch (off) {
    case 0xf1baaf:return (unsigned char *)"\xc6\x80\xd5\0\0\0\x01";
    case 0xf1bac4:return (unsigned char *)"\xf6\x40\x3b\x01";
    case 0xe00fb0:return (unsigned char *)"\xc4\xc1\x7a\x58\x94\x24\xc8\0\0\0";
    case 0xe00fba:return (unsigned char *)"\xc4\xc1\x72\x58\x8c\x24\xcc\0\0\0";
    case 0xe00fcc:return (unsigned char *)"\xc4\xc1\x7a\x58\x84\x24\xd0\0\0\0";
    default: abort();
    }
}
static int hook_calls;
int rr_redirect_lea(size_t site, size_t handler, void (*target)(void), void **original) {
    (void)site; (void)handler; (void)target;
    *original = NULL;
    hook_calls++;
    return 1;
}

static void setup(char *component, char *entity) {
    memset(items, 0, sizeof items);
    memset(component, 0, 0xc0);
    memset(entity, 0, 0x40);
    RR_AT(component, 0x18, void *) = entity;
    Tracked *t = &items[0];
    t->component = component;
    t->entity = entity;
    t->cap = 6400;
    t->speed = 4000;
    t->has_base = 1;
    t->samples = 2;
    t->sample[0].t = -0.1;
    t->sample[0].p[0] = -640;
    t->sample[1].t = 0;
    cfg.on = 1;
    cfg.fixed_ms = 0;
    test_time = 0;
}

int main(void) {
    _Alignas(16) char component[0xc0], entity[0x40];
    unsetenv("BB_ITEM_LEAD");
    unsetenv("BB_ITEM_LEAD_BOMB");
    cfg.on = -1;
    assert(!enabled());
    runtime_item_lead_install(0);
    assert(hook_calls == 2); /* remote and local registration of the same bomb handler */
    setenv("BB_ITEM_LEAD_BOMB","0",1);
    hook_calls=0;
    cfg.on=-1;
    runtime_item_lead_install(0);
    assert(hook_calls == 0);
    unsetenv("BB_ITEM_LEAD_BOMB");
    setenv("BB_ITEM_LEAD", "1", 1);
    cfg.on = -1;
    assert(enabled());
    runtime_item_lead_install(0);
    assert(hook_calls == 4);
    unsetenv("BB_ITEM_LEAD");
    cfg.on=1;
    const int rates[] = {30, 60, 72, 90, 120, 144, 240};
    const float reference = 6400.f - 2400.f * powf(.8f, 30);
    /* Old update-count blend reaches a different speed after the same 0.1 s. */
    assert(fabsf((6400 - 2400 * powf(.8f, 3)) - (6400 - 2400 * powf(.8f, 24))) > 1200);
    for (unsigned r = 0; r < sizeof rates / sizeof *rates; ++r) {
        setup(component, entity);
        for (int i = 1; i <= rates[r]; ++i) {
            test_time = (double)i / rates[r];
            lead_item(component, MISSILE);
            if (rates[r] == 30 && i == 1) assert(fabsf(items[0].speed - 4480) < .01f);
        }
        assert(fabsf(items[0].speed - reference) < .03f);
        assert(items[0].moves == 0 && items[0].jumps == 0);
        assert(RR_AT(entity, 0x20, float) == 0); /* fixed lead disabled */
        const float before = items[0].speed;
        lead_item(component, MISSILE); /* duplicate update at the same time */
        assert(items[0].speed == before);
    }
    setup(component, entity);
    for (int i = 0; i < 120; ++i) {
        test_time += i % 2 ? 1.0 / 80 : 1.0 / 240;
        lead_item(component, MISSILE);
    }
    assert(fabsf(items[0].speed - reference) < .03f);
    setup(component, entity);
    test_time = .1; /* retain the original response below 30 FPS */
    lead_item(component, MISSILE);
    assert(fabsf(items[0].speed - 4480) < .01f);
    puts("item lead timestep: ok");
}
