/* Items left on a floor that moves (Tacho, 19/12): TNT, Nitro and beakers go with it.
 *
 * The game asks for the floor under an item once, when it is dropped or thrown, and leaves it at that place in the
 * world. Its own tracks have no moving floor to drive on, so that is enough there; on one that moves (Barranco Wumpa's
 * drawbridge: an entity turned by a CRotationController) the floor then went through the items.
 *
 * Both floor callbacks are short shims that only swap their arguments and go on to the method, so they are replaced
 * whole: USA image+0xeb5430 (CDroppablePowerUpComponent: crates) and +0xf16ae0 (CSpawnedBeakerComponent), each
 * (collisions, count, component) -> (component, collisions, count). After the game's own handling the item is noted
 * with the entity it landed on and the point in that entity's space; once it has come to rest, every frame it is put
 * back at that point. An item is let go when it is gone, when its floor is gone, or when anything else moved it
 * (a TNT on a racer's head). A floor that stays still never moves an item: nothing is written then.
 *
 * A beaker left behind (state 2, dropped) never asks for the floor: only a thrown one (state 3) does. When one takes that
 * state (CSpawnedBeakerComponent::setBeakerState, 0xf14500) the next frames ask for it with the beaker's own ground query
 * (0xf16530, stopped again with 0xf142b0: it runs at once), from a little above it; the game's handling is left out then.
 *
 * Offsets: component +0x18 its entity; a collision's first pointer is the contact, its point at +0.
 * CEntity::TransformPointLocalToWorld 0xc0eaf0 (out, entity, point), CCollision::ContactEntity 0xfcb000, the world's
 * entities from that function's own reference: +0x10 -> +0x20 the entities, +0x28 -> +0x0c / +0x20 their ids. */
#include "runtime.h"
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#define FLOOR_ITEMS 64
#define REST_SECONDS 0.07f        /* the same place for this long in race time: the item has landed */
#define LANDING_SECONDS 4.0f      /* not at rest by then: forgotten */
#define NEAR_FLOOR 150.0f         /* it rests this near the point it touched */
#define MOVED_BY_OTHERS 20.0f
#define BEAKER_STATE 0xc0
#define BEAKER_DROPPED 2
#define ASK_SECONDS 1.0f          /* a dropped beaker with no floor found by then stays where it is */
#define ASK_ABOVE 60.0f

typedef void *(ABI *ContactEntity)(void *collision);
typedef void (ABI *LocalToWorld)(float *out, const void *entity, const float *point);
typedef void (ABI *ItemPosition)(float *out, void *entity);
typedef void (ABI *ItemSetPosition)(void *entity, const float *at);
typedef void (ABI *FloorMethod)(void *component, void *collisions, unsigned count);
typedef void (ABI *BeakerState)(void *component, int state);
typedef void (ABI *BeakerQuery)(void *component);

float rr_race_clock(void);        /* runtime_replay.c: the race clock, seconds (0 none; it stops in a pause) */

static ContactEntity contact_entity;
static LocalToWorld local_to_world;
static ItemPosition item_position;
static ItemSetPosition item_set_position;
static FloorMethod crate_floor, beaker_floor;
static BeakerState beaker_set_state;
static BeakerQuery beaker_ask, beaker_ask_end;
static unsigned char *entity_world;

typedef struct {
    void *item, *floor;
    void *component;              /* of a dropped beaker */
    float local[3];               /* the point touched, in the floor's space */
    float touched[3];             /* the same, in the world, then */
    float offset[3];              /* the item at rest, from that point */
    float last[3];                /* where it was last seen or put */
    float since, still;           /* race time: touched the floor, has not moved */
    int resting;
} FloorItem;
static FloorItem floor_items[FLOOR_ITEMS];
static struct { void *component, *item; float until; } dropped[FLOOR_ITEMS];   /* beakers to ask the floor for */
static void *asking;              /* the one being asked for now (the game's thread) */
static int answered;
static pthread_mutex_t floor_lock = PTHREAD_MUTEX_INITIALIZER;

static void *at_pointer(const void *base, size_t offset) {
    void *p;
    memcpy(&p, (const unsigned char *)base + offset, sizeof p);
    return p;
}

static float distance(const float *a, const float *b) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return sqrtf(x * x + y * y + z * z);
}

