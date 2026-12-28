/* cc -D_GNU_SOURCE -std=c11 -O2 -ffunction-sections -fdata-sections -Isrc
 * tests/test_live_items.c -Wl,--gc-sections -lm -pthread -o /tmp/test-live-items
 *
 * Item-box rules applied while the game runs (src/runtime_item_lead.c, live_apply): the server's
 * text goes into tables laid out as the game's (CPowerUpData, igHashTables, the race mode lists),
 * an item a table lacks goes into an empty slot, the network config's other table gets the same,
 * and the rules id is kept for the logins. */
#include <assert.h>
#include "../src/runtime_item_lead.c"

static char *fake_system, *fake_network;
void *rr_ptr(size_t offset) {
    if (offset == RR_D_SYSTEM_DATA) return fake_system;
    if (offset == D_NETWORK) return fake_network;
    return NULL;
}
void *rr_handle_object(void **slot) { (void)slot; return NULL; }
void *rr_racer_of(void *kart) { (void)kart; return NULL; }
int runtime_replay_playing(void) { return 0; }
static int ranked;
int runtime_ranked_active(void) { return ranked; }
int runtime_net_is_online(void) { return 0; }
int runtime_net_ping_view(PingPeer *out, int max) { (void)out; (void)max; return 0; }
static char told_id[48];
void runtime_items_id_set(const char *id) { snprintf(told_id, sizeof told_id, "%s", id); }

/* An igHashTable of slots values of step bytes; keys all empty */
static char *table(int slots, int step) {
    char *t = calloc(1, 0x40);
    uint32_t *keys = malloc(4 * (size_t)slots);
    for (int i = 0; i < slots; i++) keys[i] = LIVE_EMPTY;
    RR_AT(t, 0x18, char *) = calloc((size_t)slots, (size_t)step);
    RR_AT(t, 0x20, uint32_t) = 4u * (uint32_t)slots;
    RR_AT(t, 0x28, uint32_t *) = keys;
    return t;
}
static void *put(char *t, int slot, uint32_t key, int step) {
    RR_AT(t, 0x28, uint32_t *)[slot] = key;
    RR_AT(t, 0x30, uint32_t) += 1;
    return RR_AT(t, 0x18, char *) + (size_t)step * slot;
}
static char *list(int n, char **items) {
    char *l = calloc(1, 0x30);
    RR_AT(l, 0xc, int32_t) = n;
    RR_AT(l, 0x20, char **) = items;
    return l;
}

/* Wire schema independent of the parser's ordering and the game's enum values. */
static const char *const names[] = {
    "Beaker", "Bomb", "Explosive Crate", "Invincibility Mask", "Missile", "Power Shield",
    "Triple Bomb", "Triple Missile", "Turbo Boost", "Warp Orb", "N'Tropy Clock", "Super Engine", "Invisibility"
};
static unsigned key(int i) { return (unsigned)(41 - i); }
static char *weights(void) {
    char *t = table(16, 4);
    *(float *)put(t, 5, key(1), 4) = 9;
    *(float *)put(t, 8, 987, 4) = 7; /* game-specific slot outside this protocol */
    return t;
}

static char response[8192], target_seen[128];
static size_t length;
static int status = 200, switch_while_fetching;

/* The HTTP transfer API supplies a decoded, owned, NUL-terminated body. No sockets. */
int runtime_ryunet_transfer(const char *method, const char *target, const void *data, size_t size,
                            char **reply, size_t *reply_size, size_t max_reply) {
    assert(!strcmp(method, "GET") && !data && !size && max_reply >= length);
    snprintf(target_seen, sizeof target_seen, "%s", target);
    *reply = malloc(length + 1);
    memcpy(*reply, response, length);
    (*reply)[length] = 0;
    *reply_size = length;
    if (switch_while_fetching) {
        ranked = !ranked;
        live_items_tick(1);
    }
    return status;
}

static void snapshot(const char *id, int extra) {
    length = (size_t)sprintf(response, "id %s\n", id);
    for (int r = 0; r < 10; ++r) {
        for (int i = 0; i < 13; ++i) {
            if (r < 8 ? i >= 11 : (i == 9 || i == 10)) continue;
            length += (size_t)sprintf(response + length, "%s\t%d\t%d\t%s\n",
                r < 8 ? "race" : r == 8 ? "battle" : "bacon", r < 8 ? r + 1 : 0,
                10 * r + i, names[i]);
        }
        if (extra && r == 1)
            length += (size_t)sprintf(response + length, "race\t2\t3.5\tSuper Engine\n");
    }
    length += (size_t)sprintf(response + length, "cooldown\t0\t12\tN'Tropy Clock\ncooldown\t0\t2.5e+01\tWarp Orb\n");
    assert(length > 2048 && length < sizeof response);
}

static void reject(void) {
    live_fetch(live_epoch());
    assert(!LIVE.pending);
    live_items_tick(0);
    assert(!told_id[0] && !LIVE.id[0]);
}

