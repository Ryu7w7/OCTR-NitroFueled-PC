#define _GNU_SOURCE
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../src/runtime_hud_skin.c"

typedef union {
    max_align_t align;
    unsigned char bytes[0x200];
} Object;

static Object players, player_list, player, driver, skin_list, skin, pair;
static Object racer, entity, event, row;
static Object outfit, hud, minimap, native_icon;
static void *player_items[1], *skin_items[1], *portrait_items[2];
static void *meta_value, *event_vtable[1];
static void *expected_icon;
static int native_calls;

static void *ABI event_meta(void *object) {
    (void)object;
    return meta_value;
}

static void ABI set_handle(void **slot, void *object) { *slot = object; }

static void ABI capture_score(void *behavior, void *setup, void *target) {
    (void)behavior;
    (void)setup;
    (void)target;
    assert(RR_AT(row.bytes, 0x90, void *) == expected_icon);
    ++native_calls;
}

static void ABI capture_minimap(void *behavior, void *setup, void *target) {
    (void)behavior;
    (void)setup;
    (void)target;
    assert(RR_AT(event.bytes, 0x38, void *) == expected_icon);
    ++native_calls;
}

void *rr_handle_object(void **slot) { return slot ? *slot : NULL; }

void *rr_ptr(size_t offset) { return offset == 0x2ad1160 ? players.bytes : NULL; }

void *rr_game_data(int list, const char *name) {
    return list == RR_DRIVERS && name && !strcmp(name, "Pura") ? driver.bytes : NULL;
}

void *rr_kart_of(int index, int *player_id) {
    (void)index;
    (void)player_id;
    return NULL;
}

void *rr_racer_of(void *kart) { return kart == entity.bytes ? racer.bytes : NULL; }

static void list(void *object, void **items, int count) {
    RR_AT(object, 0x0c, int32_t) = count;
    RR_AT(object, 0x20, void **) = items;
}

static void setup(void) {
    memset(&players, 0, sizeof players);
    memset(&player_list, 0, sizeof player_list);
    memset(&player, 0, sizeof player);
    memset(&driver, 0, sizeof driver);
    memset(&skin_list, 0, sizeof skin_list);
    memset(&skin, 0, sizeof skin);
    memset(&pair, 0, sizeof pair);
    memset(&racer, 0, sizeof racer);
    memset(&event, 0, sizeof event);
    memset(&row, 0, sizeof row);
    player_items[0] = player.bytes;
    skin_items[0] = skin.bytes;
    portrait_items[0] = hud.bytes;
    portrait_items[1] = minimap.bytes;
    list(player_list.bytes, player_items, 1);
    list(skin_list.bytes, skin_items, 1);
    list(pair.bytes, portrait_items, 2);
    RR_AT(players.bytes, 0x10, void *) = player_list.bytes;
    RR_AT(player.bytes, 0x20, int32_t) = 0;
    RR_AT(player.bytes, 0x88, const char *) = "Pura";
    RR_AT(player.bytes, 0x90, void *) = outfit.bytes;
    RR_AT(driver.bytes, 0x98, void *) = skin_list.bytes;
    RR_AT(skin.bytes, 0x68, void *) = outfit.bytes;
    RR_AT(skin.bytes, 0x78, void *) = pair.bytes;
    RR_AT(racer.bytes, 0x10, void *) = player.bytes;
    event_vtable[0] = (void *)event_meta;
    RR_AT(event.bytes, 0, void **) = event_vtable;
    RR_AT(event.bytes, 0x20, void *) = row.bytes;
    meta_value = (void *)(uintptr_t)0x1234;
    score_setup_meta = &meta_value;
    racer_setup_meta = &meta_value;
    native_leader_handle = set_handle;
    native_highscore = capture_score;
    native_leaderboard = capture_score;
    native_minimap = capture_minimap;
    native_calls = 0;
}

int main(void) {
    setup();
    assert(local_portrait(0) == hud.bytes);
    assert(local_portrait(1) == minimap.bytes);
    assert(local_portrait(2) == NULL);

    RR_AT(row.bytes, 0x90, void *) = native_icon.bytes;
    RR_AT(row.bytes, 0x9c, uint8_t) = 1;
    expected_icon = hud.bytes;
    bind_highscore(NULL, event.bytes, NULL);
    assert(RR_AT(row.bytes, 0x90, void *) == native_icon.bytes);

    RR_AT(row.bytes, 0x9c, uint8_t) = 0;
    RR_AT(row.bytes, 0xa0, uint8_t) = 1;
    bind_leaderboard(NULL, event.bytes, NULL);
    assert(RR_AT(row.bytes, 0x90, void *) == native_icon.bytes);

    RR_AT(event.bytes, 0x10, void *) = entity.bytes;
    RR_AT(event.bytes, 0x38, void *) = native_icon.bytes;
    expected_icon = minimap.bytes;
    bind_minimap(NULL, event.bytes, NULL);
    assert(RR_AT(event.bytes, 0x38, void *) == native_icon.bytes);
    assert(native_calls == 3);
    return 0;
}
