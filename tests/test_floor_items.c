/* Items on a moving floor (src/runtime_floor_items.c): a drawbridge leaf that turns on its hinge, as Barranco Wumpa's. */
#include "../src/runtime_floor_items.c"
#include <assert.h>

static float clock_now = 1;
float rr_race_clock(void) { return clock_now; }

typedef struct { float at[3], hinge[3], angle, scale; int writes; } Thing;   /* a floor or an item */

static void ABI fake_local_to_world(float *out, const void *entity, const float *p) {
    const Thing *t = entity;
    const float c = cosf(t->angle), s = sinf(t->angle), k = t->scale;
    out[0] = t->hinge[0] + k * (p[0] * c - p[2] * s);
    out[1] = t->hinge[1] + k * p[1];
    out[2] = t->hinge[2] + k * (p[0] * s + p[2] * c);
}
static void ABI fake_position(float *out, void *entity) { memcpy(out, ((Thing *)entity)->at, 12); }
static void ABI fake_set_position(void *entity, const float *at) { Thing *t = entity; memcpy(t->at, at, 12); ++t->writes; }
static void *touching;
static void *ABI fake_contact(void *collision) { (void)collision; return touching; }
static int handled;
static void ABI fake_method(void *component, void *collisions, unsigned count) { (void)component; (void)collisions; (void)count; ++handled; }

/* the world's list of entities, as the game keeps it */
static void *entities[8];
static uint16_t ids[8];
static unsigned char ids_list[0x40], list[0x40], fake_world[0x40];
static void put(unsigned char *base, size_t at, void *p) { memcpy(base + at, &p, sizeof p); }
static void enter(int i, void *entity) { entities[i] = entity; ids[i] = (uint16_t)(i | 0x8000); }

static Thing leaf = {.hinge = {3047, -8951, 1201}, .scale = 1}, road = {.scale = 1}, tnt = {.scale = 1}, beaker = {.scale = 1};
static void frame(void) { clock_now += 1.0f / 60; runtime_floor_items_tick(); }
static void drop(Thing *item, Thing *floor, const float *local, int is_beaker) {
    float contact[4];
    unsigned char component[0x40] = {0};
    void *collision = contact;
    fake_local_to_world(contact, floor, local);
    memcpy(item->at, contact, 12);
    item->at[2] += 60;                       /* it falls from here */
    item->writes = 0;
    put(component, 0x18, item);
    touching = floor;
    (is_beaker ? beaker_touched : crate_touched)(&collision, 1, component);
    for (int i = 0; i < 6; ++i) { item->at[2] -= 10; frame(); }
    item->writes = 0;
}
static float off_floor(const Thing *item, const Thing *floor, const float *local) {
    float w[3];
    fake_local_to_world(w, floor, local);
    return distance(w, item->at);
}

/* A beaker left behind: no callback of its own; the query answers with the floor up to 100 under it. */
static Thing *under;
static const float *under_point;
static int asked, ended;
static void ABI fake_ask(void *component) {
    Thing *item;
    memcpy(&item, (unsigned char *)component + 0x18, sizeof item);
    float contact[4];
    void *collision = contact;
    ++asked;
    if (!under) return;
    fake_local_to_world(contact, under, under_point);
    if (item->at[2] < contact[2] || item->at[2] - contact[2] > 100) return;
    touching = under;
    beaker_touched(&collision, 1, component);
}
static void ABI fake_ask_end(void *component) { (void)component; ++ended; }
static void ABI fake_set_state(void *component, int state) { memcpy((unsigned char *)component + 0xc0, &state, 4); }

