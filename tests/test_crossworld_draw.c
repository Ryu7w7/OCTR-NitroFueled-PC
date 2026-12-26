/* Crossworld's draw of a room (src/runtime_crossworld.c): every PC gets the same tracks from the host's deck, they
 * fit in the memory there is, and none comes twice. The game is not needed. */
#include "../src/runtime_crossworld.c"
#include <assert.h>

static char zones_there, settings[0x40], missing[64];
void *rr_ptr(size_t offset) { return offset == RR_D_ZONE_SYSTEM ? &zones_there : offset == RR_D_RACE_SETTINGS ? settings : 0; }
static void *ABI zone_there(void *zones, const char *name) { return missing[0] && strstr(name, missing) ? 0 : zones; }
static int players = 1;
int runtime_online_mode_local_players(void) { return players; }
void runtime_own_songs_mix(char *settings_of, const char *track) { (void)settings_of, (void)track; }
#ifdef _WIN32
static uint64_t spare = UINT64_C(4096) << 20;
uint64_t runtime_memory_spare(uint64_t size) { return size < spare ? size : spare; }
#endif
uint64_t runtime_crossworld_memory(int tracks) { return tracks ? 1 : 0; }
uint64_t runtime_memory_committed(void) { return 0; }
int runtime_memory_is_mapped(uintptr_t address, size_t size) { (void)size; return address != 0; }
float blower_fx(void) { return 1; }
unsigned char *rr_game(size_t offset) { (void)offset; return 0; }
const char *rr_current_level(void) { return 0; }
void *rr_find_component(void *entity, void *meta) { (void)entity, (void)meta; return 0; }
void *rr_component(void *kart, int meta_at) { (void)kart, (void)meta_at; return 0; }
void *rr_handle_object(void **slot) { return *slot; }
void *rr_kart_of(int i, int *player_id) { (void)i, (void)player_id; return 0; }
void *rr_racer_of(void *kart) { (void)kart; return 0; }
static float race_clock;
float rr_race_clock(void) { return race_clock; }
int rr_hook_entry(size_t usa, void (*mine)(void), void **cont) { (void)usa, (void)mine, (void)cont; return 0; }
int rr_hook_bytes(size_t at, const unsigned char *first, void (*mine)(void), void **cont) { (void)at, (void)first, (void)mine, (void)cont; return 0; }
int rr_redirect_call(unsigned char *call, const unsigned char *from, void (*to)(void)) { (void)call, (void)from, (void)to; return 0; }
void *runtime_replay_kart_camera(void) { return 0; }
void *runtime_replay_watched_kart(void) { return 0; }

/* another PC's kart through a portal: its places before it, then those after it, never in between */
static int shown_from, shown_many;
static float shown_first;
static void ABI place_told(char *told, void *component, uint32_t when, int jump) {
    (void)component, (void)when, (void)jump;
    shown_many = RR_AT(told, 0x48, int32_t);
    shown_first = RR_AT(told, 0x58, float *)[0];
    shown_from++;
}
static void others(void) {
    char told[0x80] = {0}, list[6][TOLD] = {{0}};
    RR_AT(told, 0x58, char *) = list[0];
    game.told_place = place_told;
    const float x[] = {100, 200, 300, 120000, 120100, 120200};
    for (int i = 0; i < 6; i++) RR_AT(list[i], 0, float) = x[i], RR_AT(list[i], 0x24, uint32_t) = 1000 + 50 * (uint32_t)i;
    RR_AT(told, 0x48, int32_t) = 6;
    count = 0;
    told_place(told, 0, 1120, 0);
    assert(shown_many == 6);                                        /* a normal race: as always */
    count = 3;
    told_place(told, 0, 1120, 0);
    assert(shown_many == 3 && shown_first == 100 && RR_AT(told, 0x48, int32_t) == 6);
    told_place(told, 0, 1149, 0);
    assert(shown_many == 3 && RR_AT(told, 0x48, int32_t) == 6);
    told_place(told, 0, 1160, 0);
    assert(shown_many == 3 && shown_first == 120000 && RR_AT(told, 0x48, int32_t) == 3 && RR_AT(list[2], 0, float) == 120200);
    told_place(told, 0, 1200, 0);
    assert(shown_many == 3 && shown_from == 5);
    count = 0;
    fprintf(stderr, "Crossworld: another PC's kart goes through at once\n");
}

