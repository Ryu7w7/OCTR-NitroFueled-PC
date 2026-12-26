/* What a game reports of the items it saw (src/runtime_item_watch.c): the counts, the bursts and the masks. The game
 * is not needed. */
#include "../src/runtime_item_watch.c"
#include <assert.h>

const char *runtime_np_get_online_name(void) { return "Tester"; }
int runtime_online_mode_in_private(void) { return 0; }
int runtime_ryunet_transfer(const char *method, const char *target, const void *data, size_t size, char **reply,
                            size_t *reply_size, size_t max_reply) {
    (void)method, (void)target, (void)data, (void)size, (void)reply, (void)reply_size, (void)max_reply;
    return 200;
}

static struct rr_header race(void) {
    struct rr_header h = {.mode = 1, .laps = 3, .go_time = 5.0f, .duration = 185.0f, .level = "T107 Crash Cove"};
    strcpy(h.racer[0].name, "Tester"), h.racer[0].kind = RR_LOCAL, h.racer[0].finished = 2;
    strcpy(h.racer[1].name, "Rival_1"), h.racer[1].kind = RR_REMOTE, h.racer[1].finished = 1;
    strcpy(h.racer[2].name, "Coco"), h.racer[2].kind = RR_AI;
    strcpy(h.racer[3].name, "bad\"name"), h.racer[3].kind = RR_REMOTE;
    return h;
}

int main(void) {
    static struct item_watch w;
    struct rr_header h = race();
    static char out[8192];

    /* three missiles are one pick, and two crates in a row are two */
    item_watch_use(&w, 1, 1, 4, 10.0f), item_watch_use(&w, 1, 1, 4, 10.5f), item_watch_use(&w, 1, 1, 4, 11.0f);
    item_watch_use(&w, 1, 3, 4, 14.0f);
    item_watch_frame(&w, 1, 0, 6, 59.0f, 0.001f);
    item_watch_use(&w, 1, 4, 5, 60.0f);
    assert(w.racer[1].strong_count == 1 && w.racer[1].strong[0].held == 0x30 && !w.racer[1].held && !w.urgent);
    assert(item_watch_burst(&w.racer[1], 10.0f, 0) == 4 && item_watch_burst(&w.racer[1], 10.0f, 1) == 2);
    assert(w.racer[1].by_type[1] == 3 && w.racer[1].by_type[4] == 1 && w.racer[1].uses == 5);

    /* two masks: 8 s and 4 s */
    for (int i = 0; i < 180 * 60; i++) {
        const float t = (float)i / 60.0f;
        item_watch_frame(&w, 1, (t >= 60.0f && t < 68.0f) || (t >= 100.0f && t < 104.0f), 1, t, 1.0f / 60.0f);
    }
    const struct item_watch_racer *r = &w.racer[1];
    assert(r->mask_total > 11.9f && r->mask_total < 12.1f && r->mask_longest > 7.9f && r->mask_longest < 8.1f);
    assert(r->mask_first > 59.9f && r->mask_first < 60.1f && r->watched > 179.0f);

    /* the report: players only, and no name that is not a nickname */
    const size_t n = item_watch_json(out, sizeof out, &w, &h, 0);
    assert(n && n == strlen(out) && strstr(out, "\"track\":\"t107_crash_cove\"") && strstr(out, "\"name\":\"Rival_1\""));
    assert(!strstr(out, "Coco") && !strstr(out, "bad"));
    assert(strstr(out, "\"items\":[0,3,0,1,1,0,0,0,0,0,0,0,0]") && strstr(out, "\"first\":10.0"));
    assert(strstr(out, "\"strong\":[[4,48,60]]") && strstr(out, "\"codes\":0"));
    assert(!item_watch_json(out, 100, &w, &h, 0));         /* does not fit: nothing, never half a report */

    /* more uses than kept, and values out of range */
    for (int i = 0; i < 1000; i++) item_watch_use(&w, 2, 4, 1, (float)i);
    item_watch_use(&w, 8, 4, 1, 0.0f), item_watch_use(&w, -1, 4, 1, 0.0f), item_watch_use(&w, 0, 13, 1, 0.0f);
    assert(w.urgent && w.racer[2].strong_count == ITEM_WATCH_STRONG && w.racer[2].strong[5].held == 1);
    assert(w.racer[2].by_type[4] == 1000 && !w.racer[0].uses && item_watch_burst(&w.racer[2], 10.0f, 1) == 11);

    /* the longest report fits */
    for (int i = 0; i < 8; i++) {
        h.racer[i].kind = i ? RR_REMOTE : RR_LOCAL;
        memset(h.racer[i].name, 'A' + i, 16), h.racer[i].name[16] = 0;
        for (int k = 0; k < 13; k++) w.racer[i].by_type[k] = 65535;
        for (int k = 0; k < ITEM_WATCH_STRONG; k++) item_watch_use(&w, i, 7, 8, 99999.0f);
        w.racer[i].watched = w.racer[i].mask_total = 99999.0f;
    }
    memset(h.level, 'z', sizeof h.level - 1);
    assert(item_watch_json(out, sizeof out, &w, &h, 1));

    /* nobody else in the race: nothing to say */
    for (int i = 1; i < 8; i++) h.racer[i].kind = RR_AI;
    assert(!item_watch_json(out, sizeof out, &w, &h, 0));
    /* the secret codes: left on from offline play they go off and nothing is told; back on in the race, it is */
    static unsigned char image[0x2bee66d + 64];
    static unsigned char game[0xe00], set[0x40];
    static uint32_t bits = 0x40;
    *(void **)(image + CODES_GAME) = game, *(void **)(game + 0xda8) = set;
    *(int32_t *)(set + 0xc) = 1, *(uint32_t **)(set + 0x20) = &bits;
    unsigned char *f = image + 0xfcdf00;                         /* EU */
    memcpy(f, "\x55\x48\x89\xe5\x41\x57\x41\x56\x53\x50\x89\xf3\x49\x89\xfe", 15);
    memcpy(f + 0x14, "\x44\x8b\xb8\x44\x01\x00\x00", 7), memcpy(f + 0x4d, "\x41\x83\xff\x08\x0f\x94\xc0", 7);
    item_watch_codes_start(image, sizeof image);
    item_watch_codes_tick(0);
    assert(bits == 0x40);                                       /* offline they are the player's */
    for (int i = 0; i < 300; i++) item_watch_codes_tick(1);
    assert(!bits && !codes_state());
    bits = 0x40, item_watch_codes_tick(1);
    assert(!bits && codes_state() == 1);
    item_watch_codes_tick(0), item_watch_codes_tick(1);
    assert(!codes_state());                                     /* the next race starts clean */
    bits = 0x40, item_watch_codes_tick(1);
    assert(codes_state() == 1);                                 /* off at the start and on later: not left over */
    f[0x50] = 0x10;
    for (int i = 0; i < 130; i++) item_watch_codes_tick(1);
    assert(codes_state() == 3);
    item_watch_codes_start(image, sizeof image);                 /* changed before the game ran */
    assert(codes_state() == 2);
    puts("item watch: ok");
    return 0;
}