int main(void) {
    const int count = 8;
    memcpy(ids_list + 0x0c, &count, 4);
    put(ids_list, 0x20, ids);
    put(list, 0x20, entities);
    put(list, 0x28, ids_list);
    put(fake_world, 0x10, list);
    entity_world = fake_world;
    contact_entity = fake_contact; local_to_world = fake_local_to_world;
    item_position = fake_position; item_set_position = fake_set_position;
    crate_floor = beaker_floor = fake_method;
    enter(0, &road); enter(1, &leaf); enter(2, &tnt); enter(3, &beaker);

    /* the point in the floor's space and back, turned and scaled */
    const float middle[3] = {-800, 120, 0};
    float w[3], l[3];
    leaf.angle = 0.4f; leaf.scale = 2;
    fake_local_to_world(w, &leaf, middle);
    assert(world_to_local(&leaf, w, l) && distance(l, middle) < 0.1f);
    leaf.angle = 0; leaf.scale = 1;

    /* both kinds of item go up and down with the leaf for two whole turns */
    const float tip[3] = {-1500, -300, 0};
    drop(&tnt, &leaf, middle, 0);
    drop(&beaker, &leaf, tip, 1);
    assert(handled == 2);
    float worst = 0;
    for (int i = 0; i < 4 * 9 * 60; ++i) {
        leaf.angle = 0.288f * (1 - cosf((float)i * 3.14159265f / (9 * 60)));      /* 0 to 33 degrees in 9 s, and back */
        frame();
        worst = fmaxf(worst, fmaxf(off_floor(&tnt, &leaf, middle), off_floor(&beaker, &leaf, tip)));
    }
    assert(worst < 2 && tnt.writes > 100 && beaker.writes > 100);

    /* a pause (the race clock stops): nothing is lost */
    for (int i = 0; i < 200; ++i) runtime_floor_items_tick();
    leaf.angle = 0.3f; frame();
    assert(off_floor(&tnt, &leaf, middle) < 2);

    /* the TNT jumps on a racer's head: let go, the beaker stays on the leaf */
    tnt.at[2] += 120; tnt.writes = 0;
    for (int i = 0; i < 60; ++i) { leaf.angle += 0.002f; frame(); }
    assert(!tnt.writes && off_floor(&beaker, &leaf, tip) < 2);

    /* it goes off: its id is free, and a new entity at the same address is not moved */
    ids[3] = 5; beaker.writes = 0;
    leaf.angle += 0.05f; frame();
    ids[3] = 0x8003; leaf.angle += 0.05f; frame();
    assert(!beaker.writes);

    /* a floor that stays: never written; nor one with no entity (the track's own collision) */
    const float here[3] = {500, 40, 12};
    drop(&tnt, &road, here, 0);
    for (int i = 0; i < 300; ++i) frame();
    assert(!tnt.writes);
    touching = NULL;
    { float c[4] = {1, 2, 3}; void *collision = c; unsigned char component[0x40] = {0}; put(component, 0x18, &beaker); beaker_touched(&collision, 1, component); }
    for (int i = 0; i < FLOOR_ITEMS; ++i) assert(floor_items[i].item != &beaker);

    /* paused in the air: not taken for landed */
    float contact[4];
    unsigned char component[0x40] = {0};
    void *collision = contact;
    leaf.angle = 0;
    fake_local_to_world(contact, &leaf, middle);
    memcpy(tnt.at, contact, 12); tnt.at[2] += 60; tnt.writes = 0;
    put(component, 0x18, &tnt); touching = &leaf;
    crate_touched(&collision, 1, component);
    for (int i = 0; i < 500; ++i) runtime_floor_items_tick();
    for (int i = 0; i < 6; ++i) { tnt.at[2] -= 10; frame(); }
    for (int i = 0; i < 30; ++i) { leaf.angle += 0.004f; frame(); }
    assert(off_floor(&tnt, &leaf, middle) < 2);

    /* a beaker left behind: asked for, found once on the floor, and it goes with the leaf; the game's handler is not called */
    beaker_set_state = fake_set_state; beaker_ask = fake_ask; beaker_ask_end = fake_ask_end;
    static unsigned char left[0x100];
    put(left, 0x18, &beaker);
    leaf.angle = 0.1f;
    fake_local_to_world(beaker.at, &leaf, tip);
    under = &leaf; under_point = tip; handled = 0;
    beaker_state(left, 2);
    for (int i = 0; i < 10; ++i) frame();
    assert(asked == 1 && ended == 1 && !handled && off_floor(&beaker, &leaf, tip) < 2);
    for (int i = 0; i < 100; ++i) { leaf.angle += 0.004f; frame(); }
    assert(off_floor(&beaker, &leaf, tip) < 2);
    for (int i = 0; i < 100; ++i) { leaf.angle -= 0.004f; frame(); }
    assert(off_floor(&beaker, &leaf, tip) < 2);

    /* its script sets it down later, 50 lower: asked for again, then on with the leaf */
    beaker.at[2] += 50;
    for (int i = 0; i < 12; ++i) frame();
    beaker.at[2] -= 50;
    for (int i = 0; i < 20; ++i) frame();
    const float was = off_floor(&beaker, &leaf, tip);
    for (int i = 0; i < 100; ++i) { leaf.angle += 0.004f; frame(); }
    assert(asked > 1 && off_floor(&beaker, &leaf, tip) < was + 3);

    /* over no floor: asked for a second, then left alone where it was; not when it is no longer dropped */
    for (int i = 0; i < FLOOR_ITEMS; ++i) floor_items[i].item = NULL;
    under = NULL; asked = 0;
    const float kept = beaker.at[2];
    beaker_state(left, 2);
    for (int i = 0; i < 200; ++i) frame();
    assert(asked > 30 && asked < 80 && beaker.at[2] == kept && !dropped[0].component);
    asked = 0; beaker_state(left, 2); fake_set_state(left, 5); frame();
    assert(!asked && !dropped[0].component);
    beaker_state(left, 3); frame();
    assert(!asked);

    /* no race: all let go */
    clock_now = 0; runtime_floor_items_tick();
    for (int i = 0; i < FLOOR_ITEMS; ++i) assert(!floor_items[i].item);
    puts("Floor items: all checks passed");
    return 0;
}