/* Whether the entity is still one of the world's: its place in the list holds it and its id is in use. */
static int entity_alive(const void *entity) {
    const void *list = entity ? at_pointer(entity_world, 0x10) : NULL;
    const void *ids = list ? at_pointer(list, 0x28) : NULL;
    void *const *entities = list ? at_pointer(list, 0x20) : NULL;
    if (!ids || !entities) return 0;
    int count;
    memcpy(&count, (const unsigned char *)ids + 0x0c, 4);
    const uint16_t *id = at_pointer(ids, 0x20);
    if (!id || count < 0 || count > 0x8000) return 0;
    for (int i = 0; i < count; ++i) if (entities[i] == entity) return id[i] == (uint16_t)(i | 0x8000);
    return 0;
}

/* A point of the world in an entity's space, by the entity's own local-to-world (its axes may be scaled). */
static int world_to_local(const void *entity, const float *world, float *local) {
    static const float points[4][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    float p[4][3], m[3][3], v[3];
    for (int i = 0; i < 4; ++i) local_to_world(p[i], entity, points[i]);
    for (int k = 0; k < 3; ++k) {
        for (int i = 0; i < 3; ++i) m[k][i] = p[i + 1][k] - p[0][k];
        v[k] = world[k] - p[0][k];
    }
    const float c0 = m[1][1] * m[2][2] - m[1][2] * m[2][1], c1 = m[1][2] * m[2][0] - m[1][0] * m[2][2],
                c2 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
    const float det = m[0][0] * c0 + m[0][1] * c1 + m[0][2] * c2;
    if (!(fabsf(det) > 1e-9f)) return 0;
    local[0] = (v[0] * c0 + m[0][1] * (m[1][2] * v[2] - v[1] * m[2][2]) + m[0][2] * (v[1] * m[2][1] - m[1][1] * v[2])) / det;
    local[1] = (m[0][0] * (v[1] * m[2][2] - m[1][2] * v[2]) + v[0] * c1 + m[0][2] * (m[1][0] * v[2] - v[1] * m[2][0])) / det;
    local[2] = (m[0][0] * (m[1][1] * v[2] - v[1] * m[2][1]) + m[0][1] * (v[1] * m[2][0] - m[1][0] * v[2]) + v[0] * c2) / det;
    return isfinite(local[0]) && isfinite(local[1]) && isfinite(local[2]);
}

static void floor_touched(void *component, void *collisions, unsigned count) {
    const float now = rr_race_clock();
    if (!component || !collisions || !count || !(now > 0)) return;
    void *contact = at_pointer(collisions, 0), *item = at_pointer(component, 0x18);
    void *floor = contact && item ? contact_entity(collisions) : NULL;
    if (!floor || floor == item) return;
    FloorItem it = {.item = item, .floor = floor, .since = now, .still = now, .component = asking == component ? component : NULL};
    memcpy(it.touched, contact, sizeof it.touched);
    if (!world_to_local(floor, it.touched, it.local)) return;
    item_position(it.last, item);
    pthread_mutex_lock(&floor_lock);
    int place = -1;
    for (int i = 0; i < FLOOR_ITEMS; ++i) {
        if (floor_items[i].item == item) { place = i; break; }
        if (place < 0 && !floor_items[i].item) place = i;
    }
    if (place >= 0) floor_items[place] = it;
    pthread_mutex_unlock(&floor_lock);
}

static void ABI crate_touched(void *collisions, unsigned count, void *component) {
    crate_floor(component, collisions, count);
    floor_touched(component, collisions, count);
}

static void ABI beaker_touched(void *collisions, unsigned count, void *component) {
    if (asking == component) answered |= count > 0;
    else beaker_floor(component, collisions, count);
    floor_touched(component, collisions, count);
}

static int is_dropped(const void *component) {
    int state;
    memcpy(&state, (const unsigned char *)component + BEAKER_STATE, 4);
    return state == BEAKER_DROPPED;
}

static void ask_later(void *component) {
    void *item = component ? at_pointer(component, 0x18) : NULL;
    const float now = rr_race_clock();
    if (!item || !(now > 0)) return;
    pthread_mutex_lock(&floor_lock);
    int place = -1;
    for (int i = 0; i < FLOOR_ITEMS && place < 0; ++i) if (dropped[i].component == component) place = i;
    for (int i = 0; i < FLOOR_ITEMS && place < 0; ++i) if (!dropped[i].component) place = i;
    if (place >= 0) { dropped[place].component = component; dropped[place].item = item; dropped[place].until = now + ASK_SECONDS; }
    pthread_mutex_unlock(&floor_lock);
}

static void ABI beaker_state(void *component, int state) {
    beaker_set_state(component, state);
    if (state == BEAKER_DROPPED) ask_later(component);
}

/* The floor under a dropped beaker, now: 1 = no need to ask again. */
static int ask_floor(void *component, void *item, float until, float now) {
    if (now > until || now < until - ASK_SECONDS - 0.5f || !entity_alive(item) || !is_dropped(component)) return 1;
    float at[3], above[3];
    item_position(at, item);
    memcpy(above, at, sizeof at);
    above[2] += ASK_ABOVE;
    item_set_position(item, above);
    asking = component;
    answered = 0;
    beaker_ask(component);
    beaker_ask_end(component);
    asking = NULL;
    item_set_position(item, at);
    return answered;
}

/* One item, once a frame; 0 = let go. */
static int follow_floor(FloorItem *it, float now) {
    if (now < it->since || !entity_alive(it->item) || !entity_alive(it->floor)) return 0;
    float at[3], to[3];
    item_position(at, it->item);
    if (!it->resting) {
        if (distance(at, it->last) > 0.01f) {
            memcpy(it->last, at, sizeof at);
            it->still = now;
            return now - it->since < LANDING_SECONDS;
        }
        if (now - it->still < REST_SECONDS) return 1;
        if (distance(at, it->touched) > NEAR_FLOOR) return now - it->since < LANDING_SECONDS;
        for (int k = 0; k < 3; ++k) it->offset[k] = at[k] - it->touched[k];
        it->resting = 1;
    }
    if (distance(at, it->last) > MOVED_BY_OTHERS) return it->component ? -1 : 0;
    local_to_world(to, it->floor, it->local);
    for (int k = 0; k < 3; ++k) to[k] += it->offset[k];
    if (!isfinite(to[0]) || !isfinite(to[1]) || !isfinite(to[2])) return 0;
    if (distance(to, at) > 0.05f) {
        item_set_position(it->item, to);
        static int told;
        static int told_beaker;
        if (!told) { told = 1; puts("Floor items: an item goes with the moving floor it is on"); }
        if (it->component && !told_beaker) { told_beaker = 1; puts("Floor items: a beaker left behind goes with it too"); }
    }
    memcpy(it->last, to, sizeof to);
    return 1;
}

void runtime_floor_items_tick(void) {
    if (!contact_entity) return;
    const float now = rr_race_clock();
    for (int i = 0; i < FLOOR_ITEMS; ++i)   /* outside the lock: the query's answer takes it */
        if (dropped[i].component && (!(now > 0) || ask_floor(dropped[i].component, dropped[i].item, dropped[i].until, now)))
            dropped[i].component = NULL;
    void *again[FLOOR_ITEMS];
    int asks = 0;
    pthread_mutex_lock(&floor_lock);
    for (int i = 0; i < FLOOR_ITEMS; ++i) {
        if (!floor_items[i].item) continue;
        const int stays = now > 0 ? follow_floor(&floor_items[i], now) : 0;
        if (stays < 0) again[asks++] = floor_items[i].component;
        if (stays <= 0) floor_items[i].item = NULL;
    }
    pthread_mutex_unlock(&floor_lock);
    for (int i = 0; i < asks; ++i) ask_later(again[i]);   /* a dropped beaker put somewhere else */
}

static int code_writable(void *address, size_t length) {
#ifdef _WIN32
    DWORD old;
    return VirtualProtect(address, length, PAGE_EXECUTE_READWRITE, &old) != 0;
#else
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    void *start = (void *)((uintptr_t)address & ~(uintptr_t)(page - 1));
    return !mprotect(start, (size_t)((unsigned char *)address + length - (unsigned char *)start),
                     PROT_READ | PROT_WRITE | PROT_EXEC);
#endif
}

/* The code at its USA place or 0x10 lower (the European 1.21 game) */
static unsigned char *find_code(unsigned char *image, size_t usa, const unsigned char *code, size_t length) {
    for (size_t lower = 0; lower <= 0x10; lower += 0x10)
        if (!memcmp(image + usa - lower, code, length)) return image + usa - lower;
    return NULL;
}

static void put_jump(unsigned char *at, const void *target) {
    memcpy(at, "\xff\x25\0\0\0\0", 6);
    memcpy(at + 6, &target, 8);
}

int runtime_floor_items_start(unsigned char *image, size_t size) {
    /* mov rcx,rdi; mov eax,esi; mov rdi,rdx; mov rsi,rcx; mov edx,eax; jmp the method */
    static const unsigned char shim[] = {0x48,0x89,0xf9,0x89,0xf0,0x48,0x89,0xd7,0x48,0x89,0xce,0x89,0xc2,0xe9,0x0e,0,0,0};
    /* push rbp; mov rbp,rsp; push r15, r14, r12, rbx; sub rsp,0x80 */
    static const unsigned char transform[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x54,0x53,0x48,0x81,0xec,0x80,0,0,0};
    /* push rbp; mov rbp,rsp; push r15, r14, rbx; sub rsp,0x18 ; at +0x44 lea rdi,[the world] */
    static const unsigned char contact[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x48,0x83,0xec,0x18};
    static const unsigned char world[] = {0x48,0x8d,0x3d};
    /* push rbp; mov rbp,rsp; push r14; push rbx; mov r14,rdi; mov ebx,esi; mov eax,[r14+0xc0] (moved to the stub) */
    static const unsigned char state_code[] = {0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x49,0x89,0xfe,0x89,0xf3,0x41,0x8b,0x86,0xc0,0,0,0};
    /* push rbp; mov rbp,rsp; push r15, r14, r13, r12, rbx; sub rsp,0x18 */
    static const unsigned char ask_code[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x18};
    /* push rbp; mov rbp,rsp; push r14; push rbx; mov r14,rdi; mov rax,[r14+0x88] */
    static const unsigned char ask_end_code[] = {0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x49,0x89,0xfe,0x49,0x8b,0x86,0x88,0,0,0};
    if (size < 0x2ad4b78) return 1;
    unsigned char *crate = find_code(image, 0xeb5430, shim, sizeof shim), *beaker = find_code(image, 0xf16ae0, shim, sizeof shim);
    unsigned char *to_world = find_code(image, 0xc0eaf0, transform, sizeof transform);
    unsigned char *entity_of = find_code(image, 0xfcb000, contact, sizeof contact);
    if (!crate || !beaker || !to_world || !entity_of || memcmp(entity_of + 0x44, world, sizeof world) ||
        !code_writable(crate, 14) || !code_writable(beaker, 14)) {
        puts("Floor items: unexpected code (another patch, or not USA/EU 1.21); items stay where they land");
        return 1;                 /* not fatal */
    }
    int32_t away;
    memcpy(&away, entity_of + 0x47, 4);
    entity_world = entity_of + 0x4b + away;
    local_to_world = (LocalToWorld)to_world;
    item_position = (ItemPosition)(image + 0x3dc720);
    item_set_position = (ItemSetPosition)(image + 0x3dc8e0);
    crate_floor = (FloorMethod)(crate + 0x20);
    beaker_floor = (FloorMethod)(beaker + 0x20);
    contact_entity = (ContactEntity)entity_of;
    put_jump(crate, (void *)crate_touched);
    put_jump(beaker, (void *)beaker_touched);
    unsigned char *state = find_code(image, 0xf14500, state_code, sizeof state_code);
    unsigned char *ask = find_code(image, 0xf16530, ask_code, sizeof ask_code);
    unsigned char *ask_end = find_code(image, 0xf142b0, ask_end_code, sizeof ask_end_code);
#ifdef _WIN32
    unsigned char *stub = VirtualAlloc(NULL, 64, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
#else
    unsigned char *stub = mmap(NULL, 64, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stub == MAP_FAILED) stub = NULL;
#endif
    if (state && ask && ask_end && stub && code_writable(state, 14)) {
        beaker_ask = (BeakerQuery)ask;
        beaker_ask_end = (BeakerQuery)ask_end;
        memcpy(stub, state_code, sizeof state_code);                 /* the moved instructions, then back */
        put_jump(stub + sizeof state_code, state + sizeof state_code);
        beaker_set_state = (BeakerState)stub;
        put_jump(state, (void *)beaker_state);
    } else
        puts("Floor items: the beakers left behind stay where they are (unexpected code)");
#ifdef _WIN32
    FlushInstructionCache(GetCurrentProcess(), NULL, 0);
#endif
    puts("Floor items: TNT, Nitro and beakers go with a moving floor");
    return 1;
}
