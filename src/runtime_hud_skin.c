/* Skin-specific race and Time Trial portraits (issue #203).
 *
 * scripts/skin_portraits.py puts an optional RacerHud/Minimap pair handle in
 * CDriverSkinData. Native UI binders then use the active skin's matching
 * material; racers and local scores without one keep native behavior.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "runtime_replay_internal.h"

#include <stdint.h>
#include <stdio.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

typedef void *ABI portrait_fn(void *racer);
typedef void ABI handle_fn(void **slot, void *object);
typedef void ABI bind_fn(void *behavior, void *event, void *target);
typedef void *ABI meta_fn(void *object);

static portrait_fn *native_leader_portrait;
static handle_fn *native_leader_handle;
static bind_fn *native_minimap, *native_highscore, *native_leaderboard;
static void **racer_setup_meta, **score_setup_meta;
static _Thread_local void *leader_material;
static _Thread_local void *minimap_handle;
static _Thread_local void *time_trial_handle;

static void *player_of_racer(void *racer) {
    return racer ? rr_handle_object(&RR_AT(racer, 0x10, void *)) : NULL;
}

static void *racer_of_entity_handle(void **handle) {
    void *entity = handle ? rr_handle_object(handle) : NULL;
    return entity ? rr_racer_of(entity) : NULL;
}

static void racer_look(void *racer, const char **driver, void **outfit) {
    *driver = NULL;
    *outfit = NULL;
    if (!racer) return;
    void *player = player_of_racer(racer);
    *driver = player ? RR_AT(player, 0x88, const char *) : NULL;
    *outfit = player ? rr_handle_object(&RR_AT(player, 0x90, void *)) : NULL;
    if (*driver && *outfit) return;
    void *kart = NULL;
    for (int i = 0; i < 8 && !kart; ++i) {
        void *candidate = rr_kart_of(i, NULL);
        if (candidate && rr_racer_of(candidate) == racer) kart = candidate;
    }
    void *manager = rr_ptr(RR_D_RACER_MANAGER);
    void *infos = manager ? RR_AT(manager, 0x28, void *) : NULL;
    int id = -1;
    for (int i = 0; i < rr_count(infos); ++i) {
        void *info = rr_item(infos, i);
        if (info && RR_AT(info, 0x38, void *) == kart) {
            *driver = RR_AT(info, 0x18, const char *);
            id = RR_AT(info, 0xc, int32_t);
            break;
        }
    }
    void *persistent = manager ? RR_AT(manager, 0x30, void *) : NULL;
    for (int i = 0; id >= 0 && i < rr_count(persistent) && !*outfit; ++i) {
        void *info = rr_item(persistent, i);
        if (info && RR_AT(info, 0x58, int32_t) == id)
            *outfit = rr_handle_object(&RR_AT(info, 0x20, void *));
    }
}

static void *look_portrait(const char *driver, void *outfit, int index) {
    void *data = driver ? rr_game_data(RR_DRIVERS, driver) : NULL;
    void *skins = data ? RR_AT(data, 0x98, void *) : NULL;
    for (int i = 0; outfit && i < rr_count(skins); ++i) {
        void *skin = rr_item(skins, i);
        if (skin && RR_AT(skin, 0x68, void *) == outfit) {
            void *pair = rr_handle_object(&RR_AT(skin, 0x78, void *));
            return index >= 0 && index < rr_count(pair) ? rr_item(pair, index) : NULL;
        }
    }
    return NULL;
}

static void *skin_portrait(void *racer, int index) {
    const char *driver = NULL;
    void *outfit = NULL;
    racer_look(racer, &driver, &outfit);
    return look_portrait(driver, outfit, index);
}

static void *local_portrait(int index) {
    void *players = rr_ptr(0x2ad1160);
    void *list = players ? RR_AT(players, 0x10, void *) : NULL;
    for (int i = 0; i < rr_count(list); ++i) {
        void *player = rr_item(list, i);
        if (!player || (uint32_t)RR_AT(player, 0x20, int32_t) > 7) continue;
        return look_portrait(RR_AT(player, 0x88, const char *),
                             rr_handle_object(&RR_AT(player, 0x90, void *)), index);
    }
    return NULL;
}

static int event_is(void *event, void **meta) {
    return event && meta && ((meta_fn *)(*(void ***)event)[0])(event) == *meta;
}

static void *ABI leader_portrait(void *racer) {
    void *base = native_leader_portrait(racer);
    leader_material = skin_portrait(racer, 0);
    return base;
}

static void ABI leader_handle(void **slot, void *material) {
    native_leader_handle(slot, leader_material ? leader_material : material);
    leader_material = NULL;
}

static void ABI bind_minimap(void *behavior, void *event, void *target) {
    void **slot = NULL;
    void *saved = NULL;
    if (event_is(event, racer_setup_meta)) {
        void *racer = racer_of_entity_handle(&RR_AT(event, 0x10, void *));
        if (!racer) racer = racer_of_entity_handle(&RR_AT(event, 0x30, void *));
        void *material = skin_portrait(racer, 1);
        if (material) {
            native_leader_handle(&minimap_handle, material);
            slot = &RR_AT(event, 0x38, void *);
            saved = *slot;
            *slot = minimap_handle;
        }
    }
    native_minimap(behavior, event, target);
    if (slot) *slot = saved;
}

static void bind_score(bind_fn *native, int player_at, void *behavior, void *event, void *target) {
    void **slot = NULL;
    void *saved = NULL;
    void *row = event_is(event, score_setup_meta) ? RR_AT(event, 0x20, void *) : NULL;
    void *material = row && RR_AT(row, player_at, uint8_t) ? local_portrait(0) : NULL;
    if (material) {
        native_leader_handle(&time_trial_handle, material);
        slot = &RR_AT(row, 0x90, void *); /* CGuiListItemHighScore/Leaderboard::_icon */
        saved = *slot;
        *slot = time_trial_handle;
    }
    native(behavior, event, target);
    if (slot) *slot = saved;
}

