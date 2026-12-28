/* Native Normal / Speed / Battle selector; Speed uses the game's race event. */
#define _GNU_SOURCE
#include "runtime.h"
#include "runtime_hall_of_fame.h"
#include "runtime_name_colors.h"
#include "runtime_clan_tags.h"
#include "runtime_ai_catchup.h"
#include "runtime_chat.h"
#include "room_player_points.h"
#include "runtime_np_online.h"
#include "runtime_ranked.h"
#include "runtime_time_text.h"
#include "runtime_replay.h"
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <math.h>
#include <inttypes.h>
#include <pthread.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

extern void runtime_speed_mode_set(int enabled);
typedef void (ABI *EventHandler)(unsigned char *, void *, void *);
typedef void (ABI *EmitChoice)(void *, int);
typedef void (ABI *SetSeason)(void *, int);
typedef void *(ABI *GetType)(void *);
typedef void (ABI *PrivateState)(unsigned char *, unsigned char *);
static EventHandler original_event, base_event;
static EmitChoice original_choice;
static SetSeason original_season;
static PrivateState private_state, native_can_start;
typedef void (ABI *NativeNotice)(const char *, void *);
static NativeNotice native_notice;
static void **initialize_type;
static unsigned char **network;
static _Thread_local int customized_selector;
static int private_speed_selected;
static int private_collision_selected;
static int collision_refreshing;
static int private_nsane_selected;
static int private_elimination_selected;   /* ELIMINATION (index 4): runtime_elimination.c */
static int private_crossworld_selected;    /* CROSSWORLD (index 5): runtime_crossworld.c */
/* Single races without teams: Elimination and Crossworld */
static int alone_mode(void) { return runtime_elimination_mode_enabled() || runtime_crossworld_mode_enabled(); }
static int single_only(int index) { return index == 2 || index == 4 || index == 5; }   /* BATTLE, ELIMINATION, CROSSWORLD: no CUP */
static int selector_mode_index;
static int matchmaking_return_mode = -1;
static uint64_t mode_select_updated_ms;
static int mode_select_active;

void runtime_online_mode_selector_left(void) {
    mode_select_active = 0;
    __atomic_store_n(&mode_select_updated_ms, 0, __ATOMIC_RELAXED);
}
/* Pin the ModeSelect entry we return to after a matchmaking search/room ends. The native
 * party-return path cancels with route 2, which otherwise leaves this at -1 and falls back to
 * Casual Normal even when the party was in Ranked/Itemless. */
void runtime_online_mode_set_return_mode(int index) {
    if (index >= 0 && index < 3) matchmaking_return_mode = index;
}
int runtime_online_mode_return_mode(void) { return matchmaking_return_mode; }
static int private_cup_selected;
static int remote_cup_selected = -1;
static int private_settings_rejected;
static int cup_reset_pending;
static int private_cup_race_active;
static int cup_transition_pending;
static int cup_final_results_ready;
static void **racer_manager;
static unsigned char *end_timer_hud_mode;
static unsigned char *finish_timer_counter, *human_finish_shortcut;
static unsigned char *ai_reuse_branch, *ai_asset_reuse_branch;
static const unsigned char native_ai_asset_reuse[] = {0x0f,0x85,0xf2,0x0b,0,0};
static const unsigned char native_ai_reuse[] = {0x0f,0x85,0xd6,0x06,0,0};
typedef void (ABI *ObjectPin)(void *, void *, void **);
static ObjectPin object_pin;
static SetSeason set_race_mode;
static void **race_manager;
static unsigned char **race_settings;
static int picker_previous_mode = -1;
static EventHandler original_cup_item;
static EventHandler original_level_button;
static EventHandler original_lobby_event, original_timer_event;
typedef void (ABI *BehaviorUpdate)(unsigned char *, unsigned char *, float);
static BehaviorUpdate original_lobby_update, original_selector_update, original_team_slot_update;
typedef char *(ABI *InternString)(void *, const char *);
typedef void (ABI *DropString)(void *, void *);
typedef void (ABI *HandleOperation)(void **);
static InternString intern_string;
static DropString drop_string;
static HandleOperation resolve_handle, destroy_handle;
static void **string_pool;
static GetType sprite_asset;
static void *composition_vtable;
typedef unsigned char *(ABI *FindZone)(void *, const char *);
static FindZone find_zone;
static void **zone_manager;
static void **system_data;
typedef void (ABI *NativeEvent)(unsigned char *);
static NativeEvent receive_private_settings;
static NativeEvent publish_private_track;
static NativeEvent broadcast_race_settings;
static NativeEvent receive_race_settings;
typedef uintptr_t (ABI *MapRaceSettings)(unsigned char *);
static MapRaceSettings original_map_race_settings;
typedef uintptr_t (ABI *LapSetter)(void *, void *);
static LapSetter original_set_laps;
typedef void (ABI *ResizeList)(void *, int, int);
static ResizeList resize_list;
static NativeEvent clear_zone_list;
static NativeEvent refresh_selector;
static NativeEvent original_clear_participants;
static NativeEvent original_reset_racer_pool;
static NativeEvent original_spawn_cup_ai;
static NativeEvent original_place_racers;
static NativeEvent original_race_ui, original_lobby_countdown, original_lobby_start, original_countdown_init;
static NativeEvent original_map_vote_finished;
typedef void (ABI *ShowVoteResult)(unsigned char *, char **, int, int);
static ShowVoteResult show_vote_result;
typedef unsigned char (ABI *NetworkQuery)(void);
static NetworkQuery in_network_game;
typedef void (ABI *RunGraphNode)(void *, void *);
static RunGraphNode run_graph_node;
static NativeEvent finish_project_context;
typedef void (ABI *ProjectEvent)(void *, void *);
typedef void (ABI *OpenProject)(void **, void *, const char *, void *, int, void *, float);
static ProjectEvent original_project_event;
static ProjectEvent original_map_choices;
static NativeEvent clear_map_choice_names;
static OpenProject open_project;
typedef void (ABI *OpenAssetProject)(void **, void *, void *, void *, int, void *, float);
static OpenAssetProject open_asset_project;
static NativeEvent enable_project_controls;
static NativeEvent activate_project_input;
static _Thread_local int opening_team_race_ui, opening_cup_finish_ui;
static SetSeason hide_placeable;
static int search_panel_prewarm;        /* frames left to draw it early (0: already drawn) */
static int search_panel_shrunk;         /* size saved and pixels still 1x1 */
static unsigned char search_panel_size[8];
static void **gui_manager, **race_finished_type, **local_racers_finished_type;
static void *cup_ranking_project, *cup_finish_project;
static void *team_ranking_project;
static void *lobby_members_project, *hof_project, *ranked_score_project, *matchmaking_project;
static void *lobby_main_project;   /* the online menu (Octane_Lobby_Main) the game last opened */
static void *lobby_timer_project;   /* ui/Octane_Lobby_Timer, the lobby's countdown: a project of its own */
static unsigned lobby_project_generation;
static unsigned matchmaking_project_generation;
static int ranked_back_hidden, ranked_back_refresh;
static unsigned lobby_timer_generation;
static void forget_lobby_timer(void);
extern int runtime_public_vote_guest_hold(void);
extern int runtime_public_vote_guest_holding(void);
extern int runtime_public_vote_keep_screen(void);
extern int runtime_public_vote_transport_close(void);
extern int runtime_public_vote_recovering(void);
extern int runtime_public_vote_players(void);
extern int runtime_public_countdown_locked(uint64_t seed);
extern int runtime_public_locked_pick(uint64_t seed,int observed);
extern int64_t runtime_public_vote_elapsed(uint64_t seed);
static int matchmaking_private_project;
static uint64_t ranked_score_started;
static int ranked_score_phase, ranked_score_finished;
static void refresh_ranked_score(void);
static void online_name_badge(unsigned char *name, int human);
static void play_named_gui_animation(void *placeable, const char *name);
static int hof_legend_list = -1;
static void *hidden_lobby_members_root;
static int lobby_members_was_hidden;
static unsigned char *team_race_ui_owner;
static int team_score_opened, team_score_finished, team_effects_played;
static NativeEvent native_win_confetti, release_result_sound;
typedef void (ABI *PlayResultSound)(void *, const char *, void **, void **);
static PlayResultSound play_result_sound;
typedef void (ABI *AnimationSelector)(void *, const char *, int);
typedef void (ABI *AnimationEvent)(void *, const char *);
static AnimationSelector set_animation_selector;
static AnimationEvent send_animation_event;
typedef void *(ABI *GuiObjectFactory)(void *, void *, int);
typedef void (ABI *GuiAnimation)(void *, void *, void *);
static GuiObjectFactory create_gui_object;
static GuiAnimation play_gui_animation;
static NativeEvent initialize_gui_animation, release_gui_animation_tag;
static void **gui_animation_tag_type;
static void play_team_result_effects(void);
static unsigned team_score_trace_events;
static void open_team_score(void);
static void *team_leaders_project;
static int private_single_race_active;
static int private_team_selector_active;
static int team_preview;            /* the team screen opened from the room (R1), to pick only */
static uint64_t private_lobby_ms;   /* the private room's own menu (its tag OCTR_PRIVATE_LOBBY) updated just now */
static int private_lobby_last = -1; /* the lobby menu last updated was the private room's (1) or another (0) */
static int team_preview_closing;    /* confirm / back pressed on it: closed once no button is held */
static void unmute_other_screens(void);
static void *closed_selectors[4];   /* selectors of team screens opened from the room and closed: no more presses */
static void *team_preview_manager;  /* the GUI manager the room's screens open with */
static unsigned char team_preview_options[0x28];   /* their open options, copied */
static int team_preview_player = -2;               /* -2: not seen yet */
static void *active_team_selector_project;
static void **team_confirm_type, **team_unconfirm_type;
static ProjectEvent original_gui_broadcast;
static _Thread_local void *ready_delivery_event;
static _Thread_local int ready_delivery_seen;
typedef void (ABI *ReadyInsert)(void *, void *, unsigned char *, unsigned);
static ReadyInsert original_ready_insert;
static int team_result_count, team_totals[4];
typedef unsigned char (ABI *RacerAhead)(unsigned char *, unsigned char *);
static RacerAhead original_racer_ahead;
static struct { int id, position; } private_grid[8];
static int private_grid_count;
static unsigned team_finished_mask;
static int team_results_pending;
static unsigned char pending_team_results[0x40];
static int team_winner = -1, team_tiebreak;
static EventHandler original_ranking_row_event, original_team_selector_event, original_team_count_event;
static void **selector_changed_type;
static void **gui_input_type, **gui_uninitialize_type, **private_lobby_close_type;
static unsigned char **player_manager;
typedef int (ABI *ControllerPlayer)(int);
typedef unsigned char *(ABI *FindPlayer)(void *, int);
typedef unsigned char (ABI *ReadyFind)(void *, void *, unsigned, unsigned char **);
static ControllerPlayer controller_player;
static FindPlayer find_player;
static ReadyFind ready_find;
typedef void (ABI *AddLegend)(void *, int, char **, unsigned char);
static AddLegend add_legend;
static int team_legend_state = -1, team_legend_controller = 1;

static void *ranking_row_vtable;
static EventHandler original_leader_event, original_marker_event;
typedef void *(ABI *LookupHero)(void *, const char *);
static LookupHero lookup_hero;
static BehaviorUpdate original_leader_update;
static void **marker_initialize_type;
static const char *team_names[] = {"BLUE", "RED", "GREEN", "YELLOW"};
static int points_lines = 1;   /* the results' team points list: its lines (a team each) */
/* The room's team points, race after race (the lobby's list shows them): each race's totals added to the sum it
 * started with; reset with a new room or when the room is left. */
static int room_points[4], room_points_base[4], room_points_teams;
/* The same race after race for each player by nickname (room_player_points.h); the game's thread writes, the overlay reads */
static pthread_mutex_t player_points_lock = PTHREAD_MUTEX_INITIALIZER;
static RoomPlayerPoints player_points;
static char draw_best[96];                 /* the last finished draw's best player, "" none */
static int draw_best_points;
static void player_points_restart(void) {
    pthread_mutex_lock(&player_points_lock);
    rpp_clear(&player_points);
    pthread_mutex_unlock(&player_points_lock);
}
static void draw_best_forget(void) {
    pthread_mutex_lock(&player_points_lock);
    draw_best[0] = 0;
    pthread_mutex_unlock(&player_points_lock);
}
static int team_language(void);
static const char *const team_wins_format[6];
static const char *const draw_wins_format[6];
static unsigned char *find_placeable(unsigned char *placeable, const char *name, int depth);
typedef int (ABI *RacerFaction)(void *);
static RacerFaction racer_faction;
static NativeEvent original_race_setup;
static int cup_panel_done;
static SetSeason queue_pool_assets, wait_pool_assets;
static unsigned char **native_racer_pool;
static char *cup_ai_assets[8][2];
static NativeEvent original_race_results;
typedef void (ABI *SortCupRacers)(void **, void **, size_t);
static SortCupRacers sort_cup_racers;
static _Thread_local void *podium_order[8];
static _Thread_local int podium_count;
typedef int (ABI *RaceFinished)(unsigned char *);
static RaceFinished original_race_finished;
static SetSeason original_finish_racer;
static int private_team_race(void);
typedef void (ABI *RecordLap)(void *, unsigned char *, int);
typedef void (ABI *CompleteRacer)(void *, unsigned char *);
static RecordLap original_record_lap;
static CompleteRacer complete_racer;
struct CupTotal { uint64_t online_id; int id, human, points, finish_position; };
static struct CupTotal finish_order[8];
static int finish_order_count;
/* The Ranked report frozen with it (freeze_ranked_report). */
static struct runtime_ranked_racer ranked_report[8];
static int ranked_report_count;
/* The driver owns the split sequence. Observations on this PC stay
 * separate, so an echoed time never becomes an independent Ranked vote. */
struct RankedSplits {
    int ticks[5], count;
    int observed[8], observations;
    int final_observed, delivered;
    void *display;
};
static uint64_t migrated_seed;
static struct RaceIdentity *pending_driver;
extern float rr_race_clock(void);
static struct RaceIdentity {
    unsigned char *racer;
    struct CupTotal key;
    struct runtime_ranked_racer report;
    struct RankedSplits splits;
} race_identity[8];
static int race_identity_count;

static struct CupTotal team_results[8]; /* Indexed by validated host finish order. */
static struct CupTotal cup_totals[8];
static int cup_total_count;
static struct { struct CupTotal key; int position, award; } cup_results[8];
static int cup_result_count;
static int cup_timer_pending;
typedef void (ABI *MakeHandle)(void **, void *);
static MakeHandle make_handle;
static EventHandler original_navigation_input;
typedef int (ABI *InputMask)(void *, int);
static InputMask startup_input_mask;
static unsigned char **startup_network;
static void **startup_notice_type;
static void *startup_behavior, *startup_owner, *startup_project;
static void *startup_notice_target, *startup_notice_event;
typedef void (ABI *QueueNotice)(void *, void *, int);
static QueueNotice original_queue_notice;
static int startup_notice_shown;
static pthread_mutex_t startup_notice_lock = PTHREAD_MUTEX_INITIALIZER;
static int startup_disconnected;
static NativeEvent startup_release_event;
static unsigned char startup_input[0x20];
static uint64_t startup_requested_ms;
static uint64_t monotonic_ms(void);
static void startup_update(void);

typedef void (ABI *LoadMap)(const char *, int);
static LoadMap original_load_map;
static char pending_private_map[256];
static int pending_private_reason;
typedef void (ABI *NoArgument)(void);
static NoArgument assign_ai_teams;
static NoArgument return_to_lobby;
typedef void (ABI *QuitToMainMenu)(void *, int, int, int, int);
static QuitToMainMenu quit_to_main_menu;
static NativeEvent next_cup_map, original_guest_return_timer;
typedef void (ABI *ReturnDeadline)(void);
typedef void (ABI *ScheduleReturn)(void *, ReturnDeadline, void *);
static ScheduleReturn schedule_guest_return;
typedef void *(ABI *NetworkState)(void);
typedef int (ABI *NetworkRace)(int);
static NetworkState network_state;
static NetworkRace network_race;

static int write_code(void *target, const void *data, size_t length);
static void *pointer_at(const void *object, size_t offset);
static void update_private_cup_track(void);
static void ensure_default_cup(void);
static int battle_selected(void);
static int is_private(void);
static int current_cup_index(void);
static void snapshot_cup_totals(void);
static void ABI private_race_timer_done(void);
static void snapshot_cup_ai_assets(void);
static void restore_cup_total(unsigned char *racer);
static void refresh_lobby_card(unsigned char *owner);
static void clear_cup_finish_panel(void);
static void refresh_team_results(void);
static int racer_team(unsigned char *racer);
static void team_color(unsigned char *placeable, int team);
static void clear_team_selector(void);
static int collision_selector(const unsigned char *self);
static void collision_selector_event(unsigned char *self, void *event, unsigned char *owner);

static int private_team_selector_allowed(void) {
    int mode = 0, teams = 1;
    if (race_manager && *race_manager) memcpy(&mode, (unsigned char *)*race_manager + 0xd40, 4);
    if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
    return mode == 1 && (teams == 2 || teams == 4) && !runtime_public_match_active() &&
        !runtime_online_mode_private_cup() && !battle_selected() &&
        (private_team_selector_active || is_private());
}

/* The team count lives only in the native race settings (+0x28, read by the game). Race
 * manager +0xde8 is a 0x28-byte COctaneLobbyPrivateMatchRaceData: its +0x28 is the next heap
 * block's size, and writing there broke the pool on the return to the lobby
 * (docs/sacredfire/24-private-settings-overflow.md). */
static void reset_team_count(void) {
    const int single = 1;
    if (race_settings && *race_settings) memcpy(*race_settings + 0x28, &single, 4);
}

static void normalize_race_teams(void) {
    if (!race_settings || !*race_settings) return;
    int teams, mode = 0;
    memcpy(&teams, *race_settings + 0x28, 4);
    if (race_manager && *race_manager) memcpy(&mode, (unsigned char *)*race_manager + 0xd40, 4);
    if (runtime_public_match_active() || runtime_online_mode_private_cup() || alone_mode() ||
        (mode == 1 && !is_private() && !private_team_selector_active)) teams = 1;
    else if (mode == 1 && is_private() && !battle_selected() && teams == 3) teams = 2;
    memcpy(*race_settings + 0x28, &teams, 4);
    if (teams == 1) clear_team_selector();
}

static void ABI team_count_event(unsigned char *self, void *event, void *owner) {
    if (collision_selector(self)) {
        collision_selector_event(self, event, owner);
        return;
    }
    /* Elimination, Crossworld: no teams, as a CUP (and their row hidden, team_row_visibility) */
    const int cup = runtime_online_mode_private_cup() || alone_mode();
    const int single = is_private() && !battle_selected() && !cup;
    normalize_race_teams();
    GetType type = (GetType)pointer_at(pointer_at(event, 0), 0);
    int selected = 0;
    if (type(event) == *selector_changed_type) memcpy(&selected, (unsigned char *)event + 0x18, 4);
    if (!(type(event) == *selector_changed_type && (cup || (single && selected == 2))))
        original_team_count_event(self, event, owner);
    normalize_race_teams();
    if (cup || single) {
        int teams = 1;
        if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
        const int index = teams - 1;
        memcpy(self + 0x190, &index, 4);
    }
    unsigned char *available = pointer_at(self, 0x1b0);
    int count = 0;
    if (available) memcpy(&count, available + 12, 4);
    unsigned char *items = available ? pointer_at(available, 0x20) : NULL;
    if (items && count > 0 && count <= 4 && (cup || single)) {
        for (int i = 0; i < count; ++i) items[i] = cup ? i == 0 : i != 2;
    }
}

static void ABI menu_project(void *context, void *pin, void **result, unsigned char *args) {
    ensure_default_cup();
    unsigned count;
    memcpy(&count, args, sizeof count);
    const int cup = runtime_online_mode_private_cup();
    if (count >= 10 && count <= 12) {
        void **pins;
        memcpy(&pins, args + 0x10, sizeof pins);
        if (cup) {
            pin = pins[8];
            if (*race_manager && count == 11) {
                memcpy(&picker_previous_mode, (unsigned char *)*race_manager + 0xd40, 4);
                set_race_mode(*race_manager, 6);
            } else if (*race_manager && picker_previous_mode >= 0) {
                set_race_mode(*race_manager, picker_previous_mode);
                picker_previous_mode = -1;
                if (count == 12) update_private_cup_track();
            }
            puts("Native private CUP: opening native menu route");
        }
    }
    object_pin(context, pin, result);
    if (cup && count >= 10 && count <= 12)
        printf("Native private CUP: menu project %s (%p)\n", *result ? "resolved" : "MISSING", *result);
}
/* Every pick in the selector (set by runtime_room_mode.c; NULL in the unit test, which links this
 * file alone): in a private match the host's choice goes to RyuNET for the players who join, and
 * a player picking a mode stops following another host's room. */
void (*runtime_online_mode_chosen)(int mode, int private_room); /* 0 normal, 1 itemless, 2 n.sane, 3 elimination, 4 crossworld */

/* A joining player takes the room's mode from its host (runtime_room_mode.c): 0 Normal, 1 Itemless,
 * 2 N.Sane, whatever this player picked in the selector. Their own choice stays for their own room. */
void runtime_online_mode_adopt(int mode) {
    runtime_speed_mode_set(mode == 1);
    runtime_nsane_mode_set(mode == 2);
    runtime_elimination_mode_set(mode == 3);
    runtime_crossworld_mode_set(mode == 4);
    printf("Native Online mode: %s (the host's private room)\n",
           mode == 1 ? "ITEMLESS" : mode == 2 ? "N.SANE" : mode == 3 ? "ELIMINATION" : mode == 4 ? "WARPED" : "NORMAL");
}

void runtime_online_mode_private_keep(int mode) {
    private_speed_selected = mode == 1;
    private_nsane_selected = mode == 2;
    private_elimination_selected = mode == 3;
    private_crossworld_selected = mode == 4;
    selector_mode_index = mode < 2 ? mode : mode + 1;       /* 2 is BATTLE there */
    if (single_only(selector_mode_index)) private_cup_selected = 0, remote_cup_selected = -1;
}

int runtime_online_mode_private_speed(void) { return private_speed_selected; }
int runtime_online_mode_itemless_collision(void) { return private_collision_selected; }
int runtime_online_mode_private_nsane(void) { return private_nsane_selected; }
int runtime_online_mode_private_elimination(void) { return private_elimination_selected; }
int runtime_online_mode_private_crossworld(void) { return private_crossworld_selected; }

static void *pointer_at(const void *object, size_t offset) {
    void *pointer;
    memcpy(&pointer, (const unsigned char *)object + offset, sizeof pointer);
    return pointer;
}

static void set_string(unsigned char *field, const char *text) {
    char *old = pointer_at(field, 0);
    if (!text || (old && !strcmp(old, text))) return;
    char *value = intern_string(*string_pool, text);
    memcpy(field, &value, sizeof value);
    if (old) drop_string(*string_pool, old - 0x10);
}

/* Another player's racer (the lobby's customization message: +0x20 field count, +0x88 the
 * racer's name, +0x90 its outfit, +0xb0 the player's slot). A racer from a mod this game lacks
 * (DriverSonic) loads from an archive that is not here, and the lobby waits for it forever:
 * the countdown stops at 0 for everyone. It is shown as Crash here instead.
 * BB_KNOWN_HEROES: the game's own racers (scripts/online_mode.py known_heroes); a racer this
 * player's own mods add has its archive here and stays. */
typedef void (ABI *PeerCustomization)(void *, unsigned char *);
static PeerCustomization original_peer_customization;

static char lower_ascii(char c) { return (char)(c >= 'A' && c <= 'Z' ? c + 32 : c); }

static int known_hero(const char *name) {
    const char *list = getenv("BB_KNOWN_HEROES");
    if (!name || !*name || !list || !*list) return 1;
    const size_t length = strlen(name);
    for (const char *at = list; *at;) {
        const char *end = strchr(at, ',');
        const size_t n = end ? (size_t)(end - at) : strlen(at);
        size_t same = 0;
        while (n == length && same < n && lower_ascii(at[same]) == lower_ascii(name[same])) ++same;
        if (n == length && same == n) return 1;
        if (!end) break;
        at = end + 1;
    }
    char path[128], lower[64];
    if (length >= sizeof lower) return 0;
    for (size_t i = 0; i <= length; ++i) lower[i] = lower_ascii(name[i]);
    snprintf(path, sizeof path, "/app0/archives/%s.pak", lower);
    unsigned char stat[256];
    return runtime_file_stat(path, stat) == 0;
}

static void ABI peer_customization(void *self, unsigned char *message) {
    uint32_t fields = 0;
    if (message) memcpy(&fields, message + 0x20, sizeof fields);
    const char *hero = fields >= 8 ? pointer_at(message, 0x88) : NULL;
    if (hero && !known_hero(hero)) {
        int slot;
        memcpy(&slot, message + 0xb0, sizeof slot);
        printf("Native Online: player %d's racer %s is not in this game (a mod); shown as Crash\n",
               slot, hero);
        fflush(stdout);
        set_string(message + 0x88, "DriverCrash");
        void *no_outfit = NULL; /* the mod's outfit does not exist either */
        memcpy(message + 0x90, &no_outfit, sizeof no_outfit);
    }
    if (fields >= 8 && system_data) runtime_known_look(*system_data, message);
    original_peer_customization(self, message);
}

/* The port's texts go through here: they show in the game's language (src/runtime_text.c). */
static void set_text(unsigned char *placeable, const char *text) {
    if (!placeable || !text) return;
    text = runtime_text(text);
    const char *old = pointer_at(placeable, 0x30);
    if (old && !strcmp(old, text)) return;
    set_string(placeable + 0x30, text);
    unsigned flags;
    memcpy(&flags, placeable + 12, 4);
    flags |= 0x1000;
    memcpy(placeable + 12, &flags, 4);
}

void runtime_online_mode_set_text(void *placeable, const char *text) {
    set_text(placeable, text);
}

void runtime_online_mode_show_placeable(void *placeable, int shown) {
    if (placeable) hide_placeable(placeable, !shown);
}


/* The native handle may lazily resolve or redirect through another handle. */
static unsigned char *handle_object(void **slot) {
    for (int depth = 0; depth < 16 && (uintptr_t)*slot >= 0x10000; ++depth) {
        unsigned flags;
        memcpy(&flags, *slot, 4);
        if (flags & 0x10000000) resolve_handle(slot);
        if (!*slot) return NULL;
        memcpy(&flags, *slot, 4);
        unsigned char *object = pointer_at(*slot, 0x28);
        if (!(flags & 0x20000000) || !object) return object;
        slot = (void **)(object + 0x10);
    }
    return NULL;
}

typedef int (ABI *KartDamage)(unsigned char *, unsigned, void **, unsigned char);
void *runtime_online_mode_content(void *placeable) {
    unsigned char *composition = placeable ? handle_object((void **)((char *)placeable + 0x38)) : NULL;
    return composition && pointer_at(composition, 0) == composition_vtable ? pointer_at(composition, 0x20) : NULL;
}

static KartDamage original_kart_damage;

static int friendly_race_entities(unsigned char *target, unsigned char *attacker) {
    int teams = 1;
    if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
    if (!private_single_race_active || private_cup_race_active ||
        runtime_online_mode_private_cup() || (teams != 2 && teams != 4) ||
        !target || !attacker || target == attacker) return 0;
    /* Native entity factions cover humans and AI; preserve self/world hazards. */
    unsigned target_bits, attacker_bits;
    memcpy(&target_bits, target + 0x78, 4);
    memcpy(&attacker_bits, attacker + 0x78, 4);
    const unsigned mask = ((1u << teams) - 1) << 22;
    target_bits &= mask;
    attacker_bits &= mask;
    return target_bits && !(target_bits & (target_bits - 1)) && target_bits == attacker_bits;
}

static int ABI kart_damage(unsigned char *component, unsigned kind, void **source, unsigned char flags) {
    if (component && runtime_online_mode_departed_kart(pointer_at(component,0x18))) return 1;
    if (private_single_race_active &&
        friendly_race_entities(pointer_at(component, 0x18), source ? handle_object(source) : NULL))
        return 1; /* Native damage-rejected result, before any hit side effects. */
    /* Only what crushes (a train on the other side of the portal, which nobody could see): items hit there as anywhere */
    if (component && (kind == 8 || kind == 9) && runtime_crossworld_sheltered(pointer_at(component, 0x18))) return 1;
    return original_kart_damage(component, kind, source, flags);
}

typedef void (ABI *ClockTarget)(unsigned char *, unsigned char *, void *);
static ClockTarget original_clock_target;
static void ABI clock_target(unsigned char *component, unsigned char *target, void *effect) {
    if (runtime_online_mode_departed_kart(target)) return;
    if (!private_single_race_active ||
        !friendly_race_entities(target, handle_object((void **)(component + 0x28))))
        original_clock_target(component, target, effect);
}

static unsigned char *current_cup(void) {
    return race_manager && *race_manager ?
        handle_object((void **)((unsigned char *)*race_manager + 0xd88)) : NULL;
}

static void assign_handle(unsigned char *field, void *value) {
    void *old = pointer_at(field, 0);
    if (old == value) return;
    if (value) __atomic_fetch_add((unsigned *)value, 1, __ATOMIC_SEQ_CST);
    if (old) {
        unsigned before = __atomic_fetch_sub((unsigned *)old, 1, __ATOMIC_SEQ_CST);
        if ((before & 0xffff) == ((before & 0x90000000) ? 3u : 2u))
            destroy_handle(&old);
    }
    memcpy(field, &value, sizeof value);
}

static int startup_state(void) {
    int state = 0;
    if (startup_network && *startup_network) memcpy(&state, *startup_network + 0x220, 4);
    return state;
}

static void startup_cancel_input(void) {
    assign_handle((unsigned char *)&startup_behavior, NULL);
    assign_handle((unsigned char *)&startup_owner, NULL);
    assign_handle((unsigned char *)&startup_project, NULL);
}

static void startup_cancel_notice(void) {
    assign_handle((unsigned char *)&startup_notice_target, NULL);
    void *event = startup_notice_event;
    startup_notice_event = NULL;
    if (event) startup_release_event(event);
}

/* LSG login can finish before bdNet's UPnP/NAT startup. Keep the native banner truthful. */
static void ABI queue_startup_notice(void *target, void *event, int shown) {
    void *kind = event ? ((GetType)pointer_at(pointer_at(event, 0), 0))(event) : NULL;
    if (*startup_notice_type && kind == *startup_notice_type) {
        int message;
        memcpy(&message, (unsigned char *)event + 0x20, 4);
        pthread_mutex_lock(&startup_notice_lock);
        const int state = startup_state();
        if (message == 1) {
            startup_cancel_notice();
            __atomic_store_n(&startup_disconnected, 1, __ATOMIC_RELEASE);
        }
        if (message == 0 && state == 2) startup_cancel_notice();
        if (message == 0 && state != 2) {
            if (!startup_notice_event && state >= 0) {
                make_handle(&startup_notice_target, target);
                __atomic_fetch_add((unsigned *)((unsigned char *)event + 8), 1, __ATOMIC_SEQ_CST);
                startup_notice_event = event;
                startup_notice_shown = shown;
            }
            pthread_mutex_unlock(&startup_notice_lock);
            return;
        }
        pthread_mutex_unlock(&startup_notice_lock);
    }
    original_queue_notice(target, event, shown);
}

static void ABI navigation_input(unsigned char *self, void *event, void *owner) {
    int action;
    memcpy(&action, (unsigned char *)event + 0x18, 4);
    int controllers;
    memcpy(&controllers, (unsigned char *)event + 0x1c, 4);
    const int accepted = controllers & startup_input_mask(pointer_at(owner, 0x20), 0);
    if (accepted && startup_behavior && (action != 8 || handle_object(&startup_owner) != owner))
        startup_cancel_input();
    if (accepted && self[0x125] && action == 8 && startup_state() < 0) {
        native_notice(runtime_text("Failed to initialize network, try again later"), NULL);
        return;
    }
    if (accepted && self[0x125] && action == 8 && startup_state() >= 0 && startup_state() < 2) {
        if (!startup_behavior) {
            make_handle(&startup_behavior, self);
            make_handle(&startup_owner, owner);
            make_handle(&startup_project, pointer_at(owner, 0x20));
            memcpy(startup_input, event, sizeof startup_input);
            startup_requested_ms = monotonic_ms();
            puts("Online startup: waiting for native network readiness");
        }
        return;
    }
    original_navigation_input(self, event, owner);
}

static void startup_update(void) {
    if (!startup_network) return;
    const int state = startup_state();
    if (__atomic_exchange_n(&startup_disconnected, 0, __ATOMIC_ACQ_REL)) startup_cancel_input();
    pthread_mutex_lock(&startup_notice_lock);
    if (startup_notice_event && (state == 2 || state < 0)) {
        void *target_handle = startup_notice_target, *event = startup_notice_event;
        const int shown = startup_notice_shown;
        startup_notice_target = startup_notice_event = NULL;
        pthread_mutex_unlock(&startup_notice_lock);
        void *target = handle_object(&target_handle);
        if (state == 2 && target && event) original_queue_notice(target, event, shown);
        assign_handle((unsigned char *)&target_handle, NULL);
        startup_release_event(event);
    } else pthread_mutex_unlock(&startup_notice_lock);
    if (!startup_behavior) return;
    unsigned char *self = handle_object(&startup_behavior), *owner = handle_object(&startup_owner);
    unsigned char *project = handle_object(&startup_project);
    if (!self || !owner || !project || pointer_at(project, 0x50) != owner) {
        startup_cancel_input();
        return;
    }
    if (state == 0 || state == 1) {
        if (monotonic_ms() - startup_requested_ms < 45000) return;
        startup_cancel_input();
        native_notice(runtime_text("Connection timed out. Please try Online again."), NULL);
        return;
    }
    unsigned char input[sizeof startup_input];
    memcpy(input, startup_input, sizeof input);
    navigation_input(self, input, owner);
    startup_cancel_input();
}

static void refresh_lobby_members_visibility(void) {
    unsigned char *project = handle_object(&lobby_members_project);
    unsigned char *root = project ? pointer_at(project, 0x10) : NULL;
    if (!root) { hidden_lobby_members_root = NULL; return; }
    if (private_team_selector_active || runtime_hof_active()) {
        if (hidden_lobby_members_root != root) {
            unsigned flags;
            memcpy(&flags, root + 12, 4);
            lobby_members_was_hidden = !!(flags & 0x400);
            hidden_lobby_members_root = root;
        }
        hide_placeable(root, 1);
    } else if (hidden_lobby_members_root == root) {
        hide_placeable(root, lobby_members_was_hidden);
        hidden_lobby_members_root = NULL;
    }
}

static void clear_team_selector(void) {
    unsigned char *project = handle_object(&active_team_selector_project);
    if (project) {
        unsigned char *root = pointer_at(project, 0x10);
        if (root) hide_placeable(root, 1);
        project[0x34] &= ~0x20; /* A retired selector must not consume the next screen's input. */
    }
    private_team_selector_active = 0;
    team_legend_state = -1; team_legend_controller = 1;
    assign_handle((unsigned char *)&active_team_selector_project, NULL);
    refresh_lobby_members_visibility();
}

/* The native private-settings event carries mode 6 for CUP. Its map is the
 * selected first track, unique among Arcade cups; no invented playlist is sent. */
static unsigned char *cup_for_first_track(const char *map) {
    unsigned char *system = system_data ? *system_data : NULL;
    unsigned char *cups = system ? pointer_at(system, 0x188) : NULL;
    if (!cups) return NULL;
    int count;
    memcpy(&count, cups + 12, 4);
    void **items = pointer_at(cups, 0x20);
    for (int i = 0; items && i < count; ++i) {
        unsigned char *cup = items[i];
        int tracks;
        memcpy(&tracks, cup + 12, 4);
        if (tracks != 4 || cup[0x38]) continue; /* exclude Gem cups */
        void **levels = pointer_at(cup, 0x20);
        const char *first = levels && levels[0] ? pointer_at(levels[0], 0x10) : NULL;
        if (first && (!map || !strcasecmp(first, map))) return cup;
    }
    return NULL;
}

static int adopt_native_cup(unsigned char *cup) {
    unsigned char *manager = race_manager ? *race_manager : NULL;
    unsigned char *selected = manager ? pointer_at(manager, 0xd80) : NULL;
    void **tracks = cup ? pointer_at(cup, 0x20) : NULL;
    if (!selected || !tracks) return 0;
    void *zones[4];
    for (int i = 0; i < 4; ++i) {
        zones[i] = find_zone(*zone_manager, pointer_at(tracks[i], 0x10));
        if (!zones[i]) return 0;
    }
    if (current_cup() == cup) return 1;
    clear_zone_list(selected);
    resize_list(selected, 4, 8);
    void **handles = pointer_at(selected, 0x20);
    for (int i = 0; i < 4; ++i) {
        handles[i] = NULL;
        make_handle(handles + i, zones[i]);
    }
    /* Cup + 0x78 is a string, not an igHandle. Register the actual object. */
    make_handle((void **)(manager + 0xd88), cup);
    const int first = 0;
    memcpy(manager + 0xd68, &first, 4);
    return current_cup() == cup;
}

void runtime_online_mode_leave_cup(void) {
    private_settings_rejected = 0;
    clear_team_selector();
    cup_timer_pending = 0;
    reset_team_count();
    private_single_race_active = 0;
    /* Host loss can leave the native standings open. Keep their CUP mode until
     * the level actually changes; otherwise native total-point queries return 0. */
    if (race_manager && *race_manager) {
        int mode;
        memcpy(&mode, (unsigned char *)*race_manager + 0xd4c, 4);
        cup_reset_pending = mode == 6;
    }
    remote_cup_selected = -1;
}

/* Network callbacks must never release native GUI handles on their worker thread. */
static unsigned pending_online_reset;
static uint64_t lobby_updated_ms;
static int room_on, public_on;
void runtime_online_mode_request_leave(int fresh) {
    __atomic_fetch_or(&pending_online_reset, fresh ? 3u : 1u, __ATOMIC_ACQ_REL);
}

static unsigned char *ranked_settings_owner;
static int ranked_previous_laps;
static unsigned char ranked_previous_ai;
static unsigned char **cutscene_manager;
static unsigned char *ranked_cutscene_owner;
static unsigned char ranked_previous_skip;
/* The Ranked menu is active during matchmaking too. Only a track load turns
 * on race settings, and a new session or a return to the lobby ends them. */
static int ranked_track_active;

static void ranked_intro_skip(void) {
    unsigned char *manager = cutscene_manager ? *cutscene_manager : NULL;
    const int active = ranked_track_active && runtime_ranked_active();
    if (ranked_cutscene_owner && (!active || manager != ranked_cutscene_owner)) {
        if (manager == ranked_cutscene_owner) manager[0x7a] = ranked_previous_skip;
        ranked_cutscene_owner = NULL;
    }
    if (!active || !manager) return;
    if (!ranked_cutscene_owner) {
        ranked_cutscene_owner = manager;
        ranked_previous_skip = manager[0x7a];
    }
    /* Native cutscene update checks this before the saved auto-skip option. */
    manager[0x7a] = 1;
}

/* A late arrival or departure can change human count after native has
 * built 8-N AI records. Ranked races only use humans. Enable this rule
 * for a mismatched final grid, never while receiving its initial records. */
static unsigned char *ranked_grid_owner;
static void ranked_grid_ai(unsigned char *settings,int humans,int reserved,int final) {
    if (ranked_grid_owner && ranked_grid_owner!=settings) ranked_grid_owner=NULL;
    if (!settings) return;
    if (final && humans>0 && humans<=8 && reserved>=0 && reserved<=8 && humans+reserved!=8) {
        if (settings[0x10]) {
            ranked_grid_owner=settings;
            settings[0x10]=0;
            printf("Ranked grid: using human-only start (%d humans, %d old AI slots)\n",humans,reserved);
        }
    } else if (ranked_grid_owner) {
        settings[0x10]=1;
        ranked_grid_owner=NULL;
    }
}
static void ranked_race_rules(int active) {
    ranked_track_active = active;
    runtime_ranked_speed_set(active);
    unsigned char *settings = race_settings ? *race_settings : NULL;
    ranked_grid_ai(settings,0,0,0);
    if (ranked_settings_owner && (!active || settings != ranked_settings_owner)) {
        if (settings == ranked_settings_owner) {
            memcpy(settings + 0x0c, &ranked_previous_laps, 4);
            settings[0x10] = ranked_previous_ai;
        }
        ranked_settings_owner = NULL;
    }
    if (!active || !settings) return;
    if (!ranked_settings_owner) {
        ranked_settings_owner = settings;
        memcpy(&ranked_previous_laps, settings + 0x0c, 4);
        ranked_previous_ai = settings[0x10];
    }
    /* Ranked Normal 5 laps, Ranked Itemless 3 (the user, 25/11): the server checks the laps' order,
     * up to 7, not their number (ranked_consensus.go). */
    const int laps = runtime_public_itemless_active() ? 3 : 5;
    memcpy(settings + 0x0c, &laps, 4);
    settings[0x10] = 0;
}

/* The native lobby reserves 8 minus the human count in persistent
 * racer records. Turning off _wantAI while it is receiving those records
 * resets the list on each arrival. The start check then rejects the grid.
 * Apply Ranked overrides only from map load through the end of that race. */
static void refresh_ranked_track_settings(void) {
    if (ranked_track_active && runtime_ranked_active()) ranked_race_rules(1);
}

static uintptr_t ABI map_ranked_race_settings(unsigned char *settings) {
    uintptr_t result = original_map_race_settings(settings);
    refresh_ranked_track_settings();
    return result;
}

static uintptr_t ABI set_ranked_laps(void *context, void *pins) {
    uintptr_t result = original_set_laps(context, pins);
    refresh_ranked_track_settings();
    return result;
}

void runtime_online_mode_new_session(void) {
    ranked_race_rules(0);
    __atomic_store_n(&pending_online_reset, 0, __ATOMIC_RELEASE);
    runtime_online_mode_leave_cup();
    runtime_online_mode_selector_left();
    private_speed_selected = private_cup_selected = selector_mode_index = 0;
    matchmaking_return_mode = -1;
    remote_cup_selected = -1;
    private_settings_rejected = 0;
    private_cup_race_active = cup_reset_pending = cup_transition_pending = 0;
    cup_final_results_ready = 0;
    picker_previous_mode = -1;
    pending_private_map[0] = 0;
    clear_cup_finish_panel();
    assign_handle((unsigned char *)&team_ranking_project, NULL);
    assign_handle((unsigned char *)&team_leaders_project, NULL);
    assign_handle((unsigned char *)&ranked_score_project, NULL);
    assign_handle((unsigned char *)&matchmaking_project, NULL);
    team_race_ui_owner = NULL;
    team_result_count = team_results_pending = team_score_opened = team_score_finished = team_effects_played = 0;
    finish_order_count = cup_total_count = cup_result_count = private_grid_count = 0; ranked_report_count = 0;
    race_identity_count = 0;
    migrated_seed = 0;
    pending_driver = NULL;
    ranked_score_started = ranked_score_phase = ranked_score_finished = 0;
    if (race_manager && *race_manager) {
        unsigned char *manager = *race_manager;
        const int single = 1;
        set_race_mode(manager, single);
        memcpy(manager + 0xd4c, &single, 4);
        unsigned char *settings = pointer_at(manager, 0xde8);
        if (settings) memcpy(settings + 0x20, &single, 4);
        unsigned char *tracks = pointer_at(manager, 0xd80);
        if (tracks) clear_zone_list(tracks);
        assign_handle(manager + 0xd88, NULL);
    }
    if (!runtime_room_mode_following()) runtime_speed_mode_set(0);
    runtime_public_itemless_new_session();
    runtime_ranked_race_begin();
    search_panel_prewarm = 0;
    search_panel_shrunk = 0;
    __atomic_store_n(&lobby_updated_ms, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&room_on, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&public_on, 0, __ATOMIC_RELAXED);
    puts("Native Online session: reset private/team/cup/public/ranked state");
}

static void apply_pending_online_reset(void) {
    const unsigned pending = __atomic_exchange_n(&pending_online_reset, 0, __ATOMIC_ACQ_REL);
    if (pending & 2) runtime_online_mode_new_session();
    else if (pending & 1) runtime_online_mode_leave_cup();
}

static void ensure_default_cup(void) {
    if (remote_cup_selected >= 0 || !runtime_online_mode_private_cup() || current_cup()) return;
    unsigned char *cup = cup_for_first_track(NULL);
    if (cup && adopt_native_cup(cup)) update_private_cup_track();
}

static void ABI private_settings_received(unsigned char *event) {
    apply_pending_online_reset();
    int mode, type;
    memcpy(&type, event + 0x20, 4);
    memcpy(&mode, event + 0x3c, 4);
    unsigned char *cup = type == 1 && mode == 6 && pointer_at(event, 0x28) ?
        cup_for_first_track(pointer_at(event, 0x28)) : NULL;
    if (type == 1 && mode == 6 && (!cup || !adopt_native_cup(cup))) {
        private_settings_rejected = 1;
        puts("Native private CUP: rejected unsynchronized host cup; retaining native settings");
        return;
    }
    private_settings_rejected = 0;
    /* Private settings use the racing UI mode; native CUP mode is for the race. */
    if (type == 1 && mode == 6) {
        const int single = 1;
        memcpy(event + 0x3c, &single, 4);
    }
    remote_cup_selected = cup != NULL;
    receive_private_settings(event);
    if (type == 1 && (mode == 1 || mode == 6)) normalize_race_teams();
    memcpy(event + 0x3c, &mode, 4);
    printf("Native private CUP: received %s\n", remote_cup_selected ?
           (const char *)pointer_at(cup, 0x28) : "SINGLE");
}

/* arenaStartingLives is an igInt32 snapshot field, unused outside Battle.
 * Borrow it only while serializing; preserve its native value on both peers. */
#define COLLISION_SETTINGS_TAG 0x434f0000u
static void ABI broadcast_private_race_settings(unsigned char *settings) {
    uint32_t lives;
    memcpy(&lives, settings + 0x38, 4);
    if (is_private() && !battle_selected() && runtime_speed_mode_enabled() && lives <= 0x7fffu) {
        const uint32_t tagged = COLLISION_SETTINGS_TAG | lives |
            ((uint32_t)private_collision_selected << 15);
        memcpy(settings + 0x38, &tagged, 4);
    }
    broadcast_race_settings(settings);
    memcpy(settings + 0x38, &lives, 4);
}
static void ABI collision_settings_received(unsigned char *event) {
    uint32_t encoded;
    memcpy(&encoded, event + 0x40, 4);
    if ((encoded & 0xffff0000u) == COLLISION_SETTINGS_TAG) {
        private_collision_selected = (encoded >> 15) & 1;
        const uint32_t lives = encoded & 0x7fffu;
        memcpy(event + 0x40, &lives, 4);
    } else {
        private_collision_selected = 0;
    }
    receive_race_settings(event);
    refresh_ranked_track_settings();
    memcpy(event + 0x40, &encoded, 4);
}
static void ABI private_settings_sending(unsigned char *event) {
    int mode = 1;
    if (race_manager && *race_manager)
        memcpy(&mode, (unsigned char *)*race_manager + 0xd40, 4);
    if (runtime_online_mode_private_cup() && current_cup()) mode = 6;
    normalize_race_teams();
    memcpy(event + 0x3c, &mode, 4);
    int type;
    memcpy(&type, event + 0x20, sizeof type);
    /* Native lobby changes broadcast this payload only for Battle. Racing
     * and CUP need the same native event to carry settings to existing/joining peers. */
    if (type == 1 && (mode == 1 || mode == 6) && is_private() && race_settings && *race_settings)
        broadcast_private_race_settings(*race_settings);
}

/* The map loader runs after settings synchronization, on host and peers. Keep
 * the lobby's racing UI mode until this boundary, then use native CUP scoring. */
/* How many play on this PC */
int runtime_online_mode_local_players(void) {
    void *list = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
    int n = 0;
    for (int c = 0; list && c < 4; ++c) n += find_player(list, controller_player(c + 1)) != NULL;
    return n;
}

static void ABI load_private_map(const char *map, int reason) {
    apply_pending_online_reset();
    runtime_private_party_cancel();
    private_grid_count = 0;
    const int lobby = map && (!strcasecmp(map, "octane/octane_onlinelobby/octane_onlinelobby") ||
                             !strcasecmp(map, "octane/octane_startscreen/octane_startscreen"));
    if (lobby) { pending_private_map[0]=0; runtime_room_mode_end_race(); }
    else if (map && !runtime_public_match_active() && (runtime_online_mode_in_private() || runtime_private_match_active()) && !battle_selected()) {
        if (runtime_room_mode_following() && private_settings_rejected) {
            pending_private_map[0] = 0;
            return_to_lobby();
            native_notice(runtime_text("Cannot synchronize the host's cup. Return to the lobby and retry."), NULL);
            return;
        }
        int verified=runtime_room_mode_begin_race();
        if (verified<0) {
            if (strlen(map)>=sizeof pending_private_map) return;
            if (!pending_private_map[0])
                printf("Native private race: awaiting asynchronous mode verification map=%s reason=%d\n",map,reason);
            snprintf(pending_private_map,sizeof pending_private_map,"%s",map);
            pending_private_reason=reason;
            return;
        }
        pending_private_map[0]=0;
        /* Crossworld: every track of the draw is here, and room for them */
        const char *trouble = verified ? runtime_crossworld_race_trouble(map) :
            "Cannot synchronize the host's race mode. Return to the lobby and retry.";
        if (trouble) {
            printf("Native private race: %s; cancelling before track loading\n", trouble);
            return_to_lobby();
            native_notice(runtime_text(trouble), NULL);
            return;
        }
    }
    if (!lobby) runtime_ranked_race_begin();
    assign_handle((unsigned char *)&ranked_score_project, NULL);
    ranked_score_started = 0;
    ranked_score_phase = ranked_score_finished = 0;
    finish_order_count = 0;
    ranked_report_count = 0;
    race_identity_count = 0;
    migrated_seed = 0;
    pending_driver = NULL;
    cup_timer_pending = 0;
    runtime_nsane_map_loading(map);
    runtime_race_options_map_loading(map);
    runtime_elimination_map_loading(map);
    clear_team_selector();
    normalize_race_teams();
    const int team_return = team_ranking_project && map &&
        !strcasecmp(map, "octane/octane_onlinelobby/octane_onlinelobby");
    const int ranked_return = (runtime_ranked_active() || ranked_track_active) && map &&
        !strcasecmp(map, "octane/octane_onlinelobby/octane_onlinelobby");
    int next_mode = 0;
    if (race_manager && *race_manager) memcpy(&next_mode, (unsigned char *)*race_manager + 0xd40, 4);
    /* A race whose mode the host has just confirmed is a private one, though the lobby's own flag may be gone already:
     * without this a Crossworld race had no portals, and an Itemless one its boxes, for that player */
    private_single_race_active = map && !runtime_public_match_active() && (is_private() || runtime_room_mode_race_frozen()) && next_mode == 1 &&
        strcasecmp(map, "octane/octane_onlinelobby/octane_onlinelobby") &&
        strcasecmp(map, "octane/octane_startscreen/octane_startscreen");
    if (!lobby && map && !runtime_public_match_active() && (is_private() || runtime_room_mode_race_frozen()))
        printf("Native private race: private %d, confirmed %d, race mode %d, %s\n", is_private(), runtime_room_mode_race_frozen(), next_mode,
               runtime_room_mode_following() ? "a guest" : runtime_party_hosting() ? "the host" : "neither host nor guest");
    runtime_crossworld_map_loading(private_single_race_active);
    if (private_single_race_active)
        printf("Native private race: loading %s mode=%s teams=%d\n", map,
               runtime_speed_race_active() ? "ITEMLESS" : runtime_nsane_race_active() ? "N.SANE" :
               runtime_elimination_mode_enabled() ? "ELIMINATION" : runtime_crossworld_mode_enabled() ? "WARPED" : "NORMAL",
               race_settings && *race_settings ? *(int *)(*race_settings + 0x28) : 1);
    const int incomplete_cup_return = private_cup_race_active && !cup_final_results_ready &&
        map && !strcasecmp(map, "octane/octane_onlinelobby/octane_onlinelobby");
    clear_cup_finish_panel();
    team_race_ui_owner = NULL;
    team_score_opened = team_score_finished = team_effects_played = 0;
    team_score_trace_events = 0;
    assign_handle((unsigned char *)&team_ranking_project, NULL);
    assign_handle((unsigned char *)&team_leaders_project, NULL);
    team_result_count = team_results_pending = 0;
    if (cup_reset_pending && map &&
        (!strcasecmp(map, "octane/octane_onlinelobby/octane_onlinelobby") ||
         !strcasecmp(map, "octane/octane_startscreen/octane_startscreen"))) {
        const int single = 1;
        set_race_mode(*race_manager, single);
        memcpy((unsigned char *)*race_manager + 0xd4c, &single, 4);
        unsigned char *settings = pointer_at(*race_manager, 0xde8);
        if (settings) memcpy(settings + 0x20, &single, 4);
        picker_previous_mode = -1;
        cup_reset_pending = 0;
    }
    unsigned char *cup = runtime_online_mode_private_cup() ? current_cup() : NULL;
    private_cup_race_active = 0;
    void **tracks = cup ? pointer_at(cup, 0x20) : NULL;
    for (int i = 0; tracks && map && i < 4; ++i) {
        const char *path = pointer_at(tracks[i], 0x10);
        if (path && !strcasecmp(path, map)) {
            private_cup_race_active = 1;
            cup_final_results_ready = 0;
            set_race_mode(*race_manager, 6);
            memcpy((unsigned char *)*race_manager + 0xd68, &i, 4);
            printf("Native private CUP: loading race %d/4 (%s)\n", i + 1, map);
            break;
        }
    }
    cup_transition_pending = private_cup_race_active && current_cup_index() > 0;
    if (cup_transition_pending) snapshot_cup_totals();
    else cup_total_count = 0;
    cup_result_count = 0;
    snapshot_cup_ai_assets();
    /* Arcade CUP omits the online timer HUD; its behavior also expires the
     * race timeout. Select that same native HUD for private CUP loads only. */
    const unsigned char hud_mode = private_cup_race_active ? 6 : 1;
    if (end_timer_hud_mode && *end_timer_hud_mode != hud_mode &&
        !write_code(end_timer_hud_mode, &hud_mode, 1))
        fputs("Native private CUP: could not enable race timer HUD\n", stderr);
    /* Include AI in Private Single (solo/teams, Normal/Itemless) and CUP.
     * Only the timer trigger changes; native completion/replication stays intact. */
    const unsigned char counter = private_cup_race_active || private_single_race_active ? 0xff : 0xed;
    if (finish_timer_counter && *finish_timer_counter != counter &&
        !write_code(finish_timer_counter, &counter, 1))
        fputs("Native private race: could not enable AI finish countdown\n", stderr);
    /* All humans finishing must not cut off nearby AI before the timeout. */
    const unsigned char finish_gate[2] = {counter == 0xff ? 0x90 : 0x74,
                                          counter == 0xff ? 0x90 : 0x54};
    if (human_finish_shortcut && memcmp(human_finish_shortcut, finish_gate, 2) &&
        !write_code(human_finish_shortcut, finish_gate, 2))
        fputs("Native private race: could not disable human-only finish shortcut\n", stderr);
    /* Online teardown removes racer objects. Arcade's subsequent-track lookup
     * assumes they survive; use native lookup-or-create for private CUP instead. */
    const unsigned char new_racer[] = {0x90,0x90,0x90,0x90,0x90,0x90};
    const unsigned char *reuse = private_cup_race_active ? new_racer : native_ai_reuse;
    if (ai_reuse_branch && memcmp(ai_reuse_branch, reuse, sizeof native_ai_reuse) &&
        !write_code(ai_reuse_branch, reuse, sizeof native_ai_reuse))
        fputs("Native private CUP: could not enable native AI racer creation\n", stderr);
    reuse = private_cup_race_active ? new_racer : native_ai_asset_reuse;
    if (ai_asset_reuse_branch && memcmp(ai_asset_reuse_branch, reuse, sizeof native_ai_asset_reuse) &&
        !write_code(ai_asset_reuse_branch, reuse, sizeof native_ai_asset_reuse))
        fputs("Native private CUP: could not enable fresh AI driver loading\n", stderr);
    ranked_race_rules(map && *map && !lobby && runtime_ranked_active());
    ranked_intro_skip();
    original_load_map(map, reason);
    if (incomplete_cup_return || team_return || ranked_return) {
        unsigned char *zone = find_zone(*zone_manager, map);
        unsigned char *data = zone ? pointer_at(zone, 0x1b0) : NULL;
        /* Online podium data can still contain track 1/2/3 after host loss. */
        if (data) {
            data[0x71] = 0;
            puts(team_return ? "Native private TEAM: no custom podium; returning to lobby" :
                      ranked_return ? "Ranked: no podium; returning to the online room" :
                      "Native private CUP: skipped stale podium (no final host results)");
        }
    }
}

static void hide_cup_finish_panel(void) {
    unsigned char *project = handle_object(&cup_finish_project);
    unsigned char *root = project ? pointer_at(project, 0x10) : NULL;
    if (root) hide_placeable(root, 1);
}

static void clear_cup_finish_panel(void) {
    hide_cup_finish_panel();
    assign_handle((unsigned char *)&cup_finish_project, NULL);
    assign_handle((unsigned char *)&cup_ranking_project, NULL);
    cup_panel_done = 0;
}

/* Trace loading separately from graph delivery/visibility; handles alone do
 * not prove that a streaming project has resolved. */
static void trace_team_score(const char *stage, void *receiver, void *kind) {
    unsigned char *score = handle_object(&team_ranking_project);
    unsigned char *root = score ? pointer_at(score, 0x10) : NULL;
    unsigned flags = 0;
    if (root) memcpy(&flags, root + 12, sizeof flags);
    printf("Native private TEAM: scoreboard trace stage=%s handle=%p project=%p root=%p "
           "root_flags=%x finish=%p battle_slot=%p opened=%d finished=%d rows=%d receiver=%p event_type=%p\n",
           stage, team_ranking_project, score, root, flags, handle_object(&cup_finish_project),
           team_race_ui_owner ? handle_object((void **)(team_race_ui_owner + 0x68)) : NULL,
           team_score_opened, team_score_finished, team_result_count, receiver, kind);
}

static void ABI open_online_asset(void **result, void *manager, void *asset,
                                  void *options, int player, void *context, float delay) {
    if (runtime_hof_take_open()) {
        /* Named native opens load a nonresident package only with this option set. */
        unsigned char *load = options ? (unsigned char *)options + 0x21 : NULL;
        unsigned char previous = load ? *load : 0;
        if (load) *load = 1;
        open_project(result, manager, "Octane_HallOfFame", options, player, context, delay);
        if (load) *load = previous;
        refresh_lobby_members_visibility();
        unsigned char *project = result ? handle_object(result) : NULL;
        unsigned char *root = project ? pointer_at(project, 0x10) : NULL;
        unsigned char *content = runtime_online_mode_content(root);
        const char *tag = content ? pointer_at(content, 0x28) : NULL;
        printf("HOF: named open options=%p previous_load=%u handle=%p project=%p root=%p content=%p tag=%s\n",
               options, previous, result ? *result : NULL, project, root, content, tag ? tag : "-");
        unsigned char *slots = pointer_at(manager, 0x1a8);
        int count = slots ? *(int *)(slots + 12) : 0;
        void **items = slots ? pointer_at(slots, 0x20) : NULL;
        for (int i = 0; items && i < count; ++i) {
            unsigned char *slot = items[i];
            const char *name = pointer_at(slot, 0x10);
            if (!name || strcmp(name, "Octane_HallOfFame")) continue;
            printf("HOF: stream slot=%p state=%u mode=%u package=%p project=%p\n",
                   slot, *(unsigned *)(slot + 0x78), *(unsigned *)(slot + 0x20),
                   pointer_at(slot, 0x60), pointer_at(slot, 0x68));
        }
        return;
    }
    open_asset_project(result, manager, asset, options, player, context, delay);
}

static void ABI open_race_project(void **result, void *manager, const char *name,
                                 void *options, int player, void *context, float delay) {
    if (name && opening_cup_finish_ui && !strcmp(name, "Octane_CupRace_Ranking")) {
        /* Open the interim panel at the native ranking point, BEFORE the intro
         * HUD. Opening it after race_ui steals the intro's input-stack order. */
        unsigned char finish_context[0x10] = {0};
        open_project(&cup_finish_project, manager, "Octane_Race_Ranking",
                     options, player, finish_context, delay);
        finish_project_context(finish_context);
        assign_handle(finish_context + 8, NULL);
        assign_handle(finish_context, NULL);

    }
    int mode = 0;
    if (race_manager && *race_manager) memcpy(&mode, (unsigned char *)*race_manager + 0xd40, 4);
    if (name && !strcasecmp(name, "Octane_TeamSelect")) {
        normalize_race_teams();
        const int allowed = private_team_selector_allowed();
        int teams = 1;
        if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
        if (!allowed && !(!runtime_public_match_active() && mode >= 9 && mode <= 13 && teams >= 2 && teams <= 4)) {
            clear_team_selector();
            if (result) assign_handle((unsigned char *)result, NULL);
            return;
        }
        if (!allowed) clear_team_selector();
        private_team_selector_active = allowed;
        if (team_preview) unmute_other_screens();
        team_preview = team_preview_closing = 0;   /* the game's own: the match starts from it */
        memset(closed_selectors, 0, sizeof closed_selectors);
        printf("Native private TEAM: opening selector mode=%d private=%d\n", mode, private_team_selector_active);
    }
    const char *requested = name;
    name = runtime_hof_project(name);
    if (name && (!strcmp(name, "Octane_Lobby_Main") || !strcmp(name, "Octane_LobbyMembers") ||
                 !strcmp(name, "Octane_HallOfFame")))
        printf("Online UI: opening %s (requested %s, HOF active=%d)\n",
               name, requested, runtime_hof_active());
    open_project(result, manager, name, options, player, context, delay);
    if (name && (!strcmp(name, "Octane_Lobby_Main") || !strcmp(name, "Octane_LobbyMembers") ||
                 !strcmp(name, "Octane_HallOfFame"))) {
        unsigned char *project = result ? handle_object(result) : NULL;
        unsigned char *root = project ? pointer_at(project, 0x10) : NULL;
        unsigned flags = 0; float alpha = 0;
        if (root) { memcpy(&flags, root + 12, 4); memcpy(&alpha, root + 0xe0, 4); }
        printf("Online UI: opened %s project=%p root=%p flags=%x alpha=%g\n",
               name, project, root, flags, (double)alpha);
    }
    if (name && !strcmp(name, "Octane_Lobby_Main"))
        assign_handle((unsigned char *)&lobby_main_project, result ? *result : NULL);
    if (name && !strcasecmp(name, "Octane_Lobby_Timer")) {
        unsigned char *previous=handle_object(&lobby_timer_project);
        forget_lobby_timer();
        assign_handle((unsigned char *)&lobby_timer_project, result ? *result : NULL);
        unsigned char *current=handle_object(&lobby_timer_project);
        if (current && current!=previous) ++lobby_timer_generation;
        printf("Online UI: lobby timer opened (%p)\n", (void *)current);
    }
    if (name && !strcasecmp(name, "Octane_LobbyMembers")) {
        team_preview_manager = manager;
        if (options) {   /* the open options (0x986170 reads +0x00..+0x21): the team screen opens with the same */
            memcpy(team_preview_options, options, sizeof team_preview_options);
            team_preview_player = player;
            const unsigned char *o = options;
            printf("Team lobby: room screen options %02x%02x%02x%02x%02x%02x%02x%02x layer %d player %d\n", o[7], o[6], o[5],
                   o[4], o[3], o[2], o[1], o[0], *(const int *)(o + 0x18), player);
        }
        assign_handle((unsigned char *)&lobby_members_project, result ? *result : NULL);
    }
    if (runtime_ranked_active() && name && !strcasecmp(name, "Octane_Race_Ranking")) {
        assign_handle((unsigned char *)&ranked_score_project, result ? *result : NULL);
        ranked_score_phase = 0;
        ranked_score_started = 0;
        refresh_ranked_score();
    }
    refresh_lobby_members_visibility();
    if (opening_team_race_ui && name && !strcmp(name, "Octane_Race_Ranking")) {
        /* Use the native ranking creation point, before the intro/input layer.
         * A resolved project opened inside RaceFinished is not proof its VSC
         * initialization and animation bindings have completed. */
        unsigned char score_context[16] = {0};
        open_project(&team_ranking_project, manager, "Octane_BattleTeam_Ranking",
                     options, player, score_context, delay);
        trace_team_score("open-return", NULL, NULL);
        finish_project_context(score_context);
        assign_handle(score_context + 8, NULL);
        assign_handle(score_context, NULL);
    }
    /* open_project may finish before initialization/streaming. Enable input
     * in the selector's initialize handler, after native initialization. */
}

static void ABI race_ui(unsigned char *self) {
    clear_cup_finish_panel();
    team_race_ui_owner = NULL;
    team_score_opened = team_score_finished = team_effects_played = 0;
    team_score_trace_events = 0;
    assign_handle((unsigned char *)&team_ranking_project, NULL);
    assign_handle((unsigned char *)&team_leaders_project, NULL);
    team_result_count = team_results_pending = 0;
    memcpy(room_points_base, room_points, sizeof room_points);   /* this race's points go on top of these */
    int mode = 0, teams = 0;
    if (race_manager && *race_manager) memcpy(&mode, (unsigned char *)*race_manager + 0xd4c, 4);
    if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
    opening_team_race_ui = mode == 1 && !runtime_online_mode_private_cup() && teams >= 2 && teams <= 4 && runtime_online_mode_in_private();
    opening_cup_finish_ui = private_cup_race_active;
    original_race_ui(self);
    if (runtime_ranked_active() && !ranked_score_project)
        assign_handle((unsigned char *)&ranked_score_project, pointer_at(self, 0x60));
    if (opening_team_race_ui) {
        team_race_ui_owner = self;
        /* ea4540 owns Battle results population and dispatch through +68. */
        assign_handle(self + 0x68, team_ranking_project);
        assign_handle((unsigned char *)&cup_finish_project, pointer_at(self, 0x60));
        assign_handle((unsigned char *)&team_leaders_project, pointer_at(self, 0x58));
        trace_team_score("ui-owned", NULL, NULL);
        printf("Native private TEAM: race UI teams=%d ranking=%s leaders=%s\n", teams,
               team_ranking_project ? "requested" : "missing", team_leaders_project ? "requested" : "missing");
    }
    opening_team_race_ui = opening_cup_finish_ui = 0;
    if (private_cup_race_active || team_ranking_project) {
        assign_handle((unsigned char *)&cup_ranking_project, pointer_at(self, 0x60));
        puts(cup_finish_project ? "Native private race: prepared local finish time panel before intro" :
             "Native private race: local finish time panel unavailable");
    }
}

/* The online guest may not receive the Arcade-only cup-title event. */
static int refresh_cup_title(unsigned char *row, const char *title, int depth) {
    if (!row || depth>16) return 0;
    const char *name=pointer_at(row,0x28);
    if (name && !strcmp(name,"[CupName]")) { set_text(row,title); return 1; }
    unsigned char *composition=handle_object((void **)(row+0x38));
    if (composition && pointer_at(composition,0)==composition_vtable &&
        refresh_cup_title(pointer_at(composition,0x20),title,depth+1)) return 1;
    unsigned char *list=pointer_at(row,0x48);
    int count=0;
    if (list) memcpy(&count,list+12,4);
    void **items=list ? pointer_at(list,0x20) : NULL;
    if (items && count>0 && count<=512) for (int i=0;i<count;++i)
        if (refresh_cup_title(items[i],title,depth+1)) return 1;
    return 0;
}

static void synchronize_finish_time(unsigned char *racer);
static void name_color_project(unsigned char *project);
/* The Leaderboards screen's project, from its focused row (gpu/shim/bbport_graphics_tab.cpp). */
static void *leaderboards_project;
void runtime_online_mode_leaderboards(void *project) {
    if (!project || handle_object(&leaderboards_project) == project) return;
    assign_handle((unsigned char *)&leaderboards_project, NULL);
    make_handle(&leaderboards_project, project);
}
void runtime_ttrun_focus(unsigned long long pid, const char *name, float seconds);
int runtime_ttrun_legend(const char **cross, const char **triangle, unsigned *turn);
/* Octane_Lobby_Matchmaking_Root handles this notification by resetting
 * focus and playing MapVoteInfoBoxOut and HideSelectedMap. The old peer
 * session disbands even when the same Ranked room remains admitted. */
static int ranked_panel_reset(const char *name,int public_project) {
    return public_project && name && (!strcmp(name,"CGuiEventLobbyDisbanded") ||
        !strcmp(name,"CGuiEventCloseMatchMakingLobby"));
}
static void ranked_rows_replaced(void);
static void ABI cup_project_event(void *self, void *event) {
    if (private_cup_race_active &&
        (self==handle_object(&cup_finish_project) || self==handle_object(&cup_ranking_project))) {
        unsigned char *root=racer_manager ? *racer_manager : NULL;
        unsigned char *list=root ? pointer_at(root,0x10) : NULL;
        int count=0;
        if (list) memcpy(&count,list+12,4);
        void **items=list ? pointer_at(list,0x20) : NULL;
        for (int i=0;items && count<=8 && i<count;++i)
            if (items[i]) synchronize_finish_time(items[i]);
    }
    GetType event_type = (GetType)pointer_at(pointer_at(event, 0), 0);
    if (runtime_ranked_active() && self == handle_object(&ranked_score_project) &&
        event_type(event) == *race_finished_type)
        ranked_score_finished = 1;
    if (self == handle_object(&lobby_members_project) || self == handle_object(&hof_project) ||
        self == handle_object(&ranked_score_project) || self == handle_object(&matchmaking_project) ||
        self == handle_object(&lobby_timer_project) || self == handle_object(&lobby_main_project) ||
        self == handle_object(&leaderboards_project)) {
        void *kind = event_type(event);
        const char *name = kind ? pointer_at(kind, 0x10) : NULL;
        if (self == handle_object(&matchmaking_project) && name) {
            if (!strcmp(name,"igGuiEventProjectGainFocus")) ranked_back_refresh = 1;
            if (!strcmp(name,"igGuiEventProjectUnload")) ranked_back_hidden = ranked_back_refresh = 0;
        }
        /* Some layouts dispatch Back directly to the root before placeables. */
        if (name && self == handle_object(&matchmaking_project) && !matchmaking_private_project &&
            (!strcmp(name, "igGuiEventProjectInputPressed") || !strcmp(name, "igGuiEventProjectInputRepeated"))) {
            int signal;
            memcpy(&signal, (unsigned char *)event + 0x18, sizeof signal);
            if (signal == 9 && runtime_online_mode_ranked_exit_locked()) return;
        }
        /* The members and timer projects can receive the same teardown
         * before the map panel. A genuine Back, kick, room loss, race or
         * project unload must still follow its normal route. */
        const int public_panel=!matchmaking_private_project && !ranked_track_active &&
            (self==handle_object(&matchmaking_project) || self==handle_object(&lobby_timer_project) ||
             self==handle_object(&lobby_members_project) || self==handle_object(&lobby_main_project));
        /* Either event can precede the election, including on a child
         * panel between two root handles. Once the grid is committed the
         * native load owns these events, even during the late-packet guard. */
        if (ranked_panel_reset(name,public_panel) && runtime_public_vote_transport_close()) {
            if (self==handle_object(&matchmaking_project)) {
                ++matchmaking_project_generation;
                printf("Ranked lobby: kept room %" PRIu64 " and ballot through %s\n",runtime_public_room(),name);
            }
            return;
        }
        if (name && !strcmp(name, "igGuiEventProjectUnload")) {
            if (self == handle_object(&lobby_timer_project)) {
                forget_lobby_timer();
                assign_handle((unsigned char *)&lobby_timer_project, NULL);
            }
            if (self == handle_object(&lobby_main_project)) {
                ++lobby_project_generation;
                assign_handle((unsigned char *)&lobby_main_project,NULL);
            }
            if (self == handle_object(&matchmaking_project)) {
                ++lobby_project_generation;
                assign_handle((unsigned char *)&matchmaking_project,NULL);
            }
            if (self == handle_object(&ranked_score_project)) {
                assign_handle((unsigned char *)&ranked_score_project, NULL);
                ranked_score_phase = ranked_score_finished = 0;
            }
            /* Release before the domain removes the scripts backing these projects. */
            if (self == handle_object(&leaderboards_project)) {
                assign_handle((unsigned char *)&leaderboards_project, NULL);
                runtime_ttrun_focus(0, NULL, 0.0f);
            }
            if (self == handle_object(&lobby_members_project)) {
                ranked_rows_replaced();
                hidden_lobby_members_root = NULL;
                assign_handle((unsigned char *)&lobby_members_project, NULL);
            }
            if (self == handle_object(&hof_project)) {
                runtime_hof_close();
                assign_handle((unsigned char *)&hof_project, NULL);
                hof_legend_list = -1;
            }
            original_project_event(self, event);
            return; /* Native unloading may have destroyed the owner and its scripts. */
        }
    }
    const int team_finish = team_race_ui_owner && event_type(event) == *race_finished_type;
    const int trace_score_event = team_race_ui_owner &&
        (self == handle_object(&team_ranking_project) || team_finish) && team_score_trace_events++ < 32;
    if (trace_score_event) trace_team_score("event-before", self, event_type(event));
    if (team_race_ui_owner && self == handle_object(&team_ranking_project)) refresh_team_results();
    /* The interim project's RaceFinished graph starts its own end-screen flow.
     * Transfer ownership BEFORE dispatch, otherwise it can advance to Wumpa
     * while the team scoreboard is still entering. */
    if (team_finish && self == handle_object(&cup_finish_project)) {
        open_team_score();
        void *score = handle_object(&team_ranking_project);
        if (team_score_opened && score && score != self) {
            if (!team_score_finished) {
                team_score_finished = 1;
                original_project_event(score, event);
                trace_team_score("finish-forwarded", score, event_type(event));
                puts("Native private TEAM: RaceFinished owned by team scoreboard; interim flow suppressed");
            }
            refresh_team_results();
            return;
        }
        /* If loading failed, retain the native finish flow as a fallback. */
    }
    if (team_finish && self == handle_object(&team_ranking_project)) {
        open_team_score();
        if (team_score_finished) return;
        team_score_finished = 1;
    }
    if ((private_cup_race_active || team_ranking_project) && cup_ranking_project &&
        self == handle_object(&cup_ranking_project)) {
        GetType type = (GetType)pointer_at(pointer_at(event, 0), 0);
        void *kind = type(event);
        if (kind == *race_finished_type) {
            /* The native CUP project owns the full standings and next-race flow. */
            cup_panel_done = 1;
            hide_cup_finish_panel();
        } else if (!cup_panel_done && kind == *local_racers_finished_type) {
            /* Only the native finish notification crosses projects. Forwarding
             * init/input/animation events duplicates or resets their UI state. */
            unsigned char *panel = handle_object(&cup_finish_project);
            if (panel && panel != self) original_project_event(panel, event);
        }
    }
    const unsigned generation = lobby_project_generation;
    original_project_event(self, event);
    if (generation != lobby_project_generation) return; /* nested unload */
    if (private_cup_race_active && self==handle_object(&cup_ranking_project)) {
        unsigned char *cup=current_cup();
        const char *title=cup ? pointer_at(cup,0x30) : NULL;
        if (title && *title) refresh_cup_title(pointer_at(self,0x10),title,0);
    }
    name_color_project(self);
    refresh_lobby_members_visibility();
    if (trace_score_event) trace_team_score("event-after", self, event_type(event));
    if (team_ranking_project && self == handle_object(&team_ranking_project)) refresh_team_results();
}

static int current_cup_index(void) {
    int index = -1;
    if (race_manager && *race_manager)
        memcpy(&index, (unsigned char *)*race_manager + 0xd68, sizeof index);
    return index;
}

/* Retain character/kart selections, not spawned drivers or their map resources.
 * Native loading compares active and selected counts; retaining both skips reload. */
static void ABI clear_participants(unsigned char *manager) {
    unsigned char *selected = pointer_at(manager, 0x30);
    int count = 0;
    const int keep = cup_transition_pending && !cup_reset_pending && selected;
    if (keep) {
        memcpy(&count, selected + 12, 4);
        memset(selected + 12, 0, 4); /* Native cleanup must not release selections. */
    }
    original_clear_participants(manager);
    if (keep) {
        memcpy(selected + 12, &count, 4);
        printf("Native private CUP: released old AI drivers; retained %d selections\n", count);
    }
}

static void snapshot_cup_ai_assets(void) {
    for (int slot = 0; slot < 8; ++slot)
        for (int j = 0; j < 2; ++j) {
            free(cup_ai_assets[slot][j]);
            cup_ai_assets[slot][j] = NULL;
        }
    if (!cup_transition_pending || cup_reset_pending) return;
    unsigned char *pool = native_racer_pool ? *native_racer_pool : NULL;
    unsigned char *manager = racer_manager ? *racer_manager : NULL;
    unsigned char *list = manager ? pointer_at(manager, 0x38) : NULL;
    int count = 0, saved = 0;
    if (list) memcpy(&count, list + 12, 4);
    void **items = list ? pointer_at(list, 0x20) : NULL;
    if (!pool || !items || count < 0 || count > 8) return;
    for (int i = 0; i < count; ++i) {
        if (!items[i]) continue;
        int slot;
        memcpy(&slot, (unsigned char *)items[i] + 0x40, 4);
        if (slot < 0 || slot >= 8 || cup_ai_assets[slot][0]) continue;
        unsigned char *record = pointer_at(pool, 0x10 + slot * 8);
        if (!record) continue;
        const char *asset = pointer_at(record, 0x38);
        /* AI can be loaded directly, with no pending streaming request. */
        if (!asset || !*asset) asset = pointer_at(record, 0x28);
        if (!asset || !*asset) asset = pointer_at(record, 0x30);
        if (!asset || !*asset) continue;
        cup_ai_assets[slot][0] = strdup(asset);
        const char *override = pointer_at(record, 0x48);
        if (override && *override) cup_ai_assets[slot][1] = strdup(override);
        if (cup_ai_assets[slot][0]) ++saved;
    }
    printf("Native private CUP: saved %d AI asset requests before map teardown\n", saved);
}

static void restore_cup_ai_assets(unsigned char *pool) {
    if (!cup_transition_pending || cup_reset_pending) return;
    int restored = 0;
    /* Reload through native streaming; never retain old entities or resources. */
    for (int slot = 0; slot < 8; ++slot) {
        unsigned char *record = pointer_at(pool, 0x10 + slot * 8);
        if (!record || !cup_ai_assets[slot][0]) continue;
        set_string(record + 0x38, cup_ai_assets[slot][0]);
        if (cup_ai_assets[slot][1]) set_string(record + 0x48, cup_ai_assets[slot][1]);
        ++restored;
    }
    printf("Native private CUP: restored %d AI asset requests\n", restored);
}

static void ABI reset_racer_pool(unsigned char *pool) {
    original_reset_racer_pool(pool);
    restore_cup_ai_assets(pool);
}

static void ABI spawn_cup_ai(unsigned char *manager) {
    if (runtime_ranked_active()) {
        refresh_ranked_track_settings();
        return;
    }
    unsigned char *pool = native_racer_pool ? *native_racer_pool : NULL;
    if (cup_transition_pending && !cup_reset_pending && pool) {
        restore_cup_ai_assets(pool);
        queue_pool_assets(pool, 1);
        wait_pool_assets(pool, 1);
        int requested = 0, loaded = 0;
        for (int slot = 0; slot < 8; ++slot) {
            if (!cup_ai_assets[slot][0]) continue;
            ++requested;
            unsigned char *record = pointer_at(pool, 0x10 + slot * 8);
            if (record && pointer_at(record, 0x20)) ++loaded;
        }
        printf("Native private CUP: AI resources before spawn %d/%d\n", loaded, requested);
    }
    original_spawn_cup_ai(manager);
}

/* Guest 0xff89c0 makes a remote kart from its RacerNetInfos (+0x10 spawn slot, +0x20 the driver's
 * hero data, refcounted at +8). The hero is looked up once, when the infos are registered (0xff8870:
 * the manager's +0x38 list, entry +0x10 = slot, +0x28 = hero). A guest keeps the session between a
 * private CUP's tracks: the host's infos for an AI stay registered from track 1, the old AI drivers
 * are released at the track change, and the infos are never looked up again, so on track 2 the hero
 * is NULL: the game logs "SDN: RID:7 HID:7 -> INVALID!" and reads it (guest 0xc20a76, code 3).
 * Look it up again here, as 0xff8870 does (by then the new track's AI driver is loaded); with no
 * driver at all, skip that kart (the caller handles NULL) rather than crash. */
typedef void *(ABI *SpawnNetKart)(unsigned char *manager, unsigned char *infos);
static SpawnNetKart original_spawn_net_kart;

static void *ABI spawn_net_kart(unsigned char *manager, unsigned char *infos) {
    if (!manager || !infos) return NULL;
    unsigned char *hero = infos ? pointer_at(infos, 0x20) : NULL;
    if (manager && infos && (!hero || !pointer_at(hero, 0x10))) {
        int slot = -1, count = 0;
        memcpy(&slot, infos + 0x10, 4);
        unsigned char *list = pointer_at(manager, 0x38);
        if (list) memcpy(&count, list + 12, 4);
        void **entries = list ? pointer_at(list, 0x20) : NULL;
        unsigned char *found = NULL;
        for (int i = 0; entries && i < count && i < 64; ++i) {
            int id;
            if (!entries[i]) continue;
            memcpy(&id, (unsigned char *)entries[i] + 0x10, 4);
            if (id == slot) { found = pointer_at(entries[i], 0x28); break; }
        }
        if (found && pointer_at(found, 0x10) && !hero) {
            __atomic_fetch_add((int *)(found + 8), 1, __ATOMIC_SEQ_CST);
            memcpy(infos + 0x20, &found, sizeof found);
            hero = found;
        }
        const int usable = hero && pointer_at(hero, 0x10);
        printf("Native net kart: slot %d came with no driver; %s\n", slot,
               usable ? "found it among the loaded drivers" : "none loaded, kart skipped");
        if (!usable) return NULL;
    }
    return original_spawn_net_kart(manager, infos);
}

static struct RaceIdentity *saved_race_identity(unsigned char *racer) {
    for (int i=0;i<race_identity_count;++i)
        if (race_identity[i].racer==racer) return &race_identity[i];
    return NULL;
}

int runtime_online_mode_departed_kart(void *entity) {
    if (!entity || !race_identity_count || !runtime_public_match_active()) return 0;
    unsigned char *list=racer_manager && *racer_manager ? pointer_at(*racer_manager,0x10) : NULL;
    const int count=list ? *(int *)(list+12) : 0;
    void **items=list ? pointer_at(list,0x20) : NULL;
    for (int i=0;items && count<=8 && i<count;++i) {
        unsigned char *racer=items[i];
        const struct RaceIdentity *saved=saved_race_identity(racer);
        if (saved && __atomic_load_n(&saved->report.dc,__ATOMIC_ACQUIRE) &&
            handle_object((void **)(racer+0x20))==entity) return 1;
    }
    return 0;
}

static void snapshot_race_identity(void) {
    if (!runtime_public_match_active()) return;
    unsigned char *list=racer_manager && *racer_manager ? pointer_at(*racer_manager,0x10) : NULL;
    int count=list ? *(int *)(list+12) : 0;
    void **items=list ? pointer_at(list,0x20) : NULL;
    for (int i=0;items && count<=8 && i<count;++i) {
        unsigned char *racer=items[i];
        if (!racer || saved_race_identity(racer)) continue;
        unsigned char *player=handle_object((void **)(racer+0x10));
        const char *name=player ? pointer_at(player,0x68) : NULL;
        if (!name || !*name || strlen(name)>=sizeof race_identity[0].report.name || race_identity_count>=8) continue;
        struct RaceIdentity *saved=&race_identity[race_identity_count++];
        memset(saved,0,sizeof *saved);
        saved->racer=racer;saved->key.human=1;
        memcpy(&saved->key.online_id,player+0xa8,8);
        memcpy(&saved->key.id,player+0xc8,4);
        strcpy(saved->report.name,name);
        saved->report.self=racer[0xb0]!=0;
    }
}

static struct CupTotal racer_identity(unsigned char *racer) {
    struct CupTotal result = {0};
    unsigned char *player = handle_object((void **)(racer + 0x10));
    result.human = player != NULL;
    if (player) {
        memcpy(&result.online_id, player + 0xa8, 8);
        memcpy(&result.id, player + 0xc8, 4); /* native network index, not grid position */
    } else {
        memcpy(&result.id, racer + 0x164, 4);
    }
    const struct RaceIdentity *saved=saved_race_identity(racer);
    if (saved) result=saved->key;
    memcpy(&result.points, racer + 0xb8, 4);
    memcpy(&result.finish_position, racer + 0x60, 4);
    return result;
}

static int same_cup_racer(const struct CupTotal *a, const struct CupTotal *b) {
    if (a->human != b->human) return 0;
    if (!a->human) return a->id == b->id;
    return a->online_id && b->online_id ? a->online_id == b->online_id : a->id == b->id;
}

/* Native a299c1 maps an AI spawn slot through the network roster before
 * comparing result IDs. Spawn slots and network IDs need not be identical. */
static int result_racer_id(unsigned char *racer) {
    const struct CupTotal key = racer_identity(racer);
    if (key.human) return key.id;
    unsigned char *list = racer_manager && *racer_manager ? pointer_at(*racer_manager, 0x30) : NULL;
    int count = 0;
    if (list) memcpy(&count, list + 12, 4);
    void **items = list ? pointer_at(list, 0x20) : NULL;
    if (!items || count < 0 || count > 8) return -1;
    for (int i = 0; i < count; ++i) {
        if (!items[i]) continue;
        int slot, id;
        memcpy(&slot, (unsigned char *)items[i] + 0x5c, 4);
        memcpy(&id, (unsigned char *)items[i] + 0x58, 4);
        if (slot == key.id) return id;
    }
    return -1;
}

/* runtime_elimination.c: the host's id of a racer (the same on every PC), and whether a private room's single race is on. */
int runtime_online_racer_id(void *racer) { return racer ? result_racer_id(racer) : -1; }
int runtime_online_private_single_race(void) { return private_single_race_active; }

static unsigned char ABI racer_ahead(unsigned char *a, unsigned char *b) {
    const unsigned char ahead = original_racer_ahead(a, b);
    if (ahead || a == b || !private_grid_count ||
        (!private_single_race_active && !private_cup_race_active) || original_racer_ahead(b, a)) return ahead;
    /* Equal native lap/checkpoint/distance must not reshuffle the starting grid. */
    const int aid = result_racer_id(a), bid = result_racer_id(b);
    int ap = 0, bp = 0;
    for (int i = 0; i < private_grid_count; ++i) {
        if (private_grid[i].id == aid) ap = private_grid[i].position;
        if (private_grid[i].id == bid) bp = private_grid[i].position;
    }
    return ap && bp ? ap < bp : ahead;
}

static void snapshot_private_grid(void) {
    private_grid_count = 0;
    if (!private_single_race_active && !private_cup_race_active) return;
    unsigned char *list = racer_manager && *racer_manager ? pointer_at(*racer_manager, 0x10) : NULL;
    int count = 0;
    if (list) memcpy(&count, list + 12, 4);
    void **items = list ? pointer_at(list, 0x20) : NULL;
    if (!items || count < 1 || count > 8) return;
    unsigned occupied = 0;
    for (int i = 0; i < count; ++i) {
        if (!items[i]) return;
        const int id = result_racer_id(items[i]);
        int position;
        memcpy(&position, (unsigned char *)items[i] + 0x58, 4);
        if (id < 0 || position < 1 || position > count || (occupied & (1u << position))) return;
        for (int j = 0; j < i; ++j) if (private_grid[j].id == id) return;
        private_grid[i].id = id;
        private_grid[i].position = position;
        occupied |= 1u << position;
    }
    private_grid_count = count;
}

/* Native finish-time rows require all configured laps and a valid final time.
 * Race teardown sets the finished flag even for racers that timed out. */
static int team_finish_time(unsigned char *racer) {
    unsigned char *laps = pointer_at(racer, 0x90);
    int required = 0, completed = 0, time = -1;
    if (race_settings && *race_settings) memcpy(&required, *race_settings + 12, 4);
    if (laps) memcpy(&completed, laps + 12, 4);
    const int *times = laps ? pointer_at(laps, 0x20) : NULL;
    if (!racer[0x8c] || required <= 0 || completed < required || !times) return 0;
    memcpy(&time, times + required - 1, sizeof time);
    return time > 0 ? time : 0;
}

static int team_racer_finished(unsigned char *racer) {
    return team_finish_time(racer) > 0;
}

static int corrected_race_order(void) {
    return private_single_race_active || private_cup_race_active ||
        runtime_public_match_active() || runtime_speed_race_active();
}

static int ABI team_race_order(unsigned char *a, unsigned char *b) {
    if (finish_order_count) {
        const struct CupTotal keys[] = {racer_identity(a), racer_identity(b)};
        int positions[] = {-1, -1};
        for (int i = 0; i < finish_order_count; ++i)
            for (int j = 0; j < 2; ++j)
                if (keys[j].human == finish_order[i].human && keys[j].id == finish_order[i].id &&
                    keys[j].online_id == finish_order[i].online_id) positions[j] = i;
        if (positions[0] >= 0 && positions[1] >= 0) return positions[0] < positions[1];
    }
    if (corrected_race_order()) {
        const int a_time = team_finish_time(a), b_time = team_finish_time(b);
        /* Native sorting trusts stale positions once both finished flags are set. */
        if (a_time != b_time) return a_time && (!b_time || a_time < b_time);
    }
    return racer_ahead(a, b);
}

/* A racer's finish from its lap records alone: the stamp of its last required lap (the network's lap
 * timestamps, one clock on every game) when every required lap is recorded and in order, else 0. The
 * finish flag (+0x8c) is not asked: a finish whose own message reached this game late, or never, still
 * left its laps (docs/RANKED_ENDRACE_DESYNC_FIX.md, phase 2). laps/stamps: what is recorded, up to 7. */
static int lap_finish_stamp(unsigned char *racer, int *laps, int stamps[7]) {
    unsigned char *list = pointer_at(racer, 0x90);
    int required = 0, completed = 0;
    if (race_settings && *race_settings) memcpy(&required, *race_settings + 12, 4);
    if (list) memcpy(&completed, list + 12, 4);
    const int *times = list ? pointer_at(list, 0x20) : NULL;
    if (laps) *laps = times && completed > 0 ? completed : 0;
    for (int i = 0; stamps && i < 7; ++i) stamps[i] = times && i < completed ? times[i] : 0;
    if (!times || required < 1 || required > 7 || completed < required) return 0;
    if (ranked_track_active && completed != required) return 0;
    for (int i = 0; i < required; ++i)
        if (times[i] <= 0 || (i && times[i] <= times[i - 1])) return 0;
    return times[required - 1];
}

/* Record the actual cumulative samples. A late finish flag or a duplicated
 * lap can otherwise look like a normal fifth crossing in the client log. */
static void trace_ranked_laps(unsigned char *racer,const char *stage,int lap) {
    if (!ranked_track_active || !racer) return;
    const struct RaceIdentity *saved=saved_race_identity(racer);
    if (!saved || !saved->key.human) return;
    int n=0, stamps[7], current=0;
    const int finish=lap_finish_stamp(racer,&n,stamps);
    memcpy(&current,racer+0x4c,4);
    fprintf(stderr,"Ranked laps: %s pid=%llu local=%u dropped=%d event=%d current=%d count=%d "
            "ticks=[%d,%d,%d,%d,%d,%d,%d] validated=%d\n",stage,
            (unsigned long long)saved->key.online_id,(unsigned)racer[0xb0],saved->report.dc,
            lap,current,n,stamps[0],stamps[1],stamps[2],stamps[3],stamps[4],stamps[5],stamps[6],finish);
}

/* The local checkpoint recorder and the remote message handler have
 * different semantics. Never treat a temporarily simulated peer as "me". */
static int split_required(void) {
    int n=0;
    if (ranked_track_active && race_settings && *race_settings)
        memcpy(&n,*race_settings+12,4);
    return n==3 || n==5 ? n : 0;
}

static int split_identity(const struct RaceIdentity *s) {
    if (!s || !s->racer || !s->key.human || !s->key.online_id || s->report.dc) return 0;
    unsigned char *p=handle_object((void **)(s->racer+0x10));
    if (!p || p[0xe8]) return 0;
    uint64_t pid;
    unsigned slot;
    memcpy(&pid,p+0xa8,8);
    memcpy(&slot,p+0x20,4);
    return pid==s->key.online_id && (slot<=7)==!!s->report.self;
}

static void capture_local_split(struct RaceIdentity *s,int lap) {
    const int required=split_required();
    if (!s || !s->report.self || !s->racer[0xb0] || !split_identity(s) ||
        lap<1 || lap>required || lap<=s->splits.count || finish_order_count || ranked_report_count) return;
    int current, tick;
    memcpy(&current,s->racer+0x4c,4);
    memcpy(&tick,s->racer+0x98,4);
    /* This clock value is written by the checkpoint before it tries to
     * append. Retain it even if a connection swap lost an earlier list entry. */
    if (current!=lap+1 || tick<=0) return;
    if (lap!=s->splits.count+1) {
        /* This driver joined the observer late. Recover only an exact
         * native prefix ending at this locally recorded checkpoint. */
        int n=0, stamps[7];
        lap_finish_stamp(s->racer,&n,stamps);
        if (n!=lap || stamps[lap-1]!=tick || stamps[0]<=0 ||
            memcmp(stamps,s->splits.ticks,(size_t)s->splits.count*sizeof(int))) return;
        for (int i=1;i<lap;++i) if ((int64_t)stamps[i]-stamps[i-1]<8192) return;
        memcpy(s->splits.ticks,stamps,(size_t)(lap-1)*sizeof(int));
    }
    if (lap>1 && (int64_t)tick-s->splits.ticks[lap-2]<8192) return;
    s->splits.ticks[lap-1]=tick;
    s->splits.count=lap;
    pending_driver=s;
}

/* A player finished first with one lap too few on every game (race of 26/12, Hot Air Skyway). The game drops a lap
 * when the kart goes back over the line: it takes one off +0x50 and clears +0x70, and the next time over the line only
 * sets that again. Told as it happens, for the player of this PC. */
static void trace_uncounted_laps(void) {
    static unsigned char *last;
    static int mark = 1, passed;
    unsigned char *racer = NULL;
    for (int i = 0; ranked_track_active && i < race_identity_count; ++i)
        if (race_identity[i].report.self) racer = race_identity[i].racer;
    if (!racer) { last = NULL; return; }
    int now, lap;
    memcpy(&now, racer + 0x50, 4);
    memcpy(&lap, racer + 0x4c, 4);
    if (racer == last && racer[0x70] != mark)
        fprintf(stderr, "Ranked laps: %s at %.2f s: lap %d, times over the line %d (it was %d)\n",
                racer[0x70] ? "over the line again, not counted as a lap," : "went back over the line", rr_race_clock(), lap, now, passed);
    last = racer, mark = racer[0x70], passed = now;
}

/* Avoid taking networking locks from a native checkpoint callback. A
 * temporary absence of a room during the switch cannot erase a crossing. */
static void publish_pending_split(void) {
    struct RaceIdentity *s=pending_driver;
    if (!s || !ranked_track_active || !s->splits.count) return;
    uint64_t room=0, seed=runtime_ranked_vote_seed();
    int mode=0;
    if (!seed || !runtime_ranked_session(&room,&mode) || !room || split_required()!=(mode ? 3 : 5)) return;
    if (runtime_public_lap_submit(room,seed,s->splits.ticks,s->splits.count)) pending_driver=NULL;
}

/* A packet can arrive before or after its driver's next heartbeat. Record
 * both arrivals, without ever manufacturing an observation from the reply. */
static int split_seen(const struct RankedSplits *sp,int tick) {
    for (int i=0;i<sp->observations;++i) if (sp->observed[i]==tick) return 1;
    return 0;
}

int runtime_online_hold_crossing(unsigned char *racer,int lap,int network_event) {
    const int required=split_required();
    if (!required || !racer || lap<2 || finish_order_count || ranked_report_count) return 0;
    struct RaceIdentity *s=saved_race_identity(racer);
    if (!s || !s->key.human || s->report.self) return 0;
    struct RankedSplits *sp=&s->splits;
    /* During takeover a remote kart can very briefly run local checkpoint
     * code. Its driver is the only one allowed to supply a new crossing. */
    if (!network_event && racer[0xb0]) return migrated_seed && lap>=required+1;
    if (!split_identity(s)) return migrated_seed && lap>=required+1;
    unsigned char *list=pointer_at(racer,0x90);
    int n=0;
    if (list) memcpy(&n,list+12,4);
    const int *ticks=list && n>0 && n<=8 ? pointer_at(list,0x20) : NULL;
    const int tick=ticks ? ticks[n-1] : 0;
    if (network_event && tick>0 && !split_seen(sp,tick) && sp->observations<8)
        sp->observed[sp->observations++]=tick;
    if (sp->count==required && split_seen(sp,sp->ticks[required-1]))
        sp->final_observed=sp->ticks[required-1];
    /* The native receiver already incremented +0x4c and appended this
     * message. Undo a repeated stamp or two reports of one crossing less
     * than a second apart. Do not roll back an untimed start event. */
    if (network_event && ticks && n>1 && tick>0 && ticks[n-2]>0 &&
        (int64_t)tick-ticks[n-2]<8192) {
        int current;
        memcpy(&current,racer+0x4c,4);
        if (current==lap) {
            --current;
            --n;
            memcpy(racer+0x4c,&current,4);
            memcpy(list+12,&n,4);
            fprintf(stderr,"Ranked splits: pid=%" PRIu64 " duplicate %d after %d suppressed\n",
                    s->key.online_id,tick,ticks[n-1]);
        }
        return 1;
    }
    if (!migrated_seed) return 0;
    /* Correct an already-delivered heartbeat racing the native packet. */
    if (sp->count && tick>0 && tick<=sp->ticks[sp->count-1]) {
        const int current=sp->count+1;
        memcpy(racer+0x4c,&current,4);
    }
    if (lap<required+1) return 0;
    if (sp->delivered || racer[0x8c]) return 1;
    if (sp->final_observed && lap==required+1 && tick==sp->final_observed) return 0;
    fprintf(stderr,"Ranked splits: holding remote finish pid=%" PRIu64 " driver=%d/%d local=%d tick=%d\n",
            s->key.online_id,sp->count,required,n,tick);
    return 1;
}

void runtime_online_lap_sync(uint64_t room,uint64_t seed,uint64_t pid,const int *ticks,int count) {
    const int required=split_required();
    if (!room || !seed || !pid || !ticks || count<1 || count>required ||
        finish_order_count || ranked_report_count || !runtime_replay_race_active()) return;
    uint64_t current_room=0;
    int mode=0;
    if (!runtime_ranked_session(&current_room,&mode) || current_room!=room ||
        seed!=runtime_ranked_vote_seed() || (migrated_seed && seed!=migrated_seed) ||
        required!=(mode ? 3 : 5)) return;
    for (int i=0;i<count;++i)
        if (ticks[i]<=0 || (i && (int64_t)ticks[i]-ticks[i-1]<8192)) return;
    const float clock=rr_race_clock();
    if (!(clock>0 && clock+1.0f>=(float)ticks[count-1]/8192.0f)) return;
    struct RaceIdentity *s=NULL;
    for (int i=0;i<race_identity_count;++i) if (race_identity[i].key.online_id==pid) {
        if (s) return;
        s=&race_identity[i];
    }
    if (!s) return;
    unsigned char *list=racer_manager && *racer_manager ? pointer_at(*racer_manager,0x10) : NULL;
    int n=list ? *(int *)(list+12) : 0;
    void **items=list ? pointer_at(list,0x20) : NULL;
    if (!items || n<1 || n>8) return;
    int found=0;
    for (int i=0;i<n;++i) found+=items[i]==s->racer;
    if (found!=1 || !split_identity(s)) return;
    struct RankedSplits *sp=&s->splits;
    if (count<sp->count || memcmp(ticks,sp->ticks,(size_t)sp->count*sizeof(int))) return;
    if (s->report.self && count!=sp->count) return;
    migrated_seed=seed;
    if (s->report.self || s->racer[0xb0] || sp->delivered) return;
    unsigned char *racer=s->racer;
    if (count>sp->count) {
        memcpy(sp->ticks,ticks,(size_t)count*sizeof(int));
        sp->count=count;
        fprintf(stderr,"Ranked splits: room=%" PRIu64 " pid=%" PRIu64 " driver=%d/%d tick=%d\n",
                room,pid,count,required,ticks[count-1]);
    }
    const int last=ticks[count-1];
    if (count==required && split_seen(sp,last)) sp->final_observed=last;
    if (racer[0x8c]) return;
    int current;
    memcpy(&current,racer+0x4c,4);
    /* Do not wind back a real packet still waiting for its heartbeat. */
    int ahead=0;
    for (int i=0;i<sp->observations;++i) if ((int64_t)sp->observed[i]-last>=8192) ahead=1;
    if (current>0 && (current<count+1 || (!ahead && current>count+1))) {
        const int target=count+1;
        memcpy(racer+0x4c,&target,4);
    }
    if (count!=required) return;
    /* Use the actual finish event for the current world. If the native
     * packet was lost, a complete driver sequence may resume play after
     * our clock reaches the same point. It still supplies no scoring vote. */
    if (!sp->final_observed && clock<(float)last/8192.0f) return;
    fprintf(stderr,"Ranked splits: continuing pid=%" PRIu64 " finish=%d observed=%d\n",
            pid,last,sp->final_observed);
    sp->delivered=1;
    if (!runtime_elimination_confirm_remote(racer)) sp->delivered=0;
}

/* Only original local checkpoints and matching timestamps actually seen
 * on this PC can repair a report damaged by a migration. */
static int split_finish(const struct RaceIdentity *s,int *n,int stamps[7]) {
    int time=lap_finish_stamp(s->racer,n,stamps);
    const int required=split_required();
    if (!required || !migrated_seed || s->report.dc) return time;
    const struct RankedSplits *sp=&s->splits;
    if (s->report.self) {
        if (sp->count!=required) return sp->count ? 0 : time;
        if (n) *n=required;
        if (stamps) {
            memset(stamps,0,7*sizeof(int));
            memcpy(stamps,sp->ticks,(size_t)required*sizeof(int));
        }
        return sp->ticks[required-1];
    }
    if (sp->count<required) return 0;
    return sp->final_observed;
}

void runtime_online_mode_racer_left(uint64_t pid) {
    snapshot_race_identity();
    for (int i=0;i<race_identity_count;++i) {
        struct RaceIdentity *saved=&race_identity[i];
        if (saved->key.online_id!=pid || saved->report.dc) continue;
        trace_ranked_laps(saved->racer,"drop",0);
        /* Freeze human lap evidence before native conversion lets an AI drive this kart. */
        saved->report.time=split_finish(saved,&saved->report.laps,saved->report.stamps);
        saved->report.finished=saved->report.time>0;
        __atomic_store_n(&saved->report.dc,1,__ATOMIC_RELEASE);
    }
}

/* During a host switch native player removal may mark a surviving guest dropped
 * repeatedly. Only the verified returning peer can invalidate that snapshot.
 * Never rewrite a captured finish order or infer a rejoin from a grid slot. */
int runtime_online_mode_racer_rejoined(uint64_t pid, void *racer) {
    if (!pid || !racer || finish_order_count || ranked_report_count ||
        !runtime_public_match_active() ||
        !(runtime_replay_race_active() || runtime_online_mode_race_running())) return 0;
    struct RaceIdentity *saved=saved_race_identity(racer);
    if (!saved || !saved->key.human || saved->report.self || saved->key.online_id!=pid) return 0;
    for (int i=0;i<race_identity_count;++i)
        if (&race_identity[i]!=saved && race_identity[i].key.online_id==pid) return 0;

    unsigned char *list=racer_manager && *racer_manager ? pointer_at(*racer_manager,0x10) : NULL;
    int count=list ? *(int *)(list+12) : 0;
    void **items=list ? pointer_at(list,0x20) : NULL;
    if (!items || count<1 || count>8) return 0;
    int found=0;
    for (int i=0;i<count;++i) if (items[i]==racer) ++found;
    if (found!=1) return 0;
    unsigned char *row=racer;
    unsigned char *player=handle_object((void **)(row+0x10));
    if (!player) return 0;
    uint64_t current;
    unsigned controller;
    memcpy(&current,player+0xa8,8);
    memcpy(&controller,player+0x20,4);
    if (current!=pid || controller<=7) return 0;
    /* The native disconnect can leave the racer locally simulated even after
     * its kart is back under the returning peer's authority. Restore the
     * original remote role independently of the player's dropped flag. */
    const int dropped=saved->report.dc || player[0xe8];
    if (!dropped && !row[0xb0]) return 0;
    row[0xb0]=0;
    trace_ranked_laps(row,"rejoin",0);
    if (!dropped) return 1;
    player[0xe8]=0; /* CPlayer::_isDropped, not the adjacent lobby-ready byte. */
    saved->report.time=saved->report.finished=saved->report.laps=0;
    memset(saved->report.stamps,0,sizeof saved->report.stamps);
    __atomic_store_n(&saved->report.dc,0,__ATOMIC_RELEASE);
    return 1;
}

/* The Ranked report as it was when the results came (docs/RANKED_ENDRACE_DESYNC_FIX.md, phase 1):
 * names, finishes and stamps are read once here, while the racers are whole. The report is sent later
 * from its own thread, after native callbacks may have recycled them. */
static void freeze_ranked_report(void **items, int count, const struct CupTotal *order, int ordered) {
    ranked_report_count = 0;
    for (int rank = 0; rank < ordered; ++rank)
        for (int i = 0; i < count; ++i) {
            unsigned char *racer = items[i];
            if (!racer) continue;
            const struct CupTotal key = racer_identity(racer);
            if (key.human != order[rank].human || key.id != order[rank].id || key.online_id != order[rank].online_id)
                continue;
            unsigned char *player = handle_object((void **)(racer + 0x10));
            const struct RaceIdentity *saved=saved_race_identity(racer);
            const char *name = saved ? saved->report.name : player ? pointer_at(player, 0x68) : NULL;
            if (!name || !*name) break;   /* an AI has no name to report; its slot stays */
            struct runtime_ranked_racer *r = &ranked_report[ranked_report_count];
            memset(r, 0, sizeof *r);
            if (strlen(name) >= sizeof r->name) break;
            strcpy(r->name, name);
            r->time = saved ? split_finish(saved,&r->laps,r->stamps) :
                lap_finish_stamp(racer, &r->laps, r->stamps);
            /* A native finish flag alone gave a zero-time finish on six
             * records in a five-lap race. Require a valid split sequence. */
            trace_ranked_laps(racer,"results",0);
            r->finished = r->time > 0 || (!ranked_track_active && team_racer_finished(racer));
            r->self = saved ? saved->report.self : racer[0xb0] != 0;
            if (saved && saved->report.dc) *r=saved->report;
            r->pos = rank + 1;   /* the on-screen position: AIs keep their slots */
            ++ranked_report_count;
            break;
        }
}

/* Freeze the validated host permutation before native callbacks can re-sort local state. */
static int capture_finish_order(unsigned char *event) {
    if (!corrected_race_order()) return 1;
    unsigned char *list = racer_manager && *racer_manager ? pointer_at(*racer_manager, 0x10) : NULL;
    int count = 0;
    if (list) memcpy(&count, list + 12, 4);
    void **items = list ? pointer_at(list, 0x20) : NULL;
    if (!items || count < 1 || count > 8) return 0;
    struct CupTotal order[8] = {0};
    int times[8] = {0};
    unsigned occupied = 0;
    for (int i = 0; i < count; ++i) {
        if (!items[i]) return 0;
        const struct CupTotal key = racer_identity(items[i]);
        const int network_id = result_racer_id(items[i]);
        if (network_id < 0) return 0;
        int position = -1;
        for (int rank = 0; rank < count; ++rank) {
            int id;
            memcpy(&id, event + 0x20 + rank * 4, 4);
            if (id != network_id) continue;
            if (position >= 0 || (occupied & (1u << rank))) return 0;
            position = rank;
        }
        if (position < 0) return 0;
        occupied |= 1u << position;
        order[position] = key;
        /* CUP awards and cumulative standings use the validated host order. */
        const struct RaceIdentity *saved=saved_race_identity(items[i]);
        times[position] = private_cup_race_active ? 0 : saved && saved->report.dc ?
            saved->report.time : saved ? split_finish(saved,NULL,NULL) : lap_finish_stamp(items[i], NULL, NULL);
    }
    /* Correct delayed finish messages only when both racers have complete lap records.
     * A missing remote timestamp is not proof of DNF: it never moves anyone on its own. But it must not
     * stand between two known times either: after a host change the last finisher's time can still be on
     * its way, and the winner stayed behind it, 6th with the best time. */
    for (int i = 1; i < count; ++i) {
        int j = 0;
        while (j < i && !(times[i] > 0 && times[j] > times[i])) ++j;
        if (j == i) continue;
        const struct CupTotal key = order[i];
        const int time = times[i];
        printf("Race results: player %d (%d) ahead of player %d (%d): the host had them the other "
               "way round\n", key.id, time, order[j].id, times[j]);
        memmove(order + j + 1, order + j, (size_t)(i - j) * sizeof order[0]);
        memmove(times + j + 1, times + j, (size_t)(i - j) * sizeof times[0]);
        order[j] = key, times[j] = time;
    }
    for (int i=count-2;i>=0;--i) {
        int dropped=0;
        for (int k=0;k<race_identity_count;++k)
            if (race_identity[k].key.online_id==order[i].online_id &&
                race_identity[k].report.dc && !race_identity[k].report.finished) dropped=1;
        if (!dropped) continue;
        const struct CupTotal key=order[i];
        memmove(order+i,order+i+1,(size_t)(count-i-1)*sizeof order[0]);
        order[count-1]=key;
    }
    memcpy(finish_order, order, sizeof order);
    finish_order_count = count;
    freeze_ranked_report(items, count, order, count);
    return 1;
}

/* runtime_ranked.c: the validated finish order as the server scores it — the
 * in-game name of every racer, best first, with its finisher state. */
int runtime_online_mode_ranked_order(struct runtime_ranked_racer *out, int max) {
    /* the copy frozen when the results came (freeze_ranked_report), never the live racers */
    if (!out || max < ranked_report_count || ranked_report_count < 1) return 0;
    memcpy(out, ranked_report, (size_t)ranked_report_count * sizeof *out);
    return ranked_report_count;
}

/* The room's host for the team data (points, kept teams, track draw): this player does not follow another's room.
 * room_host() reads the network session, which kept the previous room's role after the players swapped hosts
 * (21/11: one player had hosted, then joined the other's room, and both took the other's part). */
static int team_room_host(void) { return !runtime_room_mode_following(); }

static void draw_results(void);   /* the track draw (Tacho), below */
static int draw_series_won;
static int draw_shown_count, draw_shown_next;

/* Freeze the final snapshot once, after native result handling. Late lap or
 * finish callbacks cannot turn a timed-out racer into a scoreboard finisher. */
static void apply_team_results(unsigned char *event) {
    if (!team_ranking_project || team_result_count) return;
    unsigned char *list = racer_manager && *racer_manager ? pointer_at(*racer_manager, 0x10) : NULL;
    int count = 0, teams = 0;
    if (list) memcpy(&count, list + 12, 4);
    if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
    void **items = list ? pointer_at(list, 0x20) : NULL;
    if (!items || count < 1 || count > 8 || teams < 2 || teams > 4) return;
    const int guest=runtime_room_mode_following();
    const int authoritative=guest ? runtime_ai_catchup_results() : -1;
    if (guest && authoritative<0) {
        if (event!=pending_team_results) memcpy(pending_team_results,event,sizeof pending_team_results);
        team_results_pending=1;
        return;
    }
    const int awards[8] = {10, 8, 6, 5, 4, 3, 2, 1};
    int totals[4] = {0};
    struct CupTotal results[8] = {0};
    int rank_team[8] = {0};
    const char *rank_name[8] = {0};     /* a person's nickname; a bot has none */
    unsigned occupied = 0, finished_mask = 0;
    for (int i = 0; i < count; ++i) {
        unsigned char *racer = items[i];
        if (!racer) return;
        struct CupTotal key = racer_identity(racer);
        unsigned char *player = handle_object((void **)(racer + 0x10));
        int team = -1;
        if (player) memcpy(&team, player + 0xe4, 4);
        else team = racer_faction(racer) - 0x16;
        if (team < 0 || team >= teams) return;
        const int network_id = result_racer_id(racer);
        int position = -1;
        for (int rank = 0; rank < count; ++rank) {
            int id;
            memcpy(&id, event + 0x20 + rank * 4, 4);
            if (id < 0 || id != network_id) continue;
            if (position >= 0 || (occupied & (1u << rank))) return;
            position = rank;
        }
        if (position < 0) return;
        occupied |= 1u << position;
        rank_team[position] = team;
        if (player) rank_name[position] = pointer_at(player, 0x68);
        results[position] = key;
        results[position].finish_position = position + 1;
        const int finished=guest ? !!(authoritative & (1u << position)) : team_racer_finished(racer);
        if (finished) finished_mask |= 1u << position;
        results[position].points = runtime_speed_mode_enabled() && !finished ? 0 : awards[position];
        totals[team] += results[position].points;
    }
    int maximum = 0, leaders = 0;
    for (int team = 0; team < teams; ++team)
        if (totals[team] > maximum) maximum = totals[team];
    for (int team = 0; team < teams; ++team)
        if (totals[team] == maximum) ++leaders;
    /* Host finish order is a validated permutation: the first tied team's
     * finisher decides head-to-head, independently of team ID or GUI order. */
    team_winner = -1;
    for (int position = 0; maximum > 0 && position < count; ++position)
        if (results[position].points > 0 && totals[rank_team[position]] == maximum) {
            team_winner = rank_team[position];
            break;
        }
    team_tiebreak = maximum > 0 && leaders > 1;
    printf("Native private TEAM: winner=%s points=%d head_to_head=%d\n",
           team_winner >= 0 ? team_names[team_winner] : "NONE", maximum, team_tiebreak);
    memcpy(team_totals, totals, sizeof totals);
    for (int t = 0; t < 4; ++t) room_points[t] = room_points_base[t] + totals[t];
    printf("Team lobby: the room's points now %d / %d / %d / %d\n", room_points[0], room_points[1], room_points[2],
           room_points[3]);
    pthread_mutex_lock(&player_points_lock);
    for (int i = 0; i < count; ++i)
        if (results[i].human && rank_name[i] && (uintptr_t)rank_name[i] > 0x10000)
            rpp_add(&player_points, rank_name[i], rank_team[i], results[i].points);
    pthread_mutex_unlock(&player_points_lock);
    draw_results();
    memcpy(team_results, results, sizeof results);
    team_result_count = count;
    team_finished_mask = finished_mask;
    team_results_pending = 0;
    if (!guest) runtime_ai_catchup_results_publish(finished_mask);
    for (int i = 0; i < count; ++i)
        printf("Native private TEAM: finish=%d %s=%d team=%s award=%d\n", i + 1,
               results[i].human ? "player" : "AI", results[i].id,
               team_names[rank_team[i]], results[i].points);
    printf("Native private TEAM: result panels ranking=%s finish=%s\n",
           handle_object(&team_ranking_project) ? "resolved" : "unresolved",
           handle_object(&cup_finish_project) ? "resolved" : "unresolved");
    printf("Native private TEAM: host results BLUE=%d RED=%d GREEN=%d YELLOW=%d\n",
           totals[0], totals[1], totals[2], totals[3]);
}

/* BattleTeam's serialized d8 flag binds rows to team statistics. Racing
 * keeps the native racer binding/name and overrides only finish rank/award. */
static void team_ranking_row(unsigned char *self) {
    unsigned char *racer = handle_object((void **)(self + 0x78));
    if (!racer) return;
    const struct CupTotal key = racer_identity(racer);
    int finished = team_result_count || team_results_pending ? 0 : team_racer_finished(racer);
    for (int i=0;i<team_result_count;++i) {
        const struct CupTotal *result=team_results+i;
        if (key.human==result->human && key.id==result->id && key.online_id==result->online_id) {
            finished=!!(team_finished_mask & (1u << i));
            break;
        }
    }
    unsigned char *name = pointer_at(self, 0xa8);
    unsigned char *highlight = pointer_at(self, 0xc0);
    if (highlight) {
        /* Keep native local-player visibility, but suppress its bright layer for DNF. */
        const float opacity = finished ? 1.0f : 0.0f;
        memcpy(highlight + 0xe0, &opacity, sizeof opacity);
        unsigned flags;
        memcpy(&flags, highlight + 12, 4); flags |= 0x1000;
        memcpy(highlight + 12, &flags, 4);
    }
    unsigned highlight_flags = 0x400;
    if (highlight) memcpy(&highlight_flags, highlight + 12, 4);
    float text_color[] = {1, 1, 1, 1};
    /* Native finish-time text uses this serialized RGBA color for the local row. */
    if (finished && !(highlight_flags & 0x400))
        for (int c = 0; c < 4; ++c) text_color[c] = self[0xda + c] / 255.0f;
    const int team = racer_team(racer);
    unsigned char *position = pointer_at(self, 0xb8);
    team_color(position, team);
    unsigned char *position_text = position ? sprite_asset(position) : NULL;
    if (position_text) {
        const int gradient = 0; /* Native local-player gradient otherwise masks the team tint. */
        memcpy(position_text + 0x40, &gradient, sizeof gradient);
    }
    if (name) {
        memcpy(name + 0xc0, text_color, sizeof text_color);
        unsigned flags;
        memcpy(&flags, name + 12, 4); flags |= 0x1000;
        memcpy(name + 12, &flags, 4);
    }
    unsigned char *avatar = pointer_at(self, 0x98);
    const char *avatar_name = avatar ? pointer_at(avatar, 0x28) : NULL;
    if (avatar_name && !strcmp(avatar_name, "OCTR_TEAM_AVATAR")) {
        hide_placeable(avatar, 0);
    }
    unsigned char *row = name ? pointer_at(name, 0x40) : NULL;
    if (row) {
        /* Fade the shared parent once: every icon, label, background and point inherits it. */
        const float opacity = finished ? 1.0f : 0.6f;
        memcpy(row + 0xe0, &opacity, sizeof opacity);
        unsigned flags;
        memcpy(&flags, row + 12, 4); flags |= 0x1000;
        memcpy(row + 12, &flags, 4);
    }
    unsigned char *engine = pointer_at(self, 0xa0);
    if (engine) {
        memcpy(engine + 0xc0, text_color, sizeof text_color);
        unsigned flags;
        memcpy(&flags, engine + 12, 4); flags |= 0x1000;
        memcpy(engine + 12, &flags, 4);
    }
    const char *engine_name = engine ? pointer_at(engine, 0x28) : NULL;
    if (engine_name && !strcmp(engine_name, "OCTR_TEAM_ENGINE")) {
        hide_placeable(engine, 0);
        unsigned char *name = pointer_at(self, 0xa8);
        if (name) {
            const float x = 158.0f; /* Native finish-panel name column. */
            memcpy(name + 0x60, &x, 4);
            /* PlayerTagText already enables native forceFitInBox. Its old
             * 259px box overlapped the points after adding portrait/engine. */
            const float width = 185.0f;
            memcpy(name + 0x90, &width, 4);
            unsigned flags;
            memcpy(&flags, name + 12, 4); flags |= 0x1000;
            memcpy(name + 12, &flags, 4);
        }
    }
    online_name_badge(name, key.human);
    /* The separate finish-time panel retains native time/status columns. */
    unsigned char *score = pointer_at(self, 0xd0);
    if (!score) return;
    memcpy(score + 0xc0, text_color, sizeof text_color);
    const float opacity = 1.0f;
    memcpy(score + 0xe0, &opacity, sizeof opacity);
    unsigned char *score_asset = sprite_asset(score);
    if (score_asset) {
        const int gradient = 0;
        memcpy(score_asset + 0x40, &gradient, sizeof gradient);
    }
    unsigned score_flags;
    memcpy(&score_flags, score + 12, 4); score_flags |= 0x1000;
    memcpy(score + 12, &score_flags, 4);
    for (int i = 0; i < team_result_count; ++i) {
        const struct CupTotal *result = team_results + i;
        if (key.human != result->human || key.id != result->id || key.online_id != result->online_id)
            continue;
        char text[16];
        snprintf(text, sizeof text, "%d", result->finish_position);
        unsigned char *position = pointer_at(self, 0xb8);
        if (position) set_text(position, text);
        snprintf(text, sizeof text, "%d POINT", result->points);
        if (score) {
            const float scale[] = {.75f, .75f, 1.0f};
            memcpy(score + 0x84, scale, sizeof scale);
            set_text(score, text);
        }
        break;
    }
}

/* The native result row reads the final lap on bind only. A promoted host
 * can miss that packet. A later corroborated finish is display-only, never
 * copied into the local lap array, frozen report, order or score. */
static void format_split_time(int ticks,char text[16]) {
    if (ticks>=600*8192) snprintf(text,16,"9:59:99");  /* native display cap for three and five laps */
    else race_time_text(text,16,(float)ticks/8192.0f);
}

static int ranked_finish_text(const struct RaceIdentity *saved,
                              const struct runtime_ranked_result *result, char text[16]) {
    if (!saved || !saved->key.human || !saved->key.online_id || !saved->racer ||
        saved->report.self || saved->report.dc || result->finish_count > 8) return 0;
    for (int i=0; i<result->finish_count; ++i) {
        if (result->finishes[i].pid != saved->key.online_id) continue;
        const int ticks=result->finishes[i].ticks;
        if (ticks<=0 || split_finish(saved,NULL,NULL)) return 0;
        /* The witness must match any final stamp already confirmed by
         * this driver's live split stream, including a withheld vote. */
        int required=split_required();
        if (migrated_seed && required && saved->splits.count==required &&
            ticks!=saved->splits.ticks[required-1]) return 0;
        format_split_time(ticks,text);
        return 1;
    }
    return 0;
}

static void refresh_ranked_finish(unsigned char *row, struct RaceIdentity *saved) {
    if (!ranked_track_active || !ranked_report_count || !saved || row[0xd8] || saved->report.dc) return;
    void *label=pointer_at(row,0xb0);
    if (!label) return;
    char text[16];
    if (migrated_seed) {
        const int verified=split_finish(saved,NULL,NULL);
        if (verified>0) {
            format_split_time(verified,text);
            set_text(label,text);
            saved->splits.display=NULL;
            return;
        }
    }
    if (saved->report.self) return;
    struct runtime_ranked_result result={0};
    runtime_ranked_result_copy(&result); /* pending and void can still confirm individual times */
    if (ranked_finish_text(saved,&result,text)) {
        set_text(label,text);
        saved->splits.display=label;
    } else if (saved->splits.display==label) {
        if (!split_finish(saved,NULL,NULL)) set_text(label,"-:--:--");
        saved->splits.display=NULL;
    } else if (migrated_seed && !split_finish(saved,NULL,NULL) &&
               lap_finish_stamp(saved->racer,NULL,NULL)) {
        /* A phantom fifth lap can also survive as text on the native row. */
        set_text(label,"-:--:--");
    }
}

static void ABI ranking_row_event(unsigned char *self, void *event, void *owner) {
    const int team_race = opening_team_race_ui || team_ranking_project != NULL;
    if (team_race) self[0xd8] = 0;
    unsigned char *extras[2] = {NULL, NULL};
    const char *tags[] = {"OCTR_TEAM_AVATAR", "OCTR_TEAM_ENGINE"};
    if (!team_race) for (int i = 0; i < 2; ++i) {
        unsigned char *icon = pointer_at(self, 0x98 + i * 8);
        const char *name = icon ? pointer_at(icon, 0x28) : NULL;
        if (name && !strcmp(name, tags[i])) {
            /* Shared Battle assets contain our extras; native binding reveals them. */
            extras[i] = icon;
            hide_placeable(icon, 1);
            void *empty = NULL;
            memcpy(self + 0x98 + i * 8, &empty, sizeof empty);
        }
    }
    original_ranking_row_event(self, event, owner);
    for (int i = 0; i < 2; ++i)
        if (extras[i]) memcpy(self + 0x98 + i * 8, &extras[i], sizeof extras[i]);
    if (team_race) team_ranking_row(self);
    unsigned char *racer = handle_object((void **)(self+0x78));
    struct RaceIdentity *saved=saved_race_identity(racer);
    if (saved && saved->report.dc) set_text(pointer_at(self,0xa8),saved->report.name);
    if (!team_race) refresh_ranked_finish(self,saved);
    if (!team_race) online_name_badge(pointer_at(self,0xa8),saved || (racer && handle_object((void **)(racer+0x10))!=NULL));
}

static int local_race_team(void) {
    unsigned char *project = handle_object(&team_ranking_project);
    int controller = 1;
    if (project) memcpy(&controller, project + 0x44, 4);
    if (!controller) controller = 1;
    int id = controller_player(controller);
    if (id < 0 && controller != 1) id = controller_player(1);
    void *list = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
    unsigned char *player = list ? find_player(list, id) : NULL;
    int team = -1;
    if (player) memcpy(&team, player + 0xe4, 4);
    return team >= 0 && team < 4 ? team : -1;
}

static void team_result_rows(unsigned char *row, int depth) {
    if (!row || depth > 16) return;
    unsigned char *composition = handle_object((void **)(row + 0x38));
    if (composition && pointer_at(composition, 0) == composition_vtable)
        team_result_rows(pointer_at(composition, 0x20), depth + 1);
    const char *own_name = pointer_at(row, 0x28);
    if (own_name && !strcmp(own_name, "OCTR_TEAM_LIST") && composition) {
        unsigned char *item = pointer_at(composition, 0x20);
        const float height = 86.0f; /* Battle row artwork needs its original 77px pitch. */
        const float y = -7.0f;
        /* Carry the clip with the list; leave space below the points heading. */
        unsigned char *parent = pointer_at(row, 0x40);
        if (parent) {
            /* under the points list: a line a team (the old single line fit in the native gap) */
            const float parent_y = 260.0f + (float)(points_lines > 1 ? points_lines - 1 : 0) * 45.0f;
            memcpy(parent + 0x64, &parent_y, 4);
            unsigned parent_flags;
            memcpy(&parent_flags, parent + 12, 4); parent_flags |= 0x1000;
            memcpy(parent + 12, &parent_flags, 4);
        }
        memcpy(row + 0x64, &y, 4);
        unsigned flags;
        memcpy(&flags, row + 12, 4); flags |= 0x1000;
        memcpy(row + 12, &flags, 4);
        const int visible = 8;
        if (item) memcpy(item + 0x94, &height, 4);
        memcpy(composition + 0x90, &visible, 4);
    }
    if (own_name && (!strcmp(own_name, "[WinnerNameText]") || !strcmp(own_name, "[WinsText]") ||
                     !strcmp(own_name, "OCTR_TEAM_POINTS"))) {
        const int best = team_winner;
        if (best >= 4 || !team_result_count) return;
        const int local = local_race_team();
        char title[128];
        float y;
        if (!strcmp(own_name, "[WinsText]")) {
            snprintf(title, sizeof title, "%s", best < 0 || local < 0 ? "RESULT" : local == best ? "WINS" : "LOSE");
            y = -19.0f;
            /* Keep the native text material's gradient, without team tint. */
        } else if (!strcmp(own_name, "OCTR_TEAM_POINTS")) {
            /* every team's points, the most first: "VERDE 14 / ROJO 12" (the room's colors) */
            int teams = 2;
            if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
            if (teams < 2 || teams > 4) teams = 2;
            int order[4] = {0, 1, 2, 3};
            for (int i = 1; i < teams; ++i)
                for (int j = i; j > 0 && team_totals[order[j]] > team_totals[order[j - 1]]; --j) {
                    const int t = order[j]; order[j] = order[j - 1]; order[j - 1] = t;
                }
            if (best >= 0)   /* the winner first, also on a tie decided head to head */
                for (int i = 0; i < teams; ++i)
                    if (order[i] == best) { for (int j = i; j > 0; --j) order[j] = order[j - 1]; order[0] = best; break; }
            /* a list, a team a line: "AMARILLO 14" */
            size_t used = 0, longest = 0;
            title[0] = 0;
            for (int i = 0; i < teams && used < sizeof title; ++i) {
                char color_name[24], line[48];
                runtime_online_team_color(order[i], NULL, color_name, sizeof color_name);
                snprintf(line, sizeof line, "%s %d%s", color_name, team_totals[order[i]], i == 0 && team_tiebreak ? runtime_text(" (H2H)") : "");
                if (strlen(line) > longest) longest = strlen(line);
                used += (size_t)snprintf(title + used, sizeof title - used, "%s%s", i ? " / " : "", line);
            }
            (void)longest;
            /* one line ("\n" is no line break in igGuiText): the text shrinks to fit its box (+0x90 width), made for
             * "14 POINTS": the box grows with the line so the letters keep their size */
            const float shrink = 1.0f;
            y = 6.0f;
            static unsigned char *points_row;
            static float points_width, points_height, points_x;
            float width, height, x;
            memcpy(&width, row + 0x90, 4);
            memcpy(&height, row + 0x94, 4);
            memcpy(&x, row + 0x60, 4);
            if (points_row != row) { points_row = row; points_width = width; points_height = height; points_x = x; }
            const size_t letters = strlen(title);
            float grow = letters > 9 ? (float)letters / 9.0f : 1.0f;
            if (grow > 2.4f) grow = 2.4f;   /* 4 teams: the letters get a little smaller to stay in the panel */
            const float wanted_w = points_width * grow, wanted_h = points_height;
            if (points_width > 0 && width != wanted_w) memcpy(row + 0x90, &wanted_w, 4);
            if (points_height > 0 && height != wanted_h) memcpy(row + 0x94, &wanted_h, 4);
            const float left = points_x - 5.0f;   /* under the title, about the native place */
            if (x != left) memcpy(row + 0x60, &left, 4);
            points_lines = 1;
            /* the letters of "WINS" / "LOSE" (its font and the native gradient: igGuiText _font, _colorMode,
             * _modifierColorA/B), found next to this line; plain orange when it is not there */
            unsigned char *wins = NULL;
            for (unsigned char *up = pointer_at(row, 0x40); up && !wins && up != row; up = NULL) {
                unsigned char *grand = pointer_at(up, 0x40);
                wins = find_placeable(grand ? grand : up, "[WinsText]", 0);
            }
            /* a text placeable's look (font, size, gradient) is its igGuiText asset, behind the handle at +0x38
             * (0x24c720): this line takes the one of "WINS" */
            void *wins_look = wins ? pointer_at(wins, 0x38) : NULL;
            static int told;
            if (!told++) printf("Team results: points in the WINS letters (WINS %p, its look %p)\n", (void *)wins, wins_look);
            if (wins_look && (uintptr_t)wins_look > 0x10000) {
                if (pointer_at(row, 0x38) != wins_look) {
                    assign_handle(row + 0x38, wins_look);
                    unsigned flags;
                    memcpy(&flags, row + 12, 4);
                    flags |= 0x1000;
                    memcpy(row + 12, &flags, 4);
                }
                const float white[] = {1.0f, 1.0f, 1.0f, 1.0f};
                memcpy(row + 0xc0, white, sizeof white);
            } else {
                const float orange[] = {1.0f, 0.58f, 0.12f, 1.0f};
                memcpy(row + 0xc0, orange, sizeof orange);
            }
            const float scale[] = {0.08081815f * shrink, 0.11369143f * shrink, 1.0f};
            memcpy(row + 0x84, scale, sizeof scale);
            hide_placeable(row, 0);
        } else {
            if (best < 0) snprintf(title, sizeof title, "NO FINISHERS");
            else {   /* the team by the color picked in the room (blue, red, green, yellow when nobody picked) */
                char color_name[24];
                runtime_online_team_color(best, NULL, color_name, sizeof color_name);
                snprintf(title, sizeof title, (draw_series_won ? draw_wins_format : team_wins_format)[team_language()],
                         color_name);
            }
            y = -9.0f;   /* up, closer to WINS: room for the points list under it */
            const float white[] = {1, 1, 1, 1};
            memcpy(row + 0xc0, white, sizeof white);
        }
        memcpy(row + 0x64, &y, sizeof y);
        unsigned flags;
        memcpy(&flags, row + 12, 4);
        flags |= 0x1000;
        memcpy(row + 12, &flags, 4);
        set_text(row, title);
    }
    unsigned char *behaviors = pointer_at(row, 0xe8);
    int behavior_count = 0;
    if (behaviors) memcpy(&behavior_count, behaviors + 12, 4);
    void **behavior_items = behaviors ? pointer_at(behaviors, 0x20) : NULL;
    if (behavior_items && behavior_count >= 0 && behavior_count <= 128)
        for (int i = 0; i < behavior_count; ++i)
            if (behavior_items[i] && pointer_at(behavior_items[i], 0) == ranking_row_vtable)
                team_ranking_row(behavior_items[i]);
    unsigned char *children = pointer_at(row, 0x48);
    int count = 0;
    if (children) memcpy(&count, children + 12, 4);
    void **items = children ? pointer_at(children, 0x20) : NULL;
    if (!items || count < 0 || count > 512) return;
    for (int i = 0; i < count; ++i) team_result_rows(items[i], depth + 1);

}

static void refresh_team_results(void) {
    if (team_results_pending) apply_team_results(pending_team_results);
    unsigned char *project = handle_object(&team_ranking_project);
    if (project) team_result_rows(pointer_at(project, 0x10), 0);
    play_team_result_effects();
}

static int racer_team(unsigned char *racer) {
    unsigned char *player = handle_object((void **)(racer + 0x10));
    int team = -1;
    if (player) memcpy(&team, player + 0xe4, 4);
    else team = racer_faction(racer) - 0x16;
    return team;
}

static int private_team_race(void) {
    int teams = 1;
    if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
    return private_single_race_active && !private_cup_race_active && (teams == 2 || teams == 4);
}

static void ABI individual_confetti(void *racer) {
    if (!private_team_race()) native_win_confetti(racer);
}

typedef void (ABI *SoundNode)(void *, unsigned char *);
static SoundNode original_team_legend_node;
static void ABI team_legend_node(void *context, unsigned char *pins) {
    int count = 0;
    if (pins) memcpy(&count, pins, 4);
    if ((count == 5 || count == 6) && private_team_selector_allowed()) return;
    original_team_legend_node(context, pins);
}

static SoundNode original_finish_sound_node;
static void ABI finish_sound_node(void *context, unsigned char *pins) {
    int count = 0;
    if (pins) memcpy(&count, pins, 4);
    /* Only the marked win/loss stings in the native race music graph. */
    if (count != 5 || !private_team_race()) original_finish_sound_node(context, pins);
}

/* Replay only native presentation after the host result and scoreboard agree.
 * f382f0 emits the confetti message; f35470 also grants rewards and is not used. */
static void play_team_result_effects(void) {
    if (team_effects_played || !team_score_finished || !team_result_count || team_winner < 0) return;
    unsigned char *project = handle_object(&team_ranking_project);
    if (!project || !racer_manager || !*racer_manager) return;
    int controller = 1;
    memcpy(&controller, project + 0x44, 4);
    if (!controller) controller = 1;
    int id = controller_player(controller);
    if (id < 0 && controller != 1) id = controller_player(1);
    void *players = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
    unsigned char *local_player = players && id >= 0 ? find_player(players, id) : NULL;
    if (!local_player) return;
    unsigned char *list = pointer_at(*racer_manager, 0x10);
    int count = 0;
    if (list) memcpy(&count, list + 12, 4);
    void **items = list ? pointer_at(list, 0x20) : NULL;
    if (!items || count < 1 || count > 8) return;
    for (int i = 0; i < count; ++i) {
        unsigned char *racer = items[i];
        unsigned char *player = racer ? handle_object((void **)(racer + 0x10)) : NULL;
        /* Controller IDs are local; the network slot can differ on a guest. */
        if (!player || player != local_player) continue;
        const int team = racer_team(racer);
        unsigned char *kart = handle_object((void **)(racer + 0x20));
        if (team < 0 || team >= 4 || !kart) return;
        GetType animation = (GetType)pointer_at(pointer_at(kart, 0), 0x110);
        void *anim = animation ? animation(kart) : NULL;
        if (!anim) return;
        const int won = team == team_winner;
        team_effects_played = 1; /* Native messages can synchronously reenter GUI dispatch. */
        set_animation_selector(anim, "VictoryLapAnimSelector", !won);
        send_animation_event(anim, "OnVictoryLap");
        if (won) native_win_confetti(racer);
        void *sound = NULL, *callback[2] = {NULL, NULL};
        play_result_sound(kart, won ? "UI_Player_Lap_Change_End_Win" : "UI_Player_Lap_Change_End_Lose",
                          &sound, callback);
        printf("Native private TEAM: scoreboard effects player=%d team=%d winner=%d confetti=%d sound=%d\n",
               id, team, team_winner, won, sound != NULL);
        if (sound) release_result_sound(sound);
        return;
    }
}

static void team_color(unsigned char *placeable, int team) {
    if (!placeable || team < 0 || team >= 4) return;
    static const float colors[4][4] = {
        {0.1f, 0.55f, 1.0f, 1.0f}, {1.0f, 0.15f, 0.12f, 1.0f},
        {0.15f, 1.0f, 0.3f, 1.0f}, {1.0f, 0.85f, 0.1f, 1.0f}
    };
    /* the room's team colors (picked on the team screen); the game's four when nobody picked */
    unsigned char rgb[3];
    const int picked = runtime_online_team_color(team, rgb, NULL, 0);
    float color[4];
    if (picked == team) memcpy(color, colors[team], sizeof color);
    else color[0] = rgb[0] / 255.0f, color[1] = rgb[1] / 255.0f, color[2] = rgb[2] / 255.0f, color[3] = 1.0f;
    /* igGuiPlaceable::_color, matching native 252c10's float conversion. */
    if (memcmp(placeable + 0xc0, color, sizeof color)) {
        memcpy(placeable + 0xc0, color, sizeof color);
        unsigned flags;
        memcpy(&flags, placeable + 12, 4);
        flags |= 0x1000;
        memcpy(placeable + 12, &flags, 4);
    }
}

static void team_leader_border(unsigned char *self) {
    if (!team_leaders_project && !opening_team_race_ui) return;
    unsigned char *racer = handle_object((void **)(self + 0x88));
    unsigned char *border = pointer_at(self, 0x50);
    if (!racer || !border) return;
    const int team = racer_team(racer);
    if (team < 0 || team >= 4) return;
    team_color(border, team);
    hide_placeable(border, 0);
}

static void team_marker(unsigned char *self) {
    if (!team_leaders_project && !opening_team_race_ui) return;
    unsigned char *racer = handle_object((void **)(self + 0x70));
    unsigned char *label = pointer_at(self, 0x50), *arrow = pointer_at(self, 0x48);
    if (!racer || !label || !arrow) return;
    self[0x88] = 1; /* Use native Battle projection and faction updates. */
    team_color(arrow, racer_team(racer));
    const float opaque = 1.0f, white[] = {1, 1, 1, 1};
    memcpy(arrow + 0xe0, &opaque, 4);
    hide_placeable(arrow, 0);
    /* The native leader decoration is a second icon; Team Race uses one arrow. */
    unsigned char *children = pointer_at(arrow, 0x48);
    int count = 0;
    if (children) memcpy(&count, children + 12, 4);
    void **items = children ? pointer_at(children, 0x20) : NULL;
    for (int i = 0; items && i < count && i < 16; ++i) hide_placeable(items[i], 1);
    const int human = handle_object((void **)(racer + 0x10)) != NULL;
    hide_placeable(label, !human);
    if (!human) set_text(label, "");
    memcpy(label + 0xc0, white, sizeof white);
    /* Place the name below the existing arrow using its own native geometry. */
    float y, height, pivot, scale, text_height, text_pivot;
    memcpy(&y, arrow + 0x64, 4); memcpy(&height, arrow + 0x94, 4);
    memcpy(&pivot, arrow + 0x70, 4); memcpy(&scale, arrow + 0x88, 4);
    memcpy(&text_height, label + 0x94, 4); memcpy(&text_pivot, label + 0x70, 4);
    y += height * scale * (1.0f - pivot) + text_height * (text_pivot + 0.2f);
    memcpy(label + 0x64, &y, 4);
    unsigned flags;
    memcpy(&flags, label + 12, 4); flags |= 0x1000;
    memcpy(label + 12, &flags, 4);
}

static void ABI marker_event(unsigned char *self, void *event, void *owner) {
    const int team = team_leaders_project || opening_team_race_ui;
    GetType event_type = event ? (GetType)pointer_at(pointer_at(event, 0), 0) : NULL;
    const int initializing = team && event_type && event_type(event) == *marker_initialize_type;
    unsigned char saved = 0;
    if (initializing) {
        saved = ((unsigned char *)event)[0x28];
        ((unsigned char *)event)[0x28] = 1; /* Skip the Race layout that hides the Battle arrow. */
    }
    original_marker_event(self, event, owner);
    if (initializing) ((unsigned char *)event)[0x28] = saved;
    team_marker(self);
}

static void ABI leader_event(unsigned char *self, void *event, void *owner) {
    original_leader_event(self, event, owner);
    team_leader_border(self);
}

static void colored_name(unsigned char *placeable, int allowed);
static int name_colors_allowed(void);

/* A player's clan tag in front of the shown name, "(MC) Ryu7w7" (runtime_clan_tags.c, the RyuNET site's clans):
 * online only, and only for players (human: a bot named as a player gets no tag; 2: a lobby's member row, online
 * by itself: in_network_game() is still 0 there while the search runs, test 27/11). The name with the voice's
 * loudspeaker after it is left to the voice (runtime_replay_play.c voice_glyph keeps the tag). */
int runtime_net_is_online(void);   /* runtime_net.c */
static int racer_is_player(unsigned char *racer) {
    return racer && handle_object((void **)(racer + 0x10)) != NULL;
}
static void clan_name(unsigned char *placeable, int human) {
    const char *current = placeable ? pointer_at(placeable, 0x30) : NULL;
    if (!human || !current || !*current || !runtime_net_is_online()) return;
    if (human != 2 && (!in_network_game || !in_network_game())) return;
    const size_t length = strlen(current);
    if (length > 40 || (length > 4 && !strcmp(current + length - 4, " \xee\x80\x93"))) return;
    char account[17], label[48];
    const char *nick = runtime_clan_identity(current, account);
    runtime_clan_label(nick, label, sizeof label);
    if (strcmp(label, current)) {
        set_text(placeable, label);
        static int told;
        if (!told && strcmp(label, nick)) { told = 1; printf("Clan tags: shown in game (%s)\n", label); }
    }
}

typedef void (ABI *VscDisplayText)(unsigned char *, const char *);
static VscDisplayText original_display_text;
static void ABI menu_display_text(unsigned char *placeable, const char *text) {
    const char *field = placeable ? pointer_at(placeable, 0x28) : NULL;
    const char *me = field && !strcmp(field, "CurrentUser") ? runtime_np_get_online_name() : NULL;
    if (me && text && !strcmp(text, me) && runtime_net_is_online()) {
        char label[48];
        runtime_clan_label(me, label, sizeof label);   /* the first time asks; the next menu shows it */
        original_display_text(placeable, label);
        return;
    }
    original_display_text(placeable, text);
}

static void ABI leader_update(unsigned char *self, unsigned char *owner, float dt) {
    original_leader_update(self, owner, dt);
    team_leader_border(self);
    clan_name(pointer_at(self, 0x20), racer_is_player(handle_object((void **)(self + 0x88))));
    colored_name(pointer_at(self, 0x20), name_colors_allowed()); /* _playerTagText */
}

static void ABI race_team_setup(unsigned char *self) {
    int mode = 0, teams = 0;
    if (race_manager && *race_manager) memcpy(&mode, (unsigned char *)*race_manager + 0xd4c, 4);
    if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
    /* Native caller assigns AI factions only for Battle; the helper itself
     * enforces host authority and replicates the entity faction normally. */
    if (mode == 1 && !runtime_online_mode_private_cup() && teams >= 2 && teams <= 4 && runtime_online_mode_in_private() && (*race_settings)[0x10])
        assign_ai_teams();
    original_race_setup(self);
}

static void ABI place_cup_racers(unsigned char *self) {
    if (private_cup_race_active && current_cup_index() > 0) {
        unsigned char *manager = racer_manager ? *racer_manager : NULL;
        unsigned char *list = manager ? pointer_at(manager, 0x10) : NULL;
        int count = 0, restored = 0;
        if (list) memcpy(&count, list + 12, 4);
        void **items = list ? pointer_at(list, 0x20) : NULL;
        for (int i = 0; items && i < count && i < 8; ++i) {
            unsigned char *racer = items[i];
            if (!racer) continue;
            const struct CupTotal key = racer_identity(racer);
            for (int j = 0; j < cup_total_count; ++j) {
                const struct CupTotal *saved = cup_totals + j;
                if (!same_cup_racer(&key, saved)) continue;
                /* Racers arrive incrementally. Keep absolute previous rank; do not compact a partial list. */
                if (saved->finish_position > 0 && saved->finish_position <= 8) {
                    memcpy(racer + 0x60, &saved->finish_position, 4);
                    ++restored;
                }
                restore_cup_total(racer);
                break;
            }
        }
        printf("Native private CUP: restored previous finish grid %d/%d before placement\n", restored, count);
    }
    original_place_racers(self);
    snapshot_private_grid();
    snapshot_race_identity();
}

static void snapshot_cup_totals(void) {
    /* Local finish callbacks can still mutate racers after the host results. */
    cup_total_count = cup_result_count;
    for (int i = 0; i < cup_result_count; ++i) {
        cup_totals[i] = cup_results[i].key;
        cup_totals[i].finish_position = cup_results[i].position;
    }
}

static void restore_finish_position(unsigned char *racer) {
    const struct CupTotal key = racer_identity(racer);
    for (int i = 0; i < finish_order_count; ++i) {
        const struct CupTotal *saved = finish_order + i;
        if (!same_cup_racer(&key, saved)) continue;
        const int position = i + 1;
        memcpy(racer + 0x58, &position, 4);
        memcpy(racer + 0x60, &position, 4);
        memcpy(racer + 0x64, &position, 4);
        break;
    }
}

static void restore_cup_total(unsigned char *racer) {
    if (!private_cup_race_active || racer[0x8c]) return;
    struct CupTotal key = racer_identity(racer);
    for (int i = 0; i < cup_total_count; ++i) {
        struct CupTotal *saved = cup_totals + i;
        if (same_cup_racer(&key, saved)) {
            memcpy(racer + 0xb8, &saved->points, 4);
            return;
        }
    }
}

/* Network lap timestamps are authoritative. A follower's local clock can
 * differ, and its final-time callback can be skipped until race teardown. */
static void synchronize_finish_time(unsigned char *racer) {
    if (!(private_cup_race_active || runtime_public_match_active()) || !racer[0x8c]) return;
    const struct RaceIdentity *s=ranked_track_active && migrated_seed ? saved_race_identity(racer) : NULL;
    if (s && !s->report.dc) {
        /* The timeout force-finishes even DNFs. Only restore a verified
         * crossing, and never copy the relayed list into native evidence. */
        const int required=split_required(), tick=split_finish(s,NULL,NULL);
        if (required && tick>0) {
            memcpy(racer+0x68,&required,4);
            memcpy(racer+0x6c,&tick,4);
        }
        return;
    }
    unsigned char *laps=pointer_at(racer,0x90);
    int required=0, count=0;
    if (race_settings && *race_settings) memcpy(&required,*race_settings+12,4);
    if (laps) memcpy(&count,laps+12,4);
    const int *times=laps ? pointer_at(laps,0x20) : NULL;
    if (!times || required<1 || required>99 || count!=required) return;
    for (int i=0;i<required;++i)
        if (times[i]<=0 || (i && times[i]<=times[i-1])) return;
    memcpy(racer+0x68,&count,4);
    memcpy(racer+0x6c,times+required-1,4);
}

static void trace_cup_finish(const char *stage, unsigned char *racer) {
    unsigned char *laps=pointer_at(racer,0x90);
    int count=0, lap=0, required=0, final_time=0;
    if (laps) memcpy(&count,laps+12,4);
    const int *times=laps ? pointer_at(laps,0x20) : NULL;
    memcpy(&lap,racer+0x4c,4);
    memcpy(&final_time,racer+0x6c,4);
    if (race_settings && *race_settings) memcpy(&required,*race_settings+12,4);
    printf("Native private CUP finish: stage=%s id=%d local=%d finished=%d lap=%d recorded=%d required=%d last_time=%d final_time=%d\n",
           stage,result_racer_id(racer),racer[0xb0]!=0,racer[0x8c]!=0,lap,count,required,
           times && count>0 && count<=99 ? times[count-1] : -1,final_time);
}

static void ABI racer_finished(unsigned char *racer, int finished) {
    restore_cup_total(racer);
    const int first_finish=finished && !racer[0x8c];
    if (first_finish && ranked_track_active) trace_ranked_laps(racer,"native-finish",0);
    restore_finish_position(racer);
    original_finish_racer(racer, finished);
    restore_finish_position(racer);
    /* Another PC's racer finishes here with its final time still 0: the finish board showed
     * "-:--:--" for them until the host's results after the countdown (19/11, Leon_EF 2nd).
     * Its network lap times are already in: the time now, as the results will set it. */
    if (first_finish) synchronize_finish_time(racer);
    if (private_cup_race_active && first_finish) trace_cup_finish("native-callback",racer);
    if (team_result_count && team_ranking_project) {
        refresh_team_results();
    }
    if (!private_cup_race_active || !cup_result_count) return;
    synchronize_finish_time(racer);
    const struct CupTotal key = racer_identity(racer);
    for (int i = 0; i < cup_result_count; ++i) {
        const struct CupTotal *result = &cup_results[i].key;
        if (!same_cup_racer(&key, result)) continue;
        /* A late finish callback must not overwrite the host's final award. */
        memcpy(racer + 0x64, &cup_results[i].position, 4);
        memcpy(racer + 0xb4, &cup_results[i].award, 4);
        memcpy(racer + 0xb8, &result->points, 4);
        break;
    }
}

/* Native lap recording is the checkpoint-validated boundary. Cup AI may
 * keep driving after that final record without the human finish callback. */
static void ABI record_private_cup_lap(void *self, unsigned char *racer, int lap) {
    struct RaceIdentity *s=ranked_track_active && racer ? saved_race_identity(racer) : NULL;
    if (migrated_seed && s && !s->report.self && racer[0xb0]) return;
    original_record_lap(self, racer, lap);
    if (s && s->report.self) capture_local_split(s,lap);
    trace_ranked_laps(racer,"crossing",lap);
    if (!private_cup_race_active || !racer || racer[0x8c] || !racer[0xb0] ||
        pointer_at(racer, 0x10)) return;
    unsigned char *entity = handle_object((void **)(racer + 0x20));
    if (!entity || !(entity[0x3b] & 1)) return;
    unsigned char *laps = pointer_at(racer, 0x90);
    int required = 0, completed = 0, current = 0;
    if (race_settings && *race_settings) memcpy(&required, *race_settings + 12, 4);
    if (laps) memcpy(&completed, laps + 12, 4);
    memcpy(&current, racer + 0x4c, 4);
    const int *times = laps ? pointer_at(laps, 0x20) : NULL;
    if (required < 1 || required > 99 || lap != required || current != required + 1 ||
        completed != required || !times) return;
    for (int i=0; i<required; ++i)
        if (times[i] <= 0 || (i && times[i] <= times[i-1])) return;
    printf("Native private CUP: completing recorded AI finish id=%d laps=%d time=%d\n",
           result_racer_id(racer), completed, times[required-1]);
    /* Native completion publishes the racer event and performs race-end
     * bookkeeping. Never set the flag/position or invent a lap time here. */
    complete_racer(self, racer);
}

/* Online results carry host player IDs in finishing order. Arcade awards made
 * before this event are provisional: replace them, never add a second award. */
static int apply_cup_results(unsigned char *event) {
    if (!private_cup_race_active) return 0;
    unsigned char *manager = racer_manager ? *racer_manager : NULL;
    unsigned char *list = manager ? pointer_at(manager, 0x10) : NULL;
    unsigned char *system = system_data ? *system_data : NULL;
    unsigned char *table = system ? pointer_at(system, 0x180) : NULL;
    int count = 0, awards = 0;
    if (list) memcpy(&count, list + 12, 4);
    if (table) memcpy(&awards, table + 12, 4);
    void **items = list ? pointer_at(list, 0x20) : NULL;
    const int *points = table ? pointer_at(table, 0x20) : NULL;
    if (!items || !points || count < 1 || count > 8 || awards < 0 || awards > 8) return 0;
    int positions[8];
    struct CupTotal keys[8];
    unsigned occupied = 0;
    for (int i = 0; i < count; ++i) {
        if (!items[i]) return 0;
        keys[i] = racer_identity(items[i]);
        positions[i] = -1;
        for (int rank = 0; rank < count; ++rank) {
            int id;
            memcpy(&id, event + 0x20 + rank * 4, 4);
            if (id < 0 || id != result_racer_id(items[i])) continue;
            if (positions[i] >= 0 || (occupied & (1u << rank))) return 0;
            positions[i] = rank;
            occupied |= 1u << rank;
        }
        if (positions[i] < 0) return 0;
    }
    for (int i = 0; i < count; ++i) {
        unsigned char *racer = items[i];
        int previous = 0;
        for (int j = 0; j < cup_total_count; ++j) {
            const struct CupTotal *saved = cup_totals + j;
            if (same_cup_racer(&keys[i], saved)) {
                previous = saved->points;
                break;
            }
        }
        synchronize_finish_time(racer);
        if (!cup_result_count) trace_cup_finish("host-results",racer);
        const int position = positions[i] + 1;
        const int award = positions[i] < awards ? points[positions[i]] : 0;
        const int total = previous + award;
        memcpy(racer + 0x58, &position, 4);
        memcpy(racer + 0x60, &position, 4);
        memcpy(racer + 0x64, &position, 4);
        memcpy(racer + 0xb4, &award, 4);
        memcpy(racer + 0xb8, &total, 4);
        cup_results[i].key = keys[i];
        cup_results[i].key.points = total;
        cup_results[i].position = position;
        cup_results[i].award = award;
    }
    cup_result_count = count;
    return 1;
}

/* Only the podium slot changes; native online code still builds the driver,
 * customization and player name, without changing the race's finish order. */
static int ABI podium_position(void *racer, int finish_position) {
    for (int i = 0; i < podium_count; ++i)
        if (podium_order[i] == racer) return i + 1;
    if (runtime_public_match_active() && finish_order_count) {
        const struct CupTotal key=racer_identity(racer);
        for (int i=0;i<finish_order_count;++i)
            if (same_cup_racer(&key,&finish_order[i])) return i+1;
    }
    return finish_position;
}

/* Activate the scoreboard prepared with the native race UI. Do not create a
 * project from inside its first RaceFinished broadcast. */
static void open_team_score(void) {
    if (!team_race_ui_owner || team_score_opened) return;
    trace_team_score("activate", NULL, NULL);
    unsigned char *score = handle_object(&team_ranking_project);
    if (!score) {
        puts("Native private TEAM: prepared scoreboard unresolved; retaining native finish flow");
        return;
    }
    assign_handle((unsigned char *)&cup_ranking_project, team_ranking_project);
    /* Native Battle dispatch already uses +68. Retire the race-only end-flow
     * slot so ea4540 does not run its separate results pipeline afterward. */
    assign_handle(team_race_ui_owner + 0x60, NULL);
    team_score_opened = 1;
    hide_cup_finish_panel();
    cup_panel_done = 1;
    puts("Native private TEAM: activated native Battle scoreboard slot; race end-flow slot retired");
}

static void ABI race_results_received(unsigned char *event) {
    podium_count = 0;
    const int captured = capture_finish_order(event);
    if (!captured) {
        unsigned char *list = racer_manager && *racer_manager ? pointer_at(*racer_manager, 0x10) : NULL;
        int count = 0;
        if (list) memcpy(&count, list + 12, 4);
        void **items = list ? pointer_at(list, 0x20) : NULL;
        fprintf(stderr, "Race results: rejected permutation count=%d ids=", count);
        for (int i = 0; i < 8; ++i) {
            int id;
            memcpy(&id, event + 0x20 + i * 4, 4);
            fprintf(stderr, "%s%d", i ? "," : "", id);
        }
        fputs(" roster=", stderr);
        for (int i = 0; items && count <= 8 && i < count; ++i)
            fprintf(stderr, "%s%d", i ? "," : "", items[i] ? result_racer_id(items[i]) : -1);
        fputc('\n', stderr);
    }
    if (captured) open_team_score();
    const int applied = captured && apply_cup_results(event);
    if (applied && current_cup_index() == 3) {
        unsigned char *list = pointer_at(*racer_manager, 0x10);
        podium_count = cup_result_count;
        memcpy(podium_order, pointer_at(list, 0x20), podium_count * sizeof(void *));
        /* Use the native CUP sorter, including its human/finish tie breakers. */
        sort_cup_racers(podium_order, podium_order + podium_count, podium_count);
        for (int i = 0; i < podium_count && i < 3; ++i) {
            const struct CupTotal key = racer_identity(podium_order[i]);
            printf("Native private CUP: podium %d player=%d points=%d\n", i + 1, key.id, key.points);
        }
    }
    original_race_results(event);
    unsigned char *list = racer_manager && *racer_manager ? pointer_at(*racer_manager, 0x10) : NULL;
    int count = 0;
    if (list) memcpy(&count, list + 12, 4);
    void **items = list ? pointer_at(list, 0x20) : NULL;
    for (int i = 0; items && i < count && i < 8; ++i)
        if (items[i]) {
            restore_finish_position(items[i]);
            synchronize_finish_time(items[i]);
        }
    /* Native result handling can complete remote racers; score that final state. */
    apply_team_results(event);
    ranked_score_finished = runtime_ranked_active();
    runtime_ranked_race_end();
    refresh_ranked_score();
    if (team_race_ui_owner) trace_team_score("results-return", NULL, NULL);
    refresh_team_results();
    if (applied && podium_count) cup_final_results_ready = 1;
    podium_count = 0;
    if (applied) {
        apply_cup_results(event);
        printf("Native private CUP: host results applied for race %d/4 (%d racers)\n",
               current_cup_index() + 1, cup_result_count);
        if (cup_timer_pending) {
            cup_timer_pending = 0;
            private_race_timer_done();
        }
    }
}

static int ABI race_finished(unsigned char *self) {
    if (runtime_elimination_holds_race(self)) return 0;  /* elimination mode: on until one racer is left */
    unsigned char *manager = racer_manager ? *racer_manager : NULL;
    unsigned char *list = manager ? pointer_at(manager, 0x10) : NULL;
    int count = 0;
    if (list) memcpy(&count, list + 12, 4);
    void **items = list ? pointer_at(list, 0x20) : NULL;
    int finished = 0;
    for (int i = 0; items && i < count; ++i) {
        unsigned char *racer = items[i];
        finished += racer[0x8c] != 0;
        if (!racer[0x8c]) cup_transition_pending = 0;
        restore_cup_total(racer);
    }
    if ((private_cup_race_active || private_single_race_active) &&
        items && count > 0 && count <= 8 && finished == count) return 1;
    return original_race_finished(self);
}

/* This is the host's native end-race timer callback, not the disconnect or
 * leave-race handlers. The fourth race retains the native lobby transition. */
static void ABI private_race_timer_done(void) {
    unsigned char *state = network_state();
    int state_id;
    memcpy(&state_id, state + 0x144, 4);
    if (!network_race(state_id)) return;
    if (runtime_online_mode_private_cup() && current_cup()) {
        if (private_cup_race_active && !cup_result_count) {
            cup_timer_pending = 1;
            return;
        }
        const int index = current_cup_index();
        if (index >= 0 && index < 3) {
            unsigned char *levels = pointer_at(*race_manager, 0xd80);
            int count = 0;
            if (levels) memcpy(&count, levels + 12, 4);
            void **items = levels ? pointer_at(levels, 0x20) : NULL;
            unsigned char *zone = items && index < count ? handle_object(items + index) : NULL;
            if (zone) {
                printf("Native private CUP: advancing from race %d/4 through native CUP map loader\n", index + 1);
                next_cup_map(zone);
                return;
            }
            fputs("Native private CUP: current track zone is missing\n", stderr);
        }
    }
    if (runtime_ranked_active()) {
        /* Ranked ends the room: go back to the online menu with the party so the
         * next race starts from a fresh queue, not the finished room's map vote. */
        printf("Ranked: race countdown reached 0, quitting to main menu with party\n");
        runtime_online_mode_set_return_mode(2);
        runtime_public_itemless_ranked_return();
        if (quit_to_main_menu && race_manager && *race_manager) {
            quit_to_main_menu(*race_manager, 0, 0, 1, 0);
            return;
        }
    }
    return_to_lobby();
}

/* Quitting a race to the main menu (0xfe6320; EU 16 bytes earlier: its 14-byte prologue is copied
 * into a trampoline). Its 4th argument is "with the party": quitToMainMenuWithParty_VSC (the
 * race's pause menu) passes 1, the plain quit 0. With the party, in a private room, it left the
 * room's players behind (19/11: the host was alone afterwards). The user's rule: a private room's
 * host takes everyone back to the room, as a private race's end does (return_to_lobby, 0xa9cbe0);
 * a Cup in progress ends there. Anything else quits as the game does. Every quit is logged with
 * its arguments and caller: some screens reach it by other paths (quitToMainMenu2_VSC, the
 * results), whose arguments are still to be read. */
static int room_host(void);
static QuitToMainMenu original_quit_to_main_menu;
static unsigned char *quit_image;   /* for the log's caller offsets */
/* The background Ranked search's direct entry (runtime_public_itemless.c ranked_direct): the race the player is in
 * (time trial, a race with bots) quit as its pause menu's Quit does, without the party. 1 when asked. */
int runtime_online_mode_quit_race(void) {
    QuitToMainMenu quit = original_quit_to_main_menu ? original_quit_to_main_menu : quit_to_main_menu;
    if (!quit || !race_manager || !*race_manager) return 0;
    quit(*race_manager, 0, 0, 0, 0);
    return 1;
}

static void ABI quit_to_main_menu_hook(void *manager, int a, int b, int with_party, int d) {
    /* In a race the game's private flag (is_private) does not hold: the private race/Cup state and the
     * party's own private flag say it (19/11: is_private() was 0 at this quit). */
    const int in_private = runtime_online_mode_in_private() || runtime_private_match_active();
    const int host = room_host();
    const int host_private = in_private && host && !runtime_public_match_active() && !runtime_ranked_active();
    printf("Quit to main menu: args %d %d party=%d %d private=%d host=%d -> %s caller=image+%#lx\n", a, b,
           with_party, d, in_private, host, with_party && host_private ? "back to the room" : "native quit",
           (unsigned long)((unsigned char *)__builtin_return_address(0) - quit_image));
    if (with_party && host_private && return_to_lobby) {
        if (race_manager && *race_manager) {
            int mode;
            memcpy(&mode, (unsigned char *)*race_manager + 0xd4c, 4);
            if (mode == 6) cup_reset_pending = 1;   /* the lobby goes back to single races, as after a Cup */
        }
        puts("Private room: Quit with party takes everyone back to the room");
        return_to_lobby();
        return;
    }
    if (runtime_public_match_active() || runtime_ranked_active())
        runtime_public_itemless_begin_race_quit();
    original_quit_to_main_menu(manager, a, b, with_party, d);
}

/* The native guest first asks the host to return to the lobby, then leaves
 * the race session (keeping the room's party) when its grace timer expires.
 * Cup races 1-3 need the same end-of-results deadline as the host, without
 * that handshake. The last race ends like a single race: going back to the
 * lobby still in the race session dropped the whole room, and the party reset
 * that followed corrupted the heap. */
static void ABI private_guest_return_timer(unsigned char *self) {
    const int index = current_cup_index();
    if (private_cup_race_active && current_cup() && index >= 0 && index < 3) {
        puts("Native private CUP: guest following host countdown; retaining session");
        schedule_guest_return(self, private_race_timer_done, self);
        return;
    }
    if (runtime_ranked_active()) {
        /* Ranked ends the room for everyone: leave with the party on the guest's
         * own timer, not the native host handshake that stalled on Wumpa. The
         * native quit-with-party sends the party leave, menu_return reports the
         * room leave — no extra deadline, no waiting on the room host. */
        puts("Ranked: guest ending race with the party");
        private_race_timer_done();
        return;
    }
    original_guest_return_timer(self);
}

static void update_private_cup_track(void) {
    unsigned char *manager = *race_manager;
    unsigned char *settings = pointer_at(manager, 0xde8);
    unsigned char *levels = pointer_at(manager, 0xd80);
    int count = 0;
    if (levels) memcpy(&count, levels + 12, 4);
    if (!settings || count != 4) return;
    void **items = pointer_at(levels, 0x20);
    unsigned char *zone = items ? handle_object(items) : NULL;
    if (zone) {
        set_string(settings + 0x10, pointer_at(zone, 0x10));
        /* The Arcade picker does not emit the private lobby's settings event. */
        publish_private_track(settings + 0x10);
    }
}

static void ABI level_button_event(unsigned char *self, void *event, void *owner) {
    ensure_default_cup();
    original_level_button(self, event, owner);
    GetType *vtable = *(GetType **)event;
    if (!runtime_online_mode_private_cup() || vtable[0](event) != *initialize_type) return;
    unsigned char *cup = current_cup();
    set_text(pointer_at(self, 0x10), cup ? pointer_at(cup, 0x30) : "SELECT CUP");
    unsigned char *icon = pointer_at(self, 0x18);
    unsigned char *sprite = icon ? sprite_asset(icon) : NULL;
    if (cup && sprite) assign_handle(sprite + 0x20, pointer_at(cup, 0x40));
    unsigned char *children = owner ? pointer_at(owner, 0x48) : NULL;
    int count = 0;
    if (children) memcpy(&count, children + 12, 4);
    void **items = children ? pointer_at(children, 0x20) : NULL;
    for (int i = 0; items && i < count; ++i) {
        unsigned char *child = items[i];
        const char *name = child ? pointer_at(child, 0x28) : NULL;
        if (name && !strcmp(name, "SelectedTrack")) set_text(child, "CUP");
    }
}

static void update_card(unsigned char *row, const char *cup_name, const char *mode, void *preview, int depth) {
    if (!row || depth > 16) return;
    const char *name = pointer_at(row, 0x28);
    if (name && (!strcmp(name, "[ModeName]") || !strcmp(name, "MapVoteResultModeName"))) set_text(row, mode);
    else if (name && !strcmp(name, "[MapName]") && cup_name) set_text(row, cup_name);
    else if (name && !strcmp(name, "OCTR_PRIVATE_PREVIEW") && preview) {
        unsigned char *sprite = sprite_asset(row);
        if (sprite && pointer_at(sprite, 0x20) != preview) {
            assign_handle(sprite + 0x20, preview);
            unsigned flags;
            memcpy(&flags, row + 12, 4);
            flags |= 0x1000; /* rebuild the existing native sprite draw state */
            memcpy(row + 12, &flags, 4);
        }
    }
    unsigned char *children = pointer_at(row, 0x48);
    int count = 0;
    if (children) memcpy(&count, children + 12, 4);
    void **items = children ? pointer_at(children, 0x20) : NULL;
    for (int i = 0; items && i < count; ++i)
        update_card(items[i], cup_name, mode, preview, depth + 1);
}

static void update_rank_card(unsigned char *row, int shown, int mode, int tier,
                             const char *rank_name, const char *mmr, const char *placement,
                             int position, int depth) {
    if (!row || depth > 16) return;
    const char *tag = pointer_at(row, 0x28);
    if (tag && !strcmp(tag, "OCTR_RANK_GLOW")) {
        hide_placeable(row, !shown);
    } else if (tag && !strncmp(tag, "OCTR_CARD_ICON_", 15)) {
        const char *rank = tag + 15;
        const int icon_mode = rank[0] - '0';
        const int icon_tier = rank[1] == '_' ? atoi(rank + 2) : 0;
        hide_placeable(row, !shown || icon_mode != mode || icon_tier != tier);
    } else if (tag && !strncmp(tag, "OCTR_RANK_NAME", 14)) {
        hide_placeable(row, !shown);
        if (shown) {
            rank_name = runtime_text(rank_name);
            set_text(row, rank_name);
            const size_t length = strlen(rank_name);
            const float scale = 1.35f * (length > 18 ? 18.0f / (float)length : 1.0f);
            memcpy(row + 0x84, &scale, sizeof scale);
            memcpy(row + 0x88, &scale, sizeof scale);
        }
    } else if (tag && !strncmp(tag, "OCTR_RANK_MMR", 13)) {
        hide_placeable(row, !shown);
        if (shown) set_text(row, mmr);
    } else if (tag && !strcmp(tag, "OCTR_RANK_PLACEMENT_BG")) {
        hide_placeable(row, !shown || !placement[0]);
    } else if (tag && !strncmp(tag, "OCTR_RANK_PLACEMENT", 19)) {
        hide_placeable(row, !shown || !placement[0]);
        if (shown && placement[0]) {
            set_text(row, placement);
            const size_t length = strlen(placement);
            const float scale = 0.85f * (length > 11 ? 11.0f / (float)length : 1.0f);
            memcpy(row + 0x84, &scale, sizeof scale);
            memcpy(row + 0x88, &scale, sizeof scale);
            if (!strcmp(tag, "OCTR_RANK_PLACEMENT")) {
                const float colors[][3] = {
                    {1.0f, 1.0f, 1.0f},
                    {1.0f, 198.0f / 255.0f, 34.0f / 255.0f},
                    {164.0f / 255.0f, 150.0f / 255.0f, 1.0f},
                    {99.0f / 255.0f, 183.0f / 255.0f, 1.0f}
                };
                memcpy(row + 0xc0, colors[position >= 1 && position <= 3 ? position : 0],
                       sizeof colors[0]);
            }
        }
    }
    unsigned char *children = pointer_at(row, 0x48);
    int count = 0;
    if (children) memcpy(&count, children + 12, 4);
    void **items = children ? pointer_at(children, 0x20) : NULL;
    for (int i = 0; items && i < count; ++i)
        update_rank_card(items[i], shown, mode, tier, rank_name, mmr, placement, position, depth + 1);
}

void runtime_online_mode_ranked_menu_update(unsigned char *root, int shown, int mode) {
    if (!root) return;
    unsigned char *table = pointer_at(root, 0x48);
    int count = 0;
    if (table) memcpy(&count, table + 12, 4);
    unsigned char *items = table ? pointer_at(table, 0x20) : NULL;
    if (!items || count < 4) return;
    int tier = 0, mmr_value = 0, placements = -1, position = 0;
    const char *name = runtime_np_get_online_name();
    const int ready = shown && name &&
        runtime_ranked_profile(name, mode, &tier, &mmr_value, &placements, &position);
    char mmr[32] = "", placement[32] = "";
    if (ready) {
        snprintf(mmr, sizeof mmr, "MMR %d", mmr_value);
        if (tier && position > 0)
            snprintf(placement, sizeof placement, "RANK %d", position);
        else if (!tier && placements >= 0 && placements <= 5)
            snprintf(placement, sizeof placement, "PLACEMENT %d/5", 5 - placements);
    }
    update_rank_card(root, shown && ready, mode, ready ? tier : 0,
        ready ? runtime_ranked_tier_name(mode, tier) : "LOADING...",
        ready ? mmr : "", placement, ready ? position : 0, 0);
}

static void ABI lobby_event(unsigned char *self, void *event, void *owner) {
    ensure_default_cup();
    original_lobby_event(self, event, owner);
    refresh_lobby_card(owner);
}

/* Team selection can hide the lobby while mode verification is in flight. */
static int resume_private_map(void) {
    if (!pending_private_map[0]) return 0;
    char map[sizeof pending_private_map]; memcpy(map,pending_private_map,sizeof map);
    load_private_map(map,pending_private_reason);
    if (!pending_private_map[0]) puts("Native private race: pending map transition handled");
    return !pending_private_map[0];
}

/* The lobby's screen is on: its behaviour updated just now. The level's name cannot say it: outside the online mode too,
 * a race that is left comes back to octane_onlinelobby, the menus' backdrop. */
static uint64_t monotonic_ms(void);


/* runtime_online_mode_in_private reads the game's entities, on the game's thread only */

static void ranked_result_sound(unsigned char *project, const char *name) {
    if (!project || !racer_manager || !*racer_manager) return;
    int controller = 1;
    memcpy(&controller, project + 0x44, 4);
    if (!controller) controller = 1;
    int id = controller_player(controller);
    if (id < 0 && controller != 1) id = controller_player(1);
    void *players = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
    void *local = players && id >= 0 ? find_player(players, id) : NULL;
    unsigned char *list = pointer_at(*racer_manager, 0x10);
    int count = list ? *(int *)(list + 12) : 0;
    void **items = list ? pointer_at(list, 0x20) : NULL;
    for (int i = 0; local && items && count <= 8 && i < count; ++i) {
        unsigned char *racer = items[i];
        if (!racer || handle_object((void **)(racer + 0x10)) != local) continue;
        void *kart = handle_object((void **)(racer + 0x20));
        if (!kart) return;
        void *sound = NULL, *callback[2] = {NULL, NULL};
        play_result_sound(kart, name, &sound, callback);
        if (sound) release_result_sound(sound);
        return;
    }
}

static void update_score_card(unsigned char *row, const struct runtime_ranked_result *result,
                              int shown, int ready, int tier, const char *animation, int depth) {
    if (!row || depth > 16) return;
    const char *tag = pointer_at(row, 0x28);
    if (tag && !strncmp(tag, "OCTR_RESULT_", 12)) {
        int visible = shown;
        const char *text = NULL;
        char label[96];
        if (!strncmp(tag, "OCTR_RESULT_ICON_", 17)) {
            int mode = -1, badge = -1;
            sscanf(tag + 17, "%d_%d", &mode, &badge);
            visible = shown && ready && mode == result->mode && badge == tier;
            if (visible && animation) play_named_gui_animation(row, animation);
        } else if (!strncmp(tag, "OCTR_RESULT_FX_", 15)) {
            const int changed = result->ranked && result->tier != result->tier_before;
            const int up = changed ? result->tier > result->tier_before : result->delta > 0;
            visible = shown && result->ready && ranked_score_phase == 2 &&
                      !strcmp(tag, up ? "OCTR_RESULT_FX_UP" : "OCTR_RESULT_FX_DOWN");
        } else if (!strcmp(tag, "OCTR_RESULT_TITLE")) {
            text = result->mode ? "ITEMLESS RANKED" : "NORMAL RANKED";
        } else if (!strcmp(tag, "OCTR_RESULT_TIER")) {
            text = ready ? runtime_ranked_tier_name(result->mode, tier) : "";
        } else if (!strcmp(tag, "OCTR_RESULT_DELTA")) {
            float color[] = {.75f, .84f, .90f, 1};
            if (!result->ready) snprintf(label, sizeof label, "CALCULATING");
            else {
                snprintf(label, sizeof label, "%+d MMR", result->delta);
                if (result->delta) {
                    color[0] = result->delta < 0 ? 1 : .73f;
                    color[1] = result->delta < 0 ? .67f : .96f;
                    color[2] = result->delta < 0 ? .58f : .43f;
                }
            }
            memcpy(row + 0xc0, color, sizeof color);
            text = label;
        } else if (!strcmp(tag, "OCTR_RESULT_MMR")) {
            if (ready && result->ranked) snprintf(label, sizeof label, runtime_text("TOTAL %d MMR"), result->mmr);
            /* Placement reports include the applied delta but no public
             * total. Keep the progress on the smaller line below it. */
            else if (ready) snprintf(label, sizeof label, "%s %d/5",
                                      runtime_text("PLACEMENT RACES"), 5 - result->placements);
            else label[0] = 0;
            text = label;
        }
        hide_placeable(row, !visible);
        const float alpha = visible ? 1.0f : 0.0f;
        memcpy(row + 0xe0, &alpha, sizeof alpha);
        if (visible && text) set_text(row, text);
    }
    unsigned char *children = pointer_at(row, 0x48);
    int count = children ? *(int *)(children + 12) : 0;
    void **items = children ? pointer_at(children, 0x20) : NULL;
    for (int i = 0; items && count <= 512 && i < count; ++i)
        update_score_card(items[i], result, shown, ready, tier, animation, depth + 1);
}

static void refresh_ranked_score(void) {
    if (!ranked_score_project) return;
    unsigned char *project = handle_object(&ranked_score_project);
    unsigned char *root = project ? pointer_at(project, 0x10) : NULL;
    root = runtime_online_mode_content(root);
    if (!root) return;
    struct runtime_ranked_result result = {0};
    const int ranked = runtime_ranked_active();
    const int scored = ranked && runtime_ranked_result_copy(&result);
    result.ready = scored;
    int ready = scored;
    if (ranked && !scored) {
        const char *name = runtime_np_get_online_name();
        ready = name && runtime_ranked_profile(name, result.mode, &result.tier, &result.mmr, &result.placements, NULL);
        result.ranked = result.tier > 0;
    }
    const int shown = ranked && (ranked_score_finished || scored);
    const int changed = scored && result.ranked && result.tier != result.tier_before;
    const uint64_t now = monotonic_ms();
    const char *animation = NULL;
    if (scored && !ranked_score_phase) {
        ranked_score_started = now;
        if (changed) {
            ranked_score_phase = 1;
            animation = "PopUpContentOut";
            ranked_result_sound(project, "UI_GrandPrix_Tier_Scroll_out");
        } else {
            ranked_score_phase = result.delta ? 2 : 3;
            if (ranked_score_phase == 2)
                ranked_result_sound(project, result.delta < 0 ? "UI_GrandPrix_Tier_Scroll_out" :
                                    "UI_GrandPrix_Challenge_Bonus_in");
        }
    } else if (changed && ranked_score_phase == 1 && now - ranked_score_started >= 750) {
        ranked_score_phase = 2;
        animation = "PopUpContentIn";
        ranked_result_sound(project, result.tier > result.tier_before ?
                            "UI_GrandPrix_Reward_Unlock" : "UI_GrandPrix_Tier_Scroll_in");
    } else if (ranked_score_phase == 2 && now - ranked_score_started >= (changed ? 1500u : 750u)) {
        ranked_score_phase = 3;
    }
    const int tier = changed && ranked_score_phase == 1 ? result.tier_before : result.tier;
    update_score_card(root, &result, shown, ready, tier, animation, 0);
}

static void team_lobby_frame(void);

/* Case-insensitive substring test: strcasestr is not in the MinGW C library (Windows build). */
static int contains_nocase(const char *text, const char *word) {
    const size_t n = strlen(word);
    for (; *text; ++text)
        if (!strncasecmp(text, word, n)) return 1;
    return 0;
}

int runtime_online_mode_race_running(void) {
    if (!network_state || !network_race) return 0;
    /* Native state 16 survives Ranked return; its predicate excludes only OnlineLobby. */
    const char *level = rr_current_level();
    if (level && (contains_nocase(level, "octane_startscreen") ||
                  contains_nocase(level, "octane_onlinelobby"))) return 0;
    unsigned char *state = network_state();
    if (!state) return 0;
    int state_id;
    memcpy(&state_id, state + 0x144, sizeof state_id);
    return network_race(state_id);
}
/* ---- Stutter log (27/11: "se traba en el online, cuando emparejas y en la pista") ----
 * Every frame of the game's thread (runtime_replay_tick, the pad read) is timed, and each of the port's own tasks
 * in it (runtime_stutter_note). Online, a frame much longer than the usual ones is told with what the port spent
 * in it and on what; a task over 8 ms is told on its own. The rest of a long frame is the game's own work or a
 * wait (the renderer's "hitch" lines say what the GPU side did). Not during loads (frames over 2 s). */
#include <time.h>
int runtime_net_is_online(void);   /* runtime_net.c (its winsock headers go before windows.h) */
uint64_t runtime_stutter_clock_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}
static struct { const char *name; uint64_t us; } stutter_top[3];
static uint64_t stutter_ours, stutter_last_frame, stutter_told_at;
static double stutter_usual;
static int stutter_frames;
void runtime_stutter_note(const char *what, uint64_t us) {
    stutter_ours += us;
    for (int i = 0; i < 3; ++i) {
        if (!stutter_top[i].name || us > stutter_top[i].us) {
            for (int j = 2; j > i; --j) stutter_top[j] = stutter_top[j - 1];
            stutter_top[i].name = what;
            stutter_top[i].us = us;
            break;
        }
    }
    if (us >= 8000 && runtime_net_is_online())
        printf("Stutter: %s took %.1f ms on the game's thread\n", what, us / 1000.0);
}

/* Where the game's thread is during a long frame (27/11: the port's tasks were 0 ms in every long frame, so the
 * time goes to the game itself or to a wait). Windows: a thread looks at it each 5 ms; once a frame has lasted
 * 70 ms it stops the game's thread for a moment (no allocation while it is stopped), takes its instruction
 * pointer, its native call chain (unwind tables: our HLE, drivers, Windows) and the guest code addresses on its
 * stack, and lets it go. The long frame's line then tells up to 4 such looks, and how much CPU the thread used
 * in that frame (near the frame's length: it was working; near 0: it was waiting). */
static unsigned char *stutter_image;
static size_t stutter_image_bytes;
static uint64_t stutter_cpu_at;
#ifdef _WIN32
#define STUTTER_LOOKS 4
#define STUTTER_CHAIN 10
#define STUTTER_GUEST 6
typedef struct {
    volatile uint64_t beat;   /* the frame start it belongs to (written last) */
    uint32_t at_ms;
    int chain_n, guest_n;
    uintptr_t chain[STUTTER_CHAIN];
    uintptr_t guest[STUTTER_GUEST];
} StutterLook;
static StutterLook stutter_looks[STUTTER_LOOKS];
static HANDLE volatile stutter_thread;   /* the thread that reads the pad now (it changes after the start) */
static volatile uint64_t stutter_beat;
static void stutter_all_threads(uint64_t beat_age_ms);
static DWORD WINAPI stutter_watch(LPVOID unused) {
    (void)unused;
    uint64_t looked_beat = 0, looked_at = 0;
    int looks = 0, told_suspend = 0, told_context = 0, told_first = 0;
    printf("Stutter watch: on, looking at thread %lu\n", (unsigned long)GetThreadId(stutter_thread));
    for (;;) {
        Sleep(5);
        const uint64_t beat = stutter_beat, now = runtime_stutter_clock_us();
        if (!beat || now < beat || now - beat < 70000 || now - beat > 2000000) continue;
        if (beat != looked_beat) { looked_beat = beat; looks = 0; looked_at = 0; }
        if (looks >= STUTTER_LOOKS || (looked_at && now - looked_at < 35000)) continue;
        StutterLook *look = &stutter_looks[looks];
        HANDLE const watched = stutter_thread;
        if (SuspendThread(watched) == (DWORD)-1) {
            if (!told_suspend++) printf("Stutter watch: could not stop the game's thread (error %lu)\n", GetLastError());
            continue;
        }
        CONTEXT c;
        memset(&c, 0, sizeof c);
        c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        int got_context = GetThreadContext(watched, &c) != 0;
        int chain_n = 0, guest_n = 0;
        if (got_context) {
            CONTEXT walk = c;
            for (; chain_n < STUTTER_CHAIN && walk.Rip; ) {
                look->chain[chain_n++] = (uintptr_t)walk.Rip;
                if (stutter_image && walk.Rip - (uintptr_t)stutter_image < stutter_image_bytes) break; /* guest */
                DWORD64 base = 0;
                PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(walk.Rip, &base, NULL);
                if (!f) break;
                PVOID data = NULL;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, walk.Rip, f, &walk, &data, &establisher, NULL);
            }
            uintptr_t stack[384];
            SIZE_T read = 0;
            ReadProcessMemory(GetCurrentProcess(), (void *)(uintptr_t)c.Rsp, stack, sizeof stack, &read);
            for (SIZE_T i = 0; i < read / sizeof stack[0] && guest_n < STUTTER_GUEST; ++i)
                if (stutter_image && stack[i] - (uintptr_t)stutter_image < stutter_image_bytes &&
                    stack[i] > (uintptr_t)stutter_image + 0x80)
                    look->guest[guest_n++] = stack[i];
        }
        const DWORD context_error = got_context ? 0 : GetLastError();
        ResumeThread(watched);
        if (!got_context) {
            if (!told_context++) printf("Stutter watch: could not read the game's thread (error %lu)\n", context_error);
            continue;
        }
        if (!told_first++) printf("Stutter watch: first look, %d native frames, %d game addresses\n", chain_n, guest_n);
        look->chain_n = chain_n;
        look->guest_n = guest_n;
        look->at_ms = (uint32_t)((now - beat) / 1000);
        MemoryBarrier();
        look->beat = beat;
        ++looks;
        looked_at = now;
        if (looks == 1) stutter_all_threads((now - beat) / 1000);
    }
    return 0;
}
static void stutter_where(char *out, size_t size, uintptr_t address) {
    HMODULE module = NULL;
    char name[MAX_PATH] = "?";
    if (stutter_image && address - (uintptr_t)stutter_image < stutter_image_bytes) {
        snprintf(out, size, "game 0x%" PRIxPTR, address - (uintptr_t)stutter_image);
        return;
    }
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)address, &module) && module) {
        GetModuleFileNameA(module, name, sizeof name);
        const char *base = strrchr(name, '\\');
        snprintf(out, size, "%s+0x%" PRIxPTR, base ? base + 1 : name, address - (uintptr_t)module);
        return;
    }
    snprintf(out, size, "%p", (void *)address);
}
/* Every thread at a long frame (27/11: the game's thread waits in its own event at 0x14d42f0 for another of
 * its threads; which one, and what that one waits on, is the question). For the first 10 long frames: each
 * thread's CPU cycles over 30 ms, then, one at a time and for a moment each, where it is: the instruction,
 * our code's return addresses and the game's on its stack (copied while it is stopped; read after). */
#include <tlhelp32.h>
#define STUTTER_THREADS 160
static void stutter_all_threads(uint64_t beat_age_ms) {
    static int told;
    if (told >= 10) return;
    ++told;
    static HANDLE h[STUTTER_THREADS];
    static DWORD tid[STUTTER_THREADS];
    static ULONG64 c0[STUTTER_THREADS], c1[STUTTER_THREADS];
    static uintptr_t rip[STUTTER_THREADS];
    static uintptr_t stack[STUTTER_THREADS][256];
    static SIZE_T stack_got[STUTTER_THREADS];
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    int n = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 e;
    e.dwSize = sizeof e;
    for (BOOL ok = Thread32First(snap, &e); ok && n < STUTTER_THREADS; ok = Thread32Next(snap, &e)) {
        if (e.th32OwnerProcessID != pid || e.th32ThreadID == self) continue;
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                              e.th32ThreadID);
        if (!t) continue;
        h[n] = t;
        tid[n] = e.th32ThreadID;
        c0[n] = 0;
        QueryThreadCycleTime(t, &c0[n]);
        ++n;
    }
    CloseHandle(snap);
    Sleep(30);
    for (int i = 0; i < n; ++i) {
        c1[i] = c0[i];
        QueryThreadCycleTime(h[i], &c1[i]);
        rip[i] = 0;
        stack_got[i] = 0;
        if (SuspendThread(h[i]) == (DWORD)-1) continue;
        CONTEXT c;
        memset(&c, 0, sizeof c);
        c.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(h[i], &c)) {
            rip[i] = (uintptr_t)c.Rip;
            ReadProcessMemory(GetCurrentProcess(), (void *)(uintptr_t)c.Rsp, stack[i], sizeof stack[i], &stack_got[i]);
        }
        ResumeThread(h[i]);
    }
    /* our exe's range */
    const uintptr_t exe = (uintptr_t)GetModuleHandleA(NULL);
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(exe + ((const IMAGE_DOS_HEADER *)exe)->e_lfanew);
    const uintptr_t exe_bytes = nt->OptionalHeader.SizeOfImage;
    printf("Stutter threads: %d threads, %llu ms into the long frame (CPU in Mcycles over 30 ms; ours = "
           "sacredfire.exe offsets, game = guest offsets)\n", n, (unsigned long long)beat_age_ms);
    for (int i = 0; i < n; ++i) {
        char name[80] = "";
        typedef HRESULT (WINAPI *GetDescription)(HANDLE, PWSTR *);
        static GetDescription get_description;
        if (!get_description)
            get_description = (GetDescription)(void (*)(void))GetProcAddress(GetModuleHandleA("kernel32.dll"),
                                                                              "GetThreadDescription");
        PWSTR d = NULL;
        if (get_description && SUCCEEDED(get_description(h[i], &d)) && d && *d)
            WideCharToMultiByte(CP_UTF8, 0, d, -1, name, sizeof name, NULL, NULL);
        if (d) LocalFree(d);
        char where[MAX_PATH + 32] = "?";
        if (rip[i]) stutter_where(where, sizeof where, rip[i]);
        char line[700];
        size_t used = (size_t)snprintf(line, sizeof line, "Stutter threads:   %lu %s%s cpu %.1f at %s;",
                                       (unsigned long)tid[i], name[0] ? name : "(no name)",
                                       tid[i] == GetThreadId(stutter_thread) ? " [pad read]" : "",
                                       (double)(c1[i] - c0[i]) / 1e6, where);
        int ours = 0, game = 0;
        for (SIZE_T k = 0; k < stack_got[i] / sizeof(uintptr_t) && used < sizeof line - 40; ++k) {
            const uintptr_t v = stack[i][k];
            if (v - exe > 0x1000 && v - exe < exe_bytes && ours < 5) {
                used += (size_t)snprintf(line + used, sizeof line - used, " ours+0x%" PRIxPTR, v - exe);
                ++ours;
            } else if (stutter_image && v - (uintptr_t)stutter_image < stutter_image_bytes &&
                       v > (uintptr_t)stutter_image + 0x80 && game < 4) {
                used += (size_t)snprintf(line + used, sizeof line - used, " game+0x%" PRIxPTR,
                                         v - (uintptr_t)stutter_image);
                ++game;
            }
        }
        printf("%s\n", line);
        CloseHandle(h[i]);
    }
}
static DWORD stutter_tid;
static uint64_t stutter_thread_cpu_us(void) {
    FILETIME a, b, k, u;
    if (!stutter_thread) return 0;
    if (!GetThreadTimes(stutter_thread, &a, &b, &k, &u)) {
        static int told;
        if (!told++) printf("Stutter watch: no CPU time for the game's thread (error %lu)\n", GetLastError());
        return 0;
    }
    const uint64_t kernel = ((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime;
    const uint64_t user = ((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime;
    return (kernel + user) / 10;
}
/* The game's thread, once: the watcher starts (online only). */
static void stutter_watch_start(void) {
    static int tried;
    if (tried || !runtime_net_is_online()) return;
    tried = 1;
    stutter_tid = GetCurrentThreadId();
    stutter_thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                                stutter_tid);
    if (!stutter_thread) {
        printf("Stutter watch: could not open the game's thread %lu (error %lu)\n", (unsigned long)stutter_tid,
               GetLastError());
        return;
    }
    HANDLE t = CreateThread(NULL, 256 * 1024, stutter_watch, NULL, 0, NULL);
    if (t) CloseHandle(t);
    else printf("Stutter watch: could not start (error %lu)\n", GetLastError());
}
/* The game reads the pad on its start thread first and on its main loop's thread after (27/11 log): the
 * watcher follows it. The old handle stays open (the watcher may hold it this moment); it happens once or twice. */
static int stutter_rebase;
static void stutter_follow(void) {
    if (!stutter_thread || GetCurrentThreadId() == stutter_tid) return;
    const DWORD tid = GetCurrentThreadId();
    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    static int told;
    if (told++ < 4)
        printf("Stutter watch: the pad read moved from thread %lu to %lu%s\n", (unsigned long)stutter_tid,
               (unsigned long)tid, h ? ", following it" : " (could not open it)");
    stutter_tid = tid;   /* a failed open is not tried again each frame */
    if (h) {
        stutter_thread = h;
        stutter_rebase = 1;
    }
}
/* Each 10 s online: frames and the game thread's CPU time (the measures work). */
static void stutter_check(uint64_t now, uint64_t cpu) {
    static uint64_t since, cpu_since;
    static unsigned frames;
    if (!stutter_thread) return;
    if (stutter_rebase) since = 0;
    ++frames;
    if (!since) { since = now; cpu_since = cpu; frames = 0; return; }
    if (now - since < 10000000) return;
    printf("Stutter check: %u frames in %.1f s, the game's thread used %.0f ms of CPU\n", frames,
           (now - since) / 1e6, (cpu - cpu_since) / 1000.0);
    since = now;
    cpu_since = cpu;
    frames = 0;
}
/* The looks taken in the frame that began at beat, and the thread's CPU time in it. */
static void stutter_tell_looks(uint64_t beat, double gap, uint64_t cpu_us) {
    if (stutter_thread) printf("Stutter:   the game's thread used %.0f ms of CPU in those %.0f ms\n", cpu_us / 1000.0, gap);
    for (int i = 0; i < STUTTER_LOOKS; ++i) {
        StutterLook *look = &stutter_looks[i];
        if (look->beat != beat) continue;
        char line[900];
        size_t used = (size_t)snprintf(line, sizeof line, "Stutter:   at %u ms:", look->at_ms);
        for (int j = 0; j < look->chain_n && used < sizeof line - 80; ++j) {
            char where[MAX_PATH + 32];
            stutter_where(where, sizeof where, look->chain[j]);
            used += (size_t)snprintf(line + used, sizeof line - used, "%s%s", j ? " < " : " ", where);
        }
        if (look->guest_n) used += (size_t)snprintf(line + used, sizeof line - used, "; game callers");
        for (int j = 0; j < look->guest_n && used < sizeof line - 24; ++j)
            used += (size_t)snprintf(line + used, sizeof line - used, " 0x%" PRIxPTR,
                                     look->guest[j] - (uintptr_t)stutter_image);
        printf("%s\n", line);
    }
}
#else
static int stutter_rebase;
static void stutter_follow(void) {}
static void stutter_check(uint64_t now, uint64_t cpu) { (void)now; (void)cpu; }
static void stutter_watch_start(void) {}
static uint64_t stutter_thread_cpu_us(void) { return 0; }
static void stutter_tell_looks(uint64_t beat, double gap, uint64_t cpu_us) { (void)beat; (void)gap; (void)cpu_us; }
#endif
/* At the start of each frame: the frame before it, told when it was long. */
void runtime_stutter_frame(const char *where) {
    const uint64_t now = runtime_stutter_clock_us();
    stutter_watch_start();
    stutter_follow();
    const uint64_t cpu = stutter_thread_cpu_us();
    stutter_check(now, cpu);
    if (stutter_rebase) {   /* a new thread: its CPU time starts from here */
        stutter_rebase = 0;
        stutter_cpu_at = cpu;
    }
    if (stutter_last_frame) {
        const double gap = (double)(now - stutter_last_frame) / 1000.0;
        if (gap < 2000.0) {
            if (stutter_frames >= 30 && gap > 45.0 && gap > stutter_usual * 1.8 && runtime_net_is_online() &&
                now - stutter_told_at > 200000) {
                stutter_told_at = now;
                char parts[160] = "";
                size_t used = 0;
                for (int i = 0; i < 3 && stutter_top[i].name && stutter_top[i].us >= 500; ++i)
                    used += (size_t)snprintf(parts + used, sizeof parts - used, "%s%s %.1f ms", used ? ", " : ": ",
                                             stutter_top[i].name, stutter_top[i].us / 1000.0);
                printf("Stutter: a frame of %.0f ms (usual %.0f) %s; the port's tasks %.1f ms%s; the rest is the "
                       "game's own work or a wait\n", gap, stutter_usual, where, stutter_ours / 1000.0, parts);
                stutter_tell_looks(stutter_last_frame, gap, cpu - stutter_cpu_at);
            }
            stutter_usual = stutter_frames ? stutter_usual * 0.95 + gap * 0.05 : gap;
            if (stutter_frames < 1000) ++stutter_frames;
        }
    }
    stutter_last_frame = now;
    stutter_cpu_at = cpu;
#ifdef _WIN32
    stutter_beat = now;
#endif
    stutter_ours = 0;
    memset(stutter_top, 0, sizeof stutter_top);
}
#define TIMED(name, call) do { const uint64_t t0_ = runtime_stutter_clock_us(); call; \
    runtime_stutter_note(name, runtime_stutter_clock_us() - t0_); } while (0)

/* The online lobby's karts (the menus' backdrop): now and then one falls through the floor (01/12, the user: on
 * entering online or back from a race, at random; not seen before). Each racer's kart is watched there: its first
 * place, the place it comes to rest, and a fall of 8 units below that (z is up: the game's gravity, see
 * runtime_race_options.c kart_motion) is logged with the time since the lobby loaded and put back at that place,
 * still, 5 times at most per kart (the backdrop only: no race runs there). A kart moved by the game (a jump of 3
 * units in a frame, a new slot) starts over. */
typedef void (ABI *LobbyKartRead)(float *, void *);
typedef void (ABI *LobbyKartWrite)(void *, const float *);
static LobbyKartRead lobby_kart_position;      /* 0x3dc720 */
static LobbyKartWrite lobby_kart_place, lobby_kart_velocity;   /* 0x3dc8e0, 0xbb5060 */
static struct LobbyKart {
    void *kart;
    float first[3], rest[3], last[3];
    int resting, still_frames, rescues, given_up;
    /* the height of its first place in this lobby, kept when the game moves it: the lobby's floor is level, and the
     * game's move to its slot (2674, 7782) came with the height it had fallen to (02/12: -94, -270; -35 rested fine
     * at -30), so the put-backs at that height fell again 5 times and the kart was gone */
    float ground;
    int has_ground;
} lobby_karts[8];
static uint64_t lobby_kart_since;

static void lobby_kart_guard(void) {
    const char *level = rr_current_level();
    const int lobby = level && !strcasecmp(level, "octane/octane_onlinelobby/octane_onlinelobby") &&
                      !runtime_level_loading();
    if (!lobby || !lobby_kart_position || !lobby_kart_place || !lobby_kart_velocity || !racer_manager || !*racer_manager) {
        if (lobby_kart_since) memset(lobby_karts, 0, sizeof lobby_karts);
        lobby_kart_since = 0;
        return;
    }
    const uint64_t now = monotonic_ms();
    if (!lobby_kart_since) lobby_kart_since = now;
    unsigned char *list = pointer_at(*racer_manager, 0x10);
    const int count = list ? *(int *)(list + 12) : 0;
    void **items = list ? pointer_at(list, 0x20) : NULL;
    for (int i = 0; i < 8; ++i) {
        struct LobbyKart *k = &lobby_karts[i];
        unsigned char *racer = items && count <= 8 && i < count ? items[i] : NULL;
        void *kart = racer ? handle_object((void **)(racer + 0x20)) : NULL;
        if (kart != k->kart) { memset(k, 0, sizeof *k); k->kart = kart; }
        if (!kart || k->given_up) continue;
        float p[3];
        lobby_kart_position(p, kart);
        if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2])) continue;
        if (!k->still_frames && !k->resting && !k->first[0] && !k->first[1] && !k->first[2]) {
            memcpy(k->first, p, sizeof p);
            memcpy(k->last, p, sizeof p);
            k->still_frames = 1;
            k->ground = p[2];
            k->has_ground = 1;
            printf("Lobby kart %d: first at %.2f %.2f %.2f, %llu ms after the lobby loaded\n", i, (double)p[0],
                   (double)p[1], (double)p[2], (unsigned long long)(now - lobby_kart_since));
            continue;
        }
        const float dx = p[0] - k->last[0], dy = p[1] - k->last[1], dz = p[2] - k->last[2];
        if (dx * dx + dy * dy + (dz > 0 ? dz * dz : 0) > 9.f) {   /* moved by the game: a new place */
            const float ground = k->ground;
            const int has_ground = k->has_ground;
            memset(k, 0, sizeof *k);
            k->kart = kart;
            k->ground = ground;
            k->has_ground = has_ground;
            printf("Lobby kart %d: moved by the game to %.2f %.2f %.2f\n", i, (double)p[0], (double)p[1], (double)p[2]);
            if (has_ground && p[2] < ground - 8.f) {   /* below the floor already: at the floor's height there */
                static const float still[3] = {0, 0, 0};
                p[2] = ground + 0.5f;
                lobby_kart_place(kart, p);
                lobby_kart_velocity(kart, still);
                printf("Lobby kart %d: that is below the lobby's floor (first place at z %.2f): put at z %.2f\n", i,
                       (double)ground, (double)p[2]);
            }
            memcpy(k->first, p, sizeof p);
            memcpy(k->last, p, sizeof p);
            k->still_frames = 1;
            continue;
        }
        memcpy(k->last, p, sizeof p);
        if (fabsf(dz) < 0.002f) {
            if (++k->still_frames >= 20 && !k->resting) {
                k->resting = 1;
                memcpy(k->rest, p, sizeof p);
                printf("Lobby kart %d: at rest at %.2f %.2f %.2f (%.2f below its first place)\n", i, (double)p[0],
                       (double)p[1], (double)p[2], (double)(k->first[2] - p[2]));
            }
        } else {
            k->still_frames = 1;
        }
        const float *home = k->resting ? k->rest : k->first;
        if (p[2] < home[2] - 8.f) {
            static const float still[3] = {0, 0, 0};
            /* never below the lobby's floor: a home under it (a move that came with a fallen height) falls again */
            const float back_z = k->has_ground && home[2] < k->ground - 8.f ? k->ground + 0.5f : home[2] + 0.5f;
            const float back[3] = {home[0], home[1], back_z};
            ++k->rescues;
            printf("Lobby kart %d: FELL to z %.2f (%s %.2f), %llu ms after the lobby loaded; put back (%d/5)\n", i,
                   (double)p[2], k->resting ? "rested at" : "first at", (double)home[2],
                   (unsigned long long)(now - lobby_kart_since), k->rescues);
            lobby_kart_place(kart, back);
            lobby_kart_velocity(kart, still);
            memcpy(k->last, back, sizeof back);
            k->still_frames = 1;
            if (k->rescues >= 5) {
                k->given_up = 1;
                printf("Lobby kart %d: fell 5 times, left as it is\n", i);
            }
        }
    }
}

static void leaderboards_legend(void);
static void recovery_tick(void);
void runtime_online_mode_note_frame(void) {
    recovery_tick();
    TIMED("lobby karts", lobby_kart_guard());
    TIMED("ranked intro", ranked_intro_skip());
    TIMED("team lobby", team_lobby_frame());
    if (runtime_online_mode_race_running()) {
        TIMED("race identity", snapshot_race_identity());
        trace_uncounted_laps();
        TIMED("party server", runtime_party_server_tick());
    }
    if (pending_driver) publish_pending_split();
    TIMED("host handoff / race host", runtime_public_itemless_poll_race_host());
    TIMED("ranked request", runtime_public_itemless_poll_ranked_request());
    TIMED("online startup", startup_update());
    TIMED("online reset", apply_pending_online_reset());
    TIMED("ranked score", refresh_ranked_score());
    if (leaderboards_project) leaderboards_legend();
    if (hof_project) {
        unsigned char *project = handle_object(&hof_project);
        if (runtime_hof_active() && project) {
            void *root = pointer_at(project, 0x10);
            runtime_hof_update(runtime_online_mode_content(root), project);
            unsigned char *focused = pointer_at(project, 0x50);
            const char *tag = focused ? pointer_at(focused, 0x28) : NULL;
            int in_list = tag && !strncmp(tag, "OCTR_HOF_ROW_", 13);
            if (in_list != hof_legend_list) runtime_online_mode_hof_legend(project);
        } else {
            assign_handle((unsigned char *)&hof_project, NULL);
            hof_legend_list = -1;
        }
    }
    __atomic_store_n(&room_on, runtime_online_mode_in_private(), __ATOMIC_RELAXED);
    __atomic_store_n(&public_on, runtime_public_match_active() && runtime_online_mode_lobby_open(), __ATOMIC_RELAXED);
}
int runtime_online_mode_room_on(void) { return __atomic_load_n(&room_on, __ATOMIC_RELAXED); }
int runtime_online_mode_public_on(void) { return __atomic_load_n(&public_on, __ATOMIC_RELAXED); }

int runtime_online_mode_lobby_open(void) {
    const uint64_t at = __atomic_load_n(&lobby_updated_ms, __ATOMIC_RELAXED);
    return at && monotonic_ms() - at < 1000;
}

/* The online menu's RANKED Mode Select screen ("go to lobby", Game Mode, the ranked badge) is on screen: its Game Mode
 * selector updates every frame while it shows (the overlay's Ranked rules notice shows only there). */
/* The mode chosen in the mode select (0 Normal, 1 Itemless, 2 Battle...): the background Ranked search's. */
int runtime_online_mode_mode_select_index(void) { return selector_mode_index; }

int runtime_online_mode_select_screen(void) {
    const uint64_t at = __atomic_load_n(&mode_select_updated_ms, __ATOMIC_RELAXED);
    return mode_select_active && at && monotonic_ms() - at < 300 && runtime_ranked_selected();   /* Ranked only */
}

/* ---- The room's members by team ----------------------------------------------------------------
 * In a private room set to 2 or 4 teams the game's "Lobby members" list (ui/Octane_LobbyMembers:
 * Root_placeable > List_MemberList) is one flat list: the team shows only on the team screen. While
 * the list is on screen, it is hidden and the overlay draws the members grouped by team in its
 * place (runtime_online_team_lobby). Read on the game's thread every frame; the overlay reads a
 * copy under a sequence counter. CPlayer: +0x68 name, +0xe4 _arenaTeamIndex, +0xe9 _isLobbyReady. */
static unsigned char *meta_image;   /* the game's image, for igGuiPlaceable's field offsets */
static TeamLobbyMember team_lobby_rows[8];
static int team_lobby_count, team_lobby_teams;
static unsigned team_lobby_seq;      /* odd while written */
#define MEMBER_ROWS 16
static struct { unsigned char *row; uint64_t seen; int clear; } member_rows[MEMBER_ROWS];   /* the game's rows */
static uint64_t member_rows_shown_ms;   /* a row was on screen (its list and screen shown) */
static int member_rows_clear;           /* the list by team is drawn: the game's rows see-through */

/* igGuiPlaceable::_alpha's offset, from the game's own field metadata: in the igMetaField objects the
 * offset sits where _position's says 0x60 and _color's 0xc0. 0 when not found (alpha then not read). */
static int placeable_alpha_offset(void) {
    static int offset = -1;
    if (offset >= 0) return offset;
    offset = 0;
    if (!meta_image) return 0;
    unsigned char *position = pointer_at(meta_image, 0x2a20b88), *color = pointer_at(meta_image, 0x2a20c18),
                  *alpha = pointer_at(meta_image, 0x2a20c28);
    if (!position || !color || !alpha) { offset = -1; return 0; }   /* not registered yet: ask again later */
    for (int at = 8; at < 64; at += 2) {
        uint16_t p, c, a;
        memcpy(&p, position + at, 2); memcpy(&c, color + at, 2); memcpy(&a, alpha + at, 2);
        if (p == 0x60 && c == 0xc0 && a > 0x60 && a < 0x200) { offset = a; break; }
    }
    printf("Team lobby: igGuiPlaceable _alpha at +0x%x\n", offset);
    return offset;
}

static unsigned char *find_placeable(unsigned char *placeable, const char *name, int depth) {
    if (!placeable || depth > 12) return NULL;
    const char *own = pointer_at(placeable, 0x28);
    if (own && (uintptr_t)own > 0x10000 && !strcmp(own, name)) return placeable;
    void *handle = pointer_at(placeable, 0x38);
    if ((uintptr_t)handle >= 0x10000) {
        unsigned flags;
        memcpy(&flags, handle, 4);
        unsigned char *composition = flags & 0x30000000 ? NULL : pointer_at(handle, 0x28);
        if (composition && pointer_at(composition, 0) == composition_vtable) {
            unsigned char *found = find_placeable(pointer_at(composition, 0x20), name, depth + 1);
            if (found) return found;
        }
    }
    unsigned char *list = pointer_at(placeable, 0x48);
    if (!list) return NULL;
    uint32_t count;
    memcpy(&count, list + 0x0c, 4);
    unsigned char **items = (unsigned char **)pointer_at(list, 0x20);
    for (uint32_t i = 0; items && count <= 256 && i < count; ++i) {
        unsigned char *found = find_placeable(items[i], name, depth + 1);
        if (found) return found;
    }
    return NULL;
}

/* On screen: no hidden bit and some alpha, from the list's parent up (the list itself is hidden here). */
static int placeable_shown(unsigned char *placeable, unsigned char *top) {
    const int alpha_at = placeable_alpha_offset();
    float alpha = 1.0f;
    for (int depth = 0; placeable && depth < 16; ++depth) {
        unsigned flags;
        memcpy(&flags, placeable + 12, 4);
        if (flags & 0x400) return 0;
        if (alpha_at) {
            float own;
            memcpy(&own, placeable + alpha_at, 4);
            if (own >= 0.0f && own <= 1.0f) alpha *= own;
        }
        if (placeable == top) break;
        placeable = pointer_at(placeable, 0x40);
    }
    if (top) {
        unsigned flags;
        memcpy(&flags, top + 12, 4);
        if (flags & 0x400) return 0;
    }
    return alpha > 0.05f;
}

/* member_update, every frame for each of the game's member rows: self +0x10 the name, its parent the row. */
static void team_lobby_row(unsigned char *self) {
    unsigned char *name = self ? pointer_at(self, 0x10) : NULL;
    unsigned char *row = name ? pointer_at(name, 0x40) : NULL;
    if (!row) return;
    const uint64_t now = monotonic_ms();
    int slot = -1, free_slot = -1;
    for (int i = 0; i < MEMBER_ROWS; ++i) {
        if (member_rows[i].row == row) slot = i;
        else if (!member_rows[i].row && free_slot < 0) free_slot = i;
    }
    if (slot < 0) {
        if (free_slot < 0) return;
        slot = free_slot;
        member_rows[slot].row = row;
        member_rows[slot].clear = 0;
    }
    member_rows[slot].seen = now;
    if (placeable_shown(pointer_at(row, 0x40), NULL)) member_rows_shown_ms = now;
    /* see-through while the list by team is drawn, back when not: only here, while the game updates this row (a row
     * of a list rebuilt when a player joins is freed at once; written later, its memory may be another object's) */
    const int alpha_at = placeable_alpha_offset();
    if (member_rows_clear) {
        if (alpha_at) {
            float a;
            memcpy(&a, row + alpha_at, 4);
            if (a != 0.0f) { const float zero = 0.0f; memcpy(row + alpha_at, &zero, 4); }
        } else if (!member_rows[slot].clear) {
            hide_placeable(row, 1);
        }
        member_rows[slot].clear = 1;
    } else if (member_rows[slot].clear) {
        if (alpha_at) { const float one = 1.0f; memcpy(row + alpha_at, &one, 4); }
        else hide_placeable(row, 0);
        member_rows[slot].clear = 0;
    }
}

static void team_lobby_publish(const TeamLobbyMember *rows, int count, int teams) {
    __atomic_add_fetch(&team_lobby_seq, 1, __ATOMIC_SEQ_CST);
    memcpy(team_lobby_rows, rows, sizeof team_lobby_rows);
    team_lobby_count = count;
    team_lobby_teams = teams;
    __atomic_add_fetch(&team_lobby_seq, 1, __ATOMIC_SEQ_CST);
}

/* ---- The local player's team, picked in the room (the in-game menu's Room tab) -----------------
 * The game sets a team only on the host: 0xbf36c0(player, team) writes CPlayer +0xe4 and tells the
 * others. A guest asks for it the way the team screen does (9c4780 -> 9c4cc0): its own +0xe4 set,
 * then a message (0x16) with the team and a cap the host checks (9c5790). The host deals out the
 * teams again when the team count changes (0xbf32d0, round robin): the pick is asked for again
 * while the room lasts, until the team screen opens (there the player changes it). */
typedef void *(ABI *NoArgPointer)(void);
typedef void (ABI *SetTeam)(void *, int);
typedef void (ABI *AskTeam)(void *, void *);
static NoArgPointer net_session_info;  /* 0x3e2430: +0x28 -> +0xc 1 on the host */
static SetTeam set_player_team;        /* 0xbf36c0 */
static AskTeam ask_player_team;        /* 0x9c4cc0 (selector: only its +0x80 cap is read, player) */
static void **online_session;          /* 0x2acc7b0, NULL offline */
typedef void (ABI *CloseGuiProject)(void *, const char *, int, void *);
static CloseGuiProject close_gui_project;   /* 0x97e200(manager, name, 0, project): the game closing a screen */
static int team_wanted = -1;           /* from the menu (any thread) */
static int team_asked = -1, team_asks;
static uint64_t team_asked_ms;

void runtime_online_team_request(int team) {
    __atomic_store_n(&team_wanted, team, __ATOMIC_RELAXED);
    printf("Team lobby: the player picks team %d\n", team);
}
int runtime_online_team_requested(void) { return __atomic_load_n(&team_wanted, __ATOMIC_RELAXED); }

/* In a private room now: its own menu (OCTR_PRIVATE_LOBBY, lobby_update) on screen lately, or its team screen. The
 * online menus after leaving keep the game's session, its private flag and the members list, so none of them says it. */
static int in_online_room(void) {
    /* the private room's menu was the last lobby menu updated, and a lobby menu is on screen (its update is not every
     * frame: a time window alone lost the room now and then) */
    const uint64_t menu_at = private_lobby_ms;
    const int on = private_team_selector_active || (private_lobby_last == 1 && runtime_online_mode_lobby_open()) ||
                   (menu_at && monotonic_ms() - menu_at < 1500);
    static int seen = -1;
    if (on != seen) {
        seen = on;
        printf("Team lobby: online session %s\n", on ? "on" : "off (no teams list)");
    }
    return on;
}

static int room_host(void) {
    if (!online_session || !*online_session) return 1;
    unsigned char *info = net_session_info ? net_session_info() : NULL;
    unsigned char *state = info ? pointer_at(info, 0x28) : NULL;
    return state && state[0xc];
}

static void apply_team_pick(int teams) {
    int wanted = __atomic_load_n(&team_wanted, __ATOMIC_RELAXED);
    if (wanted < 0 || !set_player_team || !ask_player_team) return;
    if (wanted >= teams) {   /* fewer teams now */
        __atomic_store_n(&team_wanted, -1, __ATOMIC_RELAXED);
        team_asked = -1;
        return;
    }
    void *list = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
    unsigned char *player = list ? find_player(list, controller_player(1)) : NULL;
    if (!player) return;
    int team;
    memcpy(&team, player + 0xe4, 4);
    /* the team screen opened: the pick once more if the start dealt the teams again, then the screen is in charge */
    const int last = private_team_selector_active;
    if (last) {
        __atomic_store_n(&team_wanted, -1, __ATOMIC_RELAXED);
        team_asked = -1;
        if (team == wanted) return;
        printf("Team lobby: the team screen opened with the player in team %d, picked %d: asked once more\n", team, wanted);
    }
    if (team == wanted) { team_asks = 0; return; }   /* kept, to be asked again after a new deal */
    const uint64_t now = monotonic_ms();
    if (!last && team_asked == wanted && now - team_asked_ms < 1500) return;
    if (team_asked != wanted) team_asks = 0;
    if (++team_asks > 4) {   /* the host keeps saying no (that team is full) */
        printf("Team lobby: team %d refused, the player stays in team %d\n", wanted, team);
        __atomic_store_n(&team_wanted, -1, __ATOMIC_RELAXED);
        team_asked = -1;
        return;
    }
    team_asked = wanted;
    team_asked_ms = now;
    if (room_host()) {
        printf("Team lobby: host, player team %d -> %d\n", team, wanted);
        set_player_team(player, wanted);
    } else if (!getenv("BB_TEAM_GUEST_ASK")) {
        /* a guest's pick is the team screen's own request (its timer asks the host); asking again from here with a
         * stand-in screen was the one thing only guests did when their game stopped: off */
        __atomic_store_n(&team_wanted, -1, __ATOMIC_RELAXED);
        team_asked = -1;
        return;
    } else {
        unsigned char selector[0x100];
        memset(selector, 0, sizeof selector);
        const int cap = 9 - teams;   /* as the team screen's cap here: any team the others leave a member in */
        memcpy(selector + 0x80, &cap, 4);
        printf("Team lobby: guest, asking the host for team %d (now %d)\n", wanted, team);
        memcpy(player + 0xe4, &wanted, 4);
        ask_player_team(selector, player);
    }
}

/* ---- Team colors, picked on the team screen ------------------------------------------------------
 * Each team has a color from this palette (by default blue, red, green, yellow, as the game). On the
 * team screen, up / down changes the color of the player's own team. The pick travels in the player's
 * replicated CPlayer _mapVoteIndex (+0x70: private rooms have no map vote; in a race the leaders
 * list's item routine uses it, so it is written only in the room): -(0x10000 + seq * 16 + color).
 * A team's color is its members' pick with the highest seq (a new pick is one more than the team's),
 * the lower color on a tie; a color two teams want stays with the first, the other takes its own
 * default or the first free one. Resolved the same way on every machine, kept for the race. */
static const unsigned char team_palette[16][3] = {
    {26, 140, 255}, {235, 40, 32}, {40, 200, 80}, {245, 205, 30}, {255, 135, 20}, {140, 60, 220},
    {255, 90, 170}, {30, 220, 230}, {240, 240, 240}, {40, 40, 48}, {130, 80, 40}, {170, 240, 40},
    {130, 20, 50}, {215, 170, 40}, {165, 175, 190}, {20, 160, 140}};
static const char *const team_palette_es[16] = {"AZUL", "ROJO", "VERDE", "AMARILLO", "NARANJA", "MORADO", "ROSA", "CIAN",
                                                 "BLANCO", "NEGRO", "CAF\xc3\x89", "LIMA", "VINO", "DORADO", "PLATA", "TURQUESA"};
static const char *const team_palette_en[16] = {"BLUE", "RED", "GREEN", "YELLOW", "ORANGE", "PURPLE", "PINK", "CYAN",
                                                 "WHITE", "BLACK", "BROWN", "LIME", "WINE", "GOLD", "SILVER", "TEAL"};
static int team_colors[4] = {0, 1, 2, 3};   /* the resolved color of each team */

/* The team texts follow the game's language (BB_LANGUAGE: the PS4 language id the launcher passes), not the
 * launcher's menu: 0 English, 1 Spanish, 2 French, 3 German, 4 Italian, 5 Portuguese. */
static int team_language(void) {
    const char *v = getenv("BB_LANGUAGE");
    switch (v ? atoi(v) : 1) {
    case 3: case 20: return 1;
    case 2: case 22: return 2;
    case 4: return 3;
    case 5: return 4;
    case 7: case 17: return 5;
    default: return 0;
    }
}

/* The four colors' names as they go with "team" in each language, then "<team> wins" and the room's hint. */
static const char *const team_color_words[6][4] = {
    {"BLUE", "RED", "GREEN", "YELLOW"},
    {"AZUL", "ROJO", "VERDE", "AMARILLO"},
    {"BLEUE", "ROUGE", "VERTE", "JAUNE"},
    {"BLAU", "ROT", "GR\xc3\x9cN", "GELB"},
    {"BLU", "ROSSA", "VERDE", "GIALLA"},
    {"AZUL", "VERMELHA", "VERDE", "AMARELA"}};
static const char *const team_title_format[6] = {"%s TEAM", "EQUIPO %s", "\xc3\x89QUIPE %s", "TEAM %s", "SQUADRA %s",
                                                  "EQUIPE %s"};
static const char *const team_wins_format[6] = {"%s TEAM WINS", "GANA EL EQUIPO %s", "L'\xc3\x89QUIPE %s GAGNE",
                                                 "TEAM %s GEWINNT", "VINCE LA SQUADRA %s", "A EQUIPE %s VENCE"};
static const char *const team_hint_text[6] = {"R1  Pick your team", "R1  Elegir equipo", "R1  Choisir l'\xc3\xa9quipe",
                                               "R1  Team w\xc3\xa4hlen", "R1  Scegli la squadra", "R1  Escolher equipe"};
/* the track draw (Tacho) */
static const char *const draw_wins_format[6] = {"CHAMPION: %s TEAM", "CAMPE\xc3\x93N: EQUIPO %s",
                                                "CHAMPION : \xc3\x89QUIPE %s", "CHAMPION: TEAM %s",
                                                "CAMPIONE: SQUADRA %s", "CAMPE\xc3\x83O: EQUIPE %s"};
static const char *const draw_title_format[6] = {"TRACK DRAW  %d/%d", "SORTEO DE PISTAS  %d/%d",
                                                 "TIRAGE DES CIRCUITS  %d/%d", "STRECKENAUSLOSUNG  %d/%d",
                                                 "SORTEGGIO PISTE  %d/%d", "SORTEIO DE PISTAS  %d/%d"};
static const char *const best_player_format[6] = {"BEST PLAYER: %s  %d", "MEJOR JUGADOR: %s  %d", "MEILLEUR JOUEUR : %s  %d",
                                                  "BESTER SPIELER: %s  %d", "MIGLIOR GIOCATORE: %s  %d", "MELHOR JOGADOR: %s  %d"};
static const char *const left_players_text[6] = {"Left: ", "Fuera: ", "Partis : ", "Weg: ", "Usciti: ", "Fora: "};
static const char *const draw_hint_text[6] = {"R2  Track draw (3 / 6 / 8 / 10)", "R2  Sorteo de pistas (3 / 6 / 8 / 10)",
                                              "R2  Tirage des circuits (3 / 6 / 8 / 10)", "R2  Streckenauslosung (3 / 6 / 8 / 10)",
                                              "R2  Sorteggio piste (3 / 6 / 8 / 10)", "R2  Sorteio de pistas (3 / 6 / 8 / 10)"};

/* For the overlay and the race UI (any thread): team `team`'s color, its name; the palette index. */
int runtime_online_team_color(int team, unsigned char rgb[3], char *name, size_t size) {
    const int color = team >= 0 && team < 4 ? __atomic_load_n(&team_colors[team], __ATOMIC_RELAXED) : 0;
    const int c = color >= 0 && color < 16 ? color : 0;
    if (rgb) memcpy(rgb, team_palette[c], 3);
    if (name && size) {
        const int lang = team_language();
        if (c < 4) snprintf(name, size, "%s", team_color_words[lang][c]);
        else snprintf(name, size, "%s", (lang == 1 ? team_palette_es : team_palette_en)[c]);
    }
    return c;
}

/* For the overlay (any thread): 0 the team's title ("EQUIPO AZUL"), 1 the room's hint ("R1  Elegir equipo"). */
void runtime_online_team_text(int which, int team, char *out, size_t size) {
    if (!out || !size) return;
    const int lang = team_language();
    if (which == 1) { snprintf(out, size, "%s", team_hint_text[lang]); return; }
    /* 2 the track draw's title (team = the track on now, 1-based; its count from the draw), 3 the host's draw hint */
    if (which == 2) {
        const int count = __atomic_load_n(&draw_shown_count, __ATOMIC_RELAXED);
        const int next = __atomic_load_n(&draw_shown_next, __ATOMIC_RELAXED);
        snprintf(out, size, draw_title_format[lang], next < count ? next + 1 : count, count);
        return;
    }
    if (which == 3) { snprintf(out, size, "%s", team_room_host() ? draw_hint_text[lang] : ""); return; }
    if (which == 4) {   /* the last draw's best player, "" none */
        pthread_mutex_lock(&player_points_lock);
        if (draw_best[0]) snprintf(out, size, best_player_format[lang], draw_best, draw_best_points);
        else out[0] = 0;
        pthread_mutex_unlock(&player_points_lock);
        return;
    }
    if (which == 5) {   /* those with points who are not in the room now, "" nobody */
        char here[16][24];
        const int members = runtime_online_room_members(here, 16);
        size_t used = 0;
        out[0] = 0;
        pthread_mutex_lock(&player_points_lock);
        for (int i = 0; members > 0 && i < player_points.count && used < size; ++i) {
            int in = rpp_total(&player_points, i) <= 0;
            for (int k = 0; k < members && !in; ++k) in = !strcasecmp(here[k], player_points.player[i].name);
            if (!in) used += (size_t)snprintf(out + used, size - used, "%s%s %d", used ? ", " : left_players_text[lang],
                                              player_points.player[i].name, rpp_total(&player_points, i));
        }
        pthread_mutex_unlock(&player_points_lock);
        return;
    }
    char color[24];
    runtime_online_team_color(team, NULL, color, sizeof color);
    snprintf(out, size, team_title_format[lang], color);
}

/* The team screen's columns were drawn by the overlay while a team had a color of its own: colors are the game's
 * four again (the picks did not always reach everyone), so there is nothing to draw. */
int runtime_online_team_screen(float rects[4][4]) {
    (void)rects;
    return 0;
}

int runtime_replay_signal_pressed(int signal);   /* runtime_replay_play.c */
int runtime_replay_buttons_held(void);

/* R1 in the room (team mode on): the game's team screen, to pick a team and its color before the start. */
static void open_team_preview(void) {
    void *manager = team_preview_manager;
    if (!manager || !open_project || team_preview_player == -2) {
        puts("Team lobby: R1, but the room's screen options were not seen yet: no team screen");
        return;
    }
    unsigned char context[0x10] = {0};
    unsigned char options[sizeof team_preview_options];
    memcpy(options, team_preview_options, sizeof options);
    void *result = NULL;
    team_preview = 1;
    puts("Team lobby: R1, the team screen opened to pick a team and color");
    open_project(&result, manager, "Octane_TeamSelect", options, team_preview_player, context, 0.0f);
    finish_project_context(context);
    assign_handle(context + 8, NULL);
    assign_handle(context, NULL);
    assign_handle((unsigned char *)&result, NULL);
}

/* While the team screen opened from the room is up, the room's own screens would take the same presses (X = Start
 * match): every other screen in the GUI manager's layers (manager +0x30..+0x50, each with its screens at +0x58: count
 * +0xc, list +0x20) loses its input bit (+0x34 0x20) until the team screen closes, then gets it back the game's way
 * (0x24ac80). Held by handle meanwhile. */
#define MUTED_SCREENS 24
static void *muted_screens[MUTED_SCREENS];

static void mute_other_screens(void) {
    unsigned char *mine = handle_object(&active_team_selector_project);
    unsigned char *manager = gui_manager ? *gui_manager : NULL;
    if (!mine || !manager) return;
    for (int l = 0; l < 5; ++l) {
        unsigned char *layer = pointer_at(manager, 0x30 + 8 * l);
        unsigned char *list = layer ? pointer_at(layer, 0x58) : NULL;
        int count = 0;
        if (list) memcpy(&count, list + 12, 4);
        unsigned char **items = list ? pointer_at(list, 0x20) : NULL;
        for (int i = 0; items && count > 0 && count <= 64 && i < count; ++i) {
            unsigned char *screen = items[i];
            if (!screen || screen == mine || pointer_at(screen, 0x98) == mine) continue;
            if (!(screen[0x34] & 0x20)) continue;
            int slot = -1, known = 0;
            for (int k = 0; k < MUTED_SCREENS; ++k) {
                if (muted_screens[k] && handle_object(&muted_screens[k]) == screen) known = 1;
                if (!muted_screens[k] && slot < 0) slot = k;
            }
            if (!known) {
                if (slot < 0) continue;
                make_handle(&muted_screens[slot], screen);
                printf("Team lobby: the room's screen %p takes no presses while the team screen is up\n", (void *)screen);
            }
            screen[0x34] &= ~0x20;
        }
    }
}

static void unmute_other_screens(void) {
    for (int k = 0; k < MUTED_SCREENS; ++k) {
        if (!muted_screens[k]) continue;
        unsigned char *screen = handle_object(&muted_screens[k]);
        if (screen && activate_project_input) activate_project_input(screen);
        assign_handle((unsigned char *)&muted_screens[k], NULL);
    }
}

/* Closed as the game closes a screen (0x97e200(manager, NULL, 0, project): out of its layers, so it takes no
 * more presses), then forgotten here. */
static void close_team_preview(void) {
    unsigned char *project = handle_object(&active_team_selector_project);
    void *keep = NULL;
    if (project) make_handle(&keep, project);   /* alive until the game is done with it */
    team_preview = 0;
    clear_team_selector();
    if (project && close_gui_project && gui_manager && *gui_manager) {
        close_gui_project(*gui_manager, NULL, 0, project);
        puts("Team lobby: the team screen closed, back to the room");
    } else {
        puts("Team lobby: the team screen hidden (no close function), back to the room");
    }
    assign_handle((unsigned char *)&keep, NULL);
    unmute_other_screens();
    /* the team the player stays in is kept: if the game deals the teams again, it is asked for again */
    void *list = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
    unsigned char *me = list ? find_player(list, controller_player(1)) : NULL;
    int team = -1, teams = 1;
    if (me) memcpy(&team, me + 0xe4, 4);
    if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
    if (team >= 0 && team < teams) {
        __atomic_store_n(&team_wanted, team, __ATOMIC_RELAXED);
        team_asked = -1;
        team_asks = 0;
        printf("Team lobby: the player's team %d kept\n", team);
    }
}

int runtime_rooms_created(void);   /* runtime_services.c */

/* The room's points are the host's: each guest adds up only the races it saw, so one who left and came back starts
 * from 0. The host sends its sum through the room chat's channel (runtime_chat.c, a line the chat never shows) when
 * it changes, and again now and then; a guest takes the latest from the room's host. Kept apart from the game's
 * own traffic. */
static int heard_points[5];             /* teams, then the four sums */
static unsigned heard_serial;           /* bumped by each new message (any thread) */
/* each player's points after them, line by line until the game's thread takes them */
static struct { unsigned draw; int first; char names[RPP_LINE + 1]; } heard_players[4];
static int heard_players_count;
static unsigned heard_players_first_taken;     /* the draw + 1 of the last first line taken: more of its table may come */

void runtime_online_team_points_heard(const char *nick, const char *data) {
    char host[24] = "";
    runtime_room_mode_host_name(host);
    if (!nick || !data) return;
    if (host[0] && strcasecmp(nick, host)) return;   /* another player's: the room's host only */
    int v[5];
    if (sscanf(data, "%d %d %d %d %d", &v[0], &v[1], &v[2], &v[3], &v[4]) != 5 || (v[0] != 2 && v[0] != 4)) return;
    for (int i = 1; i < 5; ++i) if (v[i] < 0 || v[i] > 100000) return;
    unsigned draw;
    int first;
    const char *names;
    if (rpp_part(data, &draw, &first, &names)) {
        pthread_mutex_lock(&player_points_lock);
        if (first || heard_players_count >= 4) heard_players_count = 0;      /* the whole table again */
        if (first || heard_players_count) {
            heard_players[heard_players_count].draw = draw;
            heard_players[heard_players_count].first = first;
            snprintf(heard_players[heard_players_count++].names, sizeof heard_players[0].names, "%s", names);
        } else if (heard_players_first_taken == draw + 1) {                   /* the first one was taken already */
            heard_players[0].draw = draw;
            heard_players[0].first = 0;
            snprintf(heard_players[heard_players_count++].names, sizeof heard_players[0].names, "%s", names);
        }
        pthread_mutex_unlock(&player_points_lock);
    }
    for (int i = 0; i < 5; ++i) __atomic_store_n(&heard_points[i], v[i], __ATOMIC_RELAXED);
    __atomic_add_fetch(&heard_serial, 1, __ATOMIC_RELEASE);
}

/* The room chat's server turns away a line sent right after another (429): the points and the track draw were sent
 * in the same frame back from a race, and the draw's line was lost each time (21/11). Data lines go at least
 * DATA_GAP_MS apart; a line not sent now goes on a later frame. */
#define DATA_GAP_MS 1000
static uint64_t data_sent_ms;

static int send_room_data(const char *line) {
    const uint64_t now = monotonic_ms();
    if (data_sent_ms && now - data_sent_ms < DATA_GAP_MS) return 0;
    if (!runtime_chat_send_data(line)) return 0;
    data_sent_ms = now;
    return 1;
}

/* A player who comes into the room hears only lines said after its first question to the chat, and the points went
 * again only every 30 s: 4-5 s or more without them (21/11). room_members_publish marks when a new name shows; the
 * host's points and draw go again 2 s and 5 s after (once the host's roster lets it read the room). */
static uint64_t member_joined_ms;

static int joiner_due(int *stage, uint64_t *seen) {
    if (*seen != member_joined_ms) *seen = member_joined_ms, *stage = 0;
    if (!member_joined_ms || *stage >= 2) return 0;
    return monotonic_ms() - member_joined_ms >= (*stage ? 5000u : 2000u);
}

static int draw_count;                    /* the track draw, below */
static unsigned draw_serial;

/* A guest: the host's table, once out of the race it does not know yet, and of the draw this game knows. */
static void take_player_points(void) {
    if (private_single_race_active) return;
    pthread_mutex_lock(&player_points_lock);
    const unsigned draw = draw_count ? draw_serial : 0;
    int taken = 0;
    while (taken < heard_players_count && heard_players[taken].draw == draw) {
        rpp_apply(&player_points, heard_players[taken].first, heard_players[taken].names);
        heard_players_first_taken = draw + 1;
        ++taken;
    }
    if (taken) {
        heard_players_count -= taken;
        memmove(heard_players, heard_players + taken, sizeof heard_players[0] * (size_t)heard_players_count);
        printf("Team lobby: the host's points of each player taken (%d players)\n", player_points.count);
    }
    pthread_mutex_unlock(&player_points_lock);
}

/* Every frame: the host tells the room its points, a guest takes the host's. */
static void share_room_points(int teams) {
    if (teams != 2 && teams != 4) return;
    const uint64_t now = monotonic_ms();
    if (team_room_host()) {
        static int sent[4] = {-1, -1, -1, -1}, sent_teams;
        static uint64_t sent_at;
        static int join_stage;
        static uint64_t join_seen;
        static int sending, next_player;  /* a long table of players takes more lines */
        static unsigned sent_players;
        const int joiner = !sending && joiner_due(&join_stage, &join_seen);
        int any = 0, changed = sent_teams != teams || sending || sent_players != player_points.revision;
        for (int t = 0; t < 4; ++t) {
            any |= room_points[t] > 0;
            changed |= sent[t] != room_points[t];
        }
        if (!any || !in_online_room() || (!changed && !joiner && now - sent_at < 30000)) return;
        char line[RPP_LINE + 1];
        if (sent_players != player_points.revision) next_player = 0;
        snprintf(line, sizeof line, RC_TEAM_POINTS_TAG "%d %d %d %d %d", teams, room_points[0], room_points[1], room_points[2],
                 room_points[3]);
        const unsigned revision = player_points.revision;      /* only this thread changes the table */
        const int upto = rpp_pack(&player_points, next_player, draw_count ? draw_serial : 0, line, sizeof line);
        if (send_room_data(line)) {
            sent_players = revision;
            sending = upto < player_points.count;
            next_player = sending ? upto : 0;
            memcpy(sent, room_points, sizeof sent);
            sent_teams = teams;
            sent_at = now;
            if (joiner) ++join_stage;
            printf("Team lobby: the room's points sent to the room (%d / %d / %d / %d)\n", room_points[0], room_points[1],
                   room_points[2], room_points[3]);
        }
        return;
    }
    take_player_points();
    static unsigned taken;
    const unsigned serial = __atomic_load_n(&heard_serial, __ATOMIC_ACQUIRE);
    if (serial == taken) return;
    taken = serial;
    int v[5];
    for (int i = 0; i < 5; ++i) v[i] = __atomic_load_n(&heard_points[i], __ATOMIC_RELAXED);
    if (v[0] != teams) {
        static unsigned told;
        if (told != serial) {
            told = serial;
            printf("Team lobby: the host's points are for %d teams, this room has %d now: kept for later\n", v[0], teams);
        }
        taken = serial - 1;   /* again when the room's teams match */
        return;
    }
    if (memcmp(room_points, v + 1, sizeof room_points)) {
        memcpy(room_points, v + 1, sizeof room_points);
        if (!private_single_race_active) memcpy(room_points_base, room_points, sizeof room_points_base);
        room_points_teams = teams;
        printf("Team lobby: the host's points for the room taken (%d / %d / %d / %d)\n", v[1], v[2], v[3], v[4]);
    }
}

/* For the overlay (any thread): a player's own points in this room so far, by the team they were made for; 0 = nobody has
 * any (nothing to show). */
int runtime_online_player_points(const char *name, int teams[4]) {
    memset(teams, 0, 4 * sizeof *teams);
    pthread_mutex_lock(&player_points_lock);
    const int any = rpp_any(&player_points), i = any && name ? rpp_find(&player_points, name) : -1;
    if (i >= 0) memcpy(teams, player_points.player[i].points, 4 * sizeof *teams);
    pthread_mutex_unlock(&player_points_lock);
    return any;
}

/* For the overlay (any thread): team `team`'s points in this room so far. */
int runtime_online_team_points(int team) {
    return team >= 0 && team < 4 && room_points_teams >= 2 ? __atomic_load_n(&room_points[team], __ATOMIC_RELAXED) : -1;
}

/* Track draw (Tacho): in a private room with 2 or 4 teams (Single race; Normal, Itemless or N.Sane) the host draws
 * 3, 6, 8 or 10 different race tracks with R2 (R2 again: the next count, then off). The room shows them under the teams;
 * the host's settings take the next drawn track whenever the room is back from a race (the host starts each race as
 * always), and the last race's results name the team with the most points of the draw. The room's points start
 * from 0 with each draw and again after it. The tracks are the race tracks of the game's Arcade cups (system data
 * +0x188, the non-Gem cups the private CUP uses), each once. The host tells the room through the chat's data line
 * (RC_TEAM_DRAW_TAG), as with the points: "<serial> <count> <next> <pool index>...". */
#define DRAW_MAX 10
#define DRAW_POOL 64
static const char *draw_pool[DRAW_POOL];   /* map names (cup level +0x10), the game's own strings */
static int draw_pool_count;
static int draw_next, draw_tracks[DRAW_MAX];   /* the host's draw (a guest: the host's, as heard); draw_count above */
/* draw_serial (above): a new draw or its end, the points start again */
static int draw_raced;                     /* host: a drawn track was raced; the next one on the way back */
static int heard_draw[3 + DRAW_MAX];       /* serial, count, next, tracks */
static unsigned heard_draw_serial;

static int build_draw_pool(void) {
    if (draw_pool_count) return draw_pool_count;
    unsigned char *system = system_data ? *system_data : NULL;
    unsigned char *cups = system ? pointer_at(system, 0x188) : NULL;
    if (!cups) return 0;
    int count;
    memcpy(&count, cups + 12, 4);
    void **items = pointer_at(cups, 0x20);
    for (int i = 0; items && i < count && i < 64; ++i) {
        unsigned char *cup = items[i];
        int tracks = 0;
        if (cup) memcpy(&tracks, cup + 12, 4);
        if (!cup || tracks != 4 || cup[0x38]) continue;   /* the Arcade cups, not the Gem cups */
        void **levels = pointer_at(cup, 0x20);
        for (int k = 0; levels && k < 4; ++k) {
            const char *map = levels[k] ? pointer_at(levels[k], 0x10) : NULL;
            if (!map || (uintptr_t)map < 0x10000 || !*map) continue;
            int seen = 0;
            for (int j = 0; j < draw_pool_count && !seen; ++j) seen = !strcasecmp(draw_pool[j], map);
            if (!seen && draw_pool_count < DRAW_POOL && find_zone(*zone_manager, map)) draw_pool[draw_pool_count++] = map;
        }
    }
    printf("Track draw: %d race tracks to draw from\n", draw_pool_count);
    return draw_pool_count;
}

static void draw_points_restart(void) {
    player_points_restart();
    memset(room_points, 0, sizeof room_points);
    memset(room_points_base, 0, sizeof room_points_base);
}

static uint64_t draw_changed_ms;   /* the host's last R2: the room is told once it settles (no burst of lines) */

static void draw_new(int count) {
    draw_changed_ms = monotonic_ms();
    ++draw_serial;
    draw_next = draw_raced = 0;
    draw_points_restart();
    if (count <= 0 || build_draw_pool() < count) {
        draw_count = 0;
        puts("Track draw: off");
        return;
    }
    int order[DRAW_POOL];
    for (int i = 0; i < draw_pool_count; ++i) order[i] = i;
    unsigned long long seed = monotonic_ms() * 6364136223846793005ULL + 1442695040888963407ULL;
    for (int i = draw_pool_count - 1; i > 0; --i) {   /* Fisher-Yates */
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        const int j = (int)((seed >> 33) % (unsigned long long)(i + 1));
        const int t = order[i]; order[i] = order[j]; order[j] = t;
    }
    draw_count = count;
    draw_best_forget();
    for (int i = 0; i < count; ++i) draw_tracks[i] = order[i];
    printf("Track draw: %d tracks:", count);
    for (int i = 0; i < count; ++i) printf(" %s", draw_pool[draw_tracks[i]]);
    putchar('\n');
}

/* The host's settings take the draw's next track (as the private CUP sets its first one). */
static void draw_set_track(void) {
    if (!draw_count || draw_next >= draw_count || !race_manager || !*race_manager) return;
    unsigned char *settings = pointer_at(*race_manager, 0xde8);
    unsigned char *zone = find_zone(*zone_manager, draw_pool[draw_tracks[draw_next]]);
    const char *want = zone ? pointer_at(zone, 0x10) : NULL;
    const char *now = settings ? pointer_at(settings, 0x10) : NULL;
    if (!settings || !want || (now && (uintptr_t)now > 0x10000 && !strcasecmp(now, want))) return;
    set_string(settings + 0x10, want);
    publish_private_track(settings + 0x10);
    printf("Track draw: track %d/%d set: %s\n", draw_next + 1, draw_count, want);
}

void runtime_online_team_draw_heard(const char *nick, const char *data) {
    char host[24] = "";
    runtime_room_mode_host_name(host);
    if (!nick || !data) return;
    if (host[0] && strcasecmp(nick, host)) return;   /* the room's host only */
    int v[3 + DRAW_MAX] = {0}, n = 0;
    const char *at = data;
    while (n < 3 + DRAW_MAX) {
        char *end;
        const long value = strtol(at, &end, 10);
        if (end == at || value < 0 || value > 1000000) break;
        v[n++] = (int)value;
        at = end;
    }
    if (n < 3 || v[1] < 0 || v[1] > DRAW_MAX || n < 3 + v[1] || v[2] < 0 || v[2] > v[1]) return;
    for (int i = 0; i < v[1]; ++i) if (v[3 + i] < 0 || v[3 + i] >= DRAW_POOL) return;
    for (int i = 0; i < 3 + DRAW_MAX; ++i) __atomic_store_n(&heard_draw[i], v[i], __ATOMIC_RELAXED);
    __atomic_add_fetch(&heard_draw_serial, 1, __ATOMIC_RELEASE);
}

/* Every frame in the room (team_lobby_frame). */
static void draw_frame(int teams, int racing) {
    const int team_room = (teams == 2 || teams == 4) && in_online_room() && !runtime_public_match_active() &&
                          is_private() && !battle_selected() && !runtime_online_mode_private_cup();
    const uint64_t now = monotonic_ms();
    if (team_room_host()) {
        const int r2 = runtime_replay_signal_pressed(11);
        if (team_room && r2 && runtime_online_mode_lobby_open() && !private_team_selector_active && !team_preview) {
            const int next = draw_count == 0 ? 3 : draw_count == 3 ? 6 : draw_count == 6 ? 8 :
                             draw_count == 8 ? 10 : 0;
            draw_new(next);
        }
        if (now - draw_changed_ms < 700) return;
        if (!draw_count) {
            static unsigned told_off;
            if (told_off == draw_serial || !in_online_room() || racing) return;
            char line[64];
            snprintf(line, sizeof line, RC_TEAM_DRAW_TAG "%u 0 0", draw_serial);
            if (send_room_data(line)) told_off = draw_serial;
            return;
        }
        if (racing) return;
        if (!team_room) return;
        if (draw_raced) {   /* back from a drawn track: the next one, or the draw is over */
            draw_raced = 0;
            if (++draw_next >= draw_count) {
                puts("Track draw: all tracks raced; the draw is over and the room's points start again");
                draw_count = draw_next = 0;
                ++draw_serial;
                draw_points_restart();
                return;
            }
        }
        static uint64_t set_at;
        if (now - set_at > 500) { set_at = now; draw_set_track(); }
        static unsigned sent_serial;
        static int sent_next = -1;
        static uint64_t sent_at;
        /* again every 8 s (a lost line, a guest who just came in), at once after a change */
        static int join_stage;
        static uint64_t join_seen;
        const int joiner = joiner_due(&join_stage, &join_seen);
        if (sent_serial == draw_serial && sent_next == draw_next && !joiner && now - sent_at < 8000) return;
        char line[128];
        int used = snprintf(line, sizeof line, RC_TEAM_DRAW_TAG "%u %d %d", draw_serial, draw_count, draw_next);
        for (int i = 0; i < draw_count && used < (int)sizeof line; ++i)
            used += snprintf(line + used, sizeof line - used, " %d", draw_tracks[i]);
        if (send_room_data(line)) {
            if (sent_serial != draw_serial || sent_next != draw_next)
                printf("Track draw: sent to the room (track %d/%d)\n", draw_next + 1, draw_count);
            sent_serial = draw_serial;
            sent_next = draw_next;
            sent_at = now;
            if (joiner) ++join_stage;
        }
        return;
    }
    /* a guest: the host's draw */
    static unsigned taken;
    const unsigned serial = __atomic_load_n(&heard_draw_serial, __ATOMIC_ACQUIRE);
    if (serial == taken) return;
    taken = serial;
    int v[3 + DRAW_MAX];
    for (int i = 0; i < 3 + DRAW_MAX; ++i) v[i] = __atomic_load_n(&heard_draw[i], __ATOMIC_RELAXED);
    if ((unsigned)v[0] != draw_serial) {   /* a new draw, or its end: the points start again, as at the host */
        draw_serial = (unsigned)v[0];
        draw_points_restart();
        if (v[1]) draw_best_forget();
    }
    draw_count = v[1];
    draw_next = v[2];
    for (int i = 0; i < v[1]; ++i) draw_tracks[i] = v[3 + i];
    build_draw_pool();
    printf("Track draw: the host's draw taken (%d tracks, next %d)\n", draw_count, draw_next + 1);
}

/* A drawn track's results (apply_team_results, host and guests): on the last one, the draw's winner and points. */
static void draw_results(void) {
    draw_series_won = 0;
    if (!draw_count || draw_next >= draw_count) return;
    if (team_room_host()) draw_raced = 1;
    if (draw_next != draw_count - 1) return;
    int teams = 2;
    if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
    if (teams < 2 || teams > 4) return;
    int best = -1, leaders = 0, maximum = -1;
    for (int t = 0; t < teams; ++t) if (room_points[t] > maximum) maximum = room_points[t];
    for (int t = 0; t < teams; ++t) if (room_points[t] == maximum) ++leaders;
    /* a tie: the team of this race's winner among the tied ones, else the first tied */
    if (leaders > 1 && team_winner >= 0 && team_winner < teams && room_points[team_winner] == maximum) best = team_winner;
    for (int t = 0; t < teams && best < 0; ++t) if (room_points[t] == maximum) best = t;
    team_winner = best;
    team_tiebreak = leaders > 1;
    memcpy(team_totals, room_points, sizeof team_totals);
    draw_series_won = 1;
    pthread_mutex_lock(&player_points_lock);
    draw_best_points = rpp_best(&player_points, draw_best, sizeof draw_best);
    pthread_mutex_unlock(&player_points_lock);
    printf("Track draw: the best player: %s with %d points\n", draw_best[0] ? draw_best : "none", draw_best_points);
    printf("Track draw: the draw ends, the winner is team %d with %d points\n", best, maximum);
}

/* For the overlay (any thread): the draw's track names (the game's), their count and the next one; 0 = no draw. */
static char draw_names[DRAW_MAX][48];
static unsigned draw_names_seq;

static void draw_publish(int shown) {
    char names[DRAW_MAX][48];
    memset(names, 0, sizeof names);
    const int count = shown ? draw_count : 0;
    for (int i = 0; i < count; ++i) {
        const char *map = draw_tracks[i] < draw_pool_count ? draw_pool[draw_tracks[i]] : NULL;
        unsigned char *zone = map ? find_zone(*zone_manager, map) : NULL;
        const char *name = zone ? pointer_at(zone, 0xa0) : NULL;
        snprintf(names[i], sizeof names[i], "%s", name && (uintptr_t)name > 0x10000 ? name : map ? map : "?");
    }
    if (count == draw_shown_count && draw_next == draw_shown_next && !memcmp(names, draw_names, sizeof names)) return;
    __atomic_add_fetch(&draw_names_seq, 1, __ATOMIC_SEQ_CST);
    memcpy(draw_names, names, sizeof names);
    draw_shown_count = count;
    draw_shown_next = draw_next;
    __atomic_add_fetch(&draw_names_seq, 1, __ATOMIC_SEQ_CST);
}

int runtime_online_team_draw(char names[][48], int max, int *next) {
    for (int tries = 0; tries < 8; ++tries) {
        const unsigned before = __atomic_load_n(&draw_names_seq, __ATOMIC_SEQ_CST);
        if (before & 1) continue;
        char copy[DRAW_MAX][48];
        memcpy(copy, draw_names, sizeof copy);
        const int count = draw_shown_count, shown_next = draw_shown_next;
        if (__atomic_load_n(&draw_names_seq, __ATOMIC_SEQ_CST) != before) continue;
        const int n = count < max ? count : max;
        if (names && n > 0) memcpy(names, copy, (size_t)n * sizeof copy[0]);
        if (next) *next = shown_next;
        return count;
    }
    return 0;
}

/* The teams of a race, kept by player name: back in the room the game deals the teams out again, and the host puts
 * every player back in the team it raced in (0xbf36c0 tells the others), for a few seconds after coming back. */
#define KEPT_TEAMS 8
static char kept_names[KEPT_TEAMS][40];
static int kept_teams[KEPT_TEAMS], kept_count, kept_pending, kept_team_count;
static uint64_t kept_since, kept_asked;
typedef void (ABI *SetTeamCount)(void *, int);
static SetTeamCount set_team_count;   /* 0xbf32d0(race settings, count): the host's team count, teams dealt again */

static void keep_race_teams(void) {
    void *list = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
    int count = 0;
    if (list) memcpy(&count, (unsigned char *)list + 12, 4);
    unsigned char **players = list ? pointer_at(list, 0x20) : NULL;
    if (!players || count < 1 || count > 16) return;
    int n = 0;
    for (int i = 0; i < count && n < KEPT_TEAMS; ++i) {
        const char *name = players[i] ? pointer_at(players[i], 0x68) : NULL;
        if (!name || (uintptr_t)name < 0x10000 || !*name) continue;
        snprintf(kept_names[n], sizeof kept_names[n], "%s", name);
        memcpy(&kept_teams[n], players[i] + 0xe4, 4);
        ++n;
    }
    if (n) {
        kept_count = n;
        kept_pending = 1;
        kept_since = 0;
        if (race_settings && *race_settings) memcpy(&kept_team_count, *race_settings + 0x28, 4);
    }
}

static void restore_race_teams(int teams) {
    const uint64_t now = monotonic_ms();
    if (!kept_since) {
        kept_since = now;
        printf("Team lobby: back in the room (%d teams now, %d in the race), %d players' teams from the race kept\n", teams,
               kept_team_count, kept_count);
    }
    if (now - kept_since > 5000) { kept_pending = 0; return; }
    if (!team_room_host() || !set_player_team || now - kept_asked < 400) return;
    kept_asked = now;
    /* the room comes back from a race without teams: the host turns them on again with the race's count */
    if (teams != kept_team_count && (kept_team_count == 2 || kept_team_count == 4) && set_team_count && race_settings &&
        *race_settings) {
        printf("Team lobby: the room came back with %d team(s): %d again\n", teams, kept_team_count);
        set_team_count(*race_settings, kept_team_count);
        teams = kept_team_count;
    }
    /* and tells the guests, as a change in the room's settings does (0xc2ed20 sends the race settings): about once a
     * second while back, so a guest still loading the room gets it too */
    static uint64_t told_guests;
    if ((kept_team_count == 2 || kept_team_count == 4) && teams == kept_team_count && broadcast_race_settings &&
        race_settings && *race_settings && now - told_guests > 1000) {
        told_guests = now;
        broadcast_race_settings(*race_settings);
        printf("Team lobby: the room's settings (%d teams) sent to the guests\n", teams);
    }
    void *list = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
    int count = 0;
    if (list) memcpy(&count, (unsigned char *)list + 12, 4);
    unsigned char **players = list ? pointer_at(list, 0x20) : NULL;
    for (int i = 0; players && count <= 16 && i < count; ++i) {
        const char *name = players[i] ? pointer_at(players[i], 0x68) : NULL;
        if (!name || (uintptr_t)name < 0x10000) continue;
        for (int k = 0; k < kept_count; ++k) {
            if (strcmp(kept_names[k], name) || kept_teams[k] < 0 || kept_teams[k] >= teams) continue;
            int team;
            memcpy(&team, players[i] + 0xe4, 4);
            if (team != kept_teams[k]) {
                printf("Team lobby: %s back to team %d (the game dealt %d)\n", name, kept_teams[k], team);
                set_player_team(players[i], kept_teams[k]);
            }
        }
    }
}

/* The room's members by name (player manager +0x10, name +0x68), for the room chat's list of who may read the room
 * (runtime_chat.c): the host sent only the players the game exchanges packets with, none in the room before a race,
 * so a guest was turned away there (403) and missed the team points and the track draw (21/11). Any thread. */
#define ROOM_MEMBERS 16
static char room_member_names[ROOM_MEMBERS][24];
static int room_member_count;
static unsigned room_member_seq;

static void room_members_publish(void) {
    char names[ROOM_MEMBERS][24];
    memset(names, 0, sizeof names);
    int n = 0;
    void *list = in_online_room() && player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
    int count = 0;
    if (list) memcpy(&count, (unsigned char *)list + 12, 4);
    unsigned char **players = list ? pointer_at(list, 0x20) : NULL;
    for (int i = 0; players && count > 0 && count <= 16 && i < count && n < ROOM_MEMBERS; ++i) {
        const char *name = players[i] ? pointer_at(players[i], 0x68) : NULL;
        if (!name || (uintptr_t)name < 0x10000 || !*name) continue;
        snprintf(names[n++], sizeof names[0], "%s", name);
    }
    if (n == room_member_count && !memcmp(names, room_member_names, sizeof names)) return;
    for (int i = 0; i < n; ++i) {   /* a new name: the points and the draw again for it (share_room_points) */
        int known = 0;
        for (int j = 0; j < room_member_count && !known; ++j) known = !strcmp(names[i], room_member_names[j]);
        if (!known && room_member_count) {
            member_joined_ms = monotonic_ms();
            printf("Team lobby: %s came into the room; the points and the draw go again\n", names[i]);
            break;
        }
    }
    __atomic_add_fetch(&room_member_seq, 1, __ATOMIC_SEQ_CST);
    memcpy(room_member_names, names, sizeof names);
    room_member_count = n;
    __atomic_add_fetch(&room_member_seq, 1, __ATOMIC_SEQ_CST);
}

int runtime_online_room_members(char names[][24], int max) {
    for (int tries = 0; tries < 8; ++tries) {
        const unsigned before = __atomic_load_n(&room_member_seq, __ATOMIC_SEQ_CST);
        if (before & 1) continue;
        char copy[ROOM_MEMBERS][24];
        memcpy(copy, room_member_names, sizeof copy);
        const int count = room_member_count;
        if (__atomic_load_n(&room_member_seq, __ATOMIC_SEQ_CST) != before) continue;
        const int n = count < max ? count : max;
        if (names && n > 0) memcpy(names, copy, (size_t)n * sizeof copy[0]);
        return n;
    }
    return 0;
}

static void team_lobby_frame(void) {
    room_members_publish();
    {   /* a room just created starts without teams (the game keeps the last room's choice) */
        static int rooms_seen = -1;
        static uint64_t new_room_until;
        const int rooms = runtime_rooms_created();
        const uint64_t now = monotonic_ms();
        if (rooms_seen >= 0 && rooms != rooms_seen) {
            new_room_until = now + 4000;   /* the game sets the room up after its session: off for a few seconds */
            memset(room_points, 0, sizeof room_points);
            memset(room_points_base, 0, sizeof room_points_base);
            player_points_restart();
            draw_best_forget();
            kept_count = kept_pending = 0;
            if (draw_count) { draw_count = draw_next = draw_raced = 0; ++draw_serial; }   /* a new room: no draw */
        }
        rooms_seen = rooms;
        if (new_room_until && now < new_room_until) {
            /* only a team count (2..4) is put back to 1, and only in the native race settings: race manager
             * +0xde8 has no team count (its +0x28 is the next heap block's size: the 65 and 0 read there
             * before a corrupt free, 19/11 13:52) */
            const int one = 1;
            int teams = 1;
            if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
            if (teams >= 2 && teams <= 4) {
                memcpy(*race_settings + 0x28, &one, 4);
                printf("Team lobby: a new room, teams off (the last room had %d)\n", teams);
            }
        } else {
            new_room_until = 0;
        }
    }
    {   /* the room's points and kept teams: per room and team count; dropped after a while away from the room */
        int teams = 1;
        if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
        static uint64_t away_since;
        const int racing = private_single_race_active;
        const int here = in_online_room() || racing || private_team_selector_active;
        const uint64_t now = monotonic_ms();
        if (here) away_since = 0;
        else if (!away_since) away_since = now;
        const int gone = away_since && now - away_since > 20000;
        /* 2 <-> 4 teams starts again; "no teams" for a moment does not (the game passes through it on its way back
         * from a race: the log of 19/11 13:01 lost the points and teams there) */
        if ((teams != room_points_teams && (teams == 2 || teams == 4) && room_points_teams != 0) || gone) {
            if (room_points_teams >= 2 || kept_count)
                printf("Team lobby: the room's team points start again (%s)\n", gone ? "left the room" : "team count changed");
            memset(room_points, 0, sizeof room_points);
            memset(room_points_base, 0, sizeof room_points_base);
            player_points_restart();
            if (gone) draw_best_forget();
            kept_count = kept_pending = 0;
            room_points_teams = gone ? 0 : teams;
            if (gone) away_since = now;   /* once */
        }
        if (room_points_teams == 0 && (teams == 2 || teams == 4)) room_points_teams = teams;   /* first teams in this room */
        if (racing && private_team_race()) keep_race_teams();
        else if (kept_pending && in_online_room()) restore_race_teams(teams);   /* teams may be off: it turns them on */
        if (!racing) share_room_points(teams);
        if (gone && draw_count) { draw_count = draw_next = draw_raced = 0; ++draw_serial; puts("Track draw: left the room, off"); }
        draw_frame(teams, racing);
    }
    {
        int room_teams = 1;
        if (race_settings && *race_settings) memcpy(&room_teams, *race_settings + 0x28, 4);
        const int team_room = (room_teams == 2 || room_teams == 4) && in_online_room() && !runtime_public_match_active() &&
                              is_private() && !battle_selected() && !runtime_online_mode_private_cup();
        if (team_preview && !private_team_selector_active) {   /* closed some other way */
            team_preview = team_preview_closing = 0;
            unmute_other_screens();
        }
        if (team_preview) mute_other_screens();
        /* a guest's team change reaches the host through the team screen's own timer (about 1.5 s after the
         * change): closed sooner, the host never had it and the guest showed a team the room did not (21/11) */
        static int preview_team = -1;
        static uint64_t preview_team_changed;
        if (team_preview) {
            void *plist = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
            unsigned char *me = plist ? find_player(plist, controller_player(1)) : NULL;
            int now_team = -1;
            if (me) memcpy(&now_team, me + 0xe4, 4);
            if (now_team != preview_team) {
                if (preview_team >= 0) preview_team_changed = monotonic_ms();
                preview_team = now_team;
            }
        } else {
            preview_team = -1;
            preview_team_changed = 0;
        }
        const int guest_waits = !team_room_host() && preview_team_changed &&
                                monotonic_ms() - preview_team_changed < 1700;
        if (team_preview && team_preview_closing) {   /* closed once the X / circle is let go, a few frames on */
            static int free_frames;
            free_frames = runtime_replay_buttons_held() ? 0 : free_frames + 1;
            if (free_frames >= 3 && !guest_waits) {
                free_frames = 0;
                team_preview_closing = 0;
                close_team_preview();
            }
        }
        /* R1 in the room: the team screen */
        const int r1 = runtime_replay_signal_pressed(10);
        if (team_room && r1 && runtime_online_mode_lobby_open() && !private_team_selector_active && !team_preview)
            open_team_preview();
        if (team_room)
            apply_team_pick(room_teams);
        else if (!runtime_online_mode_in_private()) {   /* out of the room: no pick, the game's colors */
            if (__atomic_load_n(&team_wanted, __ATOMIC_RELAXED) >= 0) __atomic_store_n(&team_wanted, -1, __ATOMIC_RELAXED);
            team_asked = -1;
        }
    }
    /* The game's rows (each a CGuiBehaviorOctaneLobbyMemberItem, updated every frame while its list
     * lives: member_update -> team_lobby_row) are made see-through while the list by team is drawn.
     * A row not updated lately may be gone: it is never touched again. */
    int teams = 1;
    if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
    const uint64_t now = monotonic_ms();
    const int rows_on = member_rows_shown_ms && now - member_rows_shown_ms < 300;
    const int wanted = rows_on && (teams == 2 || teams == 4) && runtime_online_mode_lobby_open() && in_online_room() &&
                       !runtime_public_match_active() && is_private() && !battle_selected() &&
                       !runtime_online_mode_private_cup() && !private_team_selector_active;
    const int alpha_at = placeable_alpha_offset();
    /* the rows themselves are only touched in their own update (team_lobby_row); here only forgotten when gone */
    member_rows_clear = wanted;
    draw_publish(wanted);
    for (int i = 0; i < MEMBER_ROWS; ++i)
        if (member_rows[i].row && now - member_rows[i].seen > 300) member_rows[i].row = NULL;
    {   /* once per room: what was found */
        static int told;
        const int room = (teams == 2 || teams == 4) && runtime_online_mode_lobby_open() && is_private();
        if (room && !told) {
            told = 1;
            int rows = 0;
            for (int i = 0; i < MEMBER_ROWS; ++i) rows += member_rows[i].row != NULL;
            printf("Team lobby: in a room with %d teams, %d member rows on screen, alpha at +0x%x -> list by team %s\n", teams,
                   rows, alpha_at, wanted ? "on" : "off");
        }
        if (!room) told = 0;
    }
    if (!wanted) {
        if (team_lobby_teams) {
            TeamLobbyMember none[8];
            memset(none, 0, sizeof none);
            team_lobby_publish(none, 0, 0);
        }
        return;
    }
    if (!team_lobby_teams) printf("Team lobby: the members list by team (%d teams)\n", teams);
    TeamLobbyMember rows[8];
    memset(rows, 0, sizeof rows);
    int count = 0, players_count = 0;
    void *players_list = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
    if (players_list) memcpy(&players_count, (unsigned char *)players_list + 12, 4);
    unsigned char **players = players_list ? pointer_at(players_list, 0x20) : NULL;
    unsigned char *locals[4] = {0};
    for (int c = 0; players_list && c < 4; ++c) locals[c] = find_player(players_list, controller_player(c + 1));
    for (int i = 0; players && players_count > 0 && players_count <= 16 && i < players_count && count < 8; ++i) {
        unsigned char *player = players[i];
        if (!player) continue;
        const char *name = pointer_at(player, 0x68);
        TeamLobbyMember *row = rows + count++;
        snprintf(row->name, sizeof row->name, "%s", name && (uintptr_t)name > 0x10000 ? name : "?");
        memcpy(&row->team, player + 0xe4, 4);
        row->ready = player[0xe9] != 0;
        for (int c = 0; c < 4; ++c) row->local |= locals[c] == player;
    }
    team_lobby_publish(rows, count, teams);
}

/* For the overlay (any thread): the members (their count) and the team count; -1 = the game's own list is shown. */
int runtime_online_team_lobby(TeamLobbyMember *out, int max, int *teams) {
    for (int tries = 0; tries < 8; ++tries) {
        const unsigned before = __atomic_load_n(&team_lobby_seq, __ATOMIC_SEQ_CST);
        if (before & 1) continue;
        TeamLobbyMember copy[8];
        memcpy(copy, team_lobby_rows, sizeof copy);
        const int count = team_lobby_count, shown_teams = team_lobby_teams;
        if (__atomic_load_n(&team_lobby_seq, __ATOMIC_SEQ_CST) != before) continue;
        const int n = count < max ? count : max;
        if (out && n > 0) memcpy(out, copy, (size_t)n * sizeof *out);
        if (teams) *teams = shown_teams;
        return shown_teams >= 2 ? n : -1;
    }
    return -1;
}

/* The lobby timer's two texts (ui/Octane_Lobby_Timer, a project of its own): TimerDesc ("MATCH BEGINS
 * IN") and the time, its next sibling (in the live menu the time's name field holds the time, so it
 * is found by place, not by name: the 20/11 log's dump). The project's root wraps them in an
 * igGuiComposition (runtime_online_mode_content). */
static int lobby_timer_texts(unsigned char **desc, unsigned char **value) {
    *desc = *value = NULL;
    unsigned char *project = handle_object(&lobby_timer_project);
    unsigned char *root = project ? pointer_at(project, 0x10) : NULL;
    if (!root) return 0;
    *desc = find_placeable(root, "TimerDesc", 0);
    unsigned char *content = runtime_online_mode_content(root);
    if (!*desc && content) *desc = find_placeable(content, "TimerDesc", 0);
    unsigned char *parent = *desc ? pointer_at(*desc, 0x40) : NULL;
    unsigned char *list = parent ? pointer_at(parent, 0x48) : NULL;
    uint32_t count = 0;
    if (list) memcpy(&count, list + 0x0c, 4);
    unsigned char **items = list ? (unsigned char **)pointer_at(list, 0x20) : NULL;
    for (uint32_t i = 0; items && count <= 16 && i + 1 < count; ++i)
        if (items[i] == *desc) { *value = items[i + 1]; break; }
    return *desc && *value;
}

/* The Ranked map countdown's time as the timer component has it (ranked_hold_countdown, every tick):
 * the one the race starts on, the same on every screen. */
static float ranked_component_left = -1.0f;
static uint64_t ranked_component_at;
static uint64_t ranked_component_room;
static uint64_t ranked_component_seed;
static int ranked_component_held;

static int ranked_timer_matches(uint64_t room,uint64_t seed) {
    /* A legacy timer can still be drawn without a ballot seed. */
    return room && room==ranked_component_room && seed==ranked_component_seed;
}

/* Ranked lobby timer, the timer artwork's own two lines (TimerDesc over TimerValue): while the room is
 * short of its minimum the label reads "WAITING" and the number below reads "2/3"; from the minimum the
 * label is the game's own and the number counts the map vote down, red and pulsing under ten seconds
 * (the timer's own LowTime animation, played here so it follows the component's time, not the GUI's).
 * The game's CGuiBehaviorTimer is stopped for this project: its update is the one counting and writing
 * TimerValue and playing that pulse (the behavior's vtable +0xd8), so the port owns both lines. Only
 * this instance's vtable is swapped, a copy: other timers of the game keep working. */
static unsigned char *timer_value, *timer_writer;
static BehaviorUpdate timer_native_update;
static void **timer_vtable;
static float timer_value_color[4], timer_value_scale[3];
static uint64_t timer_pulse_at;

static void forget_lobby_timer(void) {
    timer_writer = timer_value = NULL;
    timer_pulse_at = 0;
}

static void ABI timer_update(unsigned char *self, unsigned char *owner, float dt) {
    if (self == timer_writer) return;   /* the port writes this timer: no count, no pulse */
    if (timer_native_update) timer_native_update(self, owner, dt);
}

/* Stop the game's timer of this project (found by the text it writes, +0x50). Retried until it is
 * found; a project that opens later gets its own instance. */
static void timer_stop_native(unsigned char *desc, unsigned char *value) {
    if (timer_writer && pointer_at(timer_writer, 0) == timer_vtable) return;
    unsigned char *behavior = NULL, *node = pointer_at(desc, 0x40);
    for (int up = 0; node && up < 4 && !behavior; ++up, node = pointer_at(node, 0x40)) {
        unsigned char *behaviors = pointer_at(node, 0xe8);
        unsigned char *items = behaviors ? pointer_at(behaviors, 0x20) : NULL;
        uint32_t count = 0;
        if (behaviors) memcpy(&count, behaviors + 0x0c, 4);
        for (uint32_t i = 0; items && count <= 16 && i < count; ++i) {
            unsigned char *candidate = ((unsigned char **)items)[i];
            if (candidate && pointer_at(candidate, 0x50) == value) { behavior = candidate; break; }
        }
    }
    if (!behavior) return;
    if (!timer_vtable) {
        void **native = pointer_at(behavior, 0);
        if (!native) return;
        void **copy = malloc(0x100);
        if (!copy) return;
        memcpy(copy, native, 0x100);
        timer_native_update = (BehaviorUpdate)copy[0xd8 / 8];
        if (!timer_native_update) { free(copy); return; }
        copy[0xd8 / 8] = (void *)timer_update;
        timer_vtable = copy;
    }
    timer_writer = behavior;
    memcpy(behavior, &timer_vtable, sizeof timer_vtable);
    printf("Ranked lobby: the game's timer stopped (update %p)\n", (void *)timer_native_update);
}

static int ranked_waiting_players(void);
struct ranked_hold_display { int players, minimum, waiting, seconds; };
static struct ranked_hold_display ranked_hold_display(int seated,int local,int minimum,
                                                       int64_t elapsed,float remaining) {
    const int players=seated>0 && seated<=8 ? seated : local;
    /* The server freezes the ballot while peer objects are being rebuilt.
     * The display can outlive the native timer. Never count down locally. */
    const float left=elapsed>=0 ? 60.f-(float)elapsed/1000.f : remaining;
    const int seconds=left<0.f ? -1 : (int)ceilf(fmaxf(5.f,fminf(left,60.f)));
    return (struct ranked_hold_display){players,minimum,players>0 && players<minimum,seconds};
}
static int ranked_retained_display(int survivor,struct ranked_hold_display *display) {
    /* During promotion the retired native room owner can briefly report
     * room zero. The authenticated handoff still owns this screen. */
    /* The late-packet guard outlives the freeze. Once the live clock
     * resumes, paint the ticking value even if an old close is in flight. */
    const int guard=runtime_public_vote_keep_screen();
    const int keep=guard && runtime_public_vote_recovering();
    if (!guard && !(runtime_ranked_active() && runtime_public_found_room())) return 0;
    const uint64_t seed=runtime_ranked_vote_seed();
    const int current=seed && ranked_timer_matches(runtime_public_room(),seed);
    if (!keep && !survivor &&
        !(current && ranked_component_held && (guard || monotonic_ms()-ranked_component_at<1000))) return 0;
    *display=ranked_hold_display(runtime_public_vote_players(),ranked_waiting_players(),
                                runtime_public_ranked_min_players(),seed ? runtime_public_vote_elapsed(seed) : -1,
                                current ? ranked_component_left : -1.f);
    /* During the first replacement frame the new timer may not have
     * ticked yet. A locked ballot still has a valid five-second floor. */
    if (display->seconds<0 && guard && seed && runtime_public_countdown_locked(seed))
        display->seconds=5;
    return 1;
}

/* Use the same countdown and rounding as the label on this client. A
 * retained ballot can display WAITING while its old timer still reads 05.
 * A new room must never inherit that timer. Only inspect this on the UI thread. */
enum { RANKED_LOBBY_EXIT_SECONDS = 12, RANKED_REFILL_BACK_MS = 10000 };
struct ranked_back_policy {
    uint64_t room, seed, unlock_at;
    int counting, locked;
};
static struct ranked_back_policy ranked_back;

static int ranked_back_step(struct ranked_back_policy *gate, uint64_t room, uint64_t seed,
                            int waiting, int seconds, uint64_t now) {
    if (!room || !seed || room != gate->room || seed != gate->seed)
        *gate = (struct ranked_back_policy){.room=room, .seed=seed};
    if (!room || !seed) return 0;
    if (waiting) {
        /* Start once on countdown -> WAITING. Heartbeats and a second
         * host election during the same wait cannot extend the delay. */
        if (gate->counting) gate->unlock_at = now + RANKED_REFILL_BACK_MS;
        gate->counting = 0;
        gate->locked = 0;
        return now < gate->unlock_at;
    }
    /* A missing tick or replacement timer is not a new countdown. Keep
     * the last decision for this room and ballot until the clock returns. */
    if (seconds < 0) return gate->locked || now < gate->unlock_at;
    gate->counting = 1;
    gate->unlock_at = 0;
    gate->locked = seconds <= RANKED_LOBBY_EXIT_SECONDS;
    return gate->locked;
}

static int ranked_back_for_display(int retained, const struct ranked_hold_display *display) {
    if (matchmaking_private_project || ranked_track_active ||
        (!retained && (!runtime_ranked_active() || !runtime_public_match_active()))) {
        ranked_back = (struct ranked_back_policy){0};
        return 0;
    }
    const uint64_t room = runtime_public_room(), seed = runtime_ranked_vote_seed();
    const uint64_t now = monotonic_ms();
    const int waiting = retained ? display->waiting : runtime_online_mode_ranked_waiting();
    /* Input may be the first callback after a long frame. A last-seconds
     * sample from this ballot still counts, except across a refill wait. */
    const int refilling = ranked_back.room==room && ranked_back.seed==seed && ranked_back.unlock_at;
    const int current = ranked_timer_matches(room,seed) && ranked_component_at &&
        ranked_component_left >= 0.f && ranked_component_left <= 60.f &&
        (now - ranked_component_at < 1000 ||
         (!refilling && ranked_component_left <= RANKED_LOBBY_EXIT_SECONDS));
    const int seconds = retained ? display->seconds : current ? (int)ceilf(ranked_component_left) : -1;
    return ranked_back_step(&ranked_back, room, seed, waiting, seconds, now);
}

int runtime_online_mode_ranked_exit_locked(void) {
    struct ranked_hold_display display = {0};
    const int retained = ranked_retained_display(runtime_public_waiting_for_opponent(), &display);
    return ranked_back_for_display(retained, &display);
}

/* Native matchmaking uses legend slot 2 for the localized Back icon and
 * label. Change only this project's entry. Input signal 9 is distinct. */
static void ranked_back_legend(void *project, int locked) {
    if (!project || !add_legend || !gui_manager || !*gui_manager) return;
    if (ranked_back_hidden == locked && !(locked && ranked_back_refresh)) return;
    unsigned char *remove = pointer_at(*gui_manager,0xf0);
    void *vtable = pointer_at(project,0);
    ProjectEvent dispatch = vtable ? (ProjectEvent)pointer_at(vtable,0xb0) : NULL;
    if (!remove || !dispatch) return;
    ranked_back_hidden = locked;
    ranked_back_refresh = 0;
    if (locked) {
        int saved, button = 2;
        memcpy(&saved,remove+0x18,sizeof saved);
        memcpy(remove+0x18,&button,sizeof button);
        dispatch(project,remove);
        memcpy(remove+0x18,&saved,sizeof saved);
    } else {
        char *label = NULL;
        add_legend(project,2,&label,1);
    }
}

static char ranked_timer_desc[96];
static const char *ranked_countdown_title(void) {
    return ranked_timer_desc[0] && !runtime_text_is(ranked_timer_desc,"SEARCHING") &&
        !runtime_text_is(ranked_timer_desc,"WAITING") ? ranked_timer_desc : runtime_text("Match Begins In");
}
static void ranked_waiting_timer(void) {
    static int shown;
    const int survivor = runtime_public_waiting_for_opponent();
    const int found = runtime_public_found_room();
    const int ranked = runtime_ranked_active();
    struct ranked_hold_display display={0};
    const int retained=ranked_retained_display(survivor,&display);
    int elapsed = 0, timeout, range, search_ranked;
    const int searching = !retained && survivor &&
        runtime_matchmaking_view(&elapsed, &timeout, &range, &search_ranked);
    const int active = searching || retained || (ranked && found && runtime_public_match_active());
    if (!active && !shown) return;
    unsigned char *desc, *value;
    if (!lobby_timer_texts(&desc, &value)) {
        if (!active) shown = 0;   /* that lobby is gone: a new one starts with its own timer */
        return;
    }
    if (value != timer_value) {   /* a new timer project */
        shown = 0;
        timer_value = value;
        timer_pulse_at = 0;
        timer_writer = NULL;
        memcpy(timer_value_color, value + 0xc0, sizeof timer_value_color);
        memcpy(timer_value_scale, value + 0x84, sizeof timer_value_scale);
    }
    const int waiting = retained ? display.waiting : runtime_online_mode_ranked_waiting();
    const int timed = ranked_component_left >= 0.0f && monotonic_ms() - ranked_component_at < 1000 &&
                      ranked_timer_matches(runtime_public_room(),runtime_ranked_vote_seed());
    if (active && (searching || retained || waiting || timed)) {
        if (!shown) {
            const char *d = pointer_at(desc, 0x30);
            snprintf(ranked_timer_desc, sizeof ranked_timer_desc, "%s", d && (uintptr_t)d >= 0x10000 ? d : "");
            printf("Ranked lobby: the port writes the timer (label \"%s\")\n", ranked_timer_desc);
        }
        timer_stop_native(desc, value);
        char text[128];
        int seconds = -1;
        if (searching) {
            set_text(desc, runtime_text("SEARCHING"));
            snprintf(text, sizeof text, "%02d:%02d", elapsed / 60, elapsed % 60);
            set_text(value, text);
        } else if (waiting) {
            snprintf(text, sizeof text, "%s", runtime_text("WAITING"));
            set_text(desc, text);
            snprintf(text, sizeof text, "%d/%d", retained ? display.players : ranked_waiting_players(),
                     retained ? display.minimum : runtime_public_ranked_min_players());
            set_text(value, text);
        } else if (!retained || display.seconds>=0) {
            seconds = retained ? display.seconds : (int)ceilf(ranked_component_left);
            if (seconds < 0) seconds = 0;
            if (seconds > 99) seconds = 99;
            set_text(desc, ranked_countdown_title());
            snprintf(text, sizeof text, "%02d", seconds);
            set_text(value, text);
        }
        if (hide_placeable) hide_placeable(value, 0);
        if (seconds >= 0 && seconds <= 10) {
            const uint64_t now = monotonic_ms();
            if (now - timer_pulse_at >= 800) {   /* the animation runs 0.77 s: played again for a pulse */
                static int told;
                timer_pulse_at = now;
                if (!told) { told = 1; puts("Ranked lobby: the timer's own LowTime animation (red pulse)"); }
                if (gui_animation_tag_type && *gui_animation_tag_type)
                    play_named_gui_animation(value, "LowTime");
            }
        } else {
            memcpy(value + 0xc0, timer_value_color, sizeof timer_value_color);
            memcpy(value + 0x84, timer_value_scale, sizeof timer_value_scale);
        }
        shown = 1;
        return;
    }
    if (!shown) return;
    if (ranked_timer_desc[0]) set_text(desc, ranked_timer_desc);
    if (hide_placeable) hide_placeable(value, 0);
    memcpy(value + 0xc0, timer_value_color, sizeof timer_value_color);
    memcpy(value + 0x84, timer_value_scale, sizeof timer_value_scale);
    timer_writer = NULL;   /* the game's timer runs again */
    shown = 0;
    puts("Ranked lobby: the game's timer is back");
}

/* ---- Tacho: the overlay's player card (main online menu) and Mode Select panel ---------------------------------
 * Filled on the game's thread here, where the menus' behaviour runs: the main online menu's root is named
 * OCTR_MAIN_LOBBY (scripts/lobby_layout.py). */
static pthread_mutex_t overlay_info_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t main_menu_ms;
static OnlinePlayerCard player_card_info;

static void upper_ascii(char *s) {
    for (; *s; ++s) if (*s >= 'a' && *s <= 'z') *s -= 32;
}

static void fill_player_card(void) {
    OnlinePlayerCard c;
    memset(&c, 0, sizeof c);
    const char *me = runtime_np_get_online_name();
    if (me) snprintf(c.name, sizeof c.name, "%s", me);
    int tier = 0, mmr = 0, placements = 0, position = 0;
    c.ready = me && runtime_ranked_profile(me, 0, &tier, &mmr, &placements, &position);
    c.tier_index = tier;
    c.mmr = mmr;
    c.position = position;
    c.placements = placements;
    snprintf(c.tier, sizeof c.tier, "%s", runtime_text(runtime_ranked_tier_name(0, tier)));
    upper_ascii(c.tier);
    snprintf(c.rank_word, sizeof c.rank_word, "%s", runtime_text("RANK"));
    pthread_mutex_lock(&overlay_info_lock);
    player_card_info = c;
    main_menu_ms = monotonic_ms();
    pthread_mutex_unlock(&overlay_info_lock);
}

/* Any thread: 1 while the main online menu is on screen, with the local player's ranked card. */
int runtime_online_player_card(OnlinePlayerCard *out) {
    pthread_mutex_lock(&overlay_info_lock);
    const int on = main_menu_ms && monotonic_ms() - main_menu_ms < 300;
    if (on && out) *out = player_card_info;
    pthread_mutex_unlock(&overlay_info_lock);
    return on;
}

/* Any thread: 1 while the Mode Select screen ("go to lobby", Game Mode, Race Type) is on screen, not for Ranked
 * (its own notice and badge are there): the mode its selector shows (icon file name, title, description) and
 * the race type when Cup is picked. Selector: 0 Normal, 1 Itemless, 2 Battle, 3 N.Sane, 4 Elimination,
 * 5 Crossworld. */
int runtime_online_mode_choice(char *icon, size_t icon_size, char *title, size_t title_size, char *text, size_t text_size) {
    const uint64_t at = __atomic_load_n(&mode_select_updated_ms, __ATOMIC_RELAXED);
    if (!mode_select_active || !at || monotonic_ms() - at > 300 || runtime_ranked_selected()) return 0;
    static const char *const icons[] = {"normal", "itemless", "battle", "nsane", "elimination", "crossworld"};
    static const char *const names[] = {"NORMAL", "ITEMLESS", "BATTLE", "N.SANE MODE", "ELIMINATION", "WARPED"};
    static const char *const texts[] = {
        "Classic race with items: the first to cross the finish line wins.", "No items: pure driving and boosts.",
        "Battle arenas: knock out your rivals with items.", "Two items at once: chaos from start to finish.",
        "Every so often the last place is out. The last one standing wins.",
        "Every lap is on another track, drawn at random. The portal shows which one."};
    const int m = selector_mode_index >= 0 && selector_mode_index <= 5 ? selector_mode_index : 0;
    const int cup = m != 2 && is_private() && private_cup_selected;
    if (icon) snprintf(icon, icon_size, "%s", icons[m]);
    if (title) {
        if (m == 2) snprintf(title, title_size, "%s", runtime_text(names[m]));
        else snprintf(title, title_size, "%s - %s", runtime_text(cup ? "CUP" : "SINGLE"), runtime_text(names[m]));
    }
    if (text) {
        snprintf(text, text_size, "%s", runtime_text(texts[m]));
        if (cup) snprintf(text + strlen(text), text_size - strlen(text), " %s",
                          runtime_text("Several tracks in a row: whoever scores the most points wins."));
    }
    return 1;
}

/* Tacho: the main online menu is the one on screen (not under Options, the friend list...): its Ranked button
 * (lobby_layout.py names it) is shown (no 0x400 flag, alpha over a half) along its parents up to the root. */
static int main_menu_in_front(unsigned char *root) {
    unsigned char *button = find_placeable(root, "OCTR_RANKED_BUTTON", 0);
    if (!button) return 1;
    for (int depth = 0; button && depth < 16; depth++) {
        if ((*(uint32_t *)(button + 0xc) & 0x400) || *(float *)(button + 0xe0) < 0.5f) return 0;
        if (button == root) break;
        button = pointer_at(button, 0x40);
    }
    return 1;
}

static void ranked_ballot_tick(void);
static void ranked_members_tick(void);
static void ABI lobby_update(unsigned char *self, unsigned char *owner, float dt) {
    __atomic_store_n(&lobby_updated_ms, monotonic_ms(), __ATOMIC_RELAXED);
    const char *tag = owner ? pointer_at(owner, 0x28) : NULL;
    if (tag && (uintptr_t)tag < 0x10000) tag = NULL;
    if (tag && !strcmp(tag, "OCTR_MAIN_LOBBY") && main_menu_in_front(owner)) fill_player_card();
    {   /* the menus this behavior runs in, by their tag: the private room's own (OCTR_PRIVATE_LOBBY) or any other,
         * untagged too (the online menus after leaving it); the last one seen says where the player is */
        const int private_menu = tag && !strcmp(tag, "OCTR_PRIVATE_LOBBY");
        if (private_menu) private_lobby_ms = monotonic_ms();
        if (private_lobby_last != private_menu) {
            private_lobby_last = private_menu;
            printf("Team lobby: lobby menu \"%.40s\" (%s)\n", tag ? tag : "(no tag)", private_menu ? "the private room" : "not the room");
        }
    }
    if (runtime_hof_active() && owner) {
        /* Native update receives a behavior context, whose +0x20 is the project. */
        unsigned char *project = pointer_at(owner, 0x20);
        void *root = project ? pointer_at(project, 0x10) : NULL;
        runtime_hof_update(runtime_online_mode_content(root), project);
    }
    const int public_lobby = tag && !strcmp(tag, "OCTR_PUBLIC_LOBBY");
    const unsigned generation = lobby_project_generation;
    original_lobby_update(self, owner, dt);
    refresh_lobby_members_visibility();
    runtime_public_itemless_update();
    /* A rebind above can replace the timer, destroy the old owner or
     * dispatch a nested close. Resolve all panels after that work, in
     * this frame. Never dereference the previous root after an unload. */
    if (generation == lobby_project_generation) refresh_lobby_card(owner);
    if ((public_lobby && generation == lobby_project_generation) ||
        (!matchmaking_private_project && runtime_public_vote_keep_screen())) {
        ranked_members_tick();
        ranked_ballot_tick();
    }
    ranked_waiting_timer();
    runtime_party_experiment_tick();
    if (runtime_private_party_update()) return;
    resume_private_map();
}

/* The searching panel is a clone of the lobby countdown, and the game prepares its artwork the
 * first time it is drawn: that single frame stalled the search start for up to 2 s (log 20/11
 * 12:38, Play pressed, 1.9 s frozen, one image registered). Draw it once, at one pixel, as soon
 * as the lobby appears, so the work happens before the queue and the artwork stays cached. */

static void panel_visibility(unsigned char *panel, int active) {
    if (active) {
        if (search_panel_shrunk && memcmp(panel+0x90,search_panel_size,sizeof search_panel_size)) {
            memcpy(panel+0x90,search_panel_size,sizeof search_panel_size);
            *(unsigned *)(panel+12)|=0x1000;
        }
        search_panel_shrunk=0;
        search_panel_prewarm=0;
        hide_placeable(panel,0);
    } else if (search_panel_prewarm>0) {
        if (!search_panel_shrunk) {
            memcpy(search_panel_size,panel+0x90,sizeof search_panel_size);
            const float pixel[]={1.0f,1.0f};
            memcpy(panel+0x90,pixel,sizeof pixel);
            search_panel_shrunk=1;
        }
        *(unsigned *)(panel+12)|=0x1000;
        hide_placeable(panel,0); /* one frame at one pixel: its artwork is prepared now */
        --search_panel_prewarm;
    } else hide_placeable(panel,1);
}

enum matchmaking_label { MATCH_SEARCH, MATCH_WAIT, MATCH_PAUSE };
static void matchmaking_labels(unsigned char *node, int active, int elapsed, int timeout, int range, int ranked,
                               enum matchmaking_label label, int depth) {
    if (!node || depth>16) return;
    const char *tag=pointer_at(node,0x28);
    const int panel=tag && !strcmp(tag,"OCTR_SEARCH_PANEL");
    if (tag && active) {
        if (!strcmp(tag,"OCTR_SEARCH_TITLE") || !strcmp(tag,"OCTR_SEARCH_TIME")) {
            const int title=!strcmp(tag,"OCTR_SEARCH_TITLE");
            const float offset=title ? (ranked ? -28.0f : -15.5f) : (ranked ? 0.0f : 12.5f);
            const float position[]={-39.0f,84.0f+offset};
            if (memcmp(node+0x60,position,sizeof position)) {
                memcpy(node+0x60,position,sizeof position);
                *(unsigned *)(node+12)|=0x1000;
            }
        }
        if (!strcmp(tag,"OCTR_SEARCH_TITLE"))
            set_text(node,label==MATCH_WAIT ? runtime_text("WAITING") :
                          label==MATCH_PAUSE ? ranked_countdown_title() : "SEARCHING");
        else if (!strcmp(tag,"OCTR_SEARCH_TIME")) {
            char text[48];
            if (label==MATCH_WAIT) snprintf(text,sizeof text,"%d/%d",elapsed,timeout);
            else if (label==MATCH_PAUSE) snprintf(text,sizeof text,"%02d",elapsed);
            else if (!ranked) snprintf(text,sizeof text,"%02d:%02d",elapsed/60,elapsed%60);
            else snprintf(text,sizeof text,"%02d:%02d / %02d:%02d",elapsed/60,elapsed%60,timeout/60,timeout%60);
            set_text(node,text);
        } else if (!strcmp(tag,"OCTR_SEARCH_RANGE")) {
            hide_placeable(node,!ranked);
            if (ranked) {
                char text[64];
                if (range<0) snprintf(text,sizeof text,"ALL RANKS");
                else if (range>400) snprintf(text,sizeof text,runtime_text("WIDENED: %d MMR"),range);
                else if (range>0) snprintf(text,sizeof text,runtime_text("RANGE: %d MMR"),range);
                else snprintf(text,sizeof text,"CHECKING RANGE");
                set_text(node,text);
            }
        }
    }
    unsigned char *children=pointer_at(node,0x48);
    int count=children ? *(int *)(children+12) : 0;
    void **items=children ? pointer_at(children,0x20) : NULL;
    for (int i=0;items && count<=256 && i<count;++i)
        matchmaking_labels(items[i],active,elapsed,timeout,range,ranked,label,depth+1);
    /* Prepare both replacement labels before exposing the parent. */
    if (panel) panel_visibility(node,active);
}

int runtime_online_mode_matchmaking_cancel(int route) {
    void *project=handle_object(&matchmaking_project);
    void **type=matchmaking_private_project ? private_lobby_close_type : gui_input_type;
    if (!project || !type || !*type || (matchmaking_private_project && route!=2)) return 0;
    unsigned char *event=create_gui_object(*type,NULL,0);
    if (!event) return 0;
    const int signal=route==2 ? 0x10002 : route ? 0x10001 : 0x10000,controller=1;
    if (!matchmaking_private_project) {
        memcpy(event+0x18,&signal,4);memcpy(event+0x1c,&controller,4);
    }
    if (route!=2) matchmaking_return_mode=selector_mode_index;
    runtime_public_itemless_menu_return();
    /* Native enter-lobby events target the registered menu after Private closes. */
    if (matchmaking_private_project && race_manager && *race_manager)
        set_string((unsigned char *)*race_manager+0xdf0,"Octane_Lobby_WaitingRoom");
    original_project_event(project,event);
    release_gui_animation_tag(event);
    assign_handle((unsigned char *)&matchmaking_project,NULL);
    return 1;
}

/* The search / public room screen (Octane_Lobby_Matchmaking, root tag OCTR_PUBLIC_LOBBY) is open. */
int runtime_online_mode_matchmaking_screen(void) {
    return handle_object(&matchmaking_project) != NULL;
}

/* The same Back action closes customization, popups and the public lobby.
 * Only an input delivered to the live public lobby marks a room exit. */
int runtime_online_mode_public_input(const void *project) {
    return project && !matchmaking_private_project && project==handle_object(&matchmaking_project);
}

/* The room's screen opened for a player still on the online menu once in a matchmaking room (the Ranked background
 * search's direct entry, runtime_public_itemless.c), as the menus' enter-the-lobby node 0xeb81c0 does it past its
 * checks: Octane_Lobby_Matchmaking opened with 0x986820 (the node's options: +0x08 0xfffffffe00000005, +0x18 the
 * first local player's +0xb0, +0x1c -1; player -1), then Octane_Lobby_Main closed with 0x97e200. The node itself
 * returns at once for the session's host (its guests' side of the host's "go to the lobby"); run with the host flag
 * cleared, the screen came up but no map countdown nor vote started (01/12 test 15). Returns 1 when opened. */
int runtime_online_mode_open_matchmaking_room(void) {
    if (handle_object(&matchmaking_project)) return 0;
    if (!open_project || !gui_manager || !*gui_manager || !finish_project_context) {
        puts("Online UI: the room's screen: no open function");
        return 0;
    }
    int local = -1;
    void *list = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
    const int count = list ? *(const int *)((unsigned char *)list + 0xc) : 0;
    unsigned char **items = list ? pointer_at(list, 0x20) : NULL;
    for (int i = 0; items && i < count && i < 64; ++i) {
        unsigned slot = 0;
        if (!items[i]) continue;
        memcpy(&slot, items[i] + 0x20, 4);
        if (slot < 8) { memcpy(&local, items[i] + 0xb0, 4); break; }
    }
    unsigned char options[0x28] = {0}, context[0x10] = {0};
    const uint64_t kind = 0xfffffffe00000005ull;
    const int none = -1;
    memcpy(options + 0x08, &kind, 8);
    memcpy(options + 0x18, &local, 4);
    memcpy(options + 0x1c, &none, 4);
    void *result = NULL;
    printf("Online UI: opening Octane_Lobby_Matchmaking for the room (local player %d)\n", local);
    open_project(&result, *gui_manager, "Octane_Lobby_Matchmaking", options, -1, context, 0.0f);
    finish_project_context(context);
    assign_handle(context + 8, NULL);
    assign_handle(context, NULL);
    const int opened = result != NULL;
    assign_handle((unsigned char *)&result, NULL);
    unsigned char *menu = handle_object(&lobby_main_project);
    if (opened && menu && close_gui_project) {
        void *keep = NULL;
        make_handle(&keep, menu);   /* alive until the game is done with it */
        close_gui_project(*gui_manager, NULL, 0, menu);
        assign_handle((unsigned char *)&keep, NULL);
        puts("Online UI: Octane_Lobby_Main closed under the room's screen");
    }
    assign_handle((unsigned char *)&lobby_main_project, NULL);
    return opened;
}

int runtime_online_mode_matchmaking_timeout(void) {
    return runtime_online_mode_matchmaking_cancel(0);
}

void runtime_online_mode_matchmaking_update(unsigned char *root) {
    const char *tag=root ? pointer_at(root,0x28) : NULL;
    matchmaking_private_project=tag && !strcmp(tag,"OCTR_PRIVATE_LOBBY");
    void *project=root ? pointer_at(root,0x20) : NULL;
    if (project && handle_object(&matchmaking_project)!=project) {
        assign_handle((unsigned char *)&matchmaking_project,NULL);
        make_handle(&matchmaking_project,project);
        if (handle_object(&matchmaking_project)==project) ++matchmaking_project_generation;
        ranked_back_hidden = ranked_back_refresh = 0;
        /* A new lobby project: draw the searching panel once early, off the queue. */
        search_panel_prewarm=1;
        search_panel_shrunk=0;
    }
    if (matchmaking_private_project) return;
    int elapsed=0,timeout=180,range=0,ranked=0;
    struct ranked_hold_display display={0};
    const int survivor=runtime_public_waiting_for_opponent();
    const int retained=ranked_retained_display(survivor,&display);
    const int active=!retained && runtime_matchmaking_view(&elapsed,&timeout,&range,&ranked);
    /* A replacement project must never prewarm a visible Search label. */
    if (retained) search_panel_prewarm=0;
    enum matchmaking_label label=MATCH_SEARCH;
    if (retained && (display.waiting || display.seconds>=0)) {
        label=display.waiting ? MATCH_WAIT : MATCH_PAUSE;
        elapsed=display.waiting ? display.players : display.seconds;
        timeout=display.minimum;
    }
    unsigned char *desc, *value;
    const int native_timer = (retained || survivor) &&
        lobby_timer_texts(&desc, &value) && placeable_shown(desc, NULL) && placeable_shown(value, NULL);
    /* The timer belongs to the native peer session. Keep the room's copy
     * on its original anchor until the first replacement peer spawns. */
    static int showing_copy;
    const int copy=retained && label!=MATCH_SEARCH && !native_timer;
    if (copy!=showing_copy) {
        showing_copy=copy;
        if (copy) printf("Ranked lobby: holding room panel without native timer (%d/%d, %ds)\n",
                         display.players,display.minimum,display.seconds);
    }
    matchmaking_labels(root,(active || label!=MATCH_SEARCH) && !native_timer,elapsed,timeout,range,ranked,label,0);
    if (project && project == handle_object(&matchmaking_project))
        ranked_back_legend(project, ranked_back_for_display(retained, &display));
}

static void refresh_lobby_card(unsigned char *owner) {
    if (!owner) return;
    const char *tag = pointer_at(owner, 0x28);
    if (tag && !strcmp(tag, "OCTR_PUBLIC_LOBBY")) {
        runtime_online_mode_matchmaking_update(owner);
        /* Party members can retain private scene/selector state in public. */
        int type = 0;
        if (network && *network) memcpy(&type, *network + 0x13c, sizeof type);
        const int ranked = runtime_ranked_active() || runtime_public_vote_keep_screen();
        if (type != 2) {
            update_card(owner, NULL, ranked
                        ? (runtime_public_itemless_lobby_mode() ? "RANKED - ITEMLESS" : "RANKED - NORMAL")
                        : (runtime_public_itemless_lobby_mode() ? "SINGLE RACE - ITEMLESS" : "SINGLE RACE - NORMAL"), NULL, 0);
        }
        const int mode = runtime_public_itemless_lobby_mode() ? 1 : 0;
        const char *me = runtime_np_get_online_name();
        int ignored_mode = mode;
        const int tier = ranked && me ? runtime_ranked_tier(me, &ignored_mode) : 1;
        char mmr[32];
        snprintf(mmr, sizeof mmr, "MMR %d", ranked && me ? runtime_ranked_mmr(me) : 0);
        update_rank_card(owner, ranked, mode, tier,
            runtime_ranked_tier_name(mode, tier), mmr, "", 0, 0);
        return;
    }
    if (tag && !strcmp(tag, "OCTR_PRIVATE_LOBBY")) runtime_online_mode_matchmaking_update(owner);
    if (battle_selected() || !runtime_online_mode_in_private()) return;
    if (!tag || strcmp(tag, "OCTR_PRIVATE_LOBBY")) return;
    const int cup_mode = runtime_online_mode_private_cup();
    unsigned char *cup = cup_mode ? current_cup() : NULL;
    void *preview = cup ? pointer_at(cup, 0x58) : NULL;
    const char *name = cup ? pointer_at(cup, 0x30) : cup_mode ? "SELECT CUP" : NULL;
    if (!cup_mode && race_manager && *race_manager) {
        unsigned char *settings = pointer_at(*race_manager, 0xde8);
        const char *map = settings ? pointer_at(settings, 0x10) : NULL;
        unsigned char *zone = map ? find_zone(*zone_manager, map) : NULL;
        unsigned char *data = zone ? pointer_at(zone, 0x1b8) : NULL;
        if (zone) name = pointer_at(zone, 0xa0);
        if (data) preview = pointer_at(data, 0x18);
    }
    char mode[48];
    /* Show the chosen/adopted mode even before another player sends game traffic. */
    snprintf(mode, sizeof mode, "%s RACE - %s", cup_mode ? "CUP" : "SINGLE",
             runtime_speed_mode_enabled() ? "ITEMLESS" : runtime_nsane_mode_enabled() ? "N.SANE MODE" :
             runtime_elimination_mode_enabled() ? "ELIMINATION" : runtime_crossworld_mode_enabled() ? "WARPED" : "NORMAL");
    update_card(owner, name, mode, preview, 0);
}

/* Private settings dispatch this native GUI update after constructing its track
 * name, preview and mode. Decorate it here, after the network settings are applied. */
static void ABI private_lobby_update(unsigned char *project, unsigned char *event) {
    unsigned char *cup = runtime_online_mode_private_cup() ? current_cup() : NULL;
    if (cup) {
        set_string(event + 0x18, pointer_at(cup, 0x30));
        assign_handle(event + 0x20, pointer_at(cup, 0x58));
        const int cup_mode = 6;
        memcpy(event + 0x28, &cup_mode, 4);
    }
    typedef void (ABI *Dispatch)(void *, void *);
    Dispatch dispatch = (Dispatch)pointer_at(pointer_at(project, 0), 0xb0);
    dispatch(project, event);
    /* Native projects wrap their menu in an igGuiComposition asset. */
    unsigned char *root = pointer_at(project, 0x10);
    refresh_lobby_card(root);
    unsigned char *composition = root ? handle_object((void **)(root + 0x38)) : NULL;
    if (composition && pointer_at(composition, 0) == composition_vtable)
        refresh_lobby_card(pointer_at(composition, 0x20));
}

static void update_timer_label(unsigned char *row, const char *text, int depth) {
    if (!row || depth > 16) return;
    const char *name = pointer_at(row, 0x28);
    if (name && !strcmp(name, "TimerDesc")) set_text(row, text);
    unsigned char *children = pointer_at(row, 0x48);
    int count = 0;
    if (children) memcpy(&count, children + 12, 4);
    void **items = children ? pointer_at(children, 0x20) : NULL;
    for (int i = 0; items && i < count; ++i) update_timer_label(items[i], text, depth + 1);
}

static void ABI timer_event(unsigned char *self, void *event, void *owner) {
    original_timer_event(self, event, owner);
    if (!owner) return;
    const char *name = pointer_at(owner, 0x28);
    if (!name || strcmp(name, "OCTR_PRIVATE_RETURN_TIMER")) return;
    if (team_ranking_project) {
        /* Keep the countdown beside the result panel, clear of its winner title. */
        const float x = 1050.0f;
        memcpy((unsigned char *)owner + 0x60, &x, sizeof x);
        unsigned flags;
        memcpy(&flags, (unsigned char *)owner + 12, sizeof flags);
        flags |= 0x1000;
        memcpy((unsigned char *)owner + 12, &flags, sizeof flags);
    }
    if (!runtime_online_mode_private_cup()) return;
    const int index = current_cup_index();
    if (index < 0 || index >= 3) return;
    char title[32];
    snprintf(title, sizeof title, "NEXT RACE %d/4", index + 2);
    update_timer_label(owner, title, 0);
}

static void ABI cup_item_event(unsigned char *self, void *event, void *owner) {
    original_cup_item(self, event, owner);
    if (!owner || !runtime_online_mode_private_cup()) return;
    unsigned char *children = pointer_at(owner, 0x48);
    int count = 0;
    if (children) memcpy(&count, children + 12, 4);
    if (count != 2) return;
    unsigned char *stars = pointer_at(pointer_at(children, 0x20), 8);
    if (!stars) return;
    unsigned flags;
    memcpy(&flags, stars + 12, 4);
    flags |= 0x1400;
    memcpy(stars + 12, &flags, 4);
}

static int race_type_selector(const unsigned char *self) {
    const char *name = pointer_at(self, 0x148);
    return runtime_text_is(name, "RACE TYPE");
}

static int battle_selected(void) {
    /* The host's selector changes before the asynchronous lobby game type. */
    if (remote_cup_selected < 0) return selector_mode_index == 2;
    if (remote_cup_selected) return 0; /* Valid host CUP overrides a previous lobby's Battle type. */
    int type = 0;
    if (network && *network) memcpy(&type, *network + 0x13c, sizeof type);
    return type == 2;
}

int runtime_online_mode_private_cup(void) {
    if (runtime_public_match_active()) return 0;
    return private_cup_race_active || (runtime_online_mode_in_private() && !battle_selected() &&
        (remote_cup_selected >= 0 ? remote_cup_selected : private_cup_selected));
}

/* The private room's track is one that older versions do not have (BB_NEWER_TRACKS, zones from run.py): their games
 * could not load it. The track is the private settings' (race manager +0xde8, +0x10), as on the lobby's card. */
int runtime_online_mode_private_newer_track(void) {
    const char *list = getenv("BB_NEWER_TRACKS");
    if (!list || !*list || !race_manager || !*race_manager || battle_selected()) return 0;
    unsigned char *settings = pointer_at(*race_manager, 0xde8);
    const char *map = settings ? pointer_at(settings, 0x10) : NULL;
    const char *zone = map && (uintptr_t)map > 0x10000 ? strrchr(map, '/') : NULL;
    if (!zone || !zone[1]) return 0;
    const size_t length = strlen(++zone);
    for (const char *p = list; *p;) {
        const size_t n = strcspn(p, ",");
        if (n == length && !strncasecmp(p, zone, n)) return 1;
        p += n + (p[n] == ',');
    }
    return 0;
}

int runtime_online_mode_private_teams(void) {
    if (!runtime_online_mode_private_single_options() || !race_settings || !*race_settings) return 0;
    int teams = 1;
    memcpy(&teams, *race_settings + 0x28, sizeof teams);
    return teams == 2 || teams == 4;
}

int runtime_online_mode_private_single_options(void) {
    return private_state && is_private() && !battle_selected() && !runtime_online_mode_private_cup();
}

static unsigned char *row_behavior(unsigned char *row) {
    if (!row) return NULL;
    unsigned char *list = pointer_at(row, 0xe8);
    if (!list) return NULL;
    int count;
    memcpy(&count, list + 0x0c, sizeof count);
    void *items = pointer_at(list, 0x20);
    return count > 0 && items ? pointer_at(items, 0) : NULL;
}

static int collision_selector(const unsigned char *self) {
    const char *name = pointer_at(self, 0x148);
    return runtime_text_is(name, "COLLISION");
}

static void collision_selector_visibility(unsigned char *self, unsigned char *owner) {
    if (!owner) return;
    const int shown = is_private() && !battle_selected() && runtime_speed_mode_enabled();
    unsigned flags;
    memcpy(&flags, owner + 12, 4);
    flags = shown ? ((flags & ~0x1400u) | 0x1000u) : flags | 0x1400u;
    memcpy(owner + 12, &flags, 4);
    unsigned char *group = pointer_at(owner, 0x40);
    if (group) {
        const float x = shown ? 65.0f : 0.0f;
        const float height = shown ? 180.0f : 0.0f;
        float previous_height;
        memcpy(&previous_height, group + 0x64, 4);
        /* Track and the selector staircase are separate children of the same panel. */
        unsigned char *root = group;
        for (int i = 0; root && i < 9; ++i) root = pointer_at(root, 0x40);
        unsigned char *panel = root ? pointer_at(root, 0x40) : NULL;
        unsigned char *children = panel ? pointer_at(panel, 0x48) : NULL;
        int count = 0;
        if (children) memcpy(&count, children + 12, 4);
        void **items = children ? pointer_at(children, 0x20) : NULL;
        for (int i = 0; items && i < count; ++i) {
            unsigned char *child = items[i];
            float y;
            memcpy(&y, child + 0x64, 4);
            y -= height - previous_height;
            memcpy(child + 0x64, &y, 4);
        }
        memcpy(group + 0x60, &x, 4);
        memcpy(group + 0x64, &height, 4);
    }
    unsigned char *before = pointer_at(self, 0x110), *after = pointer_at(self, 0x118);
    unsigned char *previous = row_behavior(before), *next = row_behavior(after);
    void *down = shown ? owner : after, *up = shown ? owner : before;
    if (previous) memcpy(previous + 0x118, &down, sizeof down);
    if (next) memcpy(next + 0x110, &up, sizeof up);
}

static void collision_selector_event(unsigned char *self, void *event, unsigned char *owner) {
    GetType type = (GetType)pointer_at(pointer_at(event, 0), 0);
    void *kind = type(event);
    if (kind == *initialize_type) {
        const int selected = runtime_online_mode_itemless_collision();
        memcpy(self + 0x190, &selected, 4);
    }
    if (kind == *selector_changed_type) {
        if (collision_refreshing) return;
        int selected;
        memcpy(&selected, (unsigned char *)event + 0x18, 4);
        if (!is_private() || battle_selected() || !runtime_speed_mode_enabled() ||
            runtime_room_mode_following() || (selected != 0 && selected != 1)) return;
        private_collision_selected = selected;
        memcpy(self + 0x190, &selected, 4);
        if (race_settings && *race_settings) broadcast_private_race_settings(*race_settings);
    }
    if (kind == *gui_input_type && runtime_room_mode_following()) return;
    base_event(self, event, owner);
    collision_selector_visibility(self, owner);
}

/* The TEAMS row: hidden in an Elimination or Crossworld room (one racer wins, teams mean nothing there), its neighbours' up/down
 * navigation going round it; shown again for another mode. */
static void team_row_visibility(unsigned char *self, unsigned char *owner) {
    static unsigned char *hidden_owner;
    if (!owner) return;
    const int hide = is_private() && !battle_selected() && alone_mode();
    if (!hide && hidden_owner != owner) return;   /* never hidden by us: as the game has it */
    unsigned flags;
    memcpy(&flags, owner + 12, 4);
    const unsigned wanted = hide ? flags | 0x1400u : ((flags & ~0x1400u) | 0x1000u);
    if (wanted != flags) {
        memcpy(owner + 12, &wanted, 4);
        static int told = -1;   /* the game sets the row's flags again and again: told once per change */
        if (told != hide) printf("Native private TEAM: the teams row %s (a room without teams)\n", hide ? "hidden" : "shown again");
        told = hide;
    }
    hidden_owner = hide ? owner : NULL;
    unsigned char *before = pointer_at(self, 0x110), *after = pointer_at(self, 0x118);
    unsigned char *previous = row_behavior(before), *next = row_behavior(after);
    void *down = hide ? (void *)after : owner, *up = hide ? (void *)before : owner;
    if (previous) memcpy(previous + 0x118, &down, sizeof down);
    if (next) memcpy(next + 0x110, &up, sizeof up);
}

static void ABI team_count_update(unsigned char *self, unsigned char *owner, float dt) {
    original_selector_update(self, owner, dt);
    if (!collision_selector(self)) {
        if (alone_mode() && is_private() && race_settings && *race_settings) {
            int teams;
            memcpy(&teams, *race_settings + 0x28, 4);
            if (teams != 1) {
                normalize_race_teams();
                const int index = 0;
                memcpy(self + 0x190, &index, 4);
                if (pointer_at(self, 0x198)) refresh_selector(self);
                if (!runtime_room_mode_following()) broadcast_private_race_settings(*race_settings);
            }
        }
        team_row_visibility(self, owner);
    }
    if (collision_selector(self)) {
        int selected;
        memcpy(&selected, self + 0x190, 4);
        if (selected != private_collision_selected) {
            memcpy(self + 0x190, &private_collision_selected, 4);
            if (pointer_at(self, 0x198)) {
                collision_refreshing = 1;
                refresh_selector(self);
                collision_refreshing = 0;
            }
        }
        collision_selector_visibility(self, owner);
    }
}

static void race_type_visibility(unsigned char *mode, unsigned char *owner, int shown) {
    if (!owner || !pointer_at(mode, 0x118)) return;
    unsigned char *row = pointer_at(owner, 0x58);
    unsigned char *race = row_behavior(row);
    if (!race || !race_type_selector(race)) return;
    if (!shown && is_private()) {
        private_cup_selected = 0;
        remote_cup_selected = -1;
        int selected;
        memcpy(&selected, race + 0x190, sizeof selected);
        if (selected != 0) {
            const int single = 0;
            memcpy(race + 0x190, &single, sizeof single);
            const int previous = customized_selector;
            customized_selector = 2;
            if (pointer_at(race, 0x198)) refresh_selector(race);
            customized_selector = previous;
        }
    }
    unsigned flags;
    memcpy(&flags, row + 0x0c, sizeof flags);
    flags = shown ? ((flags & ~0x1400u) | 0x1000u) : (flags | 0x1400u);
    memcpy(row + 0x0c, &flags, sizeof flags);
    const float alpha = shown ? 1.0f : 0.0f;
    memcpy(row + 0xe0, &alpha, sizeof alpha);
    unsigned char *button = pointer_at(race, 0x118);
    void *next = shown ? row : button;
    memcpy(mode + 0x118, &next, sizeof next);
    unsigned char *navigation = row_behavior(button);
    if (navigation) {
        void *previous = shown ? row : owner;
        memcpy(navigation + 0x110, &previous, sizeof previous);
    }
}

unsigned char *ranked_mode_select_root(unsigned char *owner) {
    unsigned char *root = owner;
    for (int i = 0; root && i < 16; ++i, root = pointer_at(root, 0x40)) {
        unsigned char *table = pointer_at(root, 0x48);
        int count = 0;
        if (table) memcpy(&count, table + 12, 4);
        unsigned char *items = count > 0 && count <= 64 ? pointer_at(table, 0x20) : NULL;
        unsigned char *last = items ? pointer_at(items, (count - 1) * sizeof(void *)) : NULL;
        const char *tag = last ? pointer_at(last, 0x28) : NULL;
        if (tag && !strcmp(tag, "OCTR_RANK_PLACEMENT")) {
            unsigned char *buttons = pointer_at(root, 0x40);
            return buttons ? pointer_at(buttons, 0x40) : NULL;
        }
    }
    return NULL;
}

void ranked_mode_select_layout(unsigned char *root, int ranked) {
    unsigned char *root_table = root ? pointer_at(root, 0x48) : NULL;
    int count = 0;
    if (root_table) memcpy(&count, root_table + 12, 4);
    unsigned char **root_items = count == 4 ? pointer_at(root_table, 0x20) : NULL;
    unsigned char *buttons = root_items ? root_items[2] : NULL;
    unsigned char *button_table = buttons ? pointer_at(buttons, 0x48) : NULL;
    if (button_table) memcpy(&count, button_table + 12, 4);
    unsigned char **button_items = count == 1 ? pointer_at(button_table, 0x20) : NULL;
    unsigned char *header = button_items ? button_items[0] : NULL;
    unsigned char *header_table = header ? pointer_at(header, 0x48) : NULL;
    if (header_table) memcpy(&count, header_table + 12, 4);
    unsigned char **items = count >= 3 ? pointer_at(header_table, 0x20) : NULL;
    if (!items) return;
    unsigned char *first = items[0], *content = items[2];
    if (!first || !content) return;
    static unsigned char *cached_first, *cached_content;
    static float first_y, content_y;
    float current_first, current_content;
    memcpy(&current_first, first + 0x64, 4);
    memcpy(&current_content, content + 0x64, 4);
    if (first != cached_first || content != cached_content) {
        cached_first = first;
        cached_content = content;
        first_y = current_first;
        content_y = current_content;
    }
    const float target_first = first_y + (ranked ? 190.0f : 0.0f);
    const float target_content = content_y + (ranked ? 190.0f : 0.0f);
    memcpy(first + 0x64, &target_first, 4);
    memcpy(content + 0x64, &target_content, 4);
}

static int mode_selector(const unsigned char *self, int count);

static void refresh_mode_options(unsigned char *self) {
    unsigned char *options = pointer_at(self, 0x1a8);
    const int count = options ? *(int *)(options + 12) : 0;
    /* NORMAL / ITEMLESS / BATTLE, and N.SANE as a fourth option (private rooms only). */
    if (count != 3 && !(count >= 4 && mode_selector(self, count))) return;
    unsigned char *available = pointer_at(self, 0x1b0);
    unsigned char *items = available ? pointer_at(available, 0x20) : NULL;
    if (!items) return;
    const int private = is_private();
    const unsigned char enabled[] = {1,
        (unsigned char)(private || runtime_public_itemless_available()),
        (unsigned char)(private || !runtime_ranked_selected()),
        (unsigned char)(private && runtime_nsane_available()),
        (unsigned char)(private && runtime_elimination_available()),   /* ELIMINATION, CROSSWORLD: private rooms only */
        (unsigned char)(private && runtime_crossworld_available())};
    const int changed = memcmp(items, enabled, (size_t)count);
    memcpy(items, enabled, (size_t)count);
    self[0x194] = 1;
    if (changed && self[0x1b8] && pointer_at(self, 0x198)) {
        /* Refresh native disabled styling when the server recovers, preserving selection. */
        memcpy(self + 0x190, self + 0x1a0, 4);
        refresh_selector(self);
    }
}

static void ABI selector_update(unsigned char *self, unsigned char *owner, float dt) {
    if (runtime_private_party_update()) return;
    const unsigned generation = lobby_project_generation;
    refresh_mode_options(self);
    original_selector_update(self, owner, dt);
    if (generation != lobby_project_generation || runtime_public_vote_guest_holding()) return;
    unsigned char *options = pointer_at(self, 0x1a8);
    int count = 0;
    if (options) memcpy(&count, options + 12, 4);
    if (count == 3 || (count >= 4 && mode_selector(self, count))) {
        if (mode_select_active)
            __atomic_store_n(&mode_select_updated_ms, monotonic_ms(), __ATOMIC_RELAXED);
        race_type_visibility(self, owner, is_private() && !single_only(selector_mode_index));
        unsigned char *root = ranked_mode_select_root(owner);
        if (root) {
            const int ranked = runtime_ranked_selected() && !is_private();
            runtime_ranked_gate_update(root, ranked);
            ranked_mode_select_layout(root, ranked);
            runtime_online_mode_ranked_menu_update(root, ranked,
                runtime_public_itemless_selected());
        }
    } else if (count == 2 && race_type_selector(self)) {
        unsigned char *mode_owner = pointer_at(self, 0x110);
        unsigned char *mode = row_behavior(mode_owner);
        if (mode) race_type_visibility(mode, mode_owner, is_private() && !single_only(selector_mode_index));
    }
}

static void ABI set_season(void *manager, int mode) {
    /* Evaluated on each level load; retain the incoming theme for normal races. */
    original_season(manager, runtime_speed_race_active() ? 0 : mode);
}

static int is_private(void) {
    if (runtime_public_match_active()) return 0;
    unsigned char yes = 0, no = 0;
    private_state(&yes, &no);
    return yes != 0;
}

/* Use the same active No AI flag as the native difficulty selector (125fb30). */
static int reject_private_team_start(void) {
    unsigned char *settings = race_settings ? *race_settings : NULL;
    int teams = 1;
    if (settings) memcpy(&teams, settings + 0x28, 4);
    if (is_private() && !battle_selected() && settings && !settings[0x10] &&
        (teams == 2 || teams == 4)) {
        unsigned char *list = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
        int players = 0;
        if (list) memcpy(&players, list + 0x0c, 4);
        if (players < teams || players > 8 || players % teams) {
            char message[320];
            snprintf(message, sizeof message, runtime_text(teams == 2
                     ? "2 TEAMS WITH NO AI NEED 2, 4, 6 OR 8 PLAYERS.\nCURRENT PLAYERS: %d\nADJUST PLAYER COUNT OR ENABLE AI."
                     : "4 TEAMS WITH NO AI NEED 4 OR 8 PLAYERS.\nCURRENT PLAYERS: %d\nADJUST PLAYER COUNT OR ENABLE AI."),
                     players);
            native_notice(message, NULL);
            printf("Native private TEAM: Start blocked, No AI players=%d/8 teams=%d\n", players, teams);
            return 1;
        }
    }
    return 0;
}

/* The marked host-only branch runs before readyPlayerLobby changes UI state.
 * Native canStartGame is evaluated later, after the host becomes ready. */
static void ABI private_start_query(void *context, unsigned char *pins, unsigned char *outputs) {
    int count = 0;
    if (pins) memcpy(&count, pins, 4);
    void **nodes = pointer_at(outputs, 0x20);
    if (count == 1) {
        if (!reject_private_team_start()) run_graph_node(context, nodes[0]);
        return;
    }
    unsigned char yes = 0, no = 0;
    native_can_start(&yes, &no);
    if (no) run_graph_node(context, nodes[1]);
    if (yes) run_graph_node(context, nodes[0]);
}

static void ABI private_start_gate(void *object);
static void ABI resume_private_start(void *object) {
    /* A peer/native transition may have started the race while HTTP was pending. */
    if (!((unsigned char *)object)[0x42]) private_start_gate(object);
}

/* Also protect direct/native start callers before the network broadcast. */
static void ABI private_start_gate(void *object) {
    unsigned char *self=object;
    if (!self[0x42] && is_private() && !battle_selected() && !runtime_room_mode_ready()) {
        native_notice(runtime_text("Room settings are still synchronizing. Please retry Play."), NULL);
        return;
    }
    if (!self[0x42]) {
        if (reject_private_team_start()) return;
        int status=runtime_private_party_check();
        if (status == -1) runtime_private_party_defer_start(self,resume_private_start);
        if (status != 1) return;
    }
    original_lobby_start(self);
}

/* The game's own private-match flag (0 before the selector hook is installed). */
int runtime_online_mode_in_private(void) {
    if (runtime_public_match_active()) return 0;
    return private_single_race_active || private_cup_race_active || (private_state && is_private());
}
/* A private room's CUP race (set by its map load, cleared by the next one): the game's private
 * flag does not hold during these races (runtime_speed_race_active, Itemless). */
int runtime_online_mode_private_cup_race(void) { return private_cup_race_active; }

/* The Game Mode selector: NORMAL / ITEMLESS / BATTLE (/ N.SANE MODE / ELIMINATION / CROSSWORLD), recognized by its labels so
 * that another selector with as many options (team count) is never taken for it. */
static int mode_selector(const unsigned char *self, int count) {
    if (count < 3 || count > 6) return 0;
    unsigned char *options = pointer_at(self, 0x1a8);
    const char **labels = options ? pointer_at(options, 0x20) : NULL;
    return labels && runtime_text_is(labels[1], "ITEMLESS");
}

static void ABI select_mode(void *sender, int index) {
    if (customized_selector == 2) {
        if (is_private() && !battle_selected() && (index == 0 || index == 1)) {
            private_cup_selected = index;
            remote_cup_selected = -1;
            clear_team_selector();
            reset_team_count();
            if (index) { ensure_default_cup(); normalize_race_teams(); }
            printf("Native private Race Type: %s\n", index ? "CUP" : "SINGLE");
        }
        return;
    }
    if (!customized_selector) {
        original_choice(sender, index);
        return;
    }
    if (runtime_public_vote_guest_holding()) return;
    const int private = is_private();
    if (!private && index == 2 && runtime_ranked_selected()) return;
    if (!private) private_collision_selected = 0;
    if (!private && index == 1 && !runtime_public_itemless_available()) return;
    if (index == 3 && (!private || !runtime_nsane_available())) return; /* N.Sane: private rooms only */
    if (index == 4 && (!private || !runtime_elimination_available())) return; /* Elimination: private rooms only */
    if (index == 5 && (!private || !runtime_crossworld_available())) return; /* Crossworld: private rooms only */
    selector_mode_index = index;
    clear_team_selector();
    cup_timer_pending = 0;
    reset_team_count();
    runtime_public_itemless_select(!private && index == 1);
    const int speed = index == 1 && private;
    const int nsane = index == 3 && private;
    const int elimination = index == 4 && private;
    const int crossworld = index == 5 && private;
    if (private) {
        private_speed_selected = speed;
        private_nsane_selected = nsane;
        private_elimination_selected = elimination;
        private_crossworld_selected = crossworld;
        if (single_only(index)) {
            private_cup_selected = 0;
            remote_cup_selected = -1;
        }
    }
    /* Room mode for RyuNET: 0 normal, 1 itemless (speed), 2 n.sane, 3 elimination, 4 crossworld. */
    if (runtime_online_mode_chosen) runtime_online_mode_chosen(speed ? 1 : nsane ? 2 : elimination ? 3 : crossworld ? 4 : 0, private);
    runtime_speed_mode_set(speed);
    runtime_nsane_mode_set(nsane);
    runtime_elimination_mode_set(elimination);
    runtime_crossworld_mode_set(crossworld);
    printf("Native Online mode: %s (%s)\n", index == 1 ? "ITEMLESS" : index == 2 ? "BATTLE" :
           index == 3 ? "N.SANE" : index == 4 ? "ELIMINATION" : index == 5 ? "WARPED" : "NORMAL", private ? "private" : "public");
    original_choice(sender, index == 2 ? 1 : 0);
}

static void ABI selector_event(unsigned char *self, void *event, void *owner) {
    apply_pending_online_reset();
    unsigned char *options;
    memcpy(&options, self + 0x1a8, sizeof options);
    int count;
    memcpy(&count, options + 0x0c, sizeof count);
    refresh_mode_options(self);
    const int race = count == 2 && race_type_selector(self);
    GetType *vtable = *(GetType **)event;
    if (race && vtable[0](event) == *initialize_type) {
        memcpy(self + 0x190, &private_cup_selected, sizeof private_cup_selected);
        base_event(self, event, owner);
        printf("Native Race Type selector initialized: %s\n", private_cup_selected ? "CUP" : "SINGLE");
    } else if ((count == 3 || mode_selector(self, count)) && vtable[0](event) == *initialize_type) {
        /* A detached guest can visit Mode Select on the way back into
         * the same room. Leave the return choice and party intact. */
        if (runtime_public_vote_guest_hold()) {
            const int index = !!runtime_public_itemless_lobby_mode();
            memcpy(self + 0x190, &index, sizeof index);
            base_event(self, event, owner);
            return;
        }
        if (ranked_mode_select_root(owner)) runtime_public_itemless_menu_return();
        fprintf(stderr, "ModeSelect selector: ranked=%d private=%d\n",
            runtime_ranked_selected(), is_private());
        /* Mode Select is where the room's Back lands: out of the room, party leave included. */
        runtime_public_itemless_guest_room(0);
        unsigned char *available, *items;
        memcpy(&available, self + 0x1b0, sizeof available);
        memcpy(&items, available + 0x20, sizeof items);
        const int private = is_private();
        mode_select_active = 1;
        if (!private) private_collision_selected = 0;
        /* N.Sane (the fourth option): private rooms only, when its hooks are in. */
        if (count >= 4) items[3] = (unsigned char)(private && runtime_nsane_available());
        if (count >= 5) items[4] = (unsigned char)(private && runtime_elimination_available());   /* ELIMINATION */
        if (count >= 6) items[5] = (unsigned char)(private && runtime_crossworld_available());    /* CROSSWORLD */
        int type;
        memcpy(&type, *network + 0x13c, sizeof type);
        const int following = runtime_room_mode_following();
        const int private_speed = following ? runtime_speed_mode_enabled() : private_speed_selected;
        const int private_nsane = count >= 4 && items[3] &&
            (following ? runtime_nsane_mode_enabled() : private_nsane_selected);
        const int private_elimination = count >= 5 && items[4] &&
            (following ? runtime_elimination_mode_enabled() : private_elimination_selected);
        const int private_crossworld = count >= 6 && items[5] &&
            (following ? runtime_crossworld_mode_enabled() : private_crossworld_selected);
        int index = type == 2 && items[2] ? 2 : private && private_nsane ? 3 : private && private_elimination ? 4 :
                    private && private_crossworld ? 5 :
                    (items[1] && (private ? private_speed : runtime_public_itemless_selected()) ? 1 : 0);
        if (!private && matchmaking_return_mode>=0) {
            if (matchmaking_return_mode<3 && items[matchmaking_return_mode]) index=matchmaking_return_mode;
            matchmaking_return_mode=-1;
        }
        if (!private && runtime_ranked_selected()) {   /* joined from a Discord announcement: its mode */
            const int requested = runtime_public_itemless_ranked_request_take();
            if (requested >= 0 && requested < 2 && items[requested]) index = requested;
        }
        if (!private || index == 2) {
            clear_team_selector();
            reset_team_count();
        }
        selector_mode_index = index;
        memcpy(self + 0x190, &index, sizeof index);
        if (!private) runtime_public_itemless_shown(index == 1);
        runtime_speed_mode_set(private && index == 1);
        runtime_nsane_mode_set(private && index == 3);
        runtime_elimination_mode_set(private && index == 4);
        runtime_crossworld_mode_set(private && index == 5);
        if (private && !following)
            runtime_room_mode_shown(index == 1 ? 1 : index == 3 ? 2 : index == 4 ? 3 : index == 5 ? 4 : 0);
        /* The asset already supplies all options. Keep the base selector initialization. */
        base_event(self, event, owner);
        race_type_visibility(self, owner, private && !single_only(index));
    } else {
        const int previous = customized_selector;
        const int mode = mode_selector(self, count);
        const unsigned generation = lobby_project_generation;
        customized_selector = race ? 2 : mode;
        original_event(self, event, owner);
        customized_selector = previous;
        if (mode && generation == lobby_project_generation && !runtime_public_vote_guest_holding()) {
            /* The emitted choice precedes both native UI and network updates. */
            race_type_visibility(self, owner, is_private() && !single_only(selector_mode_index));
        }
    }
}

static int write_code(void *target, const void *data, size_t length) {
#ifdef _WIN32
    DWORD old, ignored;
    if (!VirtualProtect(target, length, PAGE_EXECUTE_READWRITE, &old)) return 0;
    memcpy(target, data, length);
    FlushInstructionCache(GetCurrentProcess(), target, length);
    return VirtualProtect(target, length, old, &ignored) != 0;
#else
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    void *first = (void *)((uintptr_t)target & ~(uintptr_t)(page - 1));
    const size_t span = (size_t)((unsigned char *)target + length - (unsigned char *)first);
    if (mprotect(first, span, PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
    memcpy(target, data, length);
    __builtin___clear_cache(target, (char *)target + length);
    return mprotect(first, span, PROT_READ | PROT_EXEC) == 0;
#endif
}

static void jump_to(unsigned char *code, const void *target) {
    memcpy(code, "\xff\x25\0\0\0\0", 6);
    memcpy(code + 6, &target, sizeof target);
}

typedef unsigned char (ABI *LoopbackSend)(void *, void *);
typedef unsigned char (ABI *LoopbackReceive)(void *, void *, void *);
static LoopbackSend native_loopback_send;
static LoopbackReceive native_loopback_receive;
static NativeEvent native_loopback_destroy, native_loopback_delete;
static pthread_mutex_t loopback_mutex = PTHREAD_MUTEX_INITIALIZER;

/* Native enqueue caches the tail across allocation; dequeue can free it meanwhile. */

/* The queue of the messages this game sends itself (a host is also a player): +0x38 head, +0x40 tail, +0x48
 * count; a node of 0x18 bytes: message, next, previous. Since v0.9.6 about a quarter of the crashes read a head
 * that is not an address (0x19f7e4, online, in the menus): something writes over the queue or a node of it.
 * Every change goes through the four functions below, so a copy kept here says what the queue must hold. When
 * the game's differs, the messages are given from the copy, in order, and the damage is logged: the crash does
 * not happen and the log shows what was written and where. Not the fix of what writes it. */
enum { LOOPBACK_QUEUES = 8, LOOPBACK_TRACKED = 256 };
typedef struct {
    unsigned char *self;
    void *nodes[LOOPBACK_TRACKED], *messages[LOOPBACK_TRACKED], *kinds[LOOPBACK_TRACKED];
    unsigned first, count;       /* what the game's list holds */
    unsigned rescued;            /* the first ones, taken out of a damaged list: given from here */
    int untracked;               /* more than fit: not checked until the game's list is empty */
} LoopbackCopy;
static LoopbackCopy loopback_copies[LOOPBACK_QUEUES];
static int loopback_damages;
static uintptr_t loopback_vtable;   /* the queue's own table: an object without it is not a queue (any more) */

int runtime_host_readable(const void *p, size_t n);   /* runtime_hero_guard.c */

/* Tacho (crash of 21/12, a new Casual search after leaving a room): a call can come for a queue that is gone.
 * Nothing is done with one that is not readable or has not the queue's table; its copy is forgotten. */
static int loopback_owner(unsigned char *self, const char *operation) {
    uintptr_t table = 0;
    if (self && !((uintptr_t)self & 7) && runtime_host_readable(self, 0x50)) memcpy(&table, self, sizeof table);
    if (loopback_vtable && table == loopback_vtable) return 1;
    static unsigned reports;
    if (reports < 8) {
        ++reports;
        fprintf(stderr, "Loopback queue: %s for %p ignored: not a queue now\n", operation, (void *)self);
    }
    for (int i = 0; i < LOOPBACK_QUEUES; ++i)
        if (loopback_copies[i].self == self) memset(&loopback_copies[i], 0, sizeof loopback_copies[i]);
    return 0;
}

static LoopbackCopy *loopback_copy(unsigned char *self, int create) {
    LoopbackCopy *unused = NULL;
    for (int i = 0; i < LOOPBACK_QUEUES; ++i) {
        if (loopback_copies[i].self == self) return &loopback_copies[i];
        if (!loopback_copies[i].self && !unused) unused = &loopback_copies[i];
    }
    if (!create || !unused) return NULL;
    memset(unused, 0, sizeof *unused);
    unused->self = self;
    unsigned count;
    memcpy(&count, self + 0x48, sizeof count);
    unused->untracked = count != 0;
    return unused;
}

static void loopback_words(const char *what, const unsigned char *from, size_t length) {
    fprintf(stderr, "  %s %p:", what, (const void *)from);
    if (!from || ((uintptr_t)from & 7) || !runtime_host_readable(from, length)) { fputs(" not readable\n", stderr); return; }
    for (size_t i = 0; i < length; i += 8) {
        unsigned long long word;
        memcpy(&word, from + i, sizeof word);
        fprintf(stderr, " %llx", word);
    }
    fputc('\n', stderr);
}

/* 1 when the game's list is what the copy says (only its ends are looked at: the next message to give). */
static int loopback_intact(const LoopbackCopy *q) {
    void *head = pointer_at(q->self, 0x38), *tail = pointer_at(q->self, 0x40);
    unsigned count;
    memcpy(&count, q->self + 0x48, sizeof count);
    const unsigned expected = q->count - q->rescued;
    if (count != expected) return 0;
    if (!expected) return !head && !tail;
    const unsigned first = (q->first + q->rescued) % LOOPBACK_TRACKED;
    const unsigned last = (q->first + q->count - 1) % LOOPBACK_TRACKED;
    if (head != q->nodes[first] || tail != q->nodes[last]) return 0;
    return pointer_at(head, 0) == q->messages[first] &&
        pointer_at(head, 8) == (expected > 1 ? q->nodes[(first + 1) % LOOPBACK_TRACKED] : NULL);
}

/* The game's list starts again empty; its messages wait in the copy, each with the reference its node held. The
 * nodes are left alone: who wrote over them may still use them. */
static void loopback_rescue(LoopbackCopy *q, const char *when) {
    if (loopback_damages++ < 4) {
        const unsigned first = (q->first + q->rescued) % LOOPBACK_TRACKED;
        fprintf(stderr, "Loopback queue: damaged (%s), %u messages kept; expected head %p, tail %p\n", when,
                q->count - q->rescued, q->count > q->rescued ? q->nodes[first] : NULL,
                q->count > q->rescued ? q->nodes[(q->first + q->count - 1) % LOOPBACK_TRACKED] : NULL);
        loopback_words("queue", q->self, 0x50);
        loopback_words("before the queue", q->self - 0x60, 0x60);
        if (q->count > q->rescued) {
            loopback_words("first node", q->nodes[first], 0x18);
            loopback_words("before the node", (unsigned char *)q->nodes[first] - 0x60, 0x60);
        }
        fflush(stderr);
    }
    q->rescued = q->count;
    memset(q->self + 0x38, 0, 0x14);
}

/* A rescued message given as the native receive does: the node's reference passes to the caller. */
static int loopback_give(LoopbackCopy *q, void **out, unsigned char *reliable) {
    while (q->rescued) {
        void *message = q->messages[q->first], *kind = q->kinds[q->first];
        q->first = (q->first + 1) % LOOPBACK_TRACKED;
        --q->rescued;
        --q->count;
        int references;
        memcpy(&references, (unsigned char *)message + 8, sizeof references);
        if (pointer_at(message, 0) != kind || references <= 0) continue;   /* given back already: not a message now */
        unsigned char *old = *out;
        if (old && __atomic_sub_fetch((int *)(void *)(old + 8), 1, __ATOMIC_SEQ_CST) == 0)
            ((NativeEvent)pointer_at(pointer_at(old, 0), 8))(old);
        *out = message;
        *reliable = 1;
        return 1;
    }
    return 0;
}

static unsigned char ABI loopback_send(void *self, void *message) {
    pthread_mutex_lock(&loopback_mutex);
    if (!loopback_owner(self, "send")) {
        pthread_mutex_unlock(&loopback_mutex);
        return 0;
    }
    LoopbackCopy *q = loopback_copy(self, 1);
    if (q && !q->untracked && !loopback_intact(q)) loopback_rescue(q, "sending");
    unsigned char result = native_loopback_send(self, message);
    if (q && !q->untracked && result) {
        if (q->count < LOOPBACK_TRACKED) {
            const unsigned at = (q->first + q->count++) % LOOPBACK_TRACKED;
            q->nodes[at] = pointer_at(self, 0x40);
            q->messages[at] = pointer_at(message, 0);
            q->kinds[at] = pointer_at(q->messages[at], 0);
        } else if (!q->rescued) {
            q->untracked = 1;
        }
    }
    pthread_mutex_unlock(&loopback_mutex);
    return result;
}

static unsigned char ABI loopback_receive(void *self, void *message, void *reliable) {
    pthread_mutex_lock(&loopback_mutex);
    if (!loopback_owner(self, "receive")) {
        pthread_mutex_unlock(&loopback_mutex);
        return 0;
    }
    LoopbackCopy *q = loopback_copy(self, 0);
    if (!q || q->untracked) {   /* not watched: at least a head that is not a node is not read (Tacho) */
        unsigned count;
        memcpy(&count, (unsigned char *)self + 0x48, sizeof count);
        void *head = pointer_at(self, 0x38);
        if (count && (!head || ((uintptr_t)head & 7) || !runtime_host_readable(head, 0x18))) {
            fprintf(stderr, "Loopback queue: an unwatched list with %u messages and head %p discarded\n", count, head);
            memset((unsigned char *)self + 0x38, 0, 0x14);
            if (q) memset(q, 0, sizeof *q);
            pthread_mutex_unlock(&loopback_mutex);
            return 0;
        }
    }
    if (q && !q->untracked && !loopback_intact(q)) loopback_rescue(q, "receiving");
    if (q && q->rescued && loopback_give(q, message, reliable)) {
        pthread_mutex_unlock(&loopback_mutex);
        return 1;
    }
    unsigned char result = native_loopback_receive(self, message, reliable);
    if (q && q->untracked) {
        unsigned count;
        memcpy(&count, (unsigned char *)self + 0x48, sizeof count);
        if (!count) memset(q, 0, sizeof *q);
    } else if (q && result && q->count) {
        q->first = (q->first + 1) % LOOPBACK_TRACKED;
        --q->count;
    }
    pthread_mutex_unlock(&loopback_mutex);
    return result;
}

static void loopback_forget(unsigned char *self) {
    LoopbackCopy *q = loopback_copy(self, 0);
    if (!q) return;
    if (!q->untracked && !loopback_intact(q)) loopback_rescue(q, "closing");
    memset(q, 0, sizeof *q);
}

static void ABI loopback_destroy(unsigned char *self) {
    pthread_mutex_lock(&loopback_mutex);
    if (loopback_owner(self, "destroy")) {
        loopback_forget(self);
        native_loopback_destroy(self);
    }
    pthread_mutex_unlock(&loopback_mutex);
}

static void ABI loopback_delete(unsigned char *self) {
    pthread_mutex_lock(&loopback_mutex);
    if (loopback_owner(self, "delete")) {
        loopback_forget(self);
        native_loopback_delete(self);
    }
    pthread_mutex_unlock(&loopback_mutex);
}

static int loopback_queue_start(unsigned char *image) {
    void *slots[5];
    memcpy(slots, image + 0x2423cc8, sizeof slots);
    if (slots[0] != image + 0x19f920 || slots[1] != image + 0x19fa20 ||
        slots[2] != image + 0x19f570 || slots[3] != image + 0x19f580 ||
        slots[4] != image + 0x19f7a0) return 0;
    loopback_vtable = (uintptr_t)(image + 0x2423cc8);
    native_loopback_destroy = (NativeEvent)slots[0];
    native_loopback_delete = (NativeEvent)slots[1];
    native_loopback_send = (LoopbackSend)slots[3];
    native_loopback_receive = (LoopbackReceive)slots[4];
    slots[0] = (void *)loopback_destroy;
    slots[1] = (void *)loopback_delete;
    slots[3] = (void *)loopback_send;
    slots[4] = (void *)loopback_receive;
    return write_code(image + 0x2423cc8, slots, sizeof slots);
}

/* The lobby timer the game last started and the time it started it with (ranked_hold_countdown's full
 * time: the same on every game, a late joiner included). */
static unsigned char *countdown_started_timer;
static float countdown_started_full;
static float countdown_cutoffs[3];
extern int runtime_public_vote_result(uint64_t seed,const char *observed_name,int observed_mode,
                                      char name[256],int *mode);
extern int runtime_public_ranked_vote(uint64_t seed,uint64_t pid,int observed);
static void countdown_init_native(unsigned char *self);
static void ABI countdown_init(unsigned char *self) {
    countdown_init_native(self);
    countdown_started_timer = self;
    memcpy(&countdown_started_full, self + 0x28, sizeof countdown_started_full);
    memcpy(countdown_cutoffs,self+0x30,sizeof countdown_cutoffs);
}

/* Initialize before the native timer creates its UI and replication state. */
static void countdown_init_native(unsigned char *self) {
    int mode = 0, teams = 1;
    if (race_manager && *race_manager) memcpy(&mode, (unsigned char *)*race_manager + 0xd40, 4);
    if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
    unsigned char *config = network && *network ? pointer_at(*network, 0x40) : NULL;
    if (config && mode == 1 && !runtime_online_mode_private_cup() && is_private() &&
        (teams == 2 || teams == 4)) {
        float saved[3], extended[3] = {30.f, 30.f, 30.f};
        /* +114 prepares network racers/customization: it must run before early Ready. */
        memcpy(saved, config + 0x110, sizeof saved);
        memcpy(config + 0x110, extended, sizeof extended);
        original_countdown_init(self);
        memcpy(config + 0x110, saved, sizeof saved);
        float remaining;
        memcpy(&remaining, self + 0x28, 4);
        printf("Native private TEAM: initialized selector timer=%.1f (native UI/replication)\n", remaining);
    } else if (config && is_private()) {
        /* Private rooms start 5 seconds after the host starts, not the native 10: duration +0x110 and the
         * race preparation threshold +0x114 (kept equal, so preparation still runs on the first tick). */
        float saved[2], shorter[2];
        memcpy(saved, config + 0x110, sizeof saved);
        for (int i = 0; i < 2; ++i) shorter[i] = saved[i] > 5.f ? 5.f : saved[i];
        memcpy(config + 0x110, shorter, sizeof shorter);
        original_countdown_init(self);
        memcpy(config + 0x110, saved, sizeof saved);
    } else original_countdown_init(self);
}

/* Players in the online room now, from the game's own player list (any thread reads it as the menus do). */
int runtime_online_mode_room_players(void) {
    void *list = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
    int players = 0;
    if (list) memcpy(&players, (unsigned char *)list + 0x0c, 4);
    return players > 0 && players <= 8 ? players : 0;
}

/* A Ranked room still short of the players the server asks for: its countdown is held and the lobby
 * timer reads "WAITING 2/3" (ranked_waiting_timer). */
int runtime_online_mode_ranked_waiting(void) {
    /* the game's own list of the room's players against the server's minimum (0 unknown: not waiting) */
    if (!runtime_ranked_active() || !runtime_public_found_room()) return 0;
    const int players = runtime_online_mode_room_players();
    return players > 0 && players < runtime_public_ranked_min_players();
}

/* Both timer projects display the roster that is actually on this screen.
 * The promotion document may still say one when a guest has already joined.
 * Reservations have their own rows and are not connected players. Never
 * use this display fallback to release the authoritative vote hold. */
static int ranked_waiting_players(void) {
    const int present = runtime_online_mode_room_players();
    return present ? present : runtime_public_waiting_for_opponent();
}

/* A replacement timer can start at 60 or receive one last tick from the
 * retired host. Hold the checkpoint until both rosters are ready. The
 * server's running clock already excludes the time spent refilling. */
struct ranked_pause { uint64_t seed; float left; int held; };
static float ranked_resume_time(struct ranked_pause *pause,uint64_t seed,float remaining,
                                int64_t elapsed,int64_t since,int locked,int hold) {
    if (seed!=pause->seed || !seed) *pause=(struct ranked_pause){.seed=seed,.left=-1.f};
    if (!seed || (elapsed<0 && !hold && pause->left<0.f)) return -1.f;
    if (elapsed>=0) pause->left=60.f-(float)elapsed/1000.f;
    else if (!pause->held && hold) pause->left=remaining;
    if (pause->left<5.f) pause->left=5.f;
    if (pause->left>60.f) pause->left=60.f;
    /* A confirmed winner means native already crossed the 30s mark. */
    if (locked && pause->left>30.f) pause->left=30.f;
    float left=pause->left;
    if (!hold) {
        if (since>=0) left=fminf(left,60.f-(float)since/1000.f);
        else if (!pause->held) left=fminf(left,remaining);
    }
    pause->held=hold;
    return left>0.f ? left : 0.f;
}

static void rewind_ranked_vote(unsigned char *self,int ai_slots);
/* The authenticated seat count controls the label only. The clock must
 * also be current and the peers must be back in the native player list. */
static int ranked_clock_held(int recovering,int checkpoint,int players,int needed,
                             int fresh,int64_t since,int server_players) {
    return recovering || (checkpoint && (players<needed || !fresh || since==-1 ||
        (since>=0 && server_players>0 && server_players<needed)));
}
extern int runtime_public_grid_commit(uint64_t,int,int);
static int ranked_final_wait(int humans,int minimum,int approved) {
    return minimum>0 && (humans<minimum || humans>8 || !approved);
}
static int ranked_hold_countdown(unsigned char *self, int recovering) {
    static unsigned char *timer;
    static float full;
    static int held = -1;
    static struct ranked_pause pause;
    float remaining;
    memcpy(&remaining, self + 0x28, 4);
    if (self != timer) { timer = self; full = 0; held = -1; }
    if (remaining > full) full = remaining;   /* its full time: the highest it showed */
    /* The time the game started this timer with (countdown_init), the same on every game: the highest
     * value seen is wrong for a player joining a countdown already running (it would take 37 for the
     * full time and count from there). */
    if (self == countdown_started_timer && countdown_started_full > 0.0f) full = countdown_started_full;
    if (!recovering && (!runtime_ranked_active() || !runtime_public_match_active() || full <= 0)) return 0;
    full = 60.0f;   /* Ranked: the map vote counts 60 seconds from the minimum, on every screen (user, 20/11) */
    int64_t since = 0;
    int players = 0, state;   /* 1 initial wait, 2 resumed, 3 paused, 0 native */
    const int needed = runtime_public_ranked_min_players();
    const int host = room_host();
    int server_players = 0;
    const int fresh = runtime_public_ranked_clock(&since, &server_players);
    players = runtime_online_mode_room_players();
    state = players > 0 && players < needed;   /* needed 0: the minimum not known yet, left alone */
    const uint64_t seed=runtime_ranked_vote_seed();
    const uint64_t room=runtime_public_room();
    if (room!=ranked_component_room) pause=(struct ranked_pause){0};
    const int64_t elapsed=seed ? runtime_public_vote_elapsed(seed) : -1;
    const int checkpoint=elapsed>=0 || (seed && seed==pause.seed && pause.left>=0.f);
    const int closing=seed && needed>0 && remaining<=RANKED_LOBBY_EXIT_SECONDS && !ranked_track_active;
    const int locked=seed && runtime_public_countdown_locked(seed);
    const int hold=ranked_clock_held(recovering,checkpoint || closing || locked,players,needed,fresh,since,server_players);
    const float resumed=ranked_resume_time(&pause,seed,remaining,elapsed,fresh ? since : -1,locked,hold);
    if (hold) state=3;
    else if (resumed>=0.f) state=2;
    if (state != held) {
        held = state;
        printf("Ranked lobby: %d/%d players, map countdown %s (%s)\n", players, needed,
               state == 1 ? "held at full" : state == 2 ? "resumed" : state == 3 ? "paused for refill" : "running",
               host ? "host" : "guest");
    }
    float target = remaining;
    ranked_component_at = monotonic_ms();
    ranked_component_room = room;
    ranked_component_seed = seed;
    ranked_component_held = hold;
    if (state==3) {
        unsigned char *slots=racer_manager && *racer_manager ? pointer_at(*racer_manager,0x30) : NULL;
        int reserved=-1;
        if (slots) memcpy(&reserved,slots+0xc,4);
        target=ranked_component_left=resumed>=0.f ? resumed : full;
        rewind_ranked_vote(self,reserved);
    } else if (state == 1 && remaining < full) {
        target = full;
        memcpy(self + 0x28, &full, 4);
    } else if (state == 2) {
        target = resumed;
        if (remaining - target > 0.1f || target - remaining > 0.1f) memcpy(self + 0x28, &target, 4);
    }
    /* The ordinary, unpromoted host used to cross zero on a stale 4/4.
     * Wait at one on every peer until the actual end-of-vote sample.
     * A short roster takes the five-second recovery branch above. */
    if (seed && needed>0 && !ranked_track_active) {
        const int final=!hold && target<=1.f;
        int reserved=-1;
        unsigned char *slots=racer_manager && *racer_manager ? pointer_at(*racer_manager,0x30) : NULL;
        if (slots) memcpy(&reserved,slots+0xc,4);
        ranked_grid_ai(race_settings ? *race_settings : NULL,players,reserved,final && players>=needed);
        if (final && ranked_final_wait(players,needed,fresh && since>=61500 &&
                                        runtime_public_grid_commit(seed,players,needed))) {
            target=ranked_component_left=1.f;
            memcpy(self+0x28,&target,4);
            return 1;
        }
        if (final) {
            /* Use one common deadline, not the arrival of each HTTP response. */
            target=0.f;
            memcpy(self+0x28,&target,4);
            if (ranked_component_left>0.f)
                printf("Ranked grid: approved humans=%d reserved=%d elapsed=%lld host=%d\n",
                       players,reserved,(long long)since,host);
        }
    }
    ranked_component_left = target;   /* what the timer has now: the port writes it (ranked_waiting_timer) */
    {   /* every 2 s, with the wall clock: the screens' countdowns compared across logs (20/11 test) */
        static uint64_t next_log;
        const uint64_t now_ms = monotonic_ms();
        if (now_ms >= next_log) {
            next_log = now_ms + 2000;
            struct timespec wall;
            clock_gettime(CLOCK_REALTIME, &wall);
            const float server = fresh && since >= 0 ? full - (float)since / 1000.0f : -1.0f;
            printf("Ranked countdown: wall %lld.%03ld timer %p had %.2f -> %.2f, server says %.2f (state %d, clock %s, "
                   "since %lld ms, %d/%d, %s, mode %d)\n",
                   (long long)wall.tv_sec, wall.tv_nsec / 1000000, (void *)self, remaining, target, server, state,
                   fresh ? "fresh" : "MISSING", (long long)since, players, needed, host ? "host" : "guest",
                   runtime_public_itemless_lobby_mode());
            if (target <= 15.0f && target >= 0.0f) {
                int race_mode = -1, reserved = -1;
                unsigned char *slots = racer_manager && *racer_manager ? pointer_at(*racer_manager, 0x30) : NULL;
                if (slots) memcpy(&reserved, slots + 0xc, 4);
                if (race_manager && *race_manager) memcpy(&race_mode, (unsigned char *)*race_manager + 0xd4c, 4);
                printf("Ranked grid: humans=%d persistent=%d wantAI=%d raceMode=%d track=%d\n",
                       players, reserved, race_settings && *race_settings ? (*race_settings)[0x10] : -1,
                       race_mode, ranked_track_active);
            }
        }
    }
    return hold;
}

/* Work on the component currently ticking, never the retired timer. Native
 * spends its three thresholds by writing -1. Re-arm the vote and lobby
 * lock if the same component survives. Never create a second AI grid. */
static void rewind_ranked_vote(unsigned char *self,int ai_slots) {
    const float full=60.f;
    const float held=ranked_component_left>=0.f ? ranked_component_left : full;
    memcpy(self+0x28,&held,sizeof held);
    if (self!=countdown_started_timer) return;
    for (int i=0;i<3;++i) {
        if (!i && ai_slots!=0) continue;
        float mark;
        memcpy(&mark,self+0x30+i*4,sizeof mark);
        const float saved=countdown_cutoffs[i];
        if (mark==-1.f && saved>=0.f && saved<full)
            memcpy(self+0x30+i*4,&saved,sizeof saved);
    }
}

static void ABI lobby_countdown(unsigned char *self) {
    const int recovering=runtime_public_vote_recovering() && !runtime_online_mode_race_running() &&
                         !runtime_replay_race_active();
    if (!recovering && runtime_public_waiting_for_opponent()) return;
    if (ranked_hold_countdown(self,recovering)) return;
    int mode = 0, teams = 0;
    if (race_manager && *race_manager) memcpy(&mode, (unsigned char *)*race_manager + 0xd40, 4);
    if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
    float remaining, threshold;
    memcpy(&remaining, self + 0x28, 4);
    memcpy(&threshold, self + 0x2c, 4);
    if (mode == 1 && !runtime_online_mode_private_cup() && (teams == 2 || teams == 4) &&
        is_private() && remaining > 0 && threshold >= 0)
        memcpy(self + 0x2c, &remaining, 4);
    /* Never rewrite replicated remaining time or the native all-ready shortcut. */
    original_lobby_countdown(self);
}

struct ranked_result { char name[256]; int mode; };
static int confirmed_ranked_result(uint64_t seed,struct ranked_result *result) {
    return seed && runtime_public_vote_result(seed,NULL,0,result->name,&result->mode) &&
        result->mode==1 && result->name[0];
}

/* Native receipt appends three entries; a repeated room snapshot replaces that snapshot. */
static void ABI receive_map_choices(void *self, void *event) {
    /* Late party packets must not reopen voting after the found room was left. */
    if (!runtime_public_found_room()) return;
    /* A delayed three-choice packet cannot reopen a confirmed result. */
    struct ranked_result result;
    if (confirmed_ranked_result(runtime_ranked_vote_seed(),&result)) return;
    unsigned char *names = pointer_at(self, 0x48), *modes = pointer_at(self, 0x50);
    clear_map_choice_names(names);
    const int empty = 0;
    memcpy(modes + 12, &empty, sizeof empty);
    original_map_choices(self, event);
}

/* ---- The map vote's draw: the port's new tracks in Ranked rooms only (27/11) ----
 * The lobby host draws each map of the vote (image+0xebe740: the playlist's tracks this game has, into a list made
 * for the draw, then image+0xebee30 picks one by weight; the list's count +0xc, its items +0x20, each a
 * COnlinePlaylistMapData: its name, an igString, at +0x10, its _weight, an int, at +0x18). The port's new tracks
 * are in the playlist at three times a track's weight (scripts/online_playlist.py; BB_RANKED_ONLY_TRACKS from
 * run.py names them when BB_TRACKS_ONLINE=0; empty since v0.9.9), and then only a Ranked room draws them.
 * This replaces the game's pick, which also could return an entry of weight 0 (its draw went to sum + 1, and
 * the first entry the remainder reached was taken, whatever its weight). */
static char ranked_only_tracks[512];
static int ranked_only_loaded;
static int ranked_only_track(const char *name) {
    if (!ranked_only_loaded) {
        const char *list = getenv("BB_RANKED_ONLY_TRACKS");
        snprintf(ranked_only_tracks, sizeof ranked_only_tracks, "%s", list ? list : "");
        ranked_only_loaded = 1;
    }
    if (!name || !ranked_only_tracks[0]) return 0;
    for (const char *p = ranked_only_tracks; *p;) {
        const char *end = strchr(p, ',');
        const size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n) {
            for (const char *s = name; (s = strchr(s, p[0])); ++s)
                if (!strncasecmp(s, p, n)) return 1;
        }
        if (!end) break;
        p = end + 1;
    }
    return 0;
}
/* Each pick removes one map (42, 41, 40). A server-generated ballot seed
 * and the remaining choices are shared by every potential host. Sort a
 * scratch index by internal track ID so local playlist order cannot change
 * the result. Never retain game objects or change the game's list. */
static uint64_t finished_vote_seed;
/* The game clears both map lists when the last remote peer leaves, even
 * for a retained Ranked room. Snapshot values, never engine handles. A new
 * native lobby may own the lists by the time the replacement host is up. */
struct ranked_ballot {
    uint64_t room, seed;
    char names[3][256];
    int modes[3];
    int winner, votes;
};
static struct ranked_ballot saved_ballot;

static int retain_ranked_ballot(struct ranked_ballot *saved, unsigned char *lobby,
                                uint64_t room, uint64_t seed, int held) {
    if (!room || !seed || seed == __atomic_load_n(&finished_vote_seed, __ATOMIC_ACQUIRE) ||
        !lobby || lobby[0x44]) return 0;
    const char *winner = pointer_at(lobby, 0x60);
    if (winner && *winner) return 0;
    unsigned char *names = pointer_at(lobby, 0x48), *modes = pointer_at(lobby, 0x50);
    if (!names || !modes || *(int *)(names + 0x10) < 3 || *(int *)(modes + 0x10) < 3) return 0;
    const int n = *(int *)(names + 0xc), m = *(int *)(modes + 0xc);
    char **ids = pointer_at(names, 0x20);
    int *types = pointer_at(modes, 0x20);
    if (!ids || !types) return 0;
    const int same = saved->room == room && saved->seed == seed;
    if (n == 3 && m == 3 && !same) {
        struct ranked_ballot next = {.room = room, .seed = seed};
        for (int i = 0; i < 3; ++i) {
            if (!ids[i] || !*ids[i]) return 0;
            const size_t len = strnlen(ids[i], sizeof next.names[i]);
            if (len == sizeof next.names[i]) return 0;
            memcpy(next.names[i], ids[i], len + 1);
            next.modes[i] = types[i];
        }
        *saved = next;
        return 1;
    }
    /* Native clear releases and nulls each name, retaining the list storage.
     * A restarted timer can already have +0x42 set. Only restore a completed
     * ballot in that case, so its result can be sent to joining players. */
    if (!held || !same || n || m || (lobby[0x42] && !saved->winner) || ids[0] || ids[1] || ids[2] ||
        !intern_string || !drop_string || !string_pool || !*string_pool) return 0;
    char *owned[3];
    for (int i = 0; i < 3; ++i) {
        owned[i] = intern_string(*string_pool, saved->names[i]);
        if (!owned[i]) {
            while (i) drop_string(*string_pool, owned[--i] - 0x10);
            return 0;
        }
    }
    memcpy(ids, owned, sizeof owned);
    memcpy(types, saved->modes, sizeof saved->modes);
    *(int *)(modes + 0xc) = 3;
    *(int *)(names + 0xc) = 3;
    return 2;
}

static int ranked_ballot_lists(unsigned char *lobby, char ***ids, int **types) {
    if (!lobby || lobby[0x44]) return 0;
    unsigned char *names=pointer_at(lobby,0x48), *modes=pointer_at(lobby,0x50);
    if (!names || !modes || *(int *)(names+12)!=3 || *(int *)(modes+12)!=3) return 0;
    *ids=pointer_at(names,0x20);
    *types=pointer_at(modes,0x20);
    if (!*ids || !*types) return 0;
    for (int i=0;i<3;i++) if (!(*ids)[i] || !*(*ids)[i]) return 0;
    return 1;
}

/* CPlayer vote indices are provisional. Only the committed lobby result
 * (including a resolved Random) identifies a winner on this exact draw. */
static int ranked_winner_slot(unsigned char *lobby) {
    char **ids;
    int *types, match=0;
    if (!ranked_ballot_lists(lobby,&ids,&types)) return 0;
    const char *winner=pointer_at(lobby,0x60);
    if (!winner || !*winner) return 0;
    for (int i=0;i<3;i++) {
        if (types[i]==*(int *)(lobby+0x68) && !strcmp(ids[i],winner)) {
            if (match) return 0;
            match=i+1;
        }
    }
    return match;
}

/* Rebuild the result panel locally while the roster is still refilling.
 * The engine takes its own reference and posts its regular UI message.
 * Only the timer's authoritative completion may send the network event. */
static int restore_ranked_result(unsigned char *lobby, int locked, int votes) {
    char **ids;
    int *types;
    if (locked<1 || locked>3 || !show_vote_result || !ranked_ballot_lists(lobby,&ids,&types) ||
        ranked_winner_slot(lobby)==locked) return 0;
    show_vote_result(lobby, &ids[locked-1], types[locked-1], votes>=0 && votes<=8 ? votes : 0);
    return ranked_winner_slot(lobby)==locked;
}

static int matches_ranked_result(unsigned char *lobby,const struct ranked_result *result) {
    const char *name=pointer_at(lobby,0x60);
    return name && *(int *)(lobby+0x68)==result->mode && !strcmp(name,result->name);
}

/* A guest can join after voting with no ballot at all, or a different
 * playlist at the same slot. Native +0xeb94a0 checks the zone, updates
 * the card and retains its own igString reference on success. */
static int apply_ranked_result(unsigned char *lobby,const struct ranked_result *result,int votes,int refresh) {
    if (!lobby || lobby[0x44] || result->mode!=1 || !result->name[0]) return 0;
    if (!refresh && matches_ranked_result(lobby,result)) return 1;
    if (!show_vote_result || !intern_string || !drop_string || !string_pool || !*string_pool) return 0;
    void *pool=*string_pool;
    char *id=intern_string(pool,result->name);
    if (!id) return 0;
    show_vote_result(lobby,&id,result->mode,votes>=0 && votes<=8 ? votes : 0);
    drop_string(pool,id-0x10);
    if (!matches_ranked_result(lobby,result)) return 0;
    printf("Ranked vote: restored confirmed track %s mode=%d\n",result->name,result->mode);
    return 1;
}

/* Let native select, retain its string, replicate the map and fire the
 * usual start events. The synchronous selector sees only the previously
 * committed result regardless of new votes or its Random branch. No
 * mutation of votes, permanent choice arrays or string ownership. */
static int replay_ranked_track(unsigned char *lobby,char *id,int mode) {
    if (!lobby || lobby[0x44] || !id || !*id || !original_map_vote_finished) return 0;
    unsigned char *names=pointer_at(lobby,0x48), *modes=pointer_at(lobby,0x50);
    if (!names || !modes) return 0;
    char **ids=pointer_at(names,0x20);
    int *types=pointer_at(modes,0x20);
    const int n=*(int *)(names+12), m=*(int *)(modes+12);
    if (n!=m || (n!=0 && n!=3)) return 0;
    char *locked_ids[3]={id,id,id};
    int locked_types[3]={mode,mode,mode};
    *(char ***)(names+0x20)=locked_ids;
    *(int **)(modes+0x20)=locked_types;
    *(int *)(names+12)=*(int *)(modes+12)=3;
    original_map_vote_finished(lobby);
    *(int *)(names+12)=n;
    *(int *)(modes+12)=m;
    *(char ***)(names+0x20)=ids;
    *(int **)(modes+0x20)=types;
    return 1;
}

static int replay_ranked_winner(unsigned char *lobby,int slot) {
    char **ids;
    int *types;
    if (slot<1 || slot>3 || !ranked_ballot_lists(lobby,&ids,&types) ||
        !replay_ranked_track(lobby,ids[slot-1],types[slot-1])) return 0;
    printf("Ranked countdown recovery: retained locked track slot %d\n",slot);
    return 1;
}

/* Each client carries its own choice across replacement of its CPlayer.
 * Never fill a new player's vote or override an updated local choice. */
struct carried_vote { uint64_t room,seed,pid; int choice,restore; };
static struct carried_vote previous_vote;
static void carry_ranked_vote(struct carried_vote *v,uint64_t room,uint64_t seed,
                              unsigned char *me,int recovering) {
    if (v->room!=room || v->seed!=seed)
        *v=(struct carried_vote){.room=room,.seed=seed,.choice=-1};
    if (recovering) v->restore=1;
    if (!me || !room || !seed) return;
    uint64_t pid;
    int choice;
    memcpy(&pid,me+0xa8,sizeof pid);
    memcpy(&choice,me+0x70,sizeof choice);
    if (!pid) return;
    if (v->pid!=pid) { v->pid=pid; v->choice=-1; }
    if (choice>=0 && choice<=3) v->choice=choice;
    if (v->restore && choice==-1 && v->choice>=0 && v->choice<=3)
        memcpy(me+0x70,&v->choice,sizeof v->choice);
    if (!recovering) v->restore=0;
}

/* Native counts each live CPlayer exactly once (image+0xec1120). Choices
 * 0..2 are the three maps, 3 is Random and -1 is an empty vote. A peer
 * number can be reassigned while the account id at +0xa8 stays stable. */
static void sync_ranked_votes(uint64_t room, uint64_t seed, int recovering) {
    unsigned char *list=player_manager && *player_manager ? pointer_at(*player_manager,0x10) : NULL;
    const int count=list ? *(int *)(list+12) : 0;
    unsigned char **players=count>0 && count<=8 ? pointer_at(list,0x20) : NULL;
    const int id=players && controller_player ? controller_player(1) : -1;
    unsigned char *me=id>=0 && find_player ? find_player(list,id) : NULL;
    carry_ranked_vote(&previous_vote,room,seed,NULL,recovering);
    for (int i=0;players && i<count;++i) {
        unsigned char *p=players[i];
        if (!p) continue;
        const uint64_t pid=*(uint64_t *)(p+0xa8);
        if (!pid) continue;
        int j=0;
        for (;j<count;++j) if (j!=i && players[j] && *(uint64_t *)(players[j]+0xa8)==pid) break;
        if (j!=count) continue; /* The old row has not been removed yet. */
        if (p==me) carry_ranked_vote(&previous_vote,room,seed,p,recovering);
        const int choice=*(int *)(p+0x70);
        if (choice < -1 || choice > 3 || (p!=me && choice!=-1)) continue;
        const int saved=runtime_public_ranked_vote(seed,pid,p==me ? choice : -1);
        if (choice==-1 && saved>=0 && saved<=3) {
            memcpy(p+0x70,&saved,sizeof saved);
            printf("Ranked vote: restored room %" PRIu64 " player %" PRIu64 " choice %d\n",room,pid,saved);
        }
    }
}

static void update_ranked_ballot(unsigned char *lobby,uint64_t room,uint64_t seed,int recovering,int held) {
    /* +0x42 is set when native starts the lobby timer, before voting ends. */
    if (!lobby || lobby[0x44]) return;
    /* Native can keep the result while replacing the GUI that received
     * the result event. Resend it once to the new project, never from a
     * saved engine pointer or on every frame of the same screen. */
    struct result_panel { uint64_t room,seed; unsigned project,timer; };
    static struct result_panel shown;
    const struct result_panel current={room,seed,matchmaking_project_generation,lobby_timer_generation};
    const int seen=shown.room==room && shown.seed==seed;
    struct ranked_result result;
    if (confirmed_ranked_result(seed,&result)) {
        /* Promotion can restart the native vote UI on the first rejoin
         * without replacing the enclosing matchmaking project. Resend
         * only the local result event once for that new timer. */
        const int refresh=seen && (shown.project!=current.project || shown.timer!=current.timer);
        const int votes=matches_ranked_result(lobby,&result) ? *(int *)(lobby+0x6c) : 0;
        if (apply_ranked_result(lobby,&result,votes,refresh)) shown=current;
        return;
    }
    const int selected=ranked_winner_slot(lobby);
    const int locked=runtime_public_locked_pick(seed,selected);
    if (locked && !selected &&
        seed==__atomic_load_n(&finished_vote_seed,__ATOMIC_ACQUIRE))
        __atomic_store_n(&finished_vote_seed,0,__ATOMIC_RELEASE);
    const int action = retain_ranked_ballot(&saved_ballot, lobby, room, seed, held || locked);
    if (action) printf("Ranked lobby: room %" PRIu64 " %s three map choices%s\n",
                       room, action == 1 ? "saved" : "restored", action == 2 ? " while waiting" : "");
    const int same=saved_ballot.room==room && saved_ballot.seed==seed;
    if (selected && same && !saved_ballot.winner) {
        saved_ballot.winner=selected;
        memcpy(&saved_ballot.votes,lobby+0x6c,sizeof saved_ballot.votes);
        /* Capture the old host's result on the original draw only. No
         * display string, stale selection or provisional vote is sent. */
        if (!recovering && !locked && *(int *)(lobby+0x68)==saved_ballot.modes[selected-1] &&
            !strcmp(pointer_at(lobby,0x60),saved_ballot.names[selected-1]))
            runtime_public_vote_result(seed,saved_ballot.names[selected-1],
                                       saved_ballot.modes[selected-1],NULL,NULL);
    }
    const char *winner=pointer_at(lobby,0x60);
    if (winner && *winner) {
        if (!seen) shown=current;
        return; /* Preserve the native result even on an unfamiliar list. */
    }
    if (locked) {
        /* Legacy slot-only recovery is meaningful on the same ballot. */
        char **ids;
        int *types;
        if (same && saved_ballot.winner==locked && ranked_ballot_lists(lobby,&ids,&types) &&
            types[locked-1]==saved_ballot.modes[locked-1] &&
            !strcmp(ids[locked-1],saved_ballot.names[locked-1]) &&
            restore_ranked_result(lobby,locked,saved_ballot.votes)) {
            shown=current;
            printf("Ranked vote: room %" PRIu64 " restored committed slot %d before start\n",room,locked);
        }
    } else {
        char **ids;
        int *types;
        if (ranked_ballot_lists(lobby,&ids,&types)) sync_ranked_votes(room,seed,recovering);
    }
}

static void ranked_ballot_tick(void) {
    uint64_t room = 0;
    if (runtime_online_mode_race_running() || runtime_replay_race_active()) return;
    if (!runtime_ranked_session(&room,NULL)) {
        /* A retiring native owner can temporarily report room zero. Only
         * the display may fall back to the confirmed matchmaking ticket. */
        if (!runtime_public_vote_keep_screen()) return;
        room=runtime_public_room();
    }
    const uint64_t seed = runtime_ranked_vote_seed();
    if (!seed) return;
    const int recovering=runtime_public_vote_recovering();
    const int held=runtime_public_waiting_for_opponent() || recovering || runtime_public_vote_elapsed(seed)>=0;
    update_ranked_ballot(runtime_public_vote_lobby(room, seed),room,seed,recovering,held);
}

static void finish_ranked_vote(void) {
    const uint64_t seed = runtime_ranked_vote_seed();
    if (seed) __atomic_store_n(&finished_vote_seed, seed, __ATOMIC_RELEASE);
}
struct ranked_choice { const char *name; int index, weight; };
static int ranked_choice_order(const void *a, const void *b) {
    const struct ranked_choice *x = a, *y = b;
    return strcmp(x->name, y->name);
}
static int ranked_shared_pick(unsigned char **items, int count, uint64_t seed) {
    struct ranked_choice choices[256];
    if (!seed || seed == __atomic_load_n(&finished_vote_seed, __ATOMIC_ACQUIRE) ||
        count <= 0 || (size_t)count > sizeof choices / sizeof *choices) return -1;
    int n = 0;
    uint64_t total = 0;
    for (int i = 0; i < count; ++i) {
        const int weight = items[i] ? *(int *)(items[i] + 0x18) : 0;
        if (weight <= 0) continue;
        const char *name = *(const char **)(items[i] + 0x10);
        if (!name || !*name) return -1;
        choices[n++] = (struct ranked_choice){name, i, weight};
        total += (unsigned)weight;
    }
    if (!total) return -1;
    qsort(choices, (size_t)n, sizeof *choices, ranked_choice_order);
    /* SplitMix64 at position n. Repeated callbacks have no mutable cursor. */
    uint64_t x = seed + UINT64_C(0x9e3779b97f4a7c15) * (unsigned)n;
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    uint64_t ticket = (x ^ (x >> 31)) % total;
    for (int i = 0; i < n; ++i) {
        if (ticket < (unsigned)choices[i].weight) return choices[i].index;
        ticket -= (unsigned)choices[i].weight;
    }
    return -1;
}
static uint32_t ABI vote_pick_map(unsigned char *list) {
    const int count = list ? *(int *)(list + 0xc) : 0;
    unsigned char **items = count > 0 ? *(unsigned char ***)(list + 0x20) : NULL;
    if (!items) return 0;
    const int ranked = runtime_ranked_active();
    if (ranked) {
        const int shared = ranked_shared_pick(items, count, runtime_ranked_vote_seed());
        if (shared >= 0) {
            printf("Map vote: drew %s (%d tracks; Ranked shared draw)\n", *(const char **)(items[shared] + 0x10), count);
            return (uint32_t)shared;
        }
    }
    int64_t total = 0;
    int first = -1, last = -1, left_out = 0;
    for (int i = 0; i < count; ++i) {
        const char *name = items[i] ? *(const char **)(items[i] + 0x10) : NULL;
        if (!ranked && ranked_only_track(name)) { ++left_out; continue; }
        const int weight = items[i] ? *(int *)(items[i] + 0x18) : 0;
        if (first < 0) first = i;
        last = i;
        if (weight > 0) total += weight;
    }
    if (first < 0) return 0;   /* only Ranked tracks here: the game's first (never with a whole playlist) */
    static uint64_t state;
    if (!state) state = runtime_stutter_clock_us() | 1;
    state ^= state << 13; state ^= state >> 7; state ^= state << 17;
    int picked = last;
    if (total > 0) {
        int64_t r = (int64_t)(state % (uint64_t)total);
        for (int i = 0; i < count; ++i) {
            const char *name = items[i] ? *(const char **)(items[i] + 0x10) : NULL;
            if (!ranked && ranked_only_track(name)) continue;
            const int weight = items[i] ? *(int *)(items[i] + 0x18) : 0;
            if (weight <= 0) continue;
            if (r < weight) { picked = i; break; }
            r -= weight;
        }
    }
    const char *chosen = items[picked] ? *(const char **)(items[picked] + 0x10) : NULL;
    printf("Map vote: drew %s (%d tracks%s; %s room)\n", chosen ? chosen : "?", count - left_out,
           left_out ? ", the Ranked-only ones left out" : "", ranked ? "Ranked" : "public or private");
    return (uint32_t)picked;
}

/* The native timer sends its completion only on the authoritative peer.
 * A session's host flag may still name the previous peer for this tick.
 * Never fall through to a fresh draw if the locked list isn't ready. */
static void complete_ranked_ballot(unsigned char *lobby,uint64_t room,uint64_t seed) {
    if (!lobby || lobby[0x44]) return;
    struct ranked_result result;
    if (confirmed_ranked_result(seed,&result)) {
        if (apply_ranked_result(lobby,&result,0,0) &&
            replay_ranked_track(lobby,pointer_at(lobby,0x60),result.mode)) finish_ranked_vote();
        return;
    }
    const char *winner=pointer_at(lobby,0x60);
    const int had_result=winner && *winner;
    const int locked=runtime_public_locked_pick(seed,ranked_winner_slot(lobby));
    if (locked) {
        if (had_result && ranked_winner_slot(lobby)==locked ?
                         replay_ranked_track(lobby,pointer_at(lobby,0x60),*(int *)(lobby+0x68)) :
                         replay_ranked_winner(lobby,locked)) finish_ranked_vote();
        return;
    }
    /* The replacement CPlayer may first appear on the very frame the
     * cutoff is crossed. Restore empty rows before native counts them. */
    sync_ranked_votes(room,seed,0);
    finish_ranked_vote();
    original_map_vote_finished(lobby);
    const int selected=ranked_winner_slot(lobby);
    /* Publish only a new choice from the host's synchronous chooser.
     * A retained guest card can predate this draw or even this room. */
    if (!had_result && selected)
        runtime_public_vote_result(seed,pointer_at(lobby,0x60),*(int *)(lobby+0x68),NULL,NULL);
    runtime_public_locked_pick(seed,selected);
}

/* Ranked: the exact native map-selection moment. COctaneLobbyTimerComponent posts
 * CLobbyMapVoteFinishedMessage (sender image+0x120f740, called from image+0xeb7ee0), and the
 * lobby subscribes this handler (image+0xebcd40) to that message.
 * Below the server's min_players, show the notice and cancel before the native handler selects
 * the map. */
static void ABI ranked_map_vote_finished(unsigned char *self) {
    if (runtime_public_waiting_for_opponent() || runtime_public_vote_recovering()) return;
    if (!is_private() && runtime_public_found_room()) {
        static uint64_t handled_room;
        const uint64_t seed=runtime_ranked_vote_seed();
        const int locked=seed && runtime_public_countdown_locked(seed);
        if (locked || (seed && runtime_public_vote_elapsed(seed)>=0)) {
            int64_t since=-1;
            int count=0;
            const int fresh=runtime_public_ranked_clock(&since,&count);
            if (ranked_clock_held(0,1,runtime_online_mode_room_players(),
                                  runtime_public_ranked_min_players(),fresh,since,count)) return;
        }
        /* Status codes, not booleans: -1 means the room is already dissolved, so it must not be
         * fed to a truthiness test that would cancel a second time. */
        /* A late vote-finished callback must not cancel a locked room
         * locally. The lobby clock above waits for both live rosters,
         * and the server can still explicitly close a dissolved room. */
        const int st = locked ? 0 : runtime_public_ranked_short();
        if (st == 1 || st == -1) {
            /* This handler can run more than once while a room dissolves; notice and cancel
             * once per room instead. */
            const uint64_t room = runtime_public_room();
            if (room && handled_room != room) {
                handled_room = room;
                printf("Ranked: map vote finished, room %llu short or dissolved, cancelling room\n",
                       (unsigned long long)room);
                native_notice(runtime_text("Not enough players to start Ranked. Back to queue."), NULL);
                runtime_online_mode_matchmaking_cancel(1);
            }
            return; /* do not let the native handler select the map / start the race */
        }
        handled_room = 0;
        if (seed) {
            complete_ranked_ballot(self,runtime_public_room(),seed);
            return;
        }
    }
    original_map_vote_finished(self);
}

typedef void (ABI *DisableControlsNode)(void *, unsigned char *);
static DisableControlsNode original_disable_controls_node;
static void ABI team_selector_disable_node(void *context, unsigned char *pins) {
    int count = 0;
    if (pins) memcpy(&count, pins, 4);
    if (count == 3 && private_team_selector_active && private_team_selector_allowed()) {
        puts("Native private TEAM: preserve selector controls after lobby open callback");
        return;
    }
    original_disable_controls_node(context, pins);
}

static void ABI ranking_network_branch(void *context, unsigned char *pins, unsigned char *outputs) {
    int count = 0;
    if (pins) memcpy(&count, pins, 4);
    const int manual = (count == 1 && team_ranking_project && private_single_race_active) ||
                       (count == 2 && runtime_ranked_active());
    void **nodes = pointer_at(outputs, 0x20);
    run_graph_node(context, nodes[manual ? 1 : !in_network_game()]);
}

static int ABI team_countdown_mode(void) {
    int mode = 0;
    if (race_manager && *race_manager)
        memcpy(&mode, (unsigned char *)*race_manager + 0xd40, sizeof mode);
    if (!is_private()) clear_team_selector();
    normalize_race_teams();
    private_team_selector_active = is_private() && private_team_selector_allowed();
    if (private_team_selector_active) {
        return 9;
    }
    return mode;
}

static void ABI team_initial_ready(void *table, void *player, unsigned char *ready, unsigned hash) {
    int mode = 0;
    if (race_manager && *race_manager) memcpy(&mode, (unsigned char *)*race_manager + 0xd40, 4);
    /* Online defaults to ready, which disables every native move request. */
    unsigned char value = private_team_selector_allowed() ? 0 : *ready;
    original_ready_insert(table, player, &value, hash);
    if (mode == 1 && private_team_selector_active)
        printf("Native private TEAM: initial player ready=%u -> %u\n", *ready, value);
}

/* A network Ready/Unready event is normally broadcast to the current GUI
 * layer. Private Single opens its selector from the lobby callback; deliver to
 * that still-live project if the native layer traversal did not reach it. */
static void ABI team_ready_broadcast(void *layer, void *event) {
    void *saved_event = ready_delivery_event;
    int saved_seen = ready_delivery_seen;
    void *kind = ((GetType)pointer_at(pointer_at(event, 0), 0))(event);
    const int ready_event = private_team_selector_allowed() && private_team_selector_active && active_team_selector_project &&
        (kind == *team_confirm_type || kind == *team_unconfirm_type);
    if (ready_event) { ready_delivery_event = event; ready_delivery_seen = 0; }
    original_gui_broadcast(layer, event);
    if (ready_event && !ready_delivery_seen) {
        unsigned char *project = handle_object(&active_team_selector_project);
        if (project) {
            original_project_event(project, event);
            printf("Native private TEAM: rerouted network %s to selector delivered=%d\n",
                   kind == *team_confirm_type ? "ready" : "unready", ready_delivery_seen);
        }
    }
    ready_delivery_event = saved_event; ready_delivery_seen = saved_seen;
}

/* Preserve the authored two-line label area when native binding leaves our
 * previous position intact. Recompute its center from current sizes/pivots. */
struct TeamNameLayout { void *slot, *name; float original_y, applied_y; };
static struct TeamNameLayout team_name_layouts[8];

/* Native PLAYER n is a local controller index, not a shared lobby identity. */

/* ---- Nicknames with a color of their own (runtime_name_colors.c) ----------------------------
 * Wherever these behaviors draw a player's name: the lobby's player slots, the race leaders list,
 * the tag over each kart and the results list. Never in Battle or a team race, where the names
 * carry their team's color. The whole name changes at once: the color is a tint of its element,
 * not of a letter.
 * Offsets from the game's own field metadata (src/runtime_meta_dump.c, USA 1.21): igGuiPlaceable
 * _displayText +0x30 (its text), _color +0xc0 (RGBA floats, a tint over the whole element). A
 * placeable a list reuses for another player gets its own color back. */
typedef struct { unsigned char *placeable; float color[4]; } ColoredName;
static ColoredName colored_names[32];
static BehaviorUpdate original_marker_update, original_results_item_update;

static int name_colors_allowed(void) {
    if (battle_selected() || private_team_race()) return 0;
    int teams = 1;
    if (race_settings && *race_settings) memcpy(&teams, *race_settings + 0x28, 4);
    return !(runtime_online_mode_in_private() && teams >= 2 && teams <= 4 && !runtime_online_mode_private_cup());
}

/* The game draws a placeable with the color it read last: its own setter (252c10) raises this bit. */
static void name_color_changed(unsigned char *placeable) {
    unsigned flags;
    memcpy(&flags, placeable + 12, 4);
    flags |= 0x1000;
    memcpy(placeable + 12, &flags, 4);
}

/* BB_NAME_COLORS=0: no nickname is colored and no GUI tree is walked (to rule them out in a test). */
static int name_colors_off(void) {
    static int off = -1;
    if (off < 0) {
        const char *v = getenv("BB_NAME_COLORS");
        off = v && v[0] == '0';
        if (off) puts("Native Online: nickname colors off (BB_NAME_COLORS=0)");
    }
    return off;
}

static void colored_name(unsigned char *placeable, int allowed) {
    if (!placeable || name_colors_off()) return;
    char account[17];
    const char *text = runtime_clan_identity((const char *)pointer_at(placeable, 0x30), account);
    float rgb[3];
    const int colored = allowed && text && runtime_name_color(text, rgb);
    ColoredName *entry = NULL, *free_entry = NULL;
    for (unsigned i = 0; i < sizeof colored_names / sizeof *colored_names; ++i) {
        if (colored_names[i].placeable == placeable) entry = colored_names + i;
        else if (!colored_names[i].placeable && !free_entry) free_entry = colored_names + i;
    }
    float *color = (float *)(placeable + 0xc0);
    if (colored) {
        if (!entry) {
            if (!free_entry) { /* full of names gone with their menus: the live ones come back */
                memset(colored_names, 0, sizeof colored_names);
                free_entry = colored_names;
            }
            entry = free_entry;
            entry->placeable = placeable;
            memcpy(entry->color, color, sizeof entry->color);
        }
        static int told;
        if (!told) { told = 1; puts("Native Online: a nickname drawn in its color"); }
        if (memcmp(color, rgb, sizeof rgb)) { /* alpha kept: fades still work */
            memcpy(color, rgb, sizeof rgb);
            name_color_changed(placeable);
        }
    } else if (entry) {
        memcpy(color, entry->color, 3 * sizeof(float));
        name_color_changed(placeable);
        entry->placeable = NULL;
    }
}

/* Lists a script fills (the lobby's members, the pause menu's racers) have no behavior of
 * their own: through every placeable of a GUI project (_children +0x48: an igObjectList, count
 * +0x0c, data +0x20; a nested composition behind the handle at +0x38, its root at +0x20), the
 * texts that are such a nickname get its color (name_color_project below). */
static unsigned name_color_visited;
static int name_color_debug; /* BB_NAME_COLOR_DEBUG=1: the walked trees, logged */
static int name_color_texts; /* BB_NAME_COLOR_DEBUG=1: every text the walks meet, once */
static void name_color_log_text(const unsigned char *placeable, const char *text, int depth) {
    static char seen[512][48];
    static unsigned seen_count;
    if (!text || !*text || seen_count >= 512) return;
    for (unsigned i = 0; i < seen_count; ++i)
        if (!strncmp(seen[i], text, sizeof seen[i] - 1)) return;
    snprintf(seen[seen_count++], sizeof seen[0], "%s", text);
    const char *name = pointer_at(placeable, 0x28);
    const float *c = (const float *)(placeable + 0xc0);
    printf("Name color text: depth %d %s \"%.60s\" color %.2f %.2f %.2f\n", depth, name ? name : "-", text,
           c[0], c[1], c[2]);
}
/* A handle as it stands: this walk only looks, on objects the network thread can be destroying,
 * so it never asks the game to resolve one (that writes). The game does when it uses it. */
static unsigned char *resolved_object(void *handle) {
    if ((uintptr_t)handle < 0x10000) return NULL;
    unsigned flags;
    memcpy(&flags, handle, 4);
    return flags & 0x30000000 ? NULL : pointer_at(handle, 0x28);
}

/* Prebuilt sprites share the nickname's parent, preserving team/name colors. */
static void online_name_badge(unsigned char *name, int human) {
    const char *tag = name ? pointer_at(name,0x28) : NULL;
    if (!tag || strcmp(tag,"[PlayerTagText]")) return;
    unsigned char *parent = pointer_at(name,0x40);
    unsigned char *list = parent ? pointer_at(parent,0x48) : NULL;
    int count = list ? *(int *)(list+12) : 0;
    void **items = list ? pointer_at(list,0x20) : NULL;
    if (!items || count<1 || count>512) return;
    int badges=0;
    for (int i=0;i<count;++i) {
        const char *label=items[i] ? pointer_at(items[i],0x28) : NULL;
        if (label && !strncmp(label,"OCTR_NAME_ICON_",15)) { badges=1;break; }
    }
    if (!badges) return;
    char account[17];
    const char *nick = runtime_clan_identity(pointer_at(name,0x30), account);
    int mode = runtime_speed_race_active() != 0, tier = -1;
    const int online=in_network_game() && !battle_selected();
    human=online && human>0 && nick && *nick;
    if (human) runtime_ranked_profile(nick,mode,&tier,NULL,NULL,NULL);
    struct NameBadgeLayout { void *name,*parent; float x,y,width,applied_x,applied_y,applied_width; };
    static struct NameBadgeLayout layouts[64];
    static unsigned next;
    struct NameBadgeLayout *layout = NULL;
    float x,y,width;
    memcpy(&x,name+0x60,4);memcpy(&y,name+0x64,4);memcpy(&width,name+0x90,4);
    for (unsigned i=0;i<64;++i) if (layouts[i].name==name) { layout=layouts+i;break; }
    if (!layout) { layout=layouts+next++%64; *layout=(struct NameBadgeLayout){name,parent,x,y,width,x,y,width}; }
    if (layout->parent!=parent) *layout=(struct NameBadgeLayout){name,parent,x,y,width,x,y,width};
    if (x!=layout->applied_x) layout->x=x;
    if (y!=layout->applied_y) layout->y=y;
    if (width!=layout->applied_width) layout->width=width;
    float height,pivot_x,pivot_y,sx,sy,angle;
    memcpy(&height,name+0x94,4);memcpy(&pivot_x,name+0x6c,4);memcpy(&pivot_y,name+0x70,4);
    memcpy(&sx,name+0x84,4);memcpy(&sy,name+0x88,4);memcpy(&angle,name+0x80,4);
    const float cosine=cosf(angle*(3.14159265358979323846f/180)), sine=sinf(angle*(3.14159265358979323846f/180));
    const int visible = human && tier>=0 && height>0 && layout->width>80 && !(*(unsigned *)(name+12)&0x400);
    const float size = height*.72f<36 ? height*.72f : 36;
    const float reserve = visible ? size+8 : 0;
    layout->applied_x=layout->x+reserve*(1-pivot_x)*sx*cosine;
    layout->applied_y=layout->y+reserve*(1-pivot_x)*sx*sine;
    layout->applied_width=layout->width-reserve;
    memcpy(name+0x60,&layout->applied_x,4);memcpy(name+0x64,&layout->applied_y,4);memcpy(name+0x90,&layout->applied_width,4);
    if (x!=layout->applied_x || y!=layout->applied_y || width!=layout->applied_width) name_color_changed(name);
    unsigned char *text_asset=resolved_object(pointer_at(name,0x38));
    int alignment=1;
    if (text_asset) memcpy(&alignment,text_asset+0x60,4);
    for (int i=0;i<count;++i) {
        unsigned char *icon=items[i];
        const char *label=icon ? pointer_at(icon,0x28) : NULL;
        int icon_mode,icon_tier;
        if (!label || sscanf(label,"OCTR_NAME_ICON_%d_%d",&icon_mode,&icon_tier)!=2) continue;
        const int shown=visible && mode==icon_mode && tier==icon_tier;
        hide_placeable(icon,!shown);
        float alpha=0;
        if (shown) memcpy(&alpha,name+0xe0,4);
        memcpy(icon+0xe0,&alpha,4);
        if (!shown) continue;
        const float local_x=(-layout->applied_width*pivot_x-reserve*.5f)*sx;
        const float local_y=((0.5f-pivot_y)*height+(alignment-1)*(height-size)*.5f)*sy;
        const float position[]={layout->applied_x+local_x*cosine-local_y*sine,
                                layout->applied_y+local_x*sine+local_y*cosine,-10};
        const float scale[]={size*.01f*sx,size*.01f*sy,1};
        memcpy(icon+0x60,position,sizeof position);memcpy(icon+0x84,scale,sizeof scale);
        memcpy(icon+0x78,name+0x78,12);
        name_color_changed(icon);
    }
}

static void name_color_tree(unsigned char *placeable, int depth, int allowed) {
    if (!placeable || depth > 32 || name_color_visited > 4096) return;
    ++name_color_visited;
    colored_name(placeable, allowed);
    /* a placeable hosting another composition (a nested menu: the members list, a row) */
    unsigned char *composition = resolved_object(pointer_at(placeable, 0x38));
    if (name_color_texts) name_color_log_text(placeable, pointer_at(placeable, 0x30), depth);
    if (name_color_debug) {
        const char *name = pointer_at(placeable, 0x28), *text = pointer_at(placeable, 0x30);
        const float *c = (const float *)(placeable + 0xc0);
        printf("Name color tree: %*s%s \"%.40s\" color %.2f %.2f %.2f %.2f%s\n", depth * 2, "",
               name ? name : "-", text ? text : "", c[0], c[1], c[2], c[3],
               composition && pointer_at(composition, 0) == composition_vtable ? " [composition]" : "");
    }
    if (composition && pointer_at(composition, 0) == composition_vtable)
        name_color_tree(pointer_at(composition, 0x20), depth + 1, allowed);
    unsigned char *list = pointer_at(placeable, 0x48);
    if (!list) return;
    uint32_t count;
    memcpy(&count, list + 0x0c, 4);
    unsigned char **items = (unsigned char **)pointer_at(list, 0x20);
    if (!items || count > 512) return;
    for (uint32_t i = 0; i < count; ++i) name_color_tree(items[i], depth + 1, allowed);
}

static uint64_t monotonic_ms(void) {
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
#endif
}

/* Every GUI project (an igGuiProject: +0x10 its root placeable, whose +0x38 holds the menu's
 * composition) passes its events through cup_project_event: the lobby's members, the pause
 * menu's racers, the results. Each project's tree is walked at most every 150 ms. */
static void name_color_project(unsigned char *project) {
    unsigned char *root = project && !name_colors_off() ? pointer_at(project, 0x10) : NULL;
    if (!root) return;
    static struct { unsigned char *root; uint64_t at; } roots[32];
    static unsigned next_root;
    const uint64_t now = monotonic_ms();
    unsigned i = 0;
    while (i < 32 && roots[i].root != root) ++i;
    if (i == 32) {
        i = next_root++ % 32;
        roots[i].root = root;
        roots[i].at = 0;
    }
    if (roots[i].at && now - roots[i].at < 150) return;
    const int first = !roots[i].at;
    roots[i].at = now ? now : 1;
    name_color_visited = 0;
    static int debug_walks;
    const char *debug = getenv("BB_NAME_COLOR_DEBUG");
    name_color_texts = debug && debug[0] == '1';
    name_color_debug = first && name_color_texts && debug_walks++ < 60;
    if (name_color_debug) printf("Name color tree: project %p\n", (void *)project);
    name_color_tree(root, 0, name_colors_allowed());
    name_color_debug = 0;
}

/* The lobby's members list and the pause menu's racers (ui/Octane_LobbyMembers): an igGuiList
 * whose rows (igGuiListItemList, not _children) each carry a CGuiBehaviorOctaneLobbyMemberItem
 * (vtable 0x2774cc0, USA 1.21). Its event handler (+0xc8) writes the player's name into the
 * placeable at +0x10 (_playerName) and plays the LocalPlayer / OtherMember animation that colors
 * it; its update (+0xd8) is the base one, called every frame. Both put the nickname's back on. */
static EventHandler original_member_event;
static BehaviorUpdate original_member_update;
static int ranked_icon_logged;

/* The old lobby teardown removes every remote CPlayer, including the other
 * survivors. Keep only names seen in this ballot. The confirmed admission
 * controls which of those are still present and who wears the crown. These
 * display rows are never counted by voting, matchmaking, chat or racing. */
struct ranked_name { uint64_t pid; char nick[17]; };
/* At most eight admitted accounts and eight native rows. Both sets can
 * coexist while the old peer list is torn down and replacements arrive. */
enum { RANKED_NAME_CACHE = 16 };
struct ranked_members {
    uint64_t room,seed,at;
    struct ranked_name seen[RANKED_NAME_CACHE];
    char missing[8][17], host[17];
    int count, admitted;
};
static struct ranked_members ranked_members;

static int ranked_name_index(const struct ranked_name *rows,int count,uint64_t pid) {
    for (int i=0;pid && i<count;++i) if (rows[i].pid==pid) return i;
    return -1;
}

static void ranked_members_refresh(struct ranked_members *m,uint64_t room,uint64_t seed,uint64_t now,
                                   unsigned char **players,int n,const uint64_t ids[8],int count,uint64_t host) {
    struct ranked_members next={.room=room,.seed=seed};
    if (!room || !seed) { *m=next; return; }
    struct ranked_name native[8]={0};
    int live=0;
    for (int i=0;players && n<=8 && i<n;++i) {
        if (!players[i]) continue;
        uint64_t pid;
        memcpy(&pid,players[i]+0xa8,sizeof pid);
        const char *nick=pointer_at(players[i],0x68);
        if (!pid || ranked_name_index(native,live,pid)>=0 || (uintptr_t)nick<0x10000) continue;
        const size_t len=strnlen(nick,sizeof native[0].nick);
        if (!len || len==sizeof native[0].nick) continue;
        native[live].pid=pid;
        memcpy(native[live++].nick,nick,len+1);
    }
    const int same=m->room==room && m->seed==seed;
    int valid=host && ids && count>0 && count<=8, leader=0;
    for (int i=0;valid && i<count;++i) {
        if (!ids[i]) valid=0;
        if (ids[i]==host) leader=1;
        for (int j=0;j<i;++j) if (ids[i]==ids[j]) valid=0;
    }
    valid=valid && leader;
    /* Resolve admitted accounts first. Native rows can still include the
     * retired host. Never let those rows evict a survivor. A gap between
     * admissions preserves the names without authorising any UI writes. */
    const int seats=valid ? count : same ? m->admitted : 0;
    for (int i=0;i<seats;++i) {
        const uint64_t pid=valid ? ids[i] : m->seen[i].pid;
        const int pos=ranked_name_index(native,live,pid);
        const int old=same ? ranked_name_index(m->seen,RANKED_NAME_CACHE,pid) : -1;
        if (pos<0 && old<0) continue; /* never invent a name for a new player */
        const struct ranked_name *name=pos>=0 ? &native[pos] : &m->seen[old];
        next.seen[next.admitted++]=*name;
        if (!valid) continue;
        if (pid==host) strcpy(next.host,name->nick);
        if (pos<0) strcpy(next.missing[next.count++],name->nick);
    }
    if (next.host[0]) next.at=now;
    else next.count=0;
    /* The new native peer can arrive before its admission, or disappear
     * again before the next document. Keep both kinds of observation. */
    int known=next.admitted;
    for (int i=0;i<live;++i)
        if (ranked_name_index(next.seen,known,native[i].pid)<0)
            next.seen[known++]=native[i];
    for (int i=0;same && i<RANKED_NAME_CACHE && known<RANKED_NAME_CACHE;++i)
        if (m->seen[i].pid && ranked_name_index(next.seen,known,m->seen[i].pid)<0)
            next.seen[known++]=m->seen[i];
    *m=next;
}

static void ranked_members_tick(void) {
    const uint64_t seed=runtime_ranked_vote_seed();
    if (!seed || runtime_online_mode_race_running() || runtime_replay_race_active()) {
        ranked_members=(struct ranked_members){0};
        return;
    }
    unsigned char *list=player_manager && *player_manager ? pointer_at(*player_manager,0x10) : NULL;
    const int n=list ? *(int *)(list+12) : 0;
    unsigned char **players=n>0 && n<=8 ? pointer_at(list,0x20) : NULL;
    uint64_t ids[8]={0}, host=0;
    const int count=runtime_public_vote_members(ids,&host);
    const int before=ranked_members.count;
    ranked_members_refresh(&ranked_members,runtime_public_room(),seed,monotonic_ms(),players,n,ids,count,host);
    if (before!=ranked_members.count)
        printf("Ranked member list: room %" PRIu64 " native=%d admitted=%d retained=%d\n",
               ranked_members.room,n,count,ranked_members.count);
}

/* A list can be rebuilt inside one frame. A row address is an identity
 * only, never a target for a deferred write. Change only the current row
 * inside its own update. Restore the placeholder before a native member
 * event so an actual join with exactly the same name takes ownership. */
struct ranked_label { unsigned char *row; uint64_t seen; char nick[17]; };
static struct ranked_label ranked_labels[MEMBER_ROWS];
static void ranked_rows_replaced(void) {
    /* These are row identities in the old list. Preserve the by-value
     * roster, but let the new list use every name immediately. */
    memset(ranked_labels,0,sizeof ranked_labels);
}
static int ranked_members_current(const struct ranked_members *m,uint64_t now) {
    return m->at && now-m->at<250;
}
static const char *ranked_label_for(struct ranked_label slots[MEMBER_ROWS],unsigned char *row,
                                    const char *current,const char *waiting,int empty,int visible,
                                    const struct ranked_members *m,uint64_t now) {
    struct ranked_label *slot=NULL,*free_slot=NULL;
    const int active=visible && ranked_members_current(m,now);
    unsigned claimed=0;
    for (int i=0;i<MEMBER_ROWS;++i) {
        struct ranked_label *other=&slots[i];
        if (other->row==row) { slot=other; continue; }
        if (!other->row || now-other->seen>250) { if (!free_slot) free_slot=other; continue; }
        if (active) for (int j=0;j<m->count;++j)
            if (!strcasecmp(other->nick,m->missing[j])) claimed|=1u<<j;
    }
    const int ours=slot && current && !strcasecmp(current,slot->nick);
    if (slot) {
        if (ours && active) for (int i=0;i<m->count;++i) if (!strcasecmp(slot->nick,m->missing[i])) {
            slot->seen=now;
            return NULL;
        }
        slot->row=NULL;
        if (ours && !active) return waiting;
        if (ours) empty=1;
        free_slot=slot;
    }
    if (!active || !empty || !free_slot) return NULL;
    for (int i=0;i<m->count;++i) if (!(claimed&(1u<<i))) {
        free_slot->row=row;
        free_slot->seen=now;
        strcpy(free_slot->nick,m->missing[i]);
        return free_slot->nick;
    }
    return ours ? waiting : NULL;
}

static void ranked_member_label(unsigned char *self,int update) {
    /* A new row's placeables may not be initialized before the first
     * native event. Only unwind rows borrowed by an earlier update. */
    if (!self) return;
    if (!update || !ranked_members.count) {
        int i=0;
        while (i<MEMBER_ROWS && ranked_labels[i].row!=self) ++i;
        if (i==MEMBER_ROWS) return;
    }
    unsigned char *name=pointer_at(self,0x10);
    const char *waiting=pointer_at(self,0x28);
    const char *text=name ? pointer_at(name,0x30) : NULL;
    if ((uintptr_t)waiting<0x10000 || (uintptr_t)text<0x10000) return;
    char account[17];
    const char *nick=runtime_clan_identity(text,account);
    const uint64_t now=monotonic_ms();
    const int visible=update && ranked_members_current(&ranked_members,now) &&
        !matchmaking_private_project && placeable_shown(name,NULL);
    const int empty=visible && (!strcmp(text,waiting) || !strcmp(text,runtime_text("Reserved...")));
    const char *label=ranked_label_for(ranked_labels,self,nick,waiting,empty,visible,&ranked_members,now);
    if (label) {
        /* Don't localize a nickname that coincides with a menu string. */
        set_string(name+0x30,label);
        name_color_changed(name);
    }
}

static void ranked_member_icons(unsigned char *self) {
    unsigned char *name = pointer_at(self, 0x10);
    char account[17];
    const char *nick = name ? runtime_clan_identity(pointer_at(name, 0x30), account) : NULL;
    if (!name) return;
    int mode = 0, selected_mode = -1;
    const uint64_t at = __atomic_load_n(&mode_select_updated_ms, __ATOMIC_RELAXED);
    if (mode_select_active && at && monotonic_ms() - at < 100) {
        if (selector_mode_index != 2) selected_mode = selector_mode_index;
    } else if (!battle_selected() && runtime_online_mode_lobby_open()) {
        if (is_private() && (mode_select_active || runtime_room_mode_following()))
            selected_mode = runtime_speed_mode_enabled();
        else if (runtime_public_match_active() || runtime_ranked_active())
            selected_mode = runtime_public_itemless_lobby_mode();
    }
    int tier;
    if (selected_mode >= 0) {
        mode = selected_mode;
        if (!nick || !runtime_ranked_profile(nick, mode, &tier, NULL, NULL, NULL)) tier = -1;
    } else {
        tier = runtime_ranked_badge(nick, &mode);
    }
    unsigned char *icon = pointer_at(name, 0x50);
    int matched = 0;
    /* The private room's host needs no ready tick: the crown says it (user, 20/11). The tick is the
     * row's unnamed sprite at x 20 (octane_ui_ico_ready_shadow with the tick inside; the Ready/UnReady
     * animations only change its alpha), hidden on the host's row and shown on the others. */
    const int host_row = is_private() && runtime_online_mode_lobby_open() && nick && runtime_room_host_is(nick);
    for (int i = 0; icon && i < 40; ++i, icon = pointer_at(icon, 0x50)) {
        if (!icon) continue;
        const char *label = pointer_at(icon, 0x28);
        float icon_x;
        memcpy(&icon_x, icon + 0x60, sizeof icon_x);
        if (!label && icon_x == 20.0f) {
            unsigned tick_flags;
            memcpy(&tick_flags, icon + 12, sizeof tick_flags);
            if (!!(tick_flags & 0x400) != host_row) hide_placeable(icon, host_row);
            continue;
        }
        const int background = label && !strncmp(label, "OCTR_RANK_SHADOW_", 17);
        const int foreground = label && !strncmp(label, "OCTR_RANK_ICON_", 15);
        if (!background && !foreground) continue;
        /* Rebuild generated sprite draw state during native menu focus animations. */
        if (!(*(unsigned *)(icon + 12) & 0x400)) name_color_changed(icon);
        ++matched;
        const char *rank = label + (background ? 17 : 15);
        const int icon_mode = rank[0] - '0';
        const int icon_tier = rank[1] == '_' ? atoi(rank + 2) : 0;
        if (icon_mode == 3) {
            /* "Mode" 3: a loudspeaker on the row of whoever is talking (voice chat). */
            unsigned speaker_flags;
            memcpy(&speaker_flags, icon + 12, sizeof speaker_flags);
            const int speaker_hidden = !nick || !runtime_voice_speaking(nick);
            if (!!(speaker_flags & 0x400) != speaker_hidden) hide_placeable(icon, speaker_hidden);
            continue;
        }
        if (icon_mode == 2) {
            /* "Mode" 2: the room host's crown (runtime_room_host.c), on the host's row only: private rooms,
             * public matchmaking and Ranked (the server names a found room's host, also after a migration),
             * in the lobby and in the race's pause menu, whose racers list is this same list (user, 25/11). */
            unsigned crown_flags;
            memcpy(&crown_flags, icon + 12, sizeof crown_flags);
            const int crown_hidden = !nick || (ranked_members_current(&ranked_members,monotonic_ms()) &&
                !matchmaking_private_project ? strcasecmp(nick,ranked_members.host)!=0 : !runtime_room_host_is(nick));
            if (!!(crown_flags & 0x400) != crown_hidden) hide_placeable(icon, crown_hidden);
            if (!crown_hidden) {
                /* Left of the name, first in the row (the user's pick, 19/11; scripts/online_mode.py places it at
                 * x 410, the row's right end): before the rank icon (centred at 62, 32 wide) and the name (from 82).
                 * Icons are placed by their centre (36 wide), the shadow 2 px right; it may cover the ready tick. */
                float x = 26.0f;
                if (background) x += 2.0f;
                float now_x;
                memcpy(&now_x, icon + 0x60, sizeof now_x);
                if (now_x != x) {
                    memcpy(icon + 0x60, &x, sizeof x);
                    name_color_changed(icon);
                }
            }
            continue;
        }
        if (icon_mode < 0 || icon_mode > 1 || icon_tier < 0 || icon_tier > 7) continue;

        unsigned flags;
        memcpy(&flags, icon + 12, sizeof flags);
        const int hidden = mode != icon_mode || tier != icon_tier;
        if (!!(flags & 0x400) != hidden) hide_placeable(icon, hidden);
        if (!background && !ranked_icon_logged && mode == icon_mode && tier == icon_tier) {
            ranked_icon_logged = 1;
            fprintf(stderr, "Ranked lobby icon: %s tier=%d\n", nick, tier);
        }
    }
    static unsigned row_logs;
    if (row_logs < 16 && runtime_online_mode_lobby_open()) {
        ++row_logs;
        fprintf(stderr, "Ranked member row: nick=%.32s tier=%d mode=%d icons=%d\n",
                nick ? nick : "(null)", tier, mode, matched);
    }
}

static void ABI member_event(unsigned char *self, void *event, void *owner) {
    ranked_member_label(self,0);
    original_member_event(self, event, owner);
    /* A list can render between the native event and its next update. */
    if (ranked_members.count) ranked_member_label(self,1);
    /* Lobby Members rows only exist inside a room; in a private one this guest is in the host's
     * room, and leaving it must also leave the host's party (runtime_public_itemless.c). */
    if (runtime_online_mode_in_private()) runtime_public_itemless_guest_room(1);
    clan_name(pointer_at(self, 0x10), 2);
    colored_name(pointer_at(self, 0x10), name_colors_allowed());
    ranked_member_icons(self);
}

/* "Reserved..." on empty rows of a Ranked room (02/12, the user): as many as players of that mode wait in the
 * background (runtime_ranked_queue_reserved, from the server). An empty row's name is the row's own
 * _waitingForPlayerString (+0x28: the event handler 0x1281810 copies it when the member data's +0x9a is set,
 * "Waiting on player..."); the rows written here are remembered and given that text back when fewer wait, when
 * a player takes the row (the game writes the name) or out of the room. Rows not updated for a second are gone
 * (the list is rebuilt when a player joins). */
int runtime_ranked_queue_reserved(int mode);
const char *runtime_text(const char *english);
static struct { unsigned char *self; uint64_t seen; } reserved_rows[MEMBER_ROWS];
static void reserved_row(unsigned char *self) {
    unsigned char *name = pointer_at(self, 0x10);
    const char *waiting = pointer_at(self, 0x28);
    if (!name || !waiting) return;
    const char *text = pointer_at(name, 0x30);
    const uint64_t now = monotonic_ms();
    int slot = -1, used = 0;
    for (int i = 0; i < MEMBER_ROWS; ++i) {
        if (reserved_rows[i].self && now - reserved_rows[i].seen > 1000) reserved_rows[i].self = NULL;
        if (!reserved_rows[i].self) continue;
        if (reserved_rows[i].self == self) slot = i;
        ++used;
    }
    const int in_room = runtime_ranked_active() && runtime_public_found_room() && !is_private() && !battle_selected();
    const int wanted = in_room ? runtime_ranked_queue_reserved(runtime_public_itemless_lobby_mode() ? 1 : 0) : 0;
    const char *label = runtime_text("Reserved...");
    if (slot >= 0) {
        if (!text || strcmp(text, label)) { reserved_rows[slot].self = NULL; return; }   /* the game wrote it again */
        if (used > wanted || !placeable_shown(name, NULL)) {   /* fewer wait, or a list not on screen */
            set_text(name, waiting);
            reserved_rows[slot].self = NULL;
            return;
        }
        reserved_rows[slot].seen = now;
        return;
    }
    if (used >= wanted || !text || strcmp(text, waiting)) return;   /* not an empty row, or enough reserved */
    /* only a row on screen: the lobby keeps other member lists (02/12: the guest's reservation went to one not shown) */
    if (!placeable_shown(name, NULL)) return;
    for (int i = 0; i < MEMBER_ROWS; ++i) {
        if (reserved_rows[i].self) continue;
        set_text(name, label);
        reserved_rows[i].self = self;
        reserved_rows[i].seen = now;
        return;
    }
}

/* ---- Tacho: the invite list's friends with their Discord picture ---------------------------------------------
 * ui/Octane_Online_FriendList: each row is a CGuiBehaviorFriendListEntry (vtable 0x2772740: update at +0xd8,
 * 0x126c390, called every frame with the row). Each row's nickname ([FriendName]: text at +0x30) and its rectangle
 * on screen (igGuiPlaceable::getWorldBound, 0x251da0: the bound at +0x100, min +0x40, max +0x4c) are kept for the
 * overlay, which draws the picture at the row's left (runtime_friend_rows). */
#define FRIEND_ROWS 16
static BehaviorUpdate original_friend_update;
typedef void (ABI *WorldBound)(unsigned char *, float *, float *);
static WorldBound world_bound;        /* igGuiPlaceable::getWorldBound, 0x251da0 */
static pthread_mutex_t friend_rows_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { unsigned char *row; uint64_t seen; FriendPictureRow at; } friend_rows[FRIEND_ROWS];

static void friend_row_seen(unsigned char *row) {
    if (!row) return;
    unsigned char *name = find_placeable(row, "[FriendName]", 0);
    const char *nick = name ? pointer_at(name, 0x30) : NULL;
    if (!nick || (uintptr_t)nick < 0x10000 || !*nick || !pointer_at(row, 0x100) || !world_bound) return;
    FriendPictureRow at;
    memset(&at, 0, sizeof at);
    snprintf(at.name, sizeof at.name, "%s", nick);
    float lo[3], hi[3];
    world_bound(row, lo, hi);           /* the game's getWorldBound: the local bound (+0x100) on screen */
    at.x0 = lo[0]; at.y0 = lo[1]; at.x1 = hi[0]; at.y1 = hi[1];
    at.shown = placeable_shown(row, NULL);
    const uint64_t now = monotonic_ms();
    pthread_mutex_lock(&friend_rows_lock);
    int slot = -1, free_slot = -1, oldest = 0;
    for (int i = 0; i < FRIEND_ROWS; ++i) {
        if (friend_rows[i].row == row) slot = i;
        else if ((!friend_rows[i].row || now - friend_rows[i].seen > 500) && free_slot < 0) free_slot = i;
        if (friend_rows[i].seen < friend_rows[oldest].seen) oldest = i;
    }
    if (slot < 0) slot = free_slot >= 0 ? free_slot : oldest;
    friend_rows[slot].row = row;
    friend_rows[slot].seen = now;
    friend_rows[slot].at = at;
    pthread_mutex_unlock(&friend_rows_lock);
    static int told;
    if (told < 3) {   /* for calibration: the rectangles' space */
        ++told;
        printf("Friend pictures: row \"%s\" bound (%.1f, %.1f) - (%.1f, %.1f), %s\n", at.name, at.x0, at.y0, at.x1, at.y1,
               at.shown ? "shown" : "hidden");
    }
}

/* For the overlay (any thread): the rows updated in the last 250 ms; their count (0 none). */
int runtime_friend_rows(FriendPictureRow *out, int max) {
    const uint64_t now = monotonic_ms();
    int n = 0;
    pthread_mutex_lock(&friend_rows_lock);
    for (int i = 0; i < FRIEND_ROWS; ++i)
        if (friend_rows[i].row && now - friend_rows[i].seen < 250 && friend_rows[i].at.shown) {
            if (out && n < max) out[n] = friend_rows[i].at;
            ++n;
        }
    pthread_mutex_unlock(&friend_rows_lock);
    return out && n > max ? max : n;
}

static void ABI friend_update(unsigned char *self, unsigned char *owner, float dt) {
    original_friend_update(self, owner, dt);
    friend_row_seen(owner);
}

static void ABI member_update(unsigned char *self, unsigned char *owner, float dt) {
    original_member_update(self, owner, dt);
    if (runtime_online_mode_in_private()) runtime_public_itemless_guest_room(1);
    team_lobby_row(self);
    ranked_member_label(self,1);
    clan_name(pointer_at(self, 0x10), 2);
    colored_name(pointer_at(self, 0x10), name_colors_allowed());
    ranked_member_icons(self);
    reserved_row(self);
}

static void ABI marker_update(unsigned char *self, unsigned char *owner, float dt) {
    original_marker_update(self, owner, dt);
    clan_name(pointer_at(self, 0x50), racer_is_player(handle_object((void **)(self + 0x70))));
    colored_name(pointer_at(self, 0x50), name_colors_allowed() && !self[0x88]); /* _playerTagPlaceable, _isBattle */
}

static void ABI results_item_update(unsigned char *self, unsigned char *owner, float dt) {
    unsigned char *result_racer = handle_object((void **)(self + 0x78));
    if (result_racer) synchronize_finish_time(result_racer);
    original_results_item_update(self, owner, dt);
    if (team_ranking_project) {
        if (team_results_pending) refresh_team_results();
        team_ranking_row(self);
    }
    colored_name(pointer_at(self, 0xa8), name_colors_allowed() && !self[0xd8]); /* _namePlaceable, _isTeamBattle */
    unsigned char *racer=handle_object((void **)(self+0x78));
    struct RaceIdentity *saved=saved_race_identity(racer);
    if (saved && saved->report.dc) set_text(pointer_at(self,0xa8),saved->report.name);
    if (!team_ranking_project) refresh_ranked_finish(self,saved);
    clan_name(pointer_at(self,0xa8),saved || racer_is_player(racer));
    if (!team_ranking_project) online_name_badge(pointer_at(self,0xa8),saved || (racer && handle_object((void **)(racer+0x10))!=NULL));
}

static void ABI team_slot_update(unsigned char *self, unsigned char *owner, float dt) {
    if (runtime_private_party_update()) return;
    if (resume_private_map()) return; /* Loading may invalidate the old UI objects. */
    original_team_slot_update(self, owner, dt);
    clan_name(pointer_at(self, 0x10), 2);
    colored_name(pointer_at(self, 0x10), name_colors_allowed()); /* _namePlaceable */
    refresh_lobby_members_visibility();
    if (!private_team_selector_allowed()) return;
    unsigned char *name = pointer_at(self, 0x10);
    unsigned char *number = pointer_at(self, 0x18);
    if (!number) return;
    hide_placeable(number, 1);
    if (!name) return;
    float y, number_y, height, number_height, pivot, number_pivot;
    memcpy(&y, name + 0x64, 4); memcpy(&number_y, number + 0x64, 4);
    memcpy(&height, name + 0x94, 4); memcpy(&number_height, number + 0x94, 4);
    memcpy(&pivot, name + 0x70, 4); memcpy(&number_pivot, number + 0x70, 4);
    if (!(height > 0 && number_height > 0)) return;
    struct TeamNameLayout *layout = NULL;
    for (unsigned i = 0; i < 8; ++i)
        if (team_name_layouts[i].slot == self) { layout = team_name_layouts + i; break; }
    if (!layout) {
        static unsigned next;
        layout = team_name_layouts + next++ % 8;
        *layout = (struct TeamNameLayout){self, name, y, y};
    }
    if (layout->name != name || y != layout->applied_y)
        *layout = (struct TeamNameLayout){self, name, y, y};
    const float name_top = layout->original_y - height * pivot;
    const float number_top = number_y - number_height * number_pivot;
    const float top = name_top < number_top ? name_top : number_top;
    const float bottom = name_top + height > number_top + number_height ?
                         name_top + height : number_top + number_height;
    const float centered = (top + bottom - height) * .5f + height * pivot;
    layout->applied_y = centered;
    if (y != centered) {
        memcpy(name + 0x64, &centered, 4);
        unsigned flags;
        memcpy(&flags, name + 12, 4); flags |= 0x1000;
        memcpy(name + 12, &flags, 4);
    }
    /* The native ready tick is the name's sole child, in text-local coordinates. */
    unsigned char *children = pointer_at(name, 0x48);
    int count = 0;
    if (children) memcpy(&count, children + 12, 4);
    unsigned char *tick = count == 1 ? pointer_at(pointer_at(children, 0x20), 0) : NULL;
    if (tick) {
        float tick_height, tick_scale, tick_pivot;
        memcpy(&tick_height, tick + 0x94, 4);
        memcpy(&tick_scale, tick + 0x88, 4);
        memcpy(&tick_pivot, tick + 0x70, 4);
        const float tick_y = height * .5f + tick_height * tick_scale * (tick_pivot - .5f);
        memcpy(tick + 0x64, &tick_y, 4);
        unsigned flags;
        memcpy(&flags, tick + 12, 4); flags |= 0x1000;
        memcpy(tick + 12, &flags, 4);
    }
}

static int selector_player_ready(unsigned char *self, unsigned char *player) {
    if (!player) return -1;
    void *key = NULL;
    make_handle(&key, player);
    if (!key) return -1;
    uint32_t low, high;
    memcpy(&low, (unsigned char *)key + 0x10, 4);
    memcpy(&high, (unsigned char *)key + 0x20, 4);
    uint64_t hash = (uint64_t)high << 32 | low;
    hash = hash * 0x40000 + ~hash;
    hash = (hash >> 31 ^ hash) * 21;
    hash = (hash >> 11 ^ hash) * 65;
    unsigned char *ready = NULL;
    const int found = ready_find(pointer_at(self, 0x60), &key,
                                (unsigned)(hash >> 22) ^ (unsigned)hash, &ready);
    assign_handle((unsigned char *)&key, NULL);
    return found && ready ? !!*ready : -1;
}

static void play_named_gui_animation(void *placeable, const char *name) {
    unsigned char *tag = create_gui_object(*gui_animation_tag_type, NULL, 0);
    if (!tag) return;
    set_string(tag + 0x10, name);
    unsigned char parameters[0x60] = {0};
    initialize_gui_animation(parameters);
    play_gui_animation(placeable, tag, parameters);
    assign_handle(parameters + 0x50, NULL);
    assign_handle(parameters + 0x58, NULL);
    release_gui_animation_tag(tag);
}

void runtime_online_mode_hof_cycle(void *placeable, int direction) {
    play_named_gui_animation(placeable, direction > 0 ? "CycleNext" : "CyclePrevious");
}

int runtime_online_mode_hof_activate(void *project) {
    if (!project || (((unsigned char *)project)[0x34] & 0x20)) return 0;
    enable_project_controls(project);
    activate_project_input(project);
    return 1;
}

void runtime_online_mode_hof_legend(void *project) {
    if (!project) return;
    if (handle_object(&hof_project) != project) {
        assign_handle((unsigned char *)&hof_project, NULL);
        make_handle(&hof_project, project);
    }
    unsigned char *remove = gui_manager && *gui_manager ? pointer_at(*gui_manager, 0xf0) : NULL;
    if (!project || !remove) return;
    ProjectEvent dispatch = (ProjectEvent)pointer_at(pointer_at(project, 0), 0xb0);
    const int button = 1;
    memcpy(remove + 0x18, &button, 4);
    dispatch(project, remove);
    char *label = intern_string(*string_pool, runtime_text("REFRESH"));
    add_legend(project, button, &label, 1);
    if (label) drop_string(*string_pool, label - 16);
    const int list_button = 3;
    memcpy(remove + 0x18, &list_button, 4);
    dispatch(project, remove);
    unsigned char *focused = pointer_at(project, 0x50);
    const char *tag = focused ? pointer_at(focused, 0x28) : NULL;
    /* Native leaderboard uses button 3 and these two localized English labels. */
    hof_legend_list = tag && !strncmp(tag, "OCTR_HOF_ROW_", 13);
    label = intern_string(*string_pool, hof_legend_list ?
                          "To Parameters" : "To Leaderboard");
    add_legend(project, list_button, &label, 1);
    if (label) drop_string(*string_pool, label - 16);
}

/* The Leaderboards' own button bar: Cross (1) and Triangle (4) for the focused record, as runtime_ttrun.c says. The
 * screen itself uses Circle (2) and Square (3). The bar belongs to the project: it goes with the screen. */
static void leaderboards_legend(void) {
    static void *shown_on;      /* (only compared) */
    static unsigned shown_turn;
    static char shown[2][64];
    void *project = handle_object(&leaderboards_project);
    if (!project || !add_legend) { shown_on = NULL; return; }
    if (project != shown_on) shown_on = project, shown[0][0] = shown[1][0] = 0;
    const char *text[2] = {"", ""};
    unsigned turn = 0;
    const int on = runtime_ttrun_legend(&text[0], &text[1], &turn);
    /* (a new focus: the screen may have set its bar up again) */
    if (!strcmp(text[0], shown[0]) && !strcmp(text[1], shown[1]) && (!on || turn == shown_turn)) return;
    unsigned char *remove = gui_manager && *gui_manager ? pointer_at(*gui_manager, 0xf0) : NULL;
    if (!remove) return;
    ProjectEvent dispatch = (ProjectEvent)pointer_at(pointer_at(project, 0), 0xb0);
    static const int buttons[2] = {1, 4};
    for (int i = 0; i < 2; i++) {
        if (shown[i][0] || text[i][0]) {
            memcpy(remove + 0x18, &buttons[i], 4);
            dispatch(project, remove);
        }
        if (text[i][0]) {
            char *label = intern_string(*string_pool, runtime_text(text[i]));
            add_legend(project, buttons[i], &label, 1);
            if (label) drop_string(*string_pool, label - 16);
        }
        snprintf(shown[i], sizeof shown[i], "%s", text[i]);
    }
    shown_turn = turn;
}

static void refresh_team_legend(unsigned char *self) {
    unsigned char *project = handle_object(&active_team_selector_project);
    void *list = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
    unsigned char *player = list ? find_player(list, controller_player(team_legend_controller)) : NULL;
    const int ready = selector_player_ready(self, player);
    unsigned char *remove = gui_manager && *gui_manager ? pointer_at(*gui_manager, 0xf0) : NULL;
    if (!project || !remove || ready < 0 || ready == team_legend_state) return;
    ProjectEvent dispatch = (ProjectEvent)pointer_at(pointer_at(project, 0), 0xb0);
    team_legend_state = ready; /* Native legend events may reenter this behavior. */
    for (int button = 1; button <= 2; ++button) {
        memcpy(remove + 0x18, &button, 4);
        dispatch(project, remove);
    }
    char *label = intern_string(*string_pool, runtime_text(ready ? "UNREADY" : "READY"));
    add_legend(project, ready ? 2 : 1, &label, 1);
    if (label) drop_string(*string_pool, label - 16);
}

static void ABI team_selector_event(unsigned char *self, void *event, void *owner) {
    GetType type = (GetType)pointer_at(pointer_at(event, 0), 0);
    void *kind = type(event);
    if (event == ready_delivery_event) ready_delivery_seen = 1;
    const int input = kind == *gui_input_type;
    int mode = 0;
    if (race_manager && *race_manager) memcpy(&mode, (unsigned char *)*race_manager + 0xd40, 4);
    const int team_race = private_team_selector_allowed();
    if (!team_race && (runtime_public_match_active() || !(mode >= 9 && mode <= 13)) && kind != *gui_uninitialize_type) {
        clear_team_selector();
        return;
    }
    if (input && team_race) {
        int signal, controller;
        memcpy(&signal, (unsigned char *)event + 0x18, 4);
        memcpy(&controller, (unsigned char *)event + 0x1c, 4);
        const int id = controller_player(controller);
        void *list = player_manager && *player_manager ? pointer_at(*player_manager, 0x10) : NULL;
        unsigned char *player = list ? find_player(list, id) : NULL;
        const int ready = selector_player_ready(self, player), found = ready >= 0;
        int team = -1, teams = 0, capacity = 0;
        if (player) memcpy(&team, player + 0xe4, 4);
        if (controller > 0) team_legend_controller = controller;
        memcpy(&teams, self + 0x7c, 4);
        memcpy(&capacity, self + 0x80, 4);
        /* The native move (9c4780) skips a team at its cap (+0x80: 8 / teams): in a full room the
         * team the game put a player in is the only one left. Any team can be joined while the
         * others keep a member each; the native ready check still refuses an empty team. */
        if (teams >= 2 && teams <= 4 && capacity >= 1 && capacity < 9 - teams) {
            const int open = 9 - teams;
            printf("Native private TEAM: team cap %d -> %d (any team can be joined)\n", capacity, open);
            capacity = open;
            memcpy(self + 0x80, &capacity, 4);
        }
        printf("Native private TEAM input: signal=%d controller=%d player=%d found=%d ready=%d team=%d teams=%d capacity=%d%s\n",
               signal, controller, id, found, ready, team, teams, capacity, team_preview ? " (from the room)" : "");
        /* a screen opened from the room and closed: whatever is left of it takes no more presses */
        int closed = 0;
        for (int k = 0; k < 4; ++k) closed |= closed_selectors[k] == self;
        if ((!team_preview && closed) || (team_preview && team_preview_closing)) {
            printf("Team lobby: a press (%d) for the closed team screen, ignored\n", signal);
            return;
        }
        /* opened from the room: no ready and no start; confirm or back close it the game's way (9c3bf0: back while
         * not ready sends CGuiEventCloseTeamSelect), as in a local match */
        if (team_preview && (signal == 8 || signal == 9)) {
            const char *back = pointer_at(self, 0x70);
            printf("Team lobby: closing the team screen once the button is let go (back to \"%s\")\n",
                   back && (uintptr_t)back > 0x10000 ? back : "");
            for (int k = 0; k < 4; ++k)
                if (!closed_selectors[k] || closed_selectors[k] == self) { closed_selectors[k] = self; break; }
            /* not now: the room would take the same press (X = Start match) */
            team_preview_closing = 1;
            return;
        }
        if (signal == 2 || signal == 3 || signal == 6 || signal == 7) {
            if (!player || ready != 0 || teams < 2 || teams > 4 ||
                team < 0 || team >= teams || capacity < 1 || capacity > 8) return;
            int count = 0, occupancy[4] = {0}, available = 0;
            if (list) memcpy(&count, (unsigned char *)list + 12, 4);
            void **players = list ? pointer_at(list, 0x20) : NULL;
            if (!players || count < 1 || count > 8) return;
            for (int i = 0; i < count; ++i) {
                int assigned;
                if (!players[i]) return;
                memcpy(&assigned, (unsigned char *)players[i] + 0xe4, 4);
                if (assigned < 0 || assigned >= teams) return;
                ++occupancy[assigned];
            }
            for (int i = 0; i < teams; ++i)
                if (i != team && occupancy[i] < capacity) available = 1;
            /* Native search tests the unwrapped index and can loop forever when full. */
            if (!available) return;
        }
        /* Native Cancel exits when not ready. Private match selection is locked
         * to this screen: only the native ready -> unready transition is legal. */
        if (signal == 9 && ready <= 0) { refresh_team_legend(self); return; }
    }
    original_team_selector_event(self, event, owner);
    if (kind == *gui_uninitialize_type) {
        for (int k = 0; k < 4; ++k) if (closed_selectors[k] == self) closed_selectors[k] = NULL;
        team_legend_state = -1; team_legend_controller = 1;
        private_team_selector_active = 0;
        assign_handle((unsigned char *)&active_team_selector_project, NULL);
    }
    if (kind == *initialize_type && team_race) {
        team_legend_state = -1; team_legend_controller = 1;
        private_team_selector_active = 1;
        unsigned char *project = owner ? pointer_at(owner, 0x20) : NULL;
        int disabled_depth = 0;
        if (project) {
            assign_handle((unsigned char *)&active_team_selector_project, NULL);
            make_handle(&active_team_selector_project, project);
            /* Native disableControls increments project +48; enableControls
             * decrements only once. A freshly initialized selector must not
             * inherit nested lobby/transition disables. Do this only once,
             * leaving subsequent modal/closing disables owned by the game. */
            memcpy(&disabled_depth, project + 0x48, 4);
            const int one = 1;
            memcpy(project + 0x48, &one, 4);
            enable_project_controls(project);
            /* Project input dispatch also requires an active input bit and a
             * controller mask; enableControls only clears the disable counter. */
            unsigned mask;
            memcpy(&mask, project + 0x44, 4);
            if (!mask) {
                mask = 0xff;
                memcpy(project + 0x44, &mask, 4);
            }
            if (!(project[0x34] & 0x20)) activate_project_input(project);
        }
        int players = 0, teams = 0, capacity = 0;
        memcpy(&players, self + 0x78, 4);
        memcpy(&teams, self + 0x7c, 4);
        memcpy(&capacity, self + 0x80, 4);
        printf("Native private TEAM: selector initialized players=%d teams=%d capacity=%d disabled_depth=%d controls=%s\n",
               players, teams, capacity, disabled_depth, project ? "enabled" : "missing project");
        if (project) {
            unsigned mask; memcpy(&mask, project + 0x44, 4);
            printf("Native private TEAM: input flags=%02x controller_mask=%02x\n", project[0x34], mask);
        }
    }
    if (team_race && private_team_selector_active) refresh_team_legend(self);
    refresh_lobby_members_visibility();
}

static size_t team_countdown_stub(unsigned char *code, unsigned char *image, size_t shift) {
    /* This native block starts with an aligned stack. Preserve the caller's
     * registers and floating-point state across the private-lobby query. */
    const unsigned char push[] = {0x57,0x56,0x52,0x51,0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53};
    const unsigned char pop[] = {0x41,0x5b,0x41,0x5a,0x41,0x59,0x41,0x58,0x59,0x5a,0x5e,0x5f};
    size_t at = 0;
    memcpy(code + at, push, sizeof push); at += sizeof push;
    memcpy(code + at, "\x48\x81\xec\x00\x02\x00\x00\x48\x0f\xae\x04\x24\x48\xb8", 14); at += 14;
    uintptr_t fn = (uintptr_t)team_countdown_mode;
    memcpy(code + at, &fn, 8); at += 8;
    memcpy(code + at, "\xff\xd0\x48\x0f\xae\x0c\x24\x48\x81\xc4\x00\x02\x00\x00", 14); at += 14;
    memcpy(code + at, pop, sizeof pop); at += sizeof pop;
    memcpy(code + at, "\x83\xc0\xf7\x83\xf8\x04\x77\x0e", 8); at += 8;
    jump_to(code + at, image + (0xeb79e8 - shift)); at += 14;
    jump_to(code + at, image + (0xeb7996 - shift)); at += 14;
    return at;
}

/* Preserve the native sender's already prepared network arguments. */
static size_t settings_sender_stub(unsigned char *code, int joining, void *resume) {
    const unsigned char push[] = {0x50,0x57,0x56,0x52,0x51,0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53,0x50};
    const unsigned char pop[] = {0x58,0x41,0x5b,0x41,0x5a,0x41,0x59,0x41,0x58,0x59,0x5a,0x5e,0x5f,0x58};
    size_t at = 0;
    memcpy(code + at, push, sizeof push); at += sizeof push;
    memcpy(code + at, joining ? "\x4c\x89\xf7" : "\x4c\x89\xe7", 3); at += 3;
    memcpy(code + at, "\x48\xb8", 2); at += 2;
    const uintptr_t fn = (uintptr_t)private_settings_sending;
    memcpy(code + at, &fn, 8); at += 8;
    memcpy(code + at, "\xff\xd0", 2); at += 2;
    memcpy(code + at, pop, sizeof pop); at += sizeof pop;
    if (!joining) { memcpy(code + at, "\x4c\x89\xe7", 3); at += 3; }
    jump_to(code + at, resume);
    return at + 14;
}

/* Replace the podium-only branch in the online result consumer. R13 is no
 * longer used as the race position here; the loop reloads it before advancing. */
static size_t podium_slot_stub(unsigned char *code, unsigned char *image) {
    const unsigned char push[] = {0x50,0x57,0x56,0x52,0x51,0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53,0x50};
    const unsigned char pop[] = {0x58,0x41,0x5b,0x41,0x5a,0x41,0x59,0x41,0x58,0x59,0x5a,0x5e,0x5f,0x58};
    size_t at = 0;
    memcpy(code + at, push, sizeof push); at += sizeof push;
    memcpy(code + at, "\x4c\x89\xf7\x44\x89\xee\x48\xb8", 8); at += 8;
    const uintptr_t fn = (uintptr_t)podium_position;
    memcpy(code + at, &fn, 8); at += 8;
    memcpy(code + at, "\xff\xd0\x41\x89\xc5", 5); at += 5;
    memcpy(code + at, pop, sizeof pop); at += sizeof pop;
    /* Null podium data or rank > 3: resume native loop. */
    memcpy(code + at, "\x48\x83\x7d\xb0\x00\x74\x14\x41\x83\xfd\x03\x7f\x0e", 13); at += 13;
    jump_to(code + at, image + 0xa29ac0); at += 14;
    jump_to(code + at, image + 0xa29a9f); at += 14;
    return at;
}

#include "runtime_recovery_effects.h"

int runtime_online_mode_start(unsigned char *image, size_t size) {
    const char *setting = getenv("BB_ONLINE_MODE_HOOK");
    if (!setting || !*setting) return 1;
    /* USA/EU 1.21 share globals and layouts; these EU functions start 16 bytes earlier. */
    size_t shift;
    if (!strcmp(setting, "1277e00")) shift = 0;
    else if (!strcmp(setting, "1277df0")) shift = 0x10;
    else return 0;
    if (size < 0x2af1fb0) return 0;
    stutter_image = image;
    stutter_image_bytes = size;
    const char *online = getenv("BB_ONLINE");
    const int startup = online && !strcmp(online, "1");
    static const unsigned char navigation_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x78};
    static const unsigned char upnp_default[] = {0x41,0xc6,0x87,0xe8,0,0,0,0};
    static const unsigned char notice_prefix[] = {0x55,0x48,0x89,0xe5,0x53,0x48,0x83,0xec,0x48,
        0x48,0x8b,0x1d,0x88,0xe0,0xdd,0x01};
    if (startup && (memcmp(image + (0x125c7d0 - shift), navigation_prefix, sizeof navigation_prefix) ||
                    memcmp(image + 0xa29000, notice_prefix, sizeof notice_prefix) ||
                    memcmp(image + 0x195abd, upnp_default, sizeof upnp_default))) return 0;
    const unsigned char start_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x48,0x83,0xec,0x18};
    if (memcmp(image + (0x12108f0 - shift), start_prefix, sizeof start_prefix)) return 0;
    unsigned char start_guard[] = {0x4c,0x8b,0x3d,0x14,0x8b,0x94,0x01};
    start_guard[3] += (unsigned char)shift;
    if (memcmp(image + (0xebe570 - shift), start_prefix, sizeof start_prefix) ||
        memcmp(image + (0xebe57d - shift), start_guard, sizeof start_guard)) return 0;
    const unsigned char timer_init_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x58};
    const unsigned char sound_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x38};
    unsigned char confetti_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x53,0x50,0x8a,0x05,0x68,0xa5,0xb5,0x01};
    confetti_prefix[12] += (unsigned char)shift;
    if (memcmp(image + (0xeb71d0 - shift), timer_init_prefix, sizeof timer_init_prefix) ||
        memcmp(image + (0x1093ca0 - shift), sound_prefix, sizeof sound_prefix) ||
        memcmp(image + (0xf382f0 - shift), confetti_prefix, sizeof confetti_prefix)) return 0;
    const unsigned char countdown_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x53,0x50,0x48,0x89,0xfb,0x48,0x8b,0x43,0x18};
    const unsigned char map_vote_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x38};
    const unsigned char legend_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x18};
    const unsigned char disable_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x54,0x53,0x48,0x83,0xec,0x10};
    if (memcmp(image + (0x110b9c0 - shift), disable_prefix, sizeof disable_prefix) ||
        memcmp(image + (0x110bbc0 - shift), legend_prefix, sizeof legend_prefix) ||
        memcmp(image + (0xeba370 - shift), legend_prefix, sizeof legend_prefix)) return 0;
    unsigned char network_branch[] = {0x55,0x48,0x89,0xe5,0x41,0x56,0x53,
        0x48,0x89,0xd3,0x49,0x89,0xfe,0xe8,0xbe,0x63,0x93,0xff};
    network_branch[14] += (unsigned char)shift;
    if (memcmp(image + (0xeb7950 - shift), countdown_prefix, sizeof countdown_prefix) ||
        memcmp(image + (0xebcd40 - shift), map_vote_prefix, sizeof map_vote_prefix) ||
        memcmp(image + (0x115a740 - shift), network_branch, sizeof network_branch)) return 0;
    if (pointer_at(image, 0x2778150) != image + (0x1293030 - shift)) return 0;
    if (pointer_at(image, 0x2544140) != image + 0x9c60b0) return 0;
    unsigned char team_gate[] = {0x48,0x8b,0x05,0x6e,0x64,0xc1,0x01,
        0x8b,0x80,0x40,0x0d,0,0,0x83,0xc0,0xf7,0x83,0xf8,0x04,0x77,0xae};
    team_gate[3] += (unsigned char)shift;
    if (memcmp(image + (0xeb79d3 - shift), team_gate, sizeof team_gate)) return 0;
    const unsigned char setup_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x18};
    if (memcmp(image + (0xe9de80 - shift), setup_prefix, sizeof setup_prefix)) return 0;
    unsigned char ready_site[] = {0xe8,0xfc,0x4c,0xae,0,0x48,0x8b,0x8d,0x68,0xff,0xff,0xff,
                                 0x4c,0x8b,0xbd,0x40,0xff,0xff,0xff};
    ready_site[1] -= (unsigned char)shift;
    if (memcmp(image + 0x9c153f, ready_site, sizeof ready_site)) return 0;
    if (memcmp(image + 0xa09190, "\x55\x48\x89\xe5\x53\x50\x48\x89\xfb\x48\x85\xdb", 12)) return 0;
    if (memcmp(image + 0x24ac80, "\x8a\x47\x34\x89\xc1\x80\xc9\x20", 8)) return 0;
    if (memcmp(image + 0x253970, "\x8b\x47\x48\x31\xd2\x8d\x48\xff\x83\xf8\x01\x0f\x4f\xd1\x89\x57\x48\xc3", 18) ||
        memcmp(image + 0x253990, "\xff\x47\x48\xc3", 4)) return 0;
    const unsigned char broadcast_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x18};
    if (memcmp(image + 0x248d10, broadcast_prefix, sizeof broadcast_prefix)) return 0;
    unsigned char open_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x48};
    if (memcmp(image + 0x986820, open_prefix, sizeof open_prefix)) return 0;
    unsigned char asset_open_prefix[sizeof open_prefix];
    memcpy(asset_open_prefix, open_prefix, sizeof open_prefix);
    asset_open_prefix[sizeof asset_open_prefix - 1] = 0x38;
    if (memcmp(image + 0x986170, asset_open_prefix, sizeof asset_open_prefix)) return 0;
    unsigned char prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x53,0x50,0x48,0x8d,0x05,0x97,0xa1,0x87,0x01};
    static const unsigned char season_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x54,0x53,0x48,0x83,0xec,0x20};
    prefix[13] += (unsigned char)shift;
    unsigned char open_pin[] = {0x49,0x8b,0x46,0x10,0x48,0x8b,0x30,0xe8,
        0x63,0x76,0x36,0xff,0x48,0xc7,0x45,0xc0,0,0,0,0};
    open_pin[8] += (unsigned char)shift;
    if (memcmp(image + (0x1277e00 - shift), prefix, sizeof prefix) ||
        memcmp(image + (0x1109231 - shift), open_pin, sizeof open_pin) ||
        memcmp(image + (0xfdeb70 - shift), "\x55\x48\x89\xe5\x41\x56\x53\x48\x89\xfb\x83\xfe\x06", 13) ||
        memcmp(image + (0xfb7710 - shift), season_prefix, sizeof season_prefix) ||
        memcmp(image + (0x125d570 - shift), "\x55\x48\x89\xe5\x41\x57\x41\x56", 8) ||
        memcmp(image + (0xf50350 - shift), "\x55\x48\x89\xe5\x41\x57\x41\x56", 8)) return 0;
    const unsigned char receive_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x18};
    unsigned char join_mode[] = {0x48,0x8b,0x05,0xf0,0xf9,0xc0,0x01,0x8b,0x80,0x40,0x0d,0,0,0x41,0x89,0x46,0x3c};
    int32_t join_displacement = 0x1c0f9f0 + (int32_t)shift;
    memcpy(join_mode + 3, &join_displacement, 4);
    const unsigned char changed_mode[] = {0x4c,0x89,0xe7,0x8b,0x80,0x40,0x0d,0,0,0x41,0x89,0x44,0x24,0x3c};
    const unsigned char lobby_dispatch[] = {0x49,0x8b,0x06,0x4c,0x89,0xf7,0x4c,0x89,0xfe,0xff,0x90,0xb0,0,0,0};
    if (memcmp(image + (0xeb9b60 - shift), receive_prefix, sizeof receive_prefix) ||
        memcmp(image + (0xebe451 - shift), join_mode, sizeof join_mode) ||
        memcmp(image + (0xf4f972 - shift), changed_mode, sizeof changed_mode) ||
        memcmp(image + (0xeb9ffb - shift), lobby_dispatch, sizeof lobby_dispatch)) return 0;
    const unsigned char damage_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x48};
    if (memcmp(image + 0xe330e0, damage_prefix, sizeof damage_prefix)) return 0;
    unsigned char clock_prefix[sizeof damage_prefix];
    memcpy(clock_prefix, damage_prefix, sizeof clock_prefix);
    clock_prefix[16] = 0x38;
    if (memcmp(image + (0xf1fb50 - shift), clock_prefix, sizeof clock_prefix)) return 0;
    const unsigned char load_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x48,0x81,0xec,0x30,0x01,0,0};
    unsigned char timer_prefix[] = {0x55,0x48,0x89,0xe5,0xe8,0x87,0x2c,0xaa,0xff,
        0x8b,0xb8,0x44,0x01,0,0,0xe8,0x0c,0xde,0xb4,0xff,0x84,0xc0,0x74,0x06,
        0x5d,0xe9,0xb2,0x08,0xbf,0xff,0x5d,0xc3};
    int32_t timer_call = (int32_t)(0x94efa0 - (0xeac319 - shift));
    memcpy(timer_prefix + 5, &timer_call, 4);
    timer_call = (int32_t)(0x9fa130 - (0xeac324 - shift));
    memcpy(timer_prefix + 16, &timer_call, 4);
    timer_call = (int32_t)(0xa9cbe0 - (0xeac32e - shift));
    memcpy(timer_prefix + 26, &timer_call, 4);
    if (memcmp(image + 0x9b1fc0, load_prefix, sizeof load_prefix) ||
        memcmp(image + (0xeac310 - shift), timer_prefix, sizeof timer_prefix)) return 0;
    if (memcmp(image + (0xf344e6 - shift), "\x44\x39\xf2\x74\x54", 5)) return 0;
    const unsigned char map_settings_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x50};
    const unsigned char set_laps_prefix[] = {0x55,0x48,0x89,0xe5,0x48,0x8b,0x46,0x10,
        0xba,0x03,0x00,0x00,0x00,0x48,0x8b,0x30};
    if (memcmp(image + 0xc2f1f0, map_settings_prefix, sizeof map_settings_prefix) ||
        memcmp(image + 0x119d8d0 - shift, set_laps_prefix, sizeof set_laps_prefix)) return 0;
    const unsigned char settings_broadcast_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x56,0x53,
        0x48,0x83,0xec,0x10,0x4c,0x8b,0x35,0x66,0x83,0xbd,0x01};
    if (memcmp(image + 0xc2ed20, settings_broadcast_prefix, sizeof settings_broadcast_prefix)) return 0;
    const unsigned char settings_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x53,0x50,0x49,0x89,0xff,0x48,0x8b,0x3d,0x24,0xad,0xed,0x01};
    if (memcmp(image + 0xbf3110, settings_prefix, sizeof settings_prefix)) return 0;
    const unsigned char lap_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x54,0x53,0x48,0x8b,0x5f,0x28,0x41,0x89,0xd6};
    const unsigned char complete_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x54,0x53,0x48,0x89,0xf3};
    if (memcmp(image + (0xf350c0 - shift), lap_prefix, sizeof lap_prefix) ||
        memcmp(image + (0xf351b0 - shift), complete_prefix, sizeof complete_prefix)) return 0;
    unsigned char guest_timer_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x56,0x53,
        0x8a,0x05,0,0,0,0,0x49,0x89,0xfe};
    int32_t guest_global = (int32_t)(0x2a92868 - (0xf3963d - shift));
    memcpy(guest_timer_prefix + 9, &guest_global, 4);
    if (memcmp(image + (0xf39630 - shift), guest_timer_prefix, sizeof guest_timer_prefix)) return 0;
    unsigned char hud_gate[] = {0x41,0x83,0xfd,0x01,0x0f,0x85,0xe9,0x19,0,0,
        0x48,0x8b,0x35,0x54,0xa6,0xc5,0x01};
    int32_t hud_global = 0x1c5a654;
    memcpy(hud_gate + 13, &hud_global, 4);
    if (memcmp(image + (0xe6675b), hud_gate, sizeof hud_gate)) return 0;
    if (memcmp(image + (0xf34573 - shift), "\x45\x85\xed\x7e\xc7", 5) ||
        memcmp(image + (0x125da80 - shift), "\x55\x48\x89\xe5\x41\x57\x41\x56", 8)) return 0;
    if (memcmp(image + (0x125e131 - shift), "\x83\xf9\x02\x7f\x12", 5)) return 0;
    const unsigned char participant_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x54,0x53,0x49,0x89,0xfe};
    unsigned char finished_prefix[] = {0x48,0x8b,0x05,0x39,0x07,0xba,0x01,0x4c,0x8b,0x40,0x10,0x4d,0x85,0xc0};
    int32_t racer_displacement = (int32_t)(0x2ad4b70 - (0xf34437 - shift));
    memcpy(finished_prefix + 3, &racer_displacement, 4);
    const unsigned char finish_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x54,0x53,0x49,0x89,0xfc};
    const unsigned char order_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x50};
    if (memcmp(image + (0xff11a0 - shift), order_prefix, sizeof order_prefix)) return 0;
    if (memcmp(image + (0xfff160 - shift), participant_prefix, sizeof participant_prefix) ||
        memcmp(image + (0xf34430 - shift), finished_prefix, sizeof finished_prefix) ||
        memcmp(image + (0xff2320 - shift), finish_prefix, sizeof finish_prefix)) return 0;
    if (memcmp(image + 0xe6f830, receive_prefix, sizeof receive_prefix)) return 0;
    unsigned char place_prefix[sizeof receive_prefix];
    memcpy(place_prefix, receive_prefix, sizeof place_prefix);
    place_prefix[16] = 0x58;
    if (memcmp(image + (0xf31160 - shift), place_prefix, sizeof place_prefix)) return 0;
    unsigned char ui_prefix[sizeof receive_prefix];
    memcpy(ui_prefix, receive_prefix, sizeof ui_prefix);
    ui_prefix[16] = 0x48;
    if (memcmp(image + (0xe9ba30 - shift), ui_prefix, sizeof ui_prefix)) return 0;
    const unsigned char spawn_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x81,0xec,0xd8,0,0,0};
    if (memcmp(image + (0xfff740 - shift), spawn_prefix, sizeof spawn_prefix) ||
        memcmp(image + (0xfff9c2 - shift), native_ai_reuse, sizeof native_ai_reuse) ||
        memcmp(image + (0xffd9c7 - shift), native_ai_asset_reuse, sizeof native_ai_asset_reuse) ||
        memcmp(image + (0xe73820 - shift), receive_prefix, sizeof receive_prefix) ||
        memcmp(image + (0xe73460 - shift), "\x55\x48\x89\xe5\x41\x57\x41\x56\x53\x50", 10)) return 0;
    if (memcmp(image + 0xa29a92, "\x48\x83\x7d\xb0\x00\x74\x06\x41\x83\xfd\x03\x7e\x21\x4c\x8b\x6d\x90", 17) ||
        memcmp(image + (0xeac6c0 - shift), "\x55\x48\x89\xe5\x41\x57\x41\x56", 8)) return 0;
    if (memcmp(image + 0xa2a386, "\x0f\x85\x0d\xf7\xff\xff", 6) ||
        memcmp(image + 0xa2a73a, "\x0f\x85\x59\xf3\xff\xff", 6)) return 0;
    if (memcmp(image + (0xf9c610 - shift), "\x55\x48\x89\xe5\x41\x57\x41\x56", 8)) return 0;
    uintptr_t handler;
    memcpy(&handler, image + 0x2543d68, sizeof handler);
    if (handler != (uintptr_t)(image + 0x9c1250)) return 0;
    memcpy(&handler, image + 0x2545940, sizeof handler);
    if (handler != (uintptr_t)(image + 0x9d67e0)) return 0;
    memcpy(&handler, image + 0x2546008, sizeof handler);
    if (handler != (uintptr_t)(image + 0x9de1b0)) return 0;
    memcpy(&handler, image + 0x2546018, sizeof handler);
    if (handler != (uintptr_t)(image + 0x9dedb0)) return 0;
    memcpy(&handler, image + 0x25436c8, sizeof handler);
    if (handler != (uintptr_t)(image + 0x9b73f0)) return 0;
    memcpy(&handler, image + 0x2432338, sizeof handler);
    if (handler != (uintptr_t)(image + 0x253740)) return 0;
    memcpy(&handler, image + 0x254c430, sizeof handler);
    if (handler != (uintptr_t)(image + 0xa298c0)) return 0;
    memcpy(&handler, image + 0x2773b40, sizeof handler);
    if (handler != (uintptr_t)(image + (0x1277c70 - shift))) return 0;
    memcpy(&handler, image + 0x2773b50, sizeof handler);
    if (handler != (uintptr_t)(image + 0x97dfc0)) return 0;
    memcpy(&handler, image + 0x2778160, sizeof handler);
    if (handler != (uintptr_t)(image + 0x97dfc0)) return 0;
    memcpy(&handler, image + 0x27744a8, sizeof handler);
    if (handler != (uintptr_t)(image + (0x127c6b0 - shift))) return 0;
    memcpy(&handler, image + 0x2543218, sizeof handler);
    if (handler != (uintptr_t)(image + 0x9b4940)) return 0;
    memcpy(&handler, image + 0x2778390, sizeof handler);
    if (handler != (uintptr_t)(image + (0x1293ce0 - shift))) return 0;
    memcpy(&handler, image + 0x2777748, sizeof handler);
    if (handler != (uintptr_t)(image + (0x128e3a0 - shift))) return 0;
    memcpy(&handler, image + 0x2777738, sizeof handler);
    if (handler != (uintptr_t)(image + (0x128e320 - shift))) return 0;
    if (!loopback_queue_start(image)) return 0;
#ifdef _WIN32
    /* Executable from the start: write_code() puts back the protection it found, and a
     * PAGE_READWRITE trampoline crashed the first call to the original season setter (code 3). */
    unsigned char *trampoline = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
    unsigned char *trampoline = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (trampoline == MAP_FAILED) return 0;
#endif
    if (!trampoline) return 0;
    /* Relocate the stolen RIP-relative LEA as MOVABS; preserve the original prologue. */
    memcpy(trampoline, prefix, 10);
    trampoline[10] = 0x48; trampoline[11] = 0xb8;
    const uintptr_t global = (uintptr_t)(image + 0x2af1fa8);
    memcpy(trampoline + 12, &global, sizeof global);
    jump_to(trampoline + 20, image + (0x1277e11 - shift));
    memcpy(trampoline + 64, season_prefix, sizeof season_prefix);
    jump_to(trampoline + 64 + sizeof season_prefix, image + (0xfb771f - shift));
    /* Intercept only open2's first pin read. The entry is also hooked by the graphics menu. */
    unsigned char *route = trampoline + 128;
    memcpy(route, open_pin, 7);
    memcpy(route + 7, "\x4c\x89\xf1\x48\xb8", 5); /* fourth argument = r14; movabs rax */
    const uintptr_t project_reader = (uintptr_t)menu_project;
    memcpy(route + 12, &project_reader, 8);
    memcpy(route + 20, "\xff\xd0", 2);
    memcpy(route + 22, open_pin + 12, 8);
    jump_to(route + 30, image + (0x1109245 - shift));
    memcpy(trampoline + 192, receive_prefix, sizeof receive_prefix);
    jump_to(trampoline + 192 + sizeof receive_prefix, image + (0xeb9b71 - shift));
    settings_sender_stub(trampoline + 256, 1, image + (0xebe462 - shift));
    size_t stub_end = 352 + settings_sender_stub(trampoline + 352, 0, image + (0xf4f980 - shift));
    memcpy(trampoline + 448, load_prefix, sizeof load_prefix);
    jump_to(trampoline + 448 + sizeof load_prefix, image + 0x9b1fce);
    stub_end = 448 + sizeof load_prefix + 14;
    memcpy(trampoline + 512, "\x4c\x89\xf7\x4c\x89\xfe\x48\xb8", 8);
    uintptr_t update = (uintptr_t)private_lobby_update;
    memcpy(trampoline + 520, &update, 8);
    memcpy(trampoline + 528, "\xff\xd0", 2);
    jump_to(trampoline + 530, image + (0xeba00a - shift));
    memcpy(trampoline + 544, participant_prefix, sizeof participant_prefix);
    jump_to(trampoline + 558, image + (0xfff16e - shift));
    memcpy(trampoline + 576, "\x48\xb8", 2);
    uintptr_t racers_global = (uintptr_t)(image + 0x2ad4b70);
    memcpy(trampoline + 578, &racers_global, 8);
    memcpy(trampoline + 586, "\x48\x8b\x00\x4c\x8b\x40\x10\x4d\x85\xc0", 10);
    jump_to(trampoline + 596, image + (0xf3443e - shift));
    memcpy(trampoline + 624, finish_prefix, sizeof finish_prefix);
    jump_to(trampoline + 638, image + (0xff232e - shift));
    memcpy(trampoline + 688, receive_prefix, sizeof receive_prefix);
    jump_to(trampoline + 705, image + 0xe6f841);
    memcpy(trampoline + 736, spawn_prefix, sizeof spawn_prefix);
    jump_to(trampoline + 756, image + (0xfff754 - shift));
    memcpy(trampoline + 784, place_prefix, sizeof place_prefix);
    jump_to(trampoline + 801, image + (0xf31171 - shift));
    memcpy(trampoline + 832, ui_prefix, sizeof ui_prefix);
    jump_to(trampoline + 849, image + (0xe9ba41 - shift));
    stub_end = 880 + podium_slot_stub(trampoline + 880, image);
    /* The racer receiver's prologue (no RIP-relative operand): copied, then back after it. */
    static const unsigned char custo_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,
        0x41,0x54,0x53,0x48,0x83,0xec,0x68};
    const size_t custo_at = 0xec03c0 - shift;
    const int custo_ok = !memcmp(image + custo_at, custo_prefix, sizeof custo_prefix);
    if (custo_ok) {
        memcpy(trampoline + 1024, custo_prefix, sizeof custo_prefix);
        jump_to(trampoline + 1024 + sizeof custo_prefix, image + custo_at + sizeof custo_prefix);
        stub_end = 1024 + sizeof custo_prefix + 14;
    }
    stub_end = 1120 + team_countdown_stub(trampoline + 1120, image, shift);
    memcpy(trampoline + 1280, setup_prefix, sizeof setup_prefix);
    jump_to(trampoline + 1280 + sizeof setup_prefix, image + (0xe9de91 - shift));
    stub_end = 1280 + sizeof setup_prefix + 14;
    memcpy(trampoline + 1344, "\x48\xb8", 2);
    uintptr_t ready_fn = (uintptr_t)team_initial_ready;
    memcpy(trampoline + 1346, &ready_fn, 8);
    memcpy(trampoline + 1354, "\xff\xd0", 2);
    memcpy(trampoline + 1356, ready_site + 5, 14);
    jump_to(trampoline + 1370, image + 0x9c1552);
    stub_end = 1384;
    memcpy(trampoline + 2304, asset_open_prefix, sizeof asset_open_prefix);
    jump_to(trampoline + 2321, image + 0x986181);
    memcpy(trampoline + 1408, open_prefix, sizeof open_prefix);
    jump_to(trampoline + 1425, image + 0x986831);
    memcpy(trampoline + 1472, countdown_prefix, sizeof countdown_prefix);
    jump_to(trampoline + 1489, image + (0xeb7961 - shift));
    memcpy(trampoline + 1536, damage_prefix, sizeof damage_prefix);
    jump_to(trampoline + 1553, image + 0xe330f1);
    original_kart_damage = (KartDamage)(trampoline + 1536);
    memcpy(trampoline + 1600, clock_prefix, sizeof clock_prefix);
    jump_to(trampoline + 1617, image + (0xf1fb61 - shift));
    original_clock_target = (ClockTarget)(trampoline + 1600);
    memcpy(trampoline + 1664, disable_prefix, sizeof disable_prefix);
    jump_to(trampoline + 1679, image + (0x110b9cf - shift));
    original_disable_controls_node = (DisableControlsNode)(trampoline + 1664);
    stub_end = 1693;
    memcpy(trampoline + 1728, broadcast_prefix, sizeof broadcast_prefix);
    jump_to(trampoline + 1745, image + 0x248d21);
    original_gui_broadcast = (ProjectEvent)(trampoline + 1728);
    memcpy(trampoline + 1792, start_prefix, sizeof start_prefix);
    memcpy(trampoline + 1805, "\x49\xbf", 2); /* MOVABS r15, stack-guard global. */
    void *start_guard_global = image + 0x2807098;
    memcpy(trampoline + 1807, &start_guard_global, 8);
    memcpy(trampoline + 1815, "\x4d\x8b\x3f", 3); /* MOV r15, [r15]. */
    jump_to(trampoline + 1818, image + (0xebe584 - shift));
    original_lobby_start = (NativeEvent)(trampoline + 1792);
    memcpy(trampoline + 1856, timer_init_prefix, sizeof timer_init_prefix);
    jump_to(trampoline + 1873, image + (0xeb71e1 - shift));
    original_countdown_init = (NativeEvent)(trampoline + 1856);
    memcpy(trampoline + 1920, confetti_prefix, 10);
    memcpy(trampoline + 1930, "\x48\xb8", 2);
    void *confetti_init_global = image + 0x2a92868;
    memcpy(trampoline + 1932, &confetti_init_global, 8);
    memcpy(trampoline + 1940, "\x8a\x00", 2);
    jump_to(trampoline + 1942, image + (0xf38300 - shift));
    native_win_confetti = (NativeEvent)(trampoline + 1920);
    memcpy(trampoline + 1984, sound_prefix, sizeof sound_prefix);
    jump_to(trampoline + 2001, image + (0x1093cb1 - shift));
    original_finish_sound_node = (SoundNode)(trampoline + 1984);
    memcpy(trampoline + 2048, legend_prefix, sizeof legend_prefix);
    jump_to(trampoline + 2065, image + (0x110bbd1 - shift));
    original_team_legend_node = (SoundNode)(trampoline + 2048);
    memcpy(trampoline + 2112, order_prefix, sizeof order_prefix);
    jump_to(trampoline + 2112 + sizeof order_prefix, image + (0xff11ae - shift));
    original_racer_ahead = (RacerAhead)(trampoline + 2112);
    memcpy(trampoline + 2176, guest_timer_prefix, 7);
    memcpy(trampoline + 2183, "\x48\xb8", 2);
    void *guest_init_global = image + 0x2a92868;
    memcpy(trampoline + 2185, &guest_init_global, 8);
    memcpy(trampoline + 2193, "\x8a\x00\x49\x89\xfe", 5);
    jump_to(trampoline + 2198, image + (0xf39640 - shift));
    original_guest_return_timer = (NativeEvent)(trampoline + 2176);
    schedule_guest_return = (ScheduleReturn)(image + (0xf398a0 - shift));
    memcpy(trampoline + 2240, lap_prefix, sizeof lap_prefix);
    jump_to(trampoline + 2240 + sizeof lap_prefix, image + (0xf350c0 - shift) + sizeof lap_prefix);
    original_record_lap = (RecordLap)(trampoline + 2240);
    complete_racer = (CompleteRacer)(image + (0xf351b0 - shift));
    stub_end = 2335;
    if (startup) {
        memcpy(trampoline + 2368, navigation_prefix, sizeof navigation_prefix);
        jump_to(trampoline + 2368 + sizeof navigation_prefix,
                image + (0x125c7d0 - shift) + sizeof navigation_prefix);
        original_navigation_input = (EventHandler)(trampoline + 2368);
        memcpy(trampoline + 2432, notice_prefix, 9);
        memcpy(trampoline + 2441, "\x48\xbb", 2);
        void *notice_guard = image + 0x2807098;
        memcpy(trampoline + 2443, &notice_guard, 8);
        memcpy(trampoline + 2451, "\x48\x8b\x1b", 3);
        jump_to(trampoline + 2454, image + 0xa29010);
        original_queue_notice = (QueueNotice)(trampoline + 2432);
        stub_end = 2468;
    }
    memcpy(trampoline + 2496, settings_prefix, 13);
    memcpy(trampoline + 2509, "\x48\xbf", 2);
    void *settings_manager_global = image + 0x2acde48;
    memcpy(trampoline + 2511, &settings_manager_global, 8);
    memcpy(trampoline + 2519, "\x48\x8b\x3f", 3);
    jump_to(trampoline + 2522, image + 0xbf3124);
    receive_race_settings = (NativeEvent)(trampoline + 2496);
    memcpy(trampoline + 2560, settings_broadcast_prefix, 11);
    memcpy(trampoline + 2571, "\x49\xbe", 2);
    void *broadcast_guard_global = image + 0x2807098;
    memcpy(trampoline + 2573, &broadcast_guard_global, 8);
    memcpy(trampoline + 2581, "\x4d\x8b\x36", 3);
    jump_to(trampoline + 2584, image + 0xc2ed32);
    memcpy(trampoline + 2624, map_settings_prefix, sizeof map_settings_prefix);
    jump_to(trampoline + 2624 + sizeof map_settings_prefix,
            image + 0xc2f1f0 + sizeof map_settings_prefix);
    original_map_race_settings = (MapRaceSettings)(trampoline + 2624);
    memcpy(trampoline + 2688, set_laps_prefix, sizeof set_laps_prefix);
    jump_to(trampoline + 2688 + sizeof set_laps_prefix,
            image + 0x119d8d0 - shift + sizeof set_laps_prefix);
    original_set_laps = (LapSetter)(trampoline + 2688);
    stub_end = 2718;
    /* The map-vote handler is a native function we replace, so its saved entry comes from a
     * trampoline: pointing at the patched address would jump straight back into the hook. */
    memcpy(trampoline + 2752, map_vote_prefix, sizeof map_vote_prefix);
    jump_to(trampoline + 2752 + sizeof map_vote_prefix,
            image + (0xebcd40 - shift) + sizeof map_vote_prefix);
    original_map_vote_finished = (NativeEvent)(trampoline + 2752);
    /* The chooser uses this same local result handler before broadcasting.
     * Validate the call as well as its destination on each supported image. */
    static const unsigned char result_call[] = {0x48,0x8d,0x75,0xc8,0x44,0x89,0xf2,0x44,0x89,0xe1,
                                                0xe8,0xa4,0xc5,0xff,0xff};
    const unsigned char *result_entry = image + (0xeb94a0 - shift);
    show_vote_result = !memcmp(image + (0xebceed - shift), result_call, sizeof result_call) &&
                       !memcmp(result_entry, map_vote_prefix, sizeof map_vote_prefix - 1) &&
                       result_entry[sizeof map_vote_prefix - 1] == 0x28 ? (ShowVoteResult)result_entry : NULL;
    memcpy(trampoline + 2800, legend_prefix, sizeof legend_prefix);
    jump_to(trampoline + 2800 + sizeof legend_prefix,
            image + (0xeba370 - shift) + sizeof legend_prefix);
    original_map_choices = (ProjectEvent)(trampoline + 2800);
    clear_map_choice_names = (NativeEvent)(image + (0x1510220 - shift));
    stub_end = 2800 + sizeof legend_prefix + 14;
    team_confirm_type = (void **)(image + 0x2abee50);
    team_unconfirm_type = (void **)(image + 0x2abee68);
    original_lobby_countdown = (NativeEvent)(trampoline + 1472);
    in_network_game = (NetworkQuery)(image + 0xa90b10);
    run_graph_node = (RunGraphNode)(image + 0x46efd0);
    if (!write_code(trampoline, trampoline, stub_end)) return 0;
    original_clear_participants = (NativeEvent)(trampoline + 544);
    original_reset_racer_pool = (NativeEvent)(trampoline + 688);
    original_spawn_cup_ai = (NativeEvent)(trampoline + 736);
    original_place_racers = (NativeEvent)(trampoline + 784);
    original_race_ui = (NativeEvent)(trampoline + 832);
    original_team_selector_event = (EventHandler)(image + 0x9c1250);
    original_team_slot_update = (BehaviorUpdate)(image + 0x9c60b0);
    original_team_count_event = (EventHandler)(image + (0x1293030 - shift));
    selector_changed_type = (void **)(image + 0x2ae4a38);
    gui_input_type = (void **)(image + 0x2a21d00);
    private_lobby_close_type = (void **)(image + 0x2ae3190);
    gui_uninitialize_type = (void **)(image + 0x2a21ef0);
    player_manager = (unsigned char **)(image + 0x2ad1160);
    meta_image = image;
    {   /* the team pick in the room (USA 1.21 code; any other build: off) */
        static const unsigned char info_code[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x54,0x53,0x48,0x83,0xec,0x20};
        static const unsigned char set_code[] = {0x41,0x89,0xf7,0x48,0x89,0xfb};       /* +0x18 */
        static const unsigned char ask_code[] = {0x49,0x89,0xfe};                      /* +0x1f */
        static const unsigned char saved[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x18};
        if (!memcmp(image + 0x3e2430, info_code, sizeof info_code) && !memcmp(image + 0xbf36c0, saved, sizeof saved) &&
            !memcmp(image + 0xbf36d8, set_code, sizeof set_code) && !memcmp(image + 0x9c4cc0, saved, sizeof saved) &&
            !memcmp(image + 0x9c4cdf, ask_code, sizeof ask_code)) {
            net_session_info = (NoArgPointer)(image + 0x3e2430);
            set_player_team = (SetTeam)(image + 0xbf36c0);
            ask_player_team = (AskTeam)(image + 0x9c4cc0);
            online_session = (void **)(image + 0x2acc7b0);
            static const unsigned char close_code[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,
                                                       0x50,0x49,0x89,0xcd,0x41,0x89,0xd6,0x49,0x89,0xff};
            if (!memcmp(image + 0x97e200, close_code, sizeof close_code)) close_gui_project = (CloseGuiProject)(image + 0x97e200);
            static const unsigned char count_code[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x50,0x49,0x89,0xfe,
                                                       0x41,0x89,0x76,0x28};
            if (!memcmp(image + 0xbf32d0, count_code, sizeof count_code)) set_team_count = (SetTeamCount)(image + 0xbf32d0);
        } else {
            puts("Team lobby: team pick in the room off (unknown game build)");
        }
    }
    controller_player = (ControllerPlayer)(image + 0x97f160);
    find_player = (FindPlayer)(image + 0xc02600);
    ready_find = (ReadyFind)(image + 0x9c32c0);
    add_legend = (AddLegend)(image + 0xa09d30);
    original_marker_event = (EventHandler)(image + 0x9d67e0);
    marker_initialize_type = (void **)(image + 0x2abfc40);
    lookup_hero = (LookupHero)(image + (0xf9c610 - shift));
    original_leader_event = (EventHandler)(image + 0x9de1b0);
    original_leader_update = (BehaviorUpdate)(image + 0x9dedb0);
    original_ranking_row_event = (EventHandler)(image + 0x9b73f0);
    ranking_row_vtable = image + 0x2543600;
    original_project_event = (ProjectEvent)(image + 0x253740);
    open_project = (OpenProject)(trampoline + 1408);
    open_asset_project = (OpenAssetProject)(trampoline + 2304);
    enable_project_controls = (NativeEvent)(image + 0xa09190);
    activate_project_input = (NativeEvent)(image + 0x24ac80);
    finish_project_context = (NativeEvent)(image + 0x27ae10);
    hide_placeable = (SetSeason)(image + 0x252110);
    gui_manager = (void **)(image + 0x2ac0dc0);
    race_finished_type = (void **)(image + 0x2ac02a8);
    local_racers_finished_type = (void **)(image + 0x2ac02b0);
    queue_pool_assets = (SetSeason)(image + (0xe73820 - shift));
    wait_pool_assets = (SetSeason)(image + (0xe73460 - shift));
    original_race_results = (NativeEvent)(image + 0xa298c0);
    sort_cup_racers = (SortCupRacers)(image + (0xeac6c0 - shift));
    original_race_finished = (RaceFinished)(trampoline + 576);
    original_finish_racer = (SetSeason)(trampoline + 624);
    racer_manager = (void **)(image + 0x2ad4b70);
    /* the lobby karts' watch: the same three as runtime_elimination.c (one address in both games) */
    lobby_kart_position = (LobbyKartRead)(image + 0x3dc720);
    lobby_kart_place = (LobbyKartWrite)(image + 0x3dc8e0);
    lobby_kart_velocity = (LobbyKartWrite)(image + 0xbb5060);
    racer_faction = (RacerFaction)(image + (0xff1810 - shift));
    play_result_sound = (PlayResultSound)(image + (0x1024340 - shift));
    release_result_sound = (NativeEvent)(image + (0x149d260 - shift));
    set_animation_selector = (AnimationSelector)(image + 0xcb0c70);
    send_animation_event = (AnimationEvent)(image + 0xc64790);
    /* both 0x10 lower in the European game: unshifted, the Ranked timer's LowTime pulse and the Hall
     * of Fame's cycling called into the middle of a function there (0xc000001d, 20/11) */
    create_gui_object = (GuiObjectFactory)(image + (0x14a0e30 - shift));
    play_gui_animation = (GuiAnimation)(image + 0x250b20);
    initialize_gui_animation = (NativeEvent)(image + 0x9990b0);
    release_gui_animation_tag = (NativeEvent)(image + (0x149d260 - shift));
    gui_animation_tag_type = (void **)(image + 0x2a21310);
    original_race_setup = (NativeEvent)(trampoline + 1280);
    assign_ai_teams = (NoArgument)(image + (0xe9dcf0 - shift));
    original_ready_insert = (ReadyInsert)(image + (0x14a6240 - shift));
    native_racer_pool = (unsigned char **)(image + 0x2ac57c0);
    end_timer_hud_mode = image + (0xe6675e);
    finish_timer_counter = image + (0xf34575 - shift);
    human_finish_shortcut = image + (0xf344e9 - shift);
    ai_reuse_branch = image + (0xfff9c2 - shift);
    ai_asset_reuse_branch = image + (0xffd9c7 - shift);
    original_load_map = (LoadMap)(trampoline + 448);
    next_cup_map = (NativeEvent)(image + (0x1046200 - shift));
    network_state = (NetworkState)(image + 0x94efa0);
    network_race = (NetworkRace)(image + 0x9fa130);
    return_to_lobby = (NoArgument)(image + 0xa9cbe0);
    quit_to_main_menu = (QuitToMainMenu)(image + (0xfe6320 - shift));
    quit_image = image;
    {   /* The quit's prologue: push rbp; mov rbp,rsp; push r15..r12; push rbx; push rax (14 bytes, no
         * rip-relative operand), copied into a trampoline that jumps back after it. */
        static const unsigned char quit_prologue[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,
                                                      0x41,0x54,0x53,0x50};
        unsigned char *quit = image + (0xfe6320 - shift);
#ifdef _WIN32
        unsigned char *stub = VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
        unsigned char *stub = mmap(NULL, 64, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (stub == MAP_FAILED) stub = NULL;
#endif
        unsigned char code[14];
        if (stub && !memcmp(quit, quit_prologue, sizeof quit_prologue)) {
            memcpy(stub, quit_prologue, sizeof quit_prologue);
            jump_to(stub + sizeof quit_prologue, quit + sizeof quit_prologue);
            original_quit_to_main_menu = (QuitToMainMenu)stub;
            jump_to(code, (const void *)quit_to_main_menu_hook);
            if (write_code(quit, code, sizeof code)) quit_to_main_menu = original_quit_to_main_menu;
            else fputs("Private room: the quit to the main menu could not be hooked\n", stderr);
        } else {
            fputs("Private room: the quit to the main menu not hooked (unexpected code)\n", stderr);
        }
    }
    receive_private_settings = (NativeEvent)(trampoline + 192);
    publish_private_track = (NativeEvent)(image + (0xf4f7c0 - shift));
    broadcast_race_settings = (NativeEvent)(trampoline + 2560);
    race_settings = (unsigned char **)(image + 0x2ad4e30);
    system_data = (void **)(image + 0x2ad9c38);
    resize_list = (ResizeList)(image + (0x14a6f20 - shift));
    clear_zone_list = (NativeEvent)(image + 0x9db9a0);
    make_handle = (MakeHandle)(image + (0x14bea20 - shift));
    object_pin = (ObjectPin)(image + 0x4708a0);
    original_cup_item = (EventHandler)(image + (0x127c6b0 - shift));
    original_level_button = (EventHandler)(image + 0x9b4940);
    original_timer_event = (EventHandler)(image + (0x1293ce0 - shift));
    original_lobby_event = (EventHandler)(image + (0x128e320 - shift));
    original_selector_update = (BehaviorUpdate)(image + 0x97dfc0);
    original_lobby_update = (BehaviorUpdate)(image + (0x128e3a0 - shift));
    intern_string = (InternString)(image + (0x1574080 - shift));
    drop_string = (DropString)(image + (0x1518e30 - shift));
    resolve_handle = (HandleOperation)(image + (0x149fca0 - shift));
    destroy_handle = (HandleOperation)(image + (0x149f280 - shift));
    string_pool = (void **)(image + 0x2af2600);
    sprite_asset = (GetType)(image + 0x24c720);
    composition_vtable = image + 0x2431b18;
    find_zone = (FindZone)(image + (0x102e320 - shift));
    zone_manager = (void **)(image + 0x2ae3c18);
    set_race_mode = (SetSeason)(image + (0xfdeb70 - shift));
    race_manager = (void **)(image + 0x2acde48);
    cutscene_manager = (unsigned char **)(image + 0x2ab67f0);
    original_choice = (EmitChoice)trampoline;
    original_season = (SetSeason)(trampoline + 64);
    original_event = (EventHandler)(image + (0x1277c70 - shift));
    base_event = (EventHandler)(image + (0x125d570 - shift));
    refresh_selector = (NativeEvent)(image + (0x125da80 - shift));
    private_state = (PrivateState)(image + (0xf50350 - shift));
    initialize_type = (void **)(image + 0x2a21ee8);
    network = (unsigned char **)(image + 0x2acb3d8);
    native_notice = (NativeNotice)(image + 0xa548e0);
    native_can_start = (PrivateState)(image + (0xf507f0 - shift));
    /* Native previous-option search wraps one slot early, skipping Normal. */
    const unsigned char previous_boundary = 1;
    if (!write_code(image + (0x125e133 - shift), &previous_boundary, 1)) return 0;
    unsigned char jump[14];
    startup_network = startup ? (unsigned char **)(image + 0x2a1a3d0) : NULL;
    startup_input_mask = (InputMask)(image + 0x24a560);
    startup_notice_type = (void **)(image + 0x2abfc10);
    startup_release_event = (NativeEvent)(image + (0x149d260 - shift));
    if (startup) {
        jump_to(jump, navigation_input);
        if (!write_code(image + (0x125c7d0 - shift), jump, sizeof jump)) return 0;
        jump_to(jump, queue_startup_notice);
        if (!write_code(image + 0xa29000, jump, sizeof jump)) return 0;
        /* NAT probes and the port's tunnel remain active; explicit port mapping stays opt-in. */
        const char *upnp_port = getenv("BB_UPNP_PORT");
        if (!upnp_port || !*upnp_port) {
            const unsigned char skip_upnp = 1;
            if (!write_code(image + 0x195ac4, &skip_upnp, 1)) return 0;
        }
        puts("Native Online startup: one pending entry; Connected waits for NAT readiness");
    }
    jump_to(jump, countdown_init);
    if (!write_code(image + (0xeb71d0 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, individual_confetti);
    if (!write_code(image + (0xf382f0 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, team_legend_node);
    if (!write_code(image + (0x110bbc0 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, finish_sound_node);
    if (!write_code(image + (0x1093ca0 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, private_start_query);
    if (!write_code(image + (0x12108f0 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, private_start_gate);
    if (!write_code(image + (0xebe570 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, open_online_asset);
    if (!write_code(image + 0x986170, jump, sizeof jump)) return 0;
    jump_to(jump, open_race_project);
    if (!write_code(image + 0x986820, jump, sizeof jump)) return 0;
    jump_to(jump, trampoline + 1344);
    if (!write_code(image + 0x9c153f, jump, sizeof jump)) return 0;
    jump_to(jump, race_team_setup);
    if (!write_code(image + (0xe9de80 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, trampoline + 1120);
    if (!write_code(image + (0xeb79d3 - shift), jump, sizeof jump)) return 0;
    /* This 13-byte branch ends immediately before a shared loop label.
     * R11 is unused throughout the native receiver; keep that label intact. */
    unsigned char podium_jump[13] = {0x49,0xbb};
    const uintptr_t podium_target = (uintptr_t)(trampoline + 880);
    memcpy(podium_jump + 2, &podium_target, 8);
    memcpy(podium_jump + 10, "\x41\xff\xe3", 3);
    if (!write_code(image + 0xa29a92, podium_jump, sizeof podium_jump)) return 0;
    const size_t podium_entries[] = {0xa2a386, 0xa2a73a};
    for (unsigned i = 0; i < 2; ++i) {
        const int32_t displacement = (int32_t)(0xa29a92 - (podium_entries[i] + 6));
        if (!write_code(image + podium_entries[i] + 2, &displacement, 4)) return 0;
    }
    jump_to(jump, team_ready_broadcast);
    if (!write_code(image + 0x248d10, jump, sizeof jump)) return 0;
    /* The VSC display-text setter's vtable slot (0x268ef0, the same in the European game), only when it is the
     * stock one: the signed-in name's clan tag (menu_display_text). */
    if (pointer_at(image, 0x2807238) == image + 0x268ed0 && pointer_at(image, 0x2807170) == image + 0x268ef0) {
        original_display_text = (VscDisplayText)(image + 0x268ef0);
        const VscDisplayText writer = menu_display_text;
        if (!write_code(image + 0x2807170, &writer, sizeof writer)) return 0;
    } else {
        puts("Clan tags: the signed-in name's setter is not the expected one; that name stays as it is");
    }
    const BehaviorUpdate team_slot_replacement = team_slot_update;
    if (!write_code(image + 0x2544140, &team_slot_replacement, sizeof team_slot_replacement)) return 0;
    const EventHandler team_selector_replacement = team_selector_event;
    if (!write_code(image + 0x2543d68, &team_selector_replacement, sizeof team_selector_replacement)) return 0;
    const EventHandler marker_replacement = marker_event;
    if (!write_code(image + 0x2545940, &marker_replacement, sizeof marker_replacement)) return 0;
    const EventHandler leader_replacement = leader_event;
    const BehaviorUpdate leader_tick = leader_update;
    if (!write_code(image + 0x2546008, &leader_replacement, sizeof leader_replacement) ||
        !write_code(image + 0x2546018, &leader_tick, sizeof leader_tick)) return 0;
    const EventHandler ranking_replacement = ranking_row_event;
    if (!write_code(image + 0x25436c8, &ranking_replacement, sizeof ranking_replacement)) return 0;
    /* The nicknames' colors (above): the kart tags' and the results rows' own updates, each the
     * behavior's vtable +0xd8 like the slots' and leaders' (only when they are the game's). */
    unsigned char *marker_native = pointer_at(image, 0x2545950), *results_native = pointer_at(image, 0x25436d8);
    if (marker_native > image && marker_native < image + 0x2400000 &&
        results_native > image && results_native < image + 0x2400000) {
        original_marker_update = (BehaviorUpdate)marker_native;
        original_results_item_update = (BehaviorUpdate)results_native;
        const BehaviorUpdate marker_tick = marker_update, results_tick = results_item_update;
        if (!write_code(image + 0x2545950, &marker_tick, sizeof marker_tick) ||
            !write_code(image + 0x25436d8, &results_tick, sizeof results_tick)) return 0;
        puts("Native Online: nicknames in color (lobby, race, results)");
    }
    /* the members rows' behavior: only when its slots hold the game's own functions */
    /* the EU game's functions there start `shift` (16) bytes earlier: only the USA addresses were accepted, and on EU
     * the rows had no rank icons, crown, speaker, clan tags or "Reserved..." (02/12, the user) */
    unsigned char *member_event_native = pointer_at(image, 0x2774d88), *member_update_native = pointer_at(image, 0x2774d98);
    const int member_event_known = member_event_native == image + 0x1281810 || member_event_native == image + (0x1281810 - shift);
    const int member_update_known = member_update_native == image + 0x273fc0 || member_update_native == image + (0x273fc0 - shift);
    if (!member_event_known || !member_update_known)
        printf("Native Online: the lobby members list keeps the game's rows (event +0x%llx, update +0x%llx)\n",
               (unsigned long long)(member_event_native - image), (unsigned long long)(member_update_native - image));
    if (member_event_known && member_update_known) {
        original_member_event = (EventHandler)member_event_native;
        original_member_update = (BehaviorUpdate)member_update_native;
        const EventHandler member_handler = member_event;
        const BehaviorUpdate member_tick = member_update;
        if (!write_code(image + 0x2774d88, &member_handler, sizeof member_handler) ||
            !write_code(image + 0x2774d98, &member_tick, sizeof member_tick)) return 0;
        puts("Native Online: the lobby members list shows the nicknames' colors");
    }
    /* Tacho: the invite list's rows (their nicknames and places, for the overlay's Discord pictures) */
    unsigned char *friend_update_native = pointer_at(image, 0x2772818);
    if (friend_update_native == image + (0x126c390 - shift)) {   /* getWorldBound 0x251da0: the same in both */
        original_friend_update = (BehaviorUpdate)friend_update_native;
        world_bound = (WorldBound)(image + 0x251da0);
        const BehaviorUpdate friend_tick = friend_update;
        if (write_code(image + 0x2772818, &friend_tick, sizeof friend_tick))
            puts("Native Online: the invite list's rows get the friends' pictures");
    } else {
        puts("Native Online: the invite list's row update is not the game's: no friends' pictures");
    }
    const NativeEvent results_replacement = race_results_received;
    if (!write_code(image + 0x254c430, &results_replacement, sizeof results_replacement)) return 0;
    jump_to(jump, (void *)clear_participants);
    if (!write_code(image + (0xfff160 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, (void *)reset_racer_pool);
    if (!write_code(image + 0xe6f830, jump, sizeof jump)) return 0;
    jump_to(jump, (void *)spawn_cup_ai);
    if (!write_code(image + (0xfff740 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, (void *)place_cup_racers);
    if (!write_code(image + (0xf31160 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, (void *)race_ui);
    if (!write_code(image + (0xe9ba30 - shift), jump, sizeof jump)) return 0;
    const ProjectEvent project_replacement = cup_project_event;
    if (!write_code(image + 0x2432338, &project_replacement, sizeof project_replacement)) return 0;
    jump_to(jump, clock_target);
    if (!write_code(image + (0xf1fb50 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, kart_damage);
    if (!write_code(image + 0xe330e0, jump, sizeof jump)) return 0;
    jump_to(jump, lobby_countdown);
    if (!write_code(image + (0xeb7950 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, ranked_map_vote_finished);
    if (!write_code(image + (0xebcd40 - shift), jump, sizeof jump)) return 0;
    {   /* the map vote's weighted pick (vote_pick_map): USA 0xebee30, EU 0x10 lower; the game's own if it differs */
        static const unsigned char pick_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x49,0x89,0xfe,0x49,0x63,0x46,0x0c};
        if (!memcmp(image + (0xebee30 - shift), pick_prefix, sizeof pick_prefix)) {
            jump_to(jump, vote_pick_map);
            if (write_code(image + (0xebee30 - shift), jump, sizeof jump))
                printf("Map vote: Ranked-only tracks drawn in Ranked rooms only (%s)\n",
                       getenv("BB_RANKED_ONLY_TRACKS") && *getenv("BB_RANKED_ONLY_TRACKS") ? getenv("BB_RANKED_ONLY_TRACKS") : "none");
        } else {
            puts("Map vote: the draw is not the expected code; the game's own (no Ranked-only tracks)");
        }
    }
    jump_to(jump, receive_map_choices);
    if (!write_code(image + (0xeba370 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, team_selector_disable_node);
    if (!write_code(image + (0x110b9c0 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, ranking_network_branch);
    if (!write_code(image + (0x115a740 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, (void *)race_finished);
    if (!write_code(image + (0xf34430 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, (void *)racer_finished);
    if (!write_code(image + (0xff2320 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, (void *)team_race_order);
    if (!write_code(image + (0xff11a0 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, trampoline + 512);
    if (!write_code(image + (0xeb9ffb - shift), jump, sizeof jump)) return 0;
    jump_to(jump, (void *)map_ranked_race_settings);
    if (!write_code(image + 0xc2f1f0, jump, sizeof jump)) return 0;
    jump_to(jump, (void *)set_ranked_laps);
    if (!write_code(image + 0x119d8d0 - shift, jump, sizeof jump)) return 0;
    jump_to(jump, (void *)broadcast_private_race_settings);
    if (!write_code(image + 0xc2ed20, jump, sizeof jump)) return 0;
    jump_to(jump, (void *)collision_settings_received);
    if (!write_code(image + 0xbf3110, jump, sizeof jump)) return 0;
    jump_to(jump, (void *)select_mode);
    const EventHandler team_count_replacement = team_count_event;
    if (!write_code(image + 0x2778150, &team_count_replacement, sizeof team_count_replacement)) return 0;
    const EventHandler replacement = selector_event;
    const EventHandler cup_replacement = cup_item_event;
    const EventHandler level_replacement = level_button_event;
    const EventHandler lobby_replacement = lobby_event;
    const BehaviorUpdate lobby_update_replacement = lobby_update;
    const BehaviorUpdate selector_update_replacement = selector_update;
    const BehaviorUpdate collision_update_replacement = team_count_update;
    const EventHandler timer_replacement = timer_event;
    if (!write_code(image + (0x1277e00 - shift), jump, sizeof jump) ||
        !write_code(image + 0x2773b50, &selector_update_replacement, sizeof selector_update_replacement) ||
        !write_code(image + 0x2778160, &collision_update_replacement, sizeof collision_update_replacement) ||
        !write_code(image + 0x27744a8, &cup_replacement, sizeof cup_replacement) ||
        !write_code(image + 0x2543218, &level_replacement, sizeof level_replacement) ||
        !write_code(image + 0x2778390, &timer_replacement, sizeof timer_replacement) ||
        !write_code(image + 0x2777738, &lobby_replacement, sizeof lobby_replacement) ||
        !write_code(image + 0x2777748, &lobby_update_replacement, sizeof lobby_update_replacement) ||
        !write_code(image + 0x2773b40, &replacement, sizeof replacement)) return 0;
    jump_to(jump, (void *)set_season);
    if (!write_code(image + (0xfb7710 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, route);
    if (!write_code(image + (0x1109231 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, private_settings_received);
    if (!write_code(image + (0xeb9b60 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, trampoline + 256);
    if (!write_code(image + (0xebe451 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, trampoline + 352);
    if (!write_code(image + (0xf4f972 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, load_private_map);
    if (!write_code(image + 0x9b1fc0, jump, sizeof jump)) return 0;
    jump_to(jump, private_race_timer_done);
    if (!write_code(image + (0xeac310 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, record_private_cup_lap);
    if (!write_code(image + (0xf350c0 - shift), jump, sizeof jump)) return 0;
    jump_to(jump, private_guest_return_timer);
    if (!write_code(image + (0xf39630 - shift), jump, sizeof jump)) return 0;
    if (custo_ok) {
        original_peer_customization = (PeerCustomization)(trampoline + 1024);
        jump_to(jump, (void *)peer_customization);
        if (!write_code(image + custo_at, jump, sizeof jump)) return 0;
        puts("Native Online: racers from mods this game lacks are shown as Crash");
    } else {
        puts("Native Online: racer receiver not recognized; mod racers are not replaced");
    }
    /* spawn_net_kart: found through its one caller's call (guest 0xa67db1), prologue checked. */
    static const unsigned char net_kart_prefix[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x18};
    unsigned char *net_kart = NULL;
    if (image[0xa67db1] == 0xe8) {
        int32_t rel;
        memcpy(&rel, image + 0xa67db2, 4);
        net_kart = image + 0xa67db6 + rel;
    }
    if (net_kart && !memcmp(net_kart, net_kart_prefix, sizeof net_kart_prefix) &&
        !memcmp(net_kart + 0x18, "\x49\x89\xf6\x49\x89\xfc", 6)) {
        unsigned char stub[sizeof net_kart_prefix + 14];
        memcpy(stub, net_kart_prefix, sizeof net_kart_prefix);
        jump_to(stub + sizeof net_kart_prefix, net_kart + sizeof net_kart_prefix);
        original_spawn_net_kart = (SpawnNetKart)(trampoline + 3584);
        jump_to(jump, (void *)spawn_net_kart);
        if (write_code(trampoline + 3584, stub, sizeof stub) && write_code(net_kart, jump, sizeof jump))
            puts("Native Online: remote karts with no driver data are looked up again, not a crash");
    } else {
        puts("Native Online: remote kart spawner not recognized; driverless karts are not guarded");
    }
    if (!recovery_install(image, shift, trampoline + 3648)) return 0;
    puts("Native Online mode: NORMAL / ITEMLESS / BATTLE selector installed");
    return 1;
}