int main(void) {
    game.zone_by_name = zone_there;
    installed = 1;
    char deck[72], copy[72];
    int worst = 0, fewest = WORLDS, used[TRACK_COUNT] = {0}, twins = 0;
    for (int i = 0; i < TRACK_COUNT; i++)
        if (twin_of(i) >= 0) twins++, assert(twin_of(i) != i && twin_of(twin_of(i)) == i);
    assert(twins == 2 * (int)(sizeof SAME_FILES / sizeof *SAME_FILES));         /* each name is in the table */
    for (int race = 0; race < 20000; race++) {
        const int own = race % (TRACK_COUNT + 1), laps = 2 + race % 6;
        const char *zone = own < TRACK_COUNT ? TRACKS[own].name : "t999_a_player_s_own";
        RR_AT(settings, 0xc, int32_t) = laps;
        runtime_crossworld_draw(deck, sizeof deck);
        assert(strlen(deck) == (size_t)(TRACK_COUNT - twins + 1) && runtime_crossworld_deck_set(deck));
        int a[WORLDS], b[WORLDS], took;
        const int n = from_deck(zone, tracks_wanted(), a, &took);
        memcpy(copy, deck, sizeof copy);
        assert(runtime_crossworld_deck_set(copy) && from_deck(zone, tracks_wanted(), b, 0) == n && !memcmp(a, b, (size_t)n * sizeof *a));
        assert(n <= laps - 1 && took <= ROOM_MEMORY);
        if (laps - 1 - n > 0) printf("only %d tracks more for %d laps from %s\n", n, laps, zone);
        if (own < TRACK_COUNT) assert(n == laps - 1);
        if (n < fewest && laps == 7) fewest = n;
        if (took > worst) worst = took;
        const int cove = track_number("t111_crash_cove"), ravine = track_number("t906_custom_map");
        for (int i = 0, songs = 0; i < n; i++) if (a[i] == cove || a[i] == ravine) assert(!songs++);       /* the same song's name */
        for (int i = 0; i < n; i++) {
            assert(a[i] != own && twin_of(a[i]) < 0);
            used[a[i]]++;
            for (int k = 0; k < i; k++) assert(a[i] != a[k]);
        }
        draw_room(zone);
        assert(drawn_count == n);
    }
    int least = 1 << 30, most = 0;
    for (int i = 0; i < TRACK_COUNT; i++) if (twin_of(i) < 0) least = used[i] < least ? used[i] : least, most = used[i] > most ? used[i] : most;
    fprintf(stderr, "Crossworld: %d tracks, at most %d MiB, 7 laps had at least %d more tracks; drawn %d to %d times\n", TRACK_COUNT, worst, fewest, least, most);
    assert(least > 0);

    /* the draw without a room: the two that cannot be together never are, whichever is first */
    for (int race = 0; race < 20000; race++) {
        const int own = race % (TRACK_COUNT + 1);
        RR_AT(settings, 0xc, int32_t) = 7;
        draw(own < TRACK_COUNT ? TRACKS[own].name : "t999_a_player_s_own", &zones_there, 3636);
        for (int i = 0; i < drawn_count; i++) {
            const int track = track_number(drawn[i]);
            assert(track >= 0 && track != own && (own >= TRACK_COUNT || twin_of(track) != own));
            for (int k = 0; k < i; k++) assert(track != track_number(drawn[k]) && twin_of(track) != track_number(drawn[k]));
        }
    }

    /* not of this version, twice the same, nothing */
    copy[0] = copy[0] == 'A' ? 'B' : 'A';
    assert(!runtime_crossworld_deck_set(copy) && !runtime_crossworld_deck_set("") && !runtime_crossworld_deck_set(0));
    snprintf(copy, sizeof copy, "%cAA", table_letter());
    assert(!runtime_crossworld_deck_set(copy));

    assert(!runtime_crossworld_race_trouble("octane/t111_crash_cove/t111_crash_cove"));       /* another mode */
    runtime_crossworld_mode_set(1);
    assert(runtime_crossworld_race_trouble("octane/t111_crash_cove/t111_crash_cove"));        /* no deck */
    assert(runtime_crossworld_deck_set(deck) && !runtime_crossworld_race_trouble("octane/t111_crash_cove/t111_crash_cove"));
    int tracks[WORLDS];
    RR_AT(settings, 0xc, int32_t) = 7;
    assert(from_deck("t111_crash_cove", 7, tracks, 0) == 6);
    snprintf(missing, sizeof missing, "%s", TRACKS[tracks[3]].name);
    assert(runtime_crossworld_race_trouble("octane/t111_crash_cove/t111_crash_cove"));
    missing[0] = 0, players = 2;
    assert(runtime_crossworld_race_trouble("octane/t111_crash_cove/t111_crash_cove"));
    players = 1;
#ifdef _WIN32
    spare = UINT64_C(100) << 20;
    assert(runtime_crossworld_race_trouble("octane/t111_crash_cove/t111_crash_cove"));
#endif
    RR_AT(settings, 0xc, int32_t) = 1;
    assert(!runtime_crossworld_race_trouble("octane/t111_crash_cove/t111_crash_cove"));       /* one lap: a normal race */
    RR_AT(settings, 0xc, int32_t) = 7;
    fprintf(stderr, "Crossworld: the draw of a room passed\n");
    others();
}