int main(void) {
    char *data = calloc(1, 0x100), *name_table = table(16, 8);
    for (int i = 0; i < 13; ++i) *(const char **)put(name_table, i, key(i), 8) = names[i];
    RR_AT(data, 0x88, char *) = name_table;
    char *cooldowns = table(4, 4);
    *(float *)put(cooldowns, 0, key(10), 4) = 40;
    *(float *)put(cooldowns, 1, key(9), 4) = 30;
    RR_AT(data, 0x20, char *) = cooldowns;
    fake_system = calloc(1, 0x100);
    RR_AT(fake_system, 0xf8, char *) = data;
    char *config = calloc(1, 0x200);
    fake_network = calloc(1, 0x100);
    RR_AT(fake_network, 0x40, char *) = config;
    char *rows[2][10];
    for (int t = 0; t < 2; ++t) {
        char *online = table(8, 8);
        for (int r = 0; r < 10; ++r) rows[t][r] = weights();
        *(char **)put(online, 0, 1, 8) = list(8, rows[t]);
        *(char **)put(online, 1, 9, 8) = list(1, &rows[t][8]);
        *(char **)put(online, 2, 12, 8) = list(1, &rows[t][9]);
        if (t) RR_AT(config, 0x138, char *) = online;
        else RR_AT(data, 0x18, char *) = online;
    }

    const char id[] = "0123456789abcdef";
    snapshot(id, 1);
    status = 503;
    reject();
    status = 200;
    --length;
    reject(); /* mid-line truncation */
    length = (size_t)(strstr(response, "cooldown\t0\t2.5") - response);
    reject(); /* whole missing line */
    snapshot(id, 1);
    response[29] = 0;
    reject();
    snapshot(id, 1);
    length += (size_t)sprintf(response + length, "race\t1\t1\tBomb\n");
    reject(); /* duplicate */
    snapshot(id, 1);
    memcpy(strstr(response, "3.5"), "NaN", 3);
    reject();
    snapshot(id, 1);
    memcpy(strstr(response, "2.5e+01"), "4.0e+03", 7);
    reject();
    snapshot("zzzzzzzzzzzzzzzz", 1);
    reject();
    snapshot(id, 1);
    switch_while_fetching = 1;
    reject();
    switch_while_fetching = 0;
    assert(ranked);
    live_fetch(live_epoch());
    assert(LIVE.pending && strstr(target_seen, "&mode=ranked"));
    ranked = 0;
    live_items_tick(1);
    ranked = 1;
    live_items_tick(0); /* A->B->A cannot use old A */
    assert(!LIVE.pending && !told_id[0]);
    live_fetch(live_epoch());
    live_items_tick(1);
    assert(LIVE.pending && !told_id[0]); /* no mid-race rewrite */

    /* The last secondary table is full. Nothing may change in the other 19. */
    char *last = rows[1][9];
    rows[1][9] = table(1, 4);
    *(float *)put(rows[1][9], 0, 1001, 4) = 8;
    live_items_tick(0);
    assert(LIVE.pending && !told_id[0] && !LIVE.id[0]);
    assert(*(float *)live_slot(cooldowns, key(9), 4) == 30);
    assert(*(float *)live_slot(rows[0][0], key(1), 4) == 9);
    assert(!live_slot(rows[1][1], key(11), 4));
    rows[1][9] = last;
    LIVE.retry_at = 0;
    live_items_tick(0);
    assert(!LIVE.pending && !strcmp(told_id, id) && !strcmp(LIVE.id, id));
    for (int t = 0; t < 2; ++t) {
        assert(*(float *)live_slot(rows[t][0], key(1), 4) == 1);
        assert(*(float *)live_slot(rows[t][7], key(4), 4) == 74);
        assert(*(float *)live_slot(rows[t][1], key(11), 4) == 3.5f);
        assert(*(float *)live_slot(rows[t][8], key(11), 4) == 91);
        assert(*(float *)live_slot(rows[t][9], key(12), 4) == 102);
        assert(*(float *)live_slot(rows[t][7], 987, 4) == 7);
    }
    assert(*(float *)live_slot(cooldowns, key(10), 4) == 12);
    assert(*(float *)live_slot(cooldowns, key(9), 4) == 25);

    /* Restore defaults after a mode change. Optional race item goes back to zero. */
    ranked = 0;
    live_items_tick(0);
    snapshot("none", 0);
    live_fetch(live_epoch());
    assert(!strcmp(target_seen, "/ryunet/items/live?have=0123456789abcdef"));
    live_items_tick(0);
    for (int t = 0; t < 2; ++t) assert(*(float *)live_slot(rows[t][1], key(11), 4) == 0);
    assert(!strcmp(told_id, "none") && !strcmp(LIVE.id, "none"));
    snapshot(id, 1);
    live_fetch(live_epoch());
    assert(LIVE.pending);
    length = (size_t)sprintf(response, "same\n");
    live_fetch(live_epoch());
    live_items_tick(0);
    assert(!LIVE.pending && !strcmp(told_id, "none"));
    puts("live item rules: ok");
    return 0;
}