static void ABI bind_highscore(void *behavior, void *event, void *target) {
    bind_score(native_highscore, 0x9c, behavior, event, target); /* _isPlayerScore */
}

static void ABI bind_leaderboard(void *behavior, void *event, void *target) {
    bind_score(native_leaderboard, 0xa0, behavior, event, target); /* _isPlayerScore */
}

static int writable(void *address, size_t length) {
#ifdef _WIN32
    DWORD old;
    return VirtualProtect(address, length, PAGE_EXECUTE_READWRITE, &old) != 0;
#else
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    void *start = (void *)((uintptr_t)address & ~(uintptr_t)(page - 1));
    return !mprotect(start, (char *)address + length - (char *)start,
                     PROT_READ | PROT_WRITE | PROT_EXEC);
#endif
}

int runtime_hud_skin_install(int eu) {
    const size_t shift = eu ? 0x10 : 0;
    native_leader_portrait = (portrait_fn *)rr_game(0xff1770 - shift);
    native_leader_handle = (handle_fn *)rr_game(0x14bea20 - shift);
    native_minimap = (bind_fn *)rr_game(0x9d17e0 - shift);
    native_highscore = (bind_fn *)rr_game(0x9e0cd0);
    native_leaderboard = (bind_fn *)rr_game(0x9e11e0);
    racer_setup_meta = (void **)rr_game(0x2ac04d0);
    score_setup_meta = (void **)rr_game(0x2a21db0);
    void **minimap_vtable = (void **)rr_game(0x2544f68);
    void **highscore_vtable = (void **)rr_game(0x2546660);
    void **leaderboard_vtable = (void **)rr_game(0x2546758);
    const int leader = rr_redirect_call(rr_game(0x9dd347 - shift), (unsigned char *)native_leader_portrait,
                                        (void (*)(void))leader_portrait);
    const int material = rr_redirect_call(rr_game(0x9dd4ed - shift), (unsigned char *)native_leader_handle,
                                          (void (*)(void))leader_handle);
    const int minimap = *minimap_vtable == (void *)native_minimap && writable(minimap_vtable, sizeof *minimap_vtable);
    const int scores = *highscore_vtable == (void *)native_highscore &&
                       *leaderboard_vtable == (void *)native_leaderboard &&
                       writable(highscore_vtable, sizeof *highscore_vtable) &&
                       writable(leaderboard_vtable, sizeof *leaderboard_vtable);
    if (!leader || !material || !minimap || !scores) {
        puts("Skin portraits: native race/Time Trial code not expected; disabled");
        return 0;
    }
    *minimap_vtable = (void *)bind_minimap;
    *highscore_vtable = (void *)bind_highscore;
    *leaderboard_vtable = (void *)bind_leaderboard;
    puts("Skin portraits: race and Time Trial UI use the active skin portrait");
    return 1;
}
