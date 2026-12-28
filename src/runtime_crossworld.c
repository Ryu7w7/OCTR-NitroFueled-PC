/* Crossworld (a mode of the private rooms): a race whose every lap is on another track, with no loading screen in between.
 *
 * Nothing of the game's content is made or changed: the player's own tracks are loaded, all of them during the race's
 * one loading screen. The game's levels are made of pieces ("chunks", igStreamingChunk) and a level can have several;
 * its tracks have one each. Here the race's own track is loaded as always and the other tracks of the draw are added
 * as pieces of the same level, each one moved to a place of its own far from the others:
 *   0xad1d10 (level)                 the level's file is loaded. After it, a piece per extra track goes in the level's
 *                                    list (+0xa0, ObjectProcessChunk): the game loads, spawns and starts them itself,
 *                                    and its loading screen waits for every piece.
 *   0xade980 (level, piece, n)       puts the piece's next n entities in the world, each at the place in its entry
 *                                    (+0x18): the entries are moved before the first of them.
 *   0xa8db50 (statics, chunk)        a piece's ground and walls, one body: its place goes in what 0xa85710 is given
 *                                    (+0x30, metres).
 *
 * Laps: each track keeps its own finish line (CRaceTrackSplineTransitionComponent with _incrementLap) and its own
 * sections. The race's track data is built once per track (0xe9c820, with only that track's transitions in the list),
 * and the sections are numbered on from one track to the next. A racer that completes a lap (0xe9a060, a racer goes past
 * a transition) is put on the next track's line instead of its own, and its kart is moved there with the game's own
 * teleport (0x101bb80), which keeps its speed and tells the other players of a room.
 * The order of the race needs nothing: the game compares laps first, and all the racers of a lap are on the same track.
 *
 * The last track's own line ends the race. The sky, light and fog are the track's the local player is on (0xae2740),
 * and so are the minimap and the song.
 *
 * The portal at the line, and what the screen shows going through it, are the game's own, from Hyper Spaceway: its
 * package is loaded as one more piece, cut down to the portal's files (0x22d640 reads a package's list). What is seen in
 * it is the next track's picture of the online menus, from their package, one more piece cut down to this race's: Hyper
 * Spaceway's portals show a picture of where they go, on a disc whose texture is given another one's data.
 * The sound is a loop of the port's (src/portal.pcm), louder the nearer the portal is.
 * On the lap's last stretch the picture bends around the portal, more the nearer it is, and springs back after the
 * crossing: the game's own lens, the one of the binoculars (0xb173e0 and 0xb17b50 write its numbers).
 *
 * Only the track the player is on is seen: the models of the others are hidden (draw_near), and so are their effects
 * (0x2ad1d0), which the game would draw from any distance. An effect seen again is run fast for a moment, so that a
 * sky full of clouds is already there on arrival.
 *
 * Three tracks' effects are more than the game has room for: its pools are made bigger, or let grow (0x2b8280, 0x2b9b40).
 * A player's own track must not have scripts by the name of the game's: two classes of one name, and the second has no code.
 *
 * In a room every PC loads the same tracks, in the same places: the host shuffles its tracks (the "deck", a letter each),
 * RyuNET tells it to the others with the room's mode (runtime_room_mode.c), and each PC takes from it, by the same rules,
 * the tracks of the race. In the Local Arcade (scripts/arcade_crossworld.py: the menu's button) the deck is this PC's own. A kart's place travels as it is. The game goes smoothly from one place to the next: not
 * from one track to the next (0xee60d0). The PC of a racer takes it to the next track; the others' only count its lap.
 *
 * Off with BB_CROSSWORLD=0. Tests: BB_CROSSWORLD=t132_tiger_temple,t243_electron_avenue (the tracks after the one raced; off without it), or
 * BB_CROSSWORLD=random (drawn as each race loads).
 * BB_CROSSWORLD_LAB=t111_crash_cove starts a single race there by itself, driven by the computer
 * (BB_CROSSWORLD_SPEED=3: three times as fast).
 * BB_CROSSWORLD_BEND=0.5,0.62,2.1 changes the lens: how much it bends at most, the picture's half height, and how much
 * it winds.
 * BB_CROSSWORLD_ITEM=7 gives every racer that item over and over (13: one of each).
 * BB_CROSSWORLD_LAPS=5: the laps of that single race. With more laps than tracks, they come round again.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "runtime_replay_internal.h"
#include "blower.h"
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#define WORLDS 7                        /* at most: a track per lap of the longest race, none of them twice */
#define APART 90000.0f                  /* units between the roads of two tracks, side by side */
#define ROW 150000.0f                   /* and from the middle of one to that of the next, one above the other */
#define EDGE 235000.0f                  /* online, a kart's place goes no further than 6 km */
#define METRES 0.0254f                  /* a unit is an inch; the physics is in metres */
#define SIDE 170.0f                     /* how far from the line's middle a kart arrives, at most */

enum {
    D_ENTITY = 0x2a2fa78, D_DIRECTORY = 0x2af5b38, D_EFFECT = 0x2a241c8, D_MUSIC = 0x2abb960, D_LENS = 0x2a60e90, D_BOLT = 0x2a23f10,
    D_WORLD_ENTITY = 0x2ae2ce8, D_WORLD_VISUAL = 0x2ae36f8, D_TRIGGER = 0x2acda80, D_BOX = 0x2acd908, D_WAYPOINT = 0x2ae1c30,
    D_MATERIAL = 0x2aec640, D_TEXTURE = 0x2aec8f0, D_IMAGE = 0x2aef400, D_EFFECT_SIZE = 0x2a26158, D_EFFECT_MODEL = 0x2adefb0, D_MEMORY = 0x2af1fa8,
    D_MINIMAP_SETUP = 0x2ac04f8, D_TRAIL = 0x2adb578,
    D_MODEL = 0x2a28b70, D_MODEL_PART = 0x2ac9788, D_STATIC_PART = 0x2ad9048, D_GAME_ENTITY = 0x2abb380, D_QUERIES = 0x2a654f8,
    D_PACE = 0x2adb9d0, D_CAMERA_BASE = 0x2ab2000, D_VISUALS = 0x2ae0850, D_STRINGS = 0x2af2600, D_PLAYERS = 0x2ad1160, D_PLAYER_ENTITIES = 0x2ad0730,
};

typedef void ABI level_fn(void *level);
typedef void ABI spawn_fn(void *level, void *piece, int count);
typedef void ABI spawn_at_fn(void *kind, const float *at, void *a, void *b, int c, void **out, float x, float y, float z);
typedef void ABI statics_fn(void *manager, void *chunk);
typedef void ABI box_fn(char *box, void *entity, void *chunk);
typedef void ABI border_fn(char *component);
typedef void *ABI solids_fn(void *physics, void *data, const float *place, int c);
typedef void *ABI body_fn(void *out, void *physics, void *info, int mode);
typedef void ABI build_fn(void *races);
typedef void ABI progress_fn(void *line, void *racer);
typedef void *ABI new_fn(void *pool);
typedef void ABI set_count_fn(void *list, int count, int size);
typedef char *ABI string_fn(void *pool, const char *text);
typedef void ABI release_fn(void *pool, void *header);
typedef void ABI get3_fn(float *out, void *entity);
typedef void ABI teleport_fn(float delay, void *entity, const float *place, const float *degrees, void *to, char tell, void **callback);
typedef void ABI visual_fn(void *visuals, void *visual);
typedef void *ABI zone_fn(void *zones, const char *name);
typedef void ABI nearest_fn(void *spline, const float *place, float *way, float *on);
typedef void ABI racer_fn(void *racer);
typedef void ABI gui_event_fn(void *behavior, void *event, void *place);
typedef char ABI package_fn(void *loader, char **job);
typedef void ABI effect_at_fn(float x, float y, float z, float size, void *effect, const float *place, void **out); /* degrees */
typedef void ABI effect_on_fn(void *entity, void *other, void *effect, void *overrides, void **out);
typedef void ABI effect_end_fn(void *shown, char now);
typedef void ABI handle_fn(void **slot, void *object);
typedef void ABI object_fn(void *object);
typedef void ABI song_fn(void *music, char *settings);
typedef void ABI add_model_fn(char *scene, char *model);
typedef int ABI effect_seen_fn(char *on, char *effects, char *effect);
typedef void ABI effect_room_fn(void *effects, uint32_t *cameras, float *room, char *effect);
typedef char *ABI query_new_fn(void *queries, int kind, void *found, void *owner, unsigned char most, int group);
typedef void ABI query_at_fn(char *query, const float *place);
typedef char ABI is_ground_fn(void **hit);
typedef void ABI set3_fn(void *entity, const float *v);
typedef void ABI give_fn(void *controller, int type, int backward, int juiced, int boss, float lifetime);
typedef void *ABI to_angles_fn(float *angles, const float *way);
typedef char *ABI orb_next_fn(char *orb, void **target, char *section);
typedef void ABI orb_jump_fn(char *orb, char *section);
typedef void ABI aim_fn(float *out, char *missile);
typedef void **ABI choose_fn(void **out, char *missile);
typedef void ABI item_fn(char *item, void *a, void *b, void *c);
typedef void ABI icon_fn(char *behavior, char *place);
typedef void ABI pieces_fn(void *level, char all, int long_time);
typedef void ABI way_begins_fn(char *driver, char *line, char lap);
typedef void ABI way_goes_fn(char *driver, uint32_t spline, int part);
typedef void ABI told_place_fn(char *told, void *component, uint32_t when, int jump);
typedef char ABI texture_fn(void *texture);
typedef void *ABI model_fn(const char *name, void *pool);
typedef const char *file_pair[2];            /* a package's {kind, file} */

static struct {
    level_fn *level_loaded;
    spawn_fn *spawn;
    spawn_at_fn *spawn_at;
    statics_fn *statics;
    box_fn *box_takes;
    body_fn *body;
    border_fn *border;
    solids_fn *solids;
    build_fn *build;
    progress_fn *progress;
    new_fn *new_piece;
    set_count_fn *set_count;
    string_fn *string;
    release_fn *string_release;
    get3_fn *position, *angles;
    teleport_fn *teleport;
    visual_fn *show_visual;
    zone_fn *zone_by_name;
    nearest_fn *nearest;
    racer_fn *hand_over;
    gui_event_fn *minimap_event;
    package_fn *package;
    effect_at_fn *effect_at;
    void (ABI *effect_pools)(char *manager);
    void *(ABI *new_bolt)(char *manager, void *effect, void *kind);
    void *(ABI *new_primitive)(char *manager, void *effect, uint64_t a, uint64_t b, uint64_t c, uint64_t d);
    void (ABI *instances_room)(char *manager, int more);
    void *(ABI *pool_more)(char *pool, int size, int align, int more);
    void *(ABI *new_object)(char *meta, void *pool, int c);
    void (ABI *taken_back)(char *respawn, int why, void *point);
    void (ABI *effects_full)(char *manager, const char **what);
    effect_on_fn *effect_on;
    effect_end_fn *effect_end;
    handle_fn *make_handle;
    object_fn *release, *play_song;
    song_fn *song;
    add_model_fn *add_model;
    object_fn *compose[2];
    effect_room_fn *effect_room;
    effect_seen_fn *effect_seen;
    query_new_fn *query_new;
    query_at_fn *query_from, *query_to;
    object_fn *query_start, *query_run;
    is_ground_fn *is_ground;
    set3_fn *set_position, *set_angles, *set_velocity;
    to_angles_fn *to_angles;
    orb_next_fn *orb_next;
    orb_jump_fn *orb_jump;
    char *orb_update;
    object_fn *trail_cut;
    aim_fn *aim;
    choose_fn *choose;
    item_fn *item[4];
    icon_fn *racer_icon, *orb_icon;
    object_fn *load_pace, *restart, *restarting, *paces_end, *sound_volume;
    void *(ABI *files)(void);
    void (ABI *unload)(void *files, void *file, int now, int also);
    pieces_fn *run_pieces;
    way_begins_fn *way_begins;
    way_goes_fn *way_goes;
    told_place_fn *told_place;
    texture_fn *make_texture;
    model_fn *model_by_name;
} game;

static int installed;
static char lab_level[160];
static int lab_item = -1;               /* every racer is given this item, over and over */
static float lab_deep = 3000;
static float lab_speed = 1.0f, lab_fall;        /* so many seconds after getting to a track the player falls out of it */
static int lab_laps;
static float lab_quit;                   /* and at so many seconds another race, on the next track of the list */
static char lab_list[1600];
static int lab_races;
static float lab_retry;                   /* "Retry" by itself at so many seconds of the first race */
static float lab_stand, lab_out;          /* the player waits so far from the line, driven by nobody; no items until then */
static int lab_near, lab_trace;         /* near the line: at the usual speed; frames of the camera's trace to go */
static char drawn[WORLDS][64];          /* the tracks of the draw after the race's own: archive names */
static int drawn_count, at_random;
static int mode_enabled;                 /* the room's mode, any thread */
static int mode_race;                   /* the race that loads, or is raced, is one of that mode */

/* The game's own tracks, those of its Grand Prix, and the players' own, and how many MiB each one's files take in memory.
 * One that is not installed is not drawn */
static const struct { const char *name; int size; } TRACKS[] = {
    {"t111_crash_cove", 497}, {"t112_roos_tubes", 538}, {"t113_mystery_caves", 474}, {"t114_sewer_speedway", 390},
    {"t121_slide_coliseum", 277}, {"t122_turbo_track", 338}, {"t131_coco_park", 565}, {"t132_tiger_temple", 323},
    {"t133_papus_pyramid", 525}, {"t134_dingo_canyon", 509}, {"t141_blizzard_bluff", 466}, {"t142_dragon_mines", 477},
    {"t143_polar_pass", 571}, {"t144_tiny_arena", 425}, {"t151_ngin_labs", 451}, {"t152_cortex_castle", 654},
    {"t153_hot_air_skyway", 341}, {"t154_oxide_station", 394}, {"t211_inferno_island", 579}, {"t212_jungle_boogie", 346},
    {"t213_tiny_temple", 426}, {"t221_meteor_gorge", 386}, {"t222_barin_ruins", 323}, {"t223_deep_sea_driving", 553},
    {"t231_out_of_time", 440}, {"t232_clockwork_wumpa", 477}, {"t233_thunder_struck", 528}, {"t241_assembly_lane", 423},
    {"t242_android_alley", 251}, {"t243_electron_avenue", 213}, {"t255_hyper_spaceway", 415},
    {"t155_sony_stadium", 139}, {"t501_july_world_tour", 864}, {"t502_back_in_time", 846}, {"t503_september_spyro", 744},
    {"t504_october_spooky", 774}, {"t505_nitro_festival", 633}, {"t506_luminous", 735}, {"t507_dry_land", 732},
    {"t508_toxic", 582}, {"t906_custom_map", 430}, {"t929_neo_cortex_city", 400},
    {"t905_custom_map", 493},
};
#define TRACK_COUNT ((int)(sizeof TRACKS / sizeof *TRACKS))

static struct world {
    char zone[64];                      /* "t132_tiger_temple" */
    char *piece;                        /* its ObjectProcessChunk (0: the race's own track, or none) */
    float at[3];                        /* where it is */
    float low[2], high[2];              /* its road's extent, at its own place */
    int road_points;
    int placed;
    void *files;                        /* its map file, when it was placed; one of its objects and one of its entities, */
    float *mark_of, mark[3], entry_mark[3];                 /* where they were put: "Retry" finds them there already */
    float kill;                         /* below this height a kart falls out */
    void *visual;                       /* CWorldVisualData: sky, light, fog */
    char *line;                         /* its finish line's transition */
    void *pace;                         /* the name of its file of how the others drive it */
    int sections;
    void **entities;                    /* its map's entities (not for the race's own track) */
    int entity_count;
    float *corners;                     /* its minimap script's two corners of the world */
    char map[64];                       /* its minimap: the event that sets it up (0: not seen yet) */
    char *picture;                      /* its picture's texture, as it is drawn (0: none) */
    void **songs;                       /* handles: its music (+0x50 of its world's data), and its last lap's (+0x98) */
} worlds[WORLDS];
static int count;                       /* tracks in this race, 0: a normal race */
static int shown, shown_ready;          /* the track whose sky is on; the race has begun to be shown */
static int left;                        /* the track the player was on before, still there for a moment, -1 none */
static float left_until;
static void *statics_of;                /* the chunk whose body is being made */
static void *song_on;                   /* the last song asked for */
static float song_due;                  /* the race clock by which the game asks for the last lap's song itself, 0 none */
static char *level_now;

#define LINES 512
static struct { void *line; int world; } lines[LINES];     /* every transition of the race, and its track */
static int line_count;
static void *pace_files[WORLDS];       /* how the others drive the added tracks (below, read_paces) */

static struct { char *racer; int from, to; } moves[8];
static int moving;

#define PORTAL_TRACK "t255_hyper_spaceway"
#define TEXTURE 32                      /* the GPU's description of a texture (T#), what a texture as it is drawn begins with */
#define PORTAL_NEAR 3000.0f             /* a track's portal opens when the player is far from it, or on the way back to it */
#define PORTAL_FAR 12000.0f
#define PORTAL_AGAIN 5000.0f
#define PORTAL_HEARD 32000.0f           /* its sound's reach; at PORTAL_HALF it is half as loud as at the portal */
#define PORTAL_HALF 3200.0f
#define PORTAL_LOUD 1.8f
static float flash_before = 0.12f, flash_speed = 1.8f;
#define PORTAL_BEFORE flash_before              /* seconds before the line: what the screen shows is at its brightest going through */
#define PORTAL_AFTER 1.4f               /* seconds: the sound's end, on the other side */
enum { TUNNEL, RING, SWIRL, PICTURE, SHOWN, CROSSING = SHOWN, EFFECTS };
static const char *const EFFECT_FILES[EFFECTS] = {"cr3_hub_portal_vortextunnel", "c3_intro_portal", "ctr_t255_portal_dest_01",
                                                 "ctr_t255_portal_dest_02", "ctr_t255_portal_driver_warp"};
static struct {
    char *piece;                        /* the piece that loads its files (0: a track of the race has them) */
    char *pictures;                     /* the piece that loads the tracks' pictures */
    int asked;                          /* so many times: the game asks for ever for what it cannot load */
    int has_picture;                    /* every track has its picture, and there is what shows it */
    char *screens[4], own[4][TEXTURE]; /* the textures of what is seen in it, and what they were */
    int screen_count;
    void *effects[EFFECTS];
    void *shown[SHOWN];                 /* handles */
    int at, lap;                        /* the track whose line has it now, -1 none */
    float place[3], after, clock, farthest;
    float gain, speed;
    float ahead;                        /* the line, this far ahead of the player a moment ago */
    float distance;                       /* the portal, this far: the line goes on at both sides of the road, and a bend before it can run along it */
    int flashed;                        /* what the crossing looks like has started */
    int looked;                         /* for its effects, in this race */
} portal;
/* The nearer the portal, the more the screen bends around it, as through a lens, and it throbs; on the other side it
 * springs back. The game has the lens, for a pair of binoculars it never shows: its last pass over the picture
 * (0xb173e0 and 0xb17b50, one per kind of picture) fills a CBinocularEyeBundle each frame: +0x18 on, +0x20 the size (two)
 * and the centre (two) in parts of the picture, +0x30 three numbers: at r from the centre, in sizes, the picture shows
 * what is at r * (a + b r^2 + c r^4). What falls out of the picture is blue: it never may.
 * At last the picture is also swallowed, winding around the portal, and on the other side it unwinds: a fourth number,
 * which the game does not use, turns it by d * (1 - r^2)^2. That is in the translated shader (the port's own), and what
 * falls out of the picture is then its mirror image. Without it there is only the lens. */
#define BEND_FROM 5200.0f
#define ROAD_HALF 2600.0f               /* from the middle of the line: no racer goes over it further (2190 seen) */
#define BEND_AFTER bend_out
#define TWIST_BEFORE 0.45f              /* seconds before the line, however fast */
static float bend_out = 0.3f;           /* seconds: the road is to be seen at once on the other side */
static float bend_most = 0.5f, bend_view = 0.62f;                  /* at the portal; the tangent of half the view's height */
static float twist_most = 0.9f;         /* at the portal, in its middle: radians */
static struct { int on; float lens[4], curve[4]; } bend;
static float bend_time, bend_after;
/* the tunnel's, the ring's, the swirl's and the picture's size, how high, and turn */
static float look[SHOWN][3] = {{1.55f, 430, 0}, {40, 430, 90}, {0, 430, -90}, {1.05f, 430, -90}};
static float picture_size[3] = {1, 0.5f, 1};                        /* the bowl it is on: wide, deep (flat, it looked like a poster), high */
#define PICTURE_LEAN (-7.3f)            /* degrees: it is not straight on its bowl */
#define PICTURE_MODEL "models:\\VFX\\CTR\\t255_portal_destination.igb"
#define PICTURES "juicedomain_onlinemenus"
/* The scene (0x34aec0 adds a model to it) has a list of its models: +0x10 how many, +0x20 the list, 0x48 bytes each,
 * the model first. A model with anything in its byte +0x20 is not drawn; the game uses 2 and 8 there. */
#define NOT_HERE 0x40
#define MODELS 65536                    /* a power of two */
static struct {
    char *scene;                        /* the one with most models: the race's */
    int count, seen;                    /* seen: looked at the tracks' entities, 1 when loaded, 2 when racing */
    struct { char *model; int world; } of[MODELS];
} models;

static struct { int world, next, done, on; char *models[64]; } warm;            /* the next track's models, drawn one frame each (warm_up) */

#define PAUSED 8192                     /* a power of two */
#define CATCH_UP 15                     /* frames of a second each */
static struct { char *effect; void *kind; float speed; int left; } paused[PAUSED];      /* the other tracks' effects */

#define MAP_ICONS 16
static struct {                         /* the minimap on screen, and its state before the first set-up, which adds to it */
    char *behavior, *place;
    float turn, mirror, icon_turn[MAP_ICONS], icon_mirror[MAP_ICONS];
} map;

/* ---- the game's objects ---- */
static void *meta_of(void *object) { return (*(void *(ABI ***)(void *))object)[0](object); }

static int is_a(void *object, int meta_at) {
    void *want = rr_ptr((size_t)meta_at), *meta = object ? meta_of(object) : 0;
    for (int i = 0; want && meta && i < 32; i++, meta = RR_AT(meta, 0x40, void *))
        if (meta == want) return 1;
    return 0;
}

/* Every object of a loaded map file, and of the map files in it */
static void each_object(char *dir, void (*f)(void *object, struct world *w), struct world *w, int depth) {
    if (!dir || depth > 8 || RR_AT(dir, 0x28, int32_t) != 2) return;
    const int n = RR_AT(dir, 0x78, int32_t);
    char **files = RR_AT(dir, 0x88, char **), *table = RR_AT(dir, 0x68, char *);
    const char **kinds = table ? RR_AT(table, 0x38, const char **) : 0;
    for (int i = 0; files && kinds && i < n; i++) {
        if (!files[i] || !kinds[2 * i]) continue;
        if (!strcmp(kinds[2 * i], "igx_entities")) {
            void *list = RR_AT(files[i], 0x28, void *);
            for (int k = 0; k < rr_count(list); k++)
                if (rr_item(list, k)) f(rr_item(list, k), w);
        } else if (!strcmp(kinds[2 * i], "pkg")) each_object(files[i], f, w, depth + 1);
    }
}

static void read_road(void *points, struct world *w) {
    for (int i = 0; i < rr_count(points); i++) {
        void *point = rr_handle_object(&RR_AT(points, 0x20, void **)[i]);
        if (!point || !is_a(point, D_ENTITY)) continue;
        for (int k = 0; k < 2; k++) {
            const float v = RR_AT(point, 0x20 + 4 * k, float);
            if (!w->road_points || v < w->low[k]) w->low[k] = v;
            if (!w->road_points || v > w->high[k]) w->high[k] = v;
        }
        w->road_points++;
    }
}

static void read_world(void *object, struct world *w) {
    if (meta_of(object) == rr_ptr(D_WORLD_VISUAL) && !w->visual) w->visual = object;
    if (!is_a(object, D_ENTITY)) return;
    char *data = RR_AT(object, 0x40, char *), *parts = data ? RR_AT(data, 0x10, char *) : 0;
    if (data && meta_of(object) == rr_ptr(D_WORLD_ENTITY)) {
        w->kill = RR_AT(data, 0x40, float);
        w->songs = &RR_AT(data, 0x50, void *);
    }
    const int n = parts ? (int)((RR_AT(parts, 0x10, uint32_t) & 0x7ffffff) / 8) : 0;
    char **values = parts ? RR_AT(parts, 0x18, char **) : 0;
    const char **names = parts ? RR_AT(parts, 0x28, const char **) : 0;
    for (int i = 0; values && names && i < n; i++)
        if (!values[i] || !names[i]) continue;
        else if (strstr(names[i], "CWorldRaceSystemComponentData")) w->pace = RR_AT(values[i], 0x18, void *);
        else if (strstr(names[i], "Octane_MinimapData")) w->corners = (float *)(RR_AT(values[i], 0x10, char *) + 0xc);
        else if (strstr(names[i], "CRaceTrackSplineComponentData")) read_road(RR_AT(values[i], 0x28, void *), w);   /* _respawnPoints */
}

static int moved_objects, moved_cameras;
static void add(float *v, struct world *w) {
    for (int k = 0; k < 3; k++) v[k] += w->at[k];
    w->mark_of = v, memcpy(w->mark, v, sizeof w->mark);
    moved_objects++;
}

/* A track hides the parts of it that are not seen from where the kart is: boxes (COcclusionBox), which a trigger shows, take
 * the things whose middle is in them (0xade1c0: the box, the thing, the piece it is in) as either is loaded, whatever track
 * it is of. A box of another track took the road of the race's own one and it was never shown: karts on the sky
 * (Hot Air Skyway, Barranco Wumpa; 2026-12-26). Here each box takes what is of its own track only */
static struct { const char *box; int world; } boxes[4096];
static int box_count, box_others;
static void ABI box_takes(char *box, void *entity, void *chunk) {
    if (count > 1) {
        int of = 0, thing = 0;
        for (int i = 0; i < box_count; i++) if (boxes[i].box == box) { of = boxes[i].world; break; }
        for (int i = 1; i < count; i++) if (worlds[i].piece && RR_AT(worlds[i].piece, 0x58, void *) == chunk) thing = i;
        if (of != thing) { box_others++; return; }
    }
    game.box_takes(box, entity, chunk);
}

/* what is not an entity and has a place of its own */
static void move_object(void *object, struct world *w) {
    if (is_a(object, D_WAYPOINT)) add(&RR_AT(object, 0x10, float), w);
    else if (is_a(object, D_CAMERA_BASE)) {
        /* Its place now (+0x100) is a copy the game takes as the camera is loaded (0xc430b0). Android Alley's train looks
         * for the nearest of its 42 cameras by it: it was always the same one, of the empty end of the track */
        float *now = &RR_AT(object, 0x100, float);
        if (!memcmp(now, &RR_AT(object, 0xc, float), 3 * sizeof *now)) add(now, w), moved_cameras++;
        add(&RR_AT(object, 0xc, float), w);
    }
    else if (is_a(object, D_TRIGGER)) add(&RR_AT(object, 0x1c, float), w);
    else if (is_a(object, D_BOX)) {
        if (box_count < (int)(sizeof boxes / sizeof *boxes)) boxes[box_count].box = object, boxes[box_count++].world = (int)(w - worlds);
        add(&RR_AT(object, 0x68, float), w);
        RR_AT(object, 0xa8, uint8_t) = 1;       /* _inverseMatrixDirty */
    }
}

static void push(void *list, void *object) {
    const int n = rr_count(list);
    if (n >= RR_AT(list, 0x10, int32_t)) game.set_count(list, n + 1, 8);
    else RR_AT(list, 0xc, int32_t) = n + 1;
    RR_AT(list, 0x20, void **)[n] = object;
}

static const char *zone_of(const char *level) {
    const char *slash = level ? strrchr(level, '/') : 0;
    return slash ? slash + 1 : level;
}

/* ---- loading ---- */
/* A piece of the level: another package (a map's or not), loaded, spawned and started by the game */
/* The pieces added here. "Retry" starts the same level again with all of it still loaded, these pieces too: the same
 * tracks are raced again, and what was moved in their files is where it was put. */
static struct { char *piece, path[200]; } added[WORLDS + 2];
static int added_count;

/* "Retry": the game stops the level's main piece (+0x68 = 4: loaded, nothing of it running), waits for it (0xad5330, every
 * frame) and starts it again. The added ones too. */
static void ABI restart(void *level) {
    game.restart(level);
    void *pieces = RR_AT(level, 0xa0, void *);
    for (int i = 0; count && pieces && i < rr_count(pieces); i++)
        for (int k = 0; k < added_count; k++)
            if (rr_item(pieces, i) == added[k].piece && RR_AT(added[k].piece, 0x64, int32_t) > 4) RR_AT(added[k].piece, 0x68, int32_t) = 4;
}

static void ABI restarting(void *level) {
    void *pieces = RR_AT(level, 0xa0, void *);
    for (int i = 0; count && pieces && i < rr_count(pieces); i++) {
        char *piece = rr_item(pieces, i);
        if (RR_AT(piece, 0x68, int32_t) != 4 || RR_AT(piece, 0x64, int32_t) == 4) continue;
        game.run_pieces(level, 1, 1);
        return;
    }
    game.restarting(level);
}

/* All of them are still in the level: asked for again */
static int same_race(void *pieces) {
    void **items = RR_AT(pieces, 0x20, void **);
    int found = 0;
    for (int k = 0; k < added_count; k++)
        for (int i = 0; i < rr_count(pieces); i++) {
            const char *path = items[i] == added[k].piece ? RR_AT(items[i], 0x70, const char *) : 0;
            if (!path || strcmp(path, added[k].path)) continue;
            printf("Crossworld: %s is still here: state %d, wanted %d, files %p, %d entities\n", path, RR_AT(items[i], 0x64, int32_t),
                   RR_AT(items[i], 0x68, int32_t), RR_AT(items[i], 0x58, void *), RR_AT(items[i], 0x28, int32_t));
            found++;
            break;
        }
    if (!found || found < added_count) { added_count = 0; return 0; }
    for (int k = 0; k < added_count; k++) RR_AT(added[k].piece, 0x68, int32_t) = 7;
    return 1;
}

/* The tracks' archives, for the threads that decode the next ones while the game loads one */
static void decode_ahead(void) {
    static char paths[WORLDS][1024];
    const char *list[WORLDS];
    for (int i = 0; i < count; i++) {
        char guest[128];
        snprintf(guest, sizeof guest, "/app0/archives/%s.pak", worlds[i].zone);
        for (char *p = guest; *p; p++) *p = (char)tolower((unsigned char)*p);
        if (runtime_file_translate(guest, paths[i], sizeof paths[i])) paths[i][0] = 0;
        list[i] = paths[i];
    }
    runtime_lzma_ahead(list, count);
}

static char *add_piece(void *pieces, const char *folder, const char *name) {
    char path[200], *piece = game.new_piece(0);
    if (!piece) return 0;
    snprintf(path, sizeof path, "generated/%s/%s", folder, name);
    if (added_count < (int)(sizeof added / sizeof *added)) {
        added[added_count].piece = piece;
        memcpy(added[added_count++].path, path, sizeof path);
    }
    RR_AT(piece, 0x70, char *) = game.string(rr_ptr(D_STRINGS), path);
    RR_AT(piece, 0x64, int32_t) = 0;                                /* now: not loaded */
    RR_AT(piece, 0x68, int32_t) = 7;                                /* wanted: running */
    push(pieces, piece);
    return piece;
}

static unsigned random_below(unsigned n) {
    static uint64_t state;
    if (!state) {
        struct timespec now = {0};
        timespec_get(&now, TIME_UTC);
        state = ((uint64_t)now.tv_sec << 30 ^ (uint64_t)now.tv_nsec ^ (uintptr_t)&now) | 1;
    }
    state ^= state >> 12, state ^= state << 25, state ^= state >> 27;
    return (unsigned)((state * 2685821657736338717u >> 32) % n);
}

/* BB_CROSSWORLD=random: the race's other tracks, none twice, none of those of the last races while there are others, and
 * all of them small enough for the level's memory. As many as the race has laps */
static int track_number(const char *name) {
    for (int i = 0; i < TRACK_COUNT; i++)
        if (!strcasecmp(TRACKS[i].name, name)) return i;
    return -1;
}

/* The tracks made from Crash Cove whose song and noises of the place kept its files' names: with two of them in a race
 * only one's are heard. Never two in a race either */
static const char *const SAME_SONG[] = {"t111_crash_cove", "t906_custom_map", "t905_custom_map"};
static int same_song(int track) {
    for (size_t i = 0; track >= 0 && i < sizeof SAME_SONG / sizeof *SAME_SONG; i++)
        if (!strcmp(TRACKS[track].name, SAME_SONG[i])) return 1;
    return 0;
}
static int not_together(int track, int other) {
    return track >= 0 && other >= 0 && track != other && same_song(track) && same_song(other);
}

static int level_memory(int of_all);
static char *effects_of;
static void let_grow(char *manager);
static int tests_list;                  /* BB_CROSSWORLD=a list: every race */
static int tracks_wanted(void) {
    const char *settings = rr_ptr(RR_D_RACE_SETTINGS);
    const int laps = settings ? RR_AT(settings, 0xc, int32_t) : 0;
    return laps < 2 ? 1 : laps < WORLDS ? laps : WORLDS;
}

/* The least room `n` of these tracks take */
static int smallest(const int *can, int count_of, int n, int but) {
    int size[TRACK_COUNT], many = 0, all = 0;
    for (int i = 0; i < count_of; i++) {
        if (can[i] == but) continue;
        int at = many++;
        for (; at > 0 && size[at - 1] > TRACKS[can[i]].size; at--) size[at] = size[at - 1];
        size[at] = TRACKS[can[i]].size;
    }
    for (int i = 0; i < n && i < many; i++) all += size[i];
    return many < n ? 1 << 20 : all;
}

static void draw(const char *zone, void *zones, int room) {
    static int raced[TRACK_COUNT], races;                           /* the number of the race each was last in */
    const int own = track_number(zone), wanted = tracks_wanted();
    races++;
    const int loaded = level_memory(0);                             /* the race's own is there already: any track, a player's too */
    room -= own >= 0 && TRACKS[own].size > loaded ? TRACKS[own].size : loaded;
    printf("Crossworld: %s takes %d MiB, there is room for %d more\n", zone, loaded, room);
    if (own >= 0) raced[own] = races;
    drawn_count = 0;
    int have[TRACK_COUNT], some = 0;                                /* the installed ones, not drawn yet, shuffled */
    for (int i = 0; i < TRACK_COUNT; i++) {
        char path[200];
        snprintf(path, sizeof path, "octane/%s/%s", TRACKS[i].name, TRACKS[i].name);
        if (i == own || not_together(i, own) || !game.zone_by_name(zones, path)) continue;
        const int at = (int)random_below((unsigned)++some);
        have[some - 1] = have[at], have[at] = i;
    }
    for (int more = wanted - 1; more > 0; more--) {
        int can[TRACK_COUNT], n = 0;                                /* those that leave room for the rest, the longest not raced first */
        for (int i = 0; i < some; i++) {
            if (TRACKS[have[i]].size + smallest(have, some, more - 1, have[i]) > room) continue;
            int at = n++;
            for (; at > 0 && raced[can[at - 1]] > raced[have[i]]; at--) can[at] = can[at - 1];
            can[at] = have[i];
        }
        if (!n) continue;                                           /* no room for so many: fewer, and they come round again */
        const int pick = can[random_below((unsigned)(n + 1) / 2)];
        raced[pick] = races, room -= TRACKS[pick].size;
        for (int i = 0; i < some; i++)
            if (have[i] == pick || not_together(have[i], pick)) have[i--] = have[--some];
        snprintf(drawn[drawn_count++], sizeof *drawn, "%s", TRACKS[pick].name);
        printf("Crossworld: drawn: %s (one of %d, %d MiB left)\n", TRACKS[pick].name, n, room);
    }
}

/* ---- the draw of a room ----
 * The deck: a letter that tells this table from another version's, then a letter per track, in the host's order: the
 * race's tracks are the first ones of it that fit. Every PC has to get the same: only the table's numbers are used, and
 * the laps. */
#define DECK_LETTERS "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"
#define ROOM_MEMORY 3636                /* MiB for the tracks of a race (level_memory(1), less 100) */
#define UNKNOWN_TRACK 900               /* a race's own track that is not in the table */
_Static_assert(TRACK_COUNT < 62, "a letter each");
static pthread_mutex_t deck_lock = PTHREAD_MUTEX_INITIALIZER;
static char deck_now[TRACK_COUNT + 2];

static char table_letter(void) {
    uint32_t hash = 2166136261u;
    for (int i = 0; i < TRACK_COUNT; i++) {
        for (const char *p = TRACKS[i].name; *p; p++) hash = (hash ^ (unsigned char)*p) * 16777619u;
        hash = (hash ^ (uint32_t)TRACKS[i].size) * 16777619u;
    }
    return DECK_LETTERS[hash % 62];
}

static int has_track(int track) {
    char path[200];
    void *zones = rr_ptr(RR_D_ZONE_SYSTEM);
    snprintf(path, sizeof path, "octane/%s/%s", TRACKS[track].name, TRACKS[track].name);
    return zones && game.zone_by_name(zones, path);
}

int runtime_crossworld_deck_set(const char *deck) {
    char seen[TRACK_COUNT] = {0};
    int n = 0, good = deck && deck[0] == table_letter();
    for (const char *p = deck ? deck + 1 : ""; good && *p; p++, n++) {
        const char *at = strchr(DECK_LETTERS, *p);
        good = at && at - DECK_LETTERS < TRACK_COUNT && !seen[at - DECK_LETTERS];
        if (good) seen[at - DECK_LETTERS] = 1;
    }
    good = good && n >= 1 && n <= TRACK_COUNT;
    pthread_mutex_lock(&deck_lock);
    snprintf(deck_now, sizeof deck_now, "%s", good ? deck : "");
    pthread_mutex_unlock(&deck_lock);
    if (!good) printf("Crossworld: the room's tracks are not of this version: %s\n", deck ? deck : "none");
    return good;
}

static int last_raced[TRACK_COUNT], raced_races;

/* The host's: its tracks shuffled, those of the last races at the end. The race's own track is not known yet: from_deck
 * leaves out what cannot be with it */
void runtime_crossworld_draw(char *deck, size_t size) {
    int order[TRACK_COUNT], n = 0;
    if (size) deck[0] = 0;
    if (!installed || size < TRACK_COUNT + 2) return;
    for (int i = 0; i < TRACK_COUNT; i++) {
        if (!has_track(i)) continue;
        const int at = (int)random_below((unsigned)++n);
        order[n - 1] = order[at], order[at] = i;
    }
    for (int pass = 1; pass < n; pass++) {                          /* not raced in the last three races: first, as shuffled */
        const int track = order[pass], old = last_raced[track] && raced_races - last_raced[track] < 3 ? last_raced[track] : 0;
        int at = pass;
        for (; at > 0 && old < (last_raced[order[at - 1]] && raced_races - last_raced[order[at - 1]] < 3 ? last_raced[order[at - 1]] : 0); at--) order[at] = order[at - 1];
        order[at] = track;
    }
    deck[0] = table_letter();
    for (int i = 0; i < n; i++) deck[i + 1] = DECK_LETTERS[order[i]];
    deck[n + 1] = 0;
}

/* The race's other tracks into `out`, from the deck; how many. `took`: the MiB of them all, the race's own too */
static int from_deck(const char *zone, int wanted, int *out, int *took) {
    char deck[TRACK_COUNT + 2];
    pthread_mutex_lock(&deck_lock);
    memcpy(deck, deck_now, sizeof deck);
    pthread_mutex_unlock(&deck_lock);
    const int own = track_number(zone);
    int have[TRACK_COUNT], some = 0, n = 0, room = ROOM_MEMORY - (own < 0 ? UNKNOWN_TRACK : TRACKS[own].size);
    for (const char *p = deck[0] ? deck + 1 : ""; *p; p++) {
        const int track = (int)(strchr(DECK_LETTERS, *p) - DECK_LETTERS);
        if (track != own && !not_together(track, own)) have[some++] = track;
    }
    for (int more = wanted - 1; more > 0; more--)
        for (int i = 0; i < some; i++) {
            const int track = have[i];
            if (TRACKS[track].size + smallest(have, some, more - 1, track) > room) continue;
            out[n++] = track, room -= TRACKS[track].size;
            int left_of = 0;
            for (int k = 0; k < some; k++)
                if (have[k] != track && !not_together(have[k], track)) have[left_of++] = have[k];
            some = left_of;
            break;
        }
    if (took) *took = ROOM_MEMORY - room;
    return n;
}

static void draw_room(const char *zone) {
    int tracks[WORLDS], took;
    const int n = from_deck(zone, tracks_wanted(), tracks, &took), own = track_number(zone);
    drawn_count = 0, raced_races++;
    if (own >= 0) last_raced[own] = raced_races;
    printf("Crossworld: the room's race: %s", zone);
    for (int i = 0; i < n; i++) {
        last_raced[tracks[i]] = raced_races;
        snprintf(drawn[drawn_count++], sizeof *drawn, "%s", TRACKS[tracks[i]].name);
        printf(", %s", TRACKS[tracks[i]].name);
    }
    printf(" (%d MiB)\n", took);
}

/* Before that race loads, on the game's thread */
const char *runtime_crossworld_race_trouble(const char *map) {
    if (!__atomic_load_n(&mode_enabled, __ATOMIC_ACQUIRE)) return 0;
    if (!installed) return "Warped is not available on this PC.";
    if (tracks_wanted() < 2) return 0;      /* one lap: its own track, as any race */
    int tracks[WORLDS], took = 0, missing = 0;
    const char *zone = zone_of(map);
    const int n = zone ? from_deck(zone, tracks_wanted(), tracks, &took) : 0;
    if (n < 1) return "Cannot synchronize the host's race mode. Return to the lobby and retry.";
    for (int i = 0; i < n; i++)
        if (!has_track(tracks[i])) printf("Crossworld: this PC does not have %s\n", TRACKS[tracks[i]].name), missing++;
    if (missing) return "This Warped race has tracks that you do not have. Update OCTR and retry.";
    if (runtime_online_mode_local_players() > 1) return "Warped is for one player per PC.";
#ifdef _WIN32
    const int need = took + 40 - (940 + (int)(RUNTIME_MEMORY_LEVEL_EXTRA >> 20) - 20);         /* less what every level has */
    const int there = need > 0 ? (int)(runtime_memory_spare((uint64_t)need << 20) >> 20) : need;
    if (there < need) {
        printf("Crossworld: this PC has %d of the %d MiB more for the tracks\n", there, need);
        return "Not enough memory for a Warped race. Close other programs or choose fewer laps.";
    }
#endif
    return 0;
}

void runtime_crossworld_mode_set(int on) { __atomic_store_n(&mode_enabled, !!on, __ATOMIC_RELEASE); }
int runtime_crossworld_mode_enabled(void) { return __atomic_load_n(&mode_enabled, __ATOMIC_ACQUIRE); }
int runtime_crossworld_available(void) { return installed && RUNTIME_MEMORY_TRACKS != 0; }
int runtime_crossworld_racing(void) { return count > 1; }
void runtime_crossworld_map_loading(int private_race) { mode_race = installed && private_race && runtime_crossworld_mode_enabled(); }

/* ---- Local Arcade ----
 * The menus' scripts choose the next race's mode with setNextRaceMode_VSC (0x1195760, whose end is a jump to 0xfdeb70
 * with the game and the mode: that jump comes here). The button of Crossworld
 * (scripts/arcade_crossworld.py) gives ARCADE_MODE, which the game does not have: for it the race is a single race. The
 * choice stays for the races after it ("Change Track", "Retry") until a menu chooses a mode again. */
enum { ARCADE_MODE = 101, SINGLE_RACE = 1, CLIENT_ARCADE = 8 };
#define NEXT_MODE 0xd40                 /* in [RR_D_GAME]: the next race's mode; 0x144 in the client: 8 Arcade, 16 online */
#define D_CLIENT 0x2ab3cd8
static int arcade_chosen;               /* the game's thread */
static void (ABI *set_next_mode)(void *game, int mode);

static void ABI choose_mode(void *game_object, int mode) {
    arcade_chosen = mode == ARCADE_MODE;
    set_next_mode(game_object, arcade_chosen ? SINGLE_RACE : mode);
}

/* The level that begins is a race of it. A replay is a single race too, of one track: not that one */
static int arcade_race(void) {
    char *g = rr_ptr(RR_D_GAME), *client = rr_ptr(D_CLIENT);
    if (!arcade_chosen || !installed || !g || !client || RR_AT(client, 0x144, int32_t) != CLIENT_ARCADE ||
        RR_AT(g, NEXT_MODE, int32_t) != SINGLE_RACE || runtime_replay_playing()) return 0;
    const int players = runtime_online_mode_local_players();
    if (players > 1) printf("Crossworld: %d players on this PC, a single race\n", players);
    return players < 2;
}

/* "Retry" (0x1046880) starts the level that is there again, its karts back on the grid: with other tracks in it the first one
 * was left without its ground and everybody fell for ever (the user, 2026-12-26). The game has another way, to load the map
 * again (its variable QuickRetry at 0): this does the same where it asks for the level, and the tracks are drawn again too. */
#define D_TO_LOAD 0x2ac9448             /* +0x3a: a map has been asked for */
static void *(ABI *level_there)(void *levels);
static void (ABI *load_named)(const char *map, int why);

static void *ABI retry_level(void *levels) {
    char *client = rr_ptr(D_CLIENT), *to_load = rr_ptr(D_TO_LOAD), *request = level_now ? RR_AT(level_now, 0x30, char *) : 0;
    const char *map = client ? RR_AT(client, 0xc0, const char *) : 0;
    if (!map || !*map) map = request ? RR_AT(request, 0x10, const char *) : 0;
    if (count < 2 || !to_load || !map) return level_there(levels);
    printf("Crossworld: Retry: %s is loaded again, with other tracks\n", map);
    fflush(stdout);
    load_named(map, 9);
    RR_AT(to_load, 0x3a, uint8_t) = 1;
    return 0;
}

/* The drawn tracks' memory, asked for before they load: a computer without so much races fewer, which come round again */
static void make_room(int loaded) {
#ifdef _WIN32
    const int usual = 940 + (int)(RUNTIME_MEMORY_LEVEL_EXTRA >> 20) - 20;      /* what every level has */
    for (;; drawn_count--) {
        int need = loaded + 40 - usual;
        for (int i = 0; i < drawn_count; i++) need += track_number(drawn[i]) < 0 ? 600 : TRACKS[track_number(drawn[i])].size;
        if (need <= 0 || drawn_count < 2) return;
        const int there = (int)(runtime_memory_spare((uint64_t)need << 20) >> 20);
        if (there >= need) return;
        printf("Crossworld: this computer has %d of the %d MiB more for the tracks: one track fewer\n", there, need);
    }
#else
    (void)loaded;
#endif
}

/* How much of the level's memory (its pool "GlobalChunk") is taken, MiB */
static int level_memory(int of_all) {
    char *pool = level_now ? RR_AT(level_now, 0xb0, char *) : 0;
    return pool ? (int)(RR_AT(pool, of_all ? 0x28 : 0x70, uint64_t) >> 20) : 0;
}

/* The game's memory by pools: number, MiB taken of how many (and the most there were) */
static void pools_told(const char *when) {
    char *manager = rr_ptr(0x2af1fa8), *table = manager ? RR_AT(manager, 0x38, char *) : 0, *there = table ? RR_AT(table, 0x28, char *) : 0;
    char **pools = table ? RR_AT(table, 0x20, char **) : 0;
    if (!lab_level[0] || !there || !pools) return;
    printf("Crossworld lab: memory, %s:", when);
    for (int i = 0; i < RR_AT(there, 0xc, int32_t); i++) {
        char *pool = pools[i];
        if (!pool || !runtime_memory_is_mapped((uintptr_t)pool, 0x80)) continue;
        const uint64_t size = RR_AT(pool, 0x28, uint64_t), used = RR_AT(pool, 0x70, uint64_t);
        if (used >> 20 >= 2 || !i) printf(" %d:%.1f/%.1f(%.1f)", i, (double)used / 1048576, (double)size / 1048576, (double)RR_AT(pool, 0x78, uint64_t) / 1048576);
    }
    printf("\n");
    fflush(stdout);
}

/* The game's texts, each kept once (igStringPool: +0xc how many, +0x10 the lists, +0x18 how many lists, +0x24 its lock,
 * +0x38 the memory they are in; a text: +0 the next one, +8 its users, +0x10 the letters). The memory was too small for
 * several races of seven tracks (runtime_memory_pools.c). BB_CROSSWORLD_TEXTS=folder: all of them in a file (tests) */
static void texts_told(const char *when) {
    char *texts = rr_ptr(D_STRINGS), *pool = texts ? RR_AT(texts, 0x38, char *) : 0;
    if (!pool || !runtime_memory_is_mapped((uintptr_t)pool, 0x80)) return;
    printf("Crossworld: the game's texts, %s: %u, %.1f of %.1f MiB\n", when, RR_AT(texts, 0xc, uint32_t), (double)RR_AT(pool, 0x70, uint64_t) / 1048576,
           (double)RR_AT(pool, 0x28, uint64_t) / 1048576);
    const char *folder = getenv("BB_CROSSWORLD_TEXTS");
    if (!folder || !*folder || !lab_level[0]) return;
    static int n;
    char path[600];
    snprintf(path, sizeof path, "%s/%02d-%s.txt", folder, n++, when);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    int free_now = 0;
    while (!__atomic_compare_exchange_n(&RR_AT(texts, 0x24, int32_t), &free_now, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) free_now = 0;
    char **lists = RR_AT(texts, 0x10, char **);
    for (uint32_t i = 0; i < RR_AT(texts, 0x18, uint32_t); i++)
        for (char *t = lists[i]; t; t = RR_AT(t, 0, char *)) fprintf(f, "%d\t%s\n", RR_AT(t, 8, int32_t), t + 0x10);
    __atomic_fetch_sub(&RR_AT(texts, 0x24, int32_t), 1, __ATOMIC_ACQ_REL);
    fclose(f);
}

/* Until the next level is there: the ones of the race that was left */
int runtime_crossworld_tracks(void) { return count; }

static int seen_races;                  /* levels begun: a number for each race */

static void ABI level_loaded(char *level) {
    game.level_loaded(level);
    printf("Crossworld: a level begins, %p\n", (void *)level);
    pools_told("a level begins");
    texts_told("a level begins");
    seen_races++;
    box_others = 0;
    level_now = level, song_due = 0, shown_ready = 0, left = -1;
    const int last = count;
    count = moving = line_count = 0;
    models.count = models.seen = 0, models.scene = 0;
    warm.on = 0, warm.world = -1;
    song_on = 0;
    map.behavior = map.place = 0;
    struct world before[WORLDS];
    char *portal_piece = portal.piece, *pictures = portal.pictures;
    for (int i = 0; i < WORLDS; i++) free(worlds[i].entities);
    memcpy(before, worlds, sizeof before);
    memset(worlds, 0, sizeof worlds);
    const int screens = portal.has_picture && portal.at >= 0 ? portal.screen_count : 0;
    char *screen[4], own[4][TEXTURE];
    memcpy(screen, portal.screens, sizeof screen), memcpy(own, portal.own, sizeof own);
    memset(&portal, 0, sizeof portal);
    memset(paused, 0, sizeof paused);
    portal.at = -1;
    memset(pace_files, 0, sizeof pace_files);                       /* given back at the race's end (paces_end) */
    char *request = RR_AT(level, 0x30, char *), *main_piece = RR_AT(level, 0x98, char *);
    const char *name = request ? RR_AT(request, 0x10, const char *) : 0, *zone = zone_of(name);
    void *zones = rr_ptr(RR_D_ZONE_SYSTEM), *pieces = RR_AT(level, 0xa0, void *);
    const int room_race = mode_race && name && !strncmp(name, "octane/t", 8);
    if (!room_race && mode_race) mode_race = 0;                     /* back in the lobby */
    const int alone = !room_race && !drawn_count && !at_random && name && !strncmp(name, "octane/t", 8) && arcade_race();
    if (!(drawn_count || at_random || room_race || alone) || !name || strncmp(name, "octane/t", 8) || !zones || !pieces || !main_piece) return;
    const int again = last > 1 && !strcasecmp(before[0].zone, zone) && same_race(pieces);
    if (!again) added_count = box_count = 0;                   /* "Retry": the boxes are where they were put */
    if (!again && alone) {
        char deck[TRACK_COUNT + 2];
        runtime_crossworld_draw(deck, sizeof deck);
        runtime_crossworld_deck_set(deck);
        draw_room(zone), make_room(level_memory(0));
    } else if (!again && room_race) draw_room(zone);
    else if (!again && at_random) draw(zone, zones, level_memory(1) ? level_memory(1) - 100 : 1372), make_room(level_memory(0));
    snprintf(worlds[0].zone, sizeof worlds[0].zone, "%s", zone);
    each_object(RR_AT(main_piece, 0x58, char *), read_world, &worlds[0], 0);
    count = 1;
    for (int i = 1; again && i < last; i++) {
        struct world *w = &worlds[count++], *old = &before[i];
        memcpy(w->zone, old->zone, sizeof w->zone);
        w->piece = old->piece, w->files = old->files, w->mark_of = old->mark_of;
        memcpy(w->mark, old->mark, sizeof w->mark), memcpy(w->entry_mark, old->entry_mark, sizeof w->entry_mark);
        memcpy(w->at, old->at, sizeof w->at), memcpy(w->low, old->low, sizeof w->low), memcpy(w->high, old->high, sizeof w->high);
    }
    if (again) portal.piece = portal_piece, portal.pictures = pictures;
    for (int i = 0; again && i < screens; i++) memcpy(screen[i], own[i], TEXTURE);              /* "Retry" with a portal open */
    for (int i = 0; !again && i < drawn_count && count < tracks_wanted(); i++) {
        char path[200], folder[100];
        snprintf(path, sizeof path, "octane/%s/%s", drawn[i], drawn[i]);
        snprintf(folder, sizeof folder, "maps/octane/%s", drawn[i]);
        if (!strcasecmp(drawn[i], zone)) continue;                  /* the race's own */
        if (!game.zone_by_name(zones, path)) { printf("Crossworld: this game has no %s\n", path); continue; }
        char *piece = add_piece(pieces, folder, drawn[i]);
        if (!piece) continue;
        struct world *w = &worlds[count];
        snprintf(w->zone, sizeof w->zone, "%s", drawn[i]);
        w->piece = piece;
        count++;
    }
    if (count < 2) count = 0;
    if (count && effects_of) let_grow(effects_of);
    if ((room_race || alone) && !at_random && !tests_list) drawn_count = 0;    /* the next race is a normal one */
    int here = 0;
    for (int i = 0; i < count; i++) here |= !strcasecmp(worlds[i].zone, PORTAL_TRACK);
    if (!again && count && !here && game.zone_by_name(zones, "octane/" PORTAL_TRACK "/" PORTAL_TRACK)) portal.piece = add_piece(pieces, "maps/octane/" PORTAL_TRACK, PORTAL_TRACK);
    if (!again && count) portal.pictures = add_piece(pieces, "ui/domains", PICTURES);
    if (!again && count) decode_ahead();
    printf("Crossworld: %s, %d more tracks asked, %d pieces in the level\n", name, count ? count - 1 : 0, rr_count(pieces));
    fflush(stdout);
}

static int has(const char *text, const char *part) {
    const size_t n = strlen(part);
    for (; text && *text; text++)
        if (!strncasecmp(text, part, n)) return 1;
    return 0;
}

/* The menus' picture of a track is the file "...octane_ui_raceselect_bg_" PICTURE "`tga,101.igz" */
#define PICTURE_FILE "octane_ui_raceselect_bg_"
#define PICTURE_PATH "textures/guistandard_diffuse,textures@!ui!octane!raceselect!" PICTURE_FILE     /* the list has others in "background!" */
static const char *picture_of(const char *zone, char *name, size_t size) {
    static const char *const others[][2] = {
        {"t112_roos_tubes", "roostube"}, {"t151_ngin_labs", "nginlab"}, {"t154_oxide_station", "oxydestation"},
        {"t501_july_world_tour", "twilighttour"}, {"t502_back_in_time", "prehistoricplayground"}, {"t503_september_spyro", "spyrocircuit"},
        {"t504_october_spooky", "ninasnigthmare"}, {"t505_nitro_festival", "kongcircus"}, {"t506_luminous", "winter"},
        {"t906_custom_map", "t906custommap"}, {"t929_neo_cortex_city", "neocortexcity_custom"},
        {"t905_custom_map", "t905custommap"},
    };
    size_t n = 0;
    for (size_t i = 0; i < sizeof others / sizeof *others; i++)
        if (!strcasecmp(zone, others[i][0])) { snprintf(name, size, "%s", others[i][1]); return name; }
    for (const char *at = strchr(zone, '_'); at && *at && n + 1 < size; at++)
        if (*at != '_') name[n++] = *at;                            /* t132_tiger_temple: tigertemple */
    name[n] = 0;
    return name;
}

/* The menus' package loads the pictures of this race's tracks and nothing else. It lists the game's own: the names are
 * put over those of the first ones, for the players' own tracks' too. */
static int only_pictures(file_pair *files, int n) {
    int kept = 0;
    for (int i = 0; i < n && kept < count; i++) {
        if (!files[i][0] || !files[i][1] || strcmp(files[i][0], "texture") || !strstr(files[i][1], PICTURE_FILE)) continue;
        char name[64], path[300];
        snprintf(path, sizeof path, PICTURE_PATH "%s`tga,101.igz", picture_of(worlds[kept].zone, name, sizeof name));
        const char *kind = files[kept][0];
        files[kept][0] = files[i][0], files[i][0] = kind;
        files[i][1] = files[kept][1];
        files[kept++][1] = game.string(rr_ptr(D_STRINGS), path);
    }
    return kept;
}

/* The files the portal needs, of the 751 in its track's package */
static int of_portal(const char *kind, const char *file) {
    static const char *const kinds[] = {"effect", "model", "havokanimdb", "material_instances", "texture"};
    static const char *const parts[] = {"portal", "cm_vortex", "!misc!c3_", "basicshardsdebrissheet", "!common!g_",
                                        "default_{b,b,m}", "wipsysmoke_tileable", "ring_gradient", "beam_spots_nocore", "disto_twirl", "righttopcornerradial", "mm_sky", "elec_tile_contrast"};
    int yes = 0;
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++) yes |= !strcmp(kind, kinds[i]);
    for (size_t i = 0; yes && i < sizeof parts / sizeof *parts; i++)
        if (has(file, parts[i])) return 1;
    return 0;
}

/* A script ("vsc") makes a class with the file's name, and there can be only one of each name. The game's tracks have the
 * same files for the same names; a player's track made from one of them can have its own copies in another folder: the
 * second class of a name has no code, and the game stops at its first object. The track has to use the game's files
 * (sending it to the other's here is not enough). This only tells. */
static struct { char *file; const char *name; } scripts[512];
static int script_count;
static atomic_flag scripts_busy = ATOMIC_FLAG_INIT;
static void one_of_each_script(const char *of, file_pair *files, int n) {
    int added = 0;
    for (int i = 1; i < count; i++) added |= has(of, worlds[i].zone);
    while (atomic_flag_test_and_set(&scripts_busy)) { }
    if (!added) while (script_count) free(scripts[--script_count].file);
    for (int i = 0; files && i < n; i++) {
        if (!files[i][0] || !files[i][1] || strcmp(files[i][0], "vsc")) continue;
        const char *slash = strrchr(files[i][1], '/'), *name = slash ? slash + 1 : files[i][1];
        int k = 0;
        while (k < script_count && strcasecmp(scripts[k].name, name)) k++;
        if (k == script_count && k < 512 && (scripts[k].file = strdup(files[i][1]))) scripts[k].name = scripts[k].file + (name - files[i][1]), script_count++;
        else if (k < script_count && strcasecmp(scripts[k].file, files[i][1])) printf("Crossworld: two scripts of the same name: %s and %s\n", scripts[k].file, files[i][1]);
    }
    atomic_flag_clear(&scripts_busy);
    fflush(stdout);
}

/* The loader's thread has read a package: +0x68 its list (+0x28 how many, +0x38 {kind, file}) */
static char ABI package(void *loader, char **job) {
    const char done = game.package(loader, job);
    char *item = *job, *list = done && item ? RR_AT(item, 0x68, char *) : 0;
    const char *of = list ? RR_AT(item, 0x38, const char *) : 0;
    /* only the portal's own piece: a race that begins on its track, right after another race, is not cut down */
    const int portals = list && portal.piece && has(of, PORTAL_TRACK) && RR_AT(portal.piece, 0x58, char *) == item;
    if (of && has(of, "/maps/") && !portals) one_of_each_script(of, RR_AT(list, 0x38, file_pair *), RR_AT(list, 0x28, int32_t));
    const int pictures = list && portal.pictures && RR_AT(portal.pictures, 0x58, char *) == item;
    if (!list || !(pictures || portals)) return done;
    file_pair *files = RR_AT(list, 0x38, file_pair *);
    const int n = RR_AT(list, 0x28, int32_t);
    if (pictures && portal.asked++ > 2) {                           /* no memory for them, or one is missing: the race goes without */
        RR_AT(list, 0x28, int32_t) = 0;
        if (portal.asked == 4) puts("Crossworld: the tracks' pictures cannot be loaded: portals without them");
        return done;
    }
    int kept = files && pictures ? only_pictures(files, n) : 0;
    for (int i = 0; files && !pictures && i < n; i++) {
        if (!files[i][0] || !files[i][1] || !of_portal(files[i][0], files[i][1])) continue;
        for (int k = 0; k < 2; k++) {
            const char *other = files[kept][k];
            files[kept][k] = files[i][k], files[i][k] = other;
        }
        kept++;
    }
    RR_AT(list, 0x28, int32_t) = kept;
    printf("Crossworld: the portal: %d of the %d files of %s\n", kept, n, RR_AT(item, 0x38, const char *));
    fflush(stdout);
    return done;
}

/* ---- only the track the player is on is drawn ---- */
static int frame_number;
static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static unsigned first_slot(char *model) { return (unsigned)((uintptr_t)model >> 4) * 2654435761u >> 16 & (MODELS - 1); }

static unsigned slot_of(char *model) {
    unsigned i = first_slot(model);
    while (models.of[i].model && models.of[i].model != model) i = (i + 1) & (MODELS - 1);
    return i;
}

static void ABI add_model(char *scene, char *model) {
    if (count && !models.seen && (!models.scene || RR_AT(scene, 0x10, int32_t) > RR_AT(models.scene, 0x10, int32_t))) models.scene = scene;
    if (model) RR_AT(model, 0x20, uint8_t) &= (uint8_t)~NOT_HERE;           /* one used again */
    game.add_model(scene, model);
}

static int is_object(void *p) {         /* its first word points at the game's tables */
    if ((uintptr_t)p < 0x10000 || (uintptr_t)p & 7) return 0;
    const size_t table = (size_t)(RR_AT(p, 0, unsigned char *) - rr_game(0));
    return table >= 0x2400000 && table < 0x2c00000;
}

static void tag(void *holder, int world) {
    for (int i = 0; i < 2; i++) {
        if (!is_object(holder)) return;
        if (is_a(holder, D_MODEL)) break;
        holder = RR_AT(holder, 0x28, void *);
    }
    if (!is_object(holder) || !is_a(holder, D_MODEL) || models.count > MODELS * 3 / 4) return;
    const unsigned i = slot_of(holder);
    models.count += !models.of[i].model;
    models.of[i].model = holder, models.of[i].world = world;
}

/* What is on no list (fires' lights, what the scripts and the effects make, karts) goes by where it is */
static int world_at(const float *p) {
    int best = 0;
    float least = 0;
    for (int w = 0; w < count; w++) {
        const struct world *t = &worlds[w];
        const float x = p[0] - t->at[0], y = p[1] - t->at[1];
        const float dx = fmaxf(fmaxf(t->low[0] - x, x - t->high[0]), 0), dy = fmaxf(fmaxf(t->low[1] - y, y - t->high[1]), 0), away = dx * dx + dy * dy;
        if (!w || away < least) least = away, best = w;
    }
    return best;
}

/* A track's sky has things so far from its road (clouds) that they are nearer to another's: these are known by their place */
static struct { float place[3]; int world; } strays[4096];
static int stray_count;

/* Sony Stadium has its ground and signs twice, to be read the right way round in the mirror mode too: a script of the race's
 * own track takes the second away (the first, in that mode), and those of the added tracks do not run */
static int mirror_twin(int w, int entity) { return w > 0 && entity == 1 && !strcmp(worlds[w].zone, "t155_sony_stadium"); }

/* The models of the things in each track's map: what is not on the list (karts, effects) is always drawn */
static void tag_models(void) {
    memset(models.of, 0, sizeof models.of);
    models.count = stray_count = 0;
    for (int w = 0; w < count; w++)
        for (int i = 0; i < worlds[w].entity_count; i++) {
            char *entity = worlds[w].entities[i];
            const int of = mirror_twin(w, i) ? WORLDS : w;          /* of no track: never drawn */
            void *parts = entity ? RR_AT(entity, 0x18, void *) : 0;
            for (int k = 0; k < rr_count(parts); k++) {
                void *part = rr_item(parts, k);
                if (part && (is_a(part, D_STATIC_PART) || is_a(part, D_MODEL_PART))) tag(RR_AT(part, 0x28, void *), of);
            }
            const float *at = entity ? &RR_AT(entity, 0x20, float) : 0;
            if (at && at[0] != 0 && world_at(at) != w && stray_count < (int)(sizeof strays / sizeof *strays))
                memcpy(strays[stray_count].place, at, 3 * sizeof *at), strays[stray_count++].world = w;
            if (entity && is_a(entity, D_GAME_ENTITY)) tag(RR_AT(entity, 0xb0, void *), of);
        }
}

/* For now: how the models of each track are (Barranco had no scenery when it was the first track right after a race where it
 * was an added one): what is in the byte that hides them, how many have no size, and how many are far from their track */
static void models_told(const char *when) {
    struct { int n, flags[9], flat, away; float low[3], high[3]; } of[WORLDS] = {0};
    char *entry = models.scene ? RR_AT(models.scene, 0x20, char *) : 0;
    for (int i = 0; entry && i < RR_AT(models.scene, 0x10, int32_t); i++, entry += 0x48) {
        char *model = RR_AT(entry, 0, char *);
        const unsigned at = model ? slot_of(model) : 0;
        const int w = model && models.of[at].model ? models.of[at].world : -1;
        if (w < 0 || w >= count) continue;
        const unsigned char byte = RR_AT(model, 0x20, uint8_t);
        const float *low = &RR_AT(model, 0x70, float), *high = &RR_AT(model, 0x80, float);
        of[w].n++, of[w].flags[8] += !byte;
        for (int k = 0; k < 8; k++) of[w].flags[k] += byte >> k & 1;
        if (!(high[0] - low[0] > 0.01f) && !(high[1] - low[1] > 0.01f)) { of[w].flat++; continue; }
        const float x = (low[0] + high[0]) / 2 - worlds[w].at[0], y = (low[1] + high[1]) / 2 - worlds[w].at[1];
        of[w].away += !(x > worlds[w].low[0] - 25000 && x < worlds[w].high[0] + 25000 && y > worlds[w].low[1] - 25000 && y < worlds[w].high[1] + 25000);
        for (int k = 0; k < 3; k++) {
            if (of[w].n == 1 || low[k] < of[w].low[k]) of[w].low[k] = low[k];
            if (of[w].n == 1 || high[k] > of[w].high[k]) of[w].high[k] = high[k];
        }
    }
    for (int w = 0; w < count; w++) {
        printf("Crossworld: models, %s, %s%s: %d, %d shown, hidden by", when, worlds[w].zone, w == shown ? " (here)" : "", of[w].n, of[w].flags[8]);
        for (int k = 0; k < 8; k++) if (of[w].flags[k]) printf(" %x:%d", 1 << k, of[w].flags[k]);
        printf("; %d with no size, %d far away; from %.0f %.0f %.0f to %.0f %.0f %.0f\n", of[w].flat, of[w].away, of[w].low[0], of[w].low[1], of[w].low[2], of[w].high[0], of[w].high[1], of[w].high[2]);
    }
    fflush(stdout);
}

static void draw_only(int world) {
    char *entry = models.scene ? RR_AT(models.scene, 0x20, char *) : 0;
    int n[WORLDS + 1] = {0};
    const int all = entry ? RR_AT(models.scene, 0x10, int32_t) : 0;
    for (int i = 0; i < all; i++, entry += 0x48) {
        if (i + 24 < all) {                                         /* 17,000 of them, each somewhere else in memory: asked for ahead */
            char *later = RR_AT(entry + 24 * 0x48, 0, char *);
            __builtin_prefetch(&models.of[first_slot(later)]);
            __builtin_prefetch(later + 0x20, 1);
        }
        char *model = RR_AT(entry, 0, char *);
        const unsigned at = model ? slot_of(model) : 0;
        const int w = model && models.of[at].model ? models.of[at].world : -1;
        n[w < 0 ? WORLDS : w]++;
        if (w < 0) continue;
        if (w == world) RR_AT(model, 0x20, uint8_t) &= (uint8_t)~NOT_HERE;
        else RR_AT(model, 0x20, uint8_t) |= NOT_HERE;
    }
    printf("Crossworld: drawing %s (models:", worlds[world].zone);
    for (int w = 0; w < count; w++) printf(" %d", n[w]);
    printf(", others %d; %d known)\n", n[WORLDS], models.count);
}

/* Players had only the sky of a track (2026-12-26, see box_takes): two seconds after a track comes on the screen, how many
 * of its models are there to be drawn. One that is hidden as another track's is shown again */
static void track_told(void) {
    static int of = -1, races;
    static float since;
    const float clock = rr_race_clock();
    if (of != shown || races != seen_races) { of = shown, races = seen_races, since = clock < 0 ? 0 : clock; return; }
    if (since < 0 || clock < since + 2) return;
    since = -1;
    int n = 0, on = 0, ours = 0, others = 0, boxed = 0;
    char *entry = models.scene ? RR_AT(models.scene, 0x20, char *) : 0;
    const int all = entry ? RR_AT(models.scene, 0x10, int32_t) : 0;
    for (int i = 0; i < all; i++, entry += 0x48) {
        char *model = RR_AT(entry, 0, char *);
        const unsigned at = model ? slot_of(model) : 0;
        if (!model || !models.of[at].model || models.of[at].world != shown) continue;
        const unsigned char byte = RR_AT(model, 0x20, uint8_t);
        n++, on += !byte, ours += byte == NOT_HERE, others += byte && byte != NOT_HERE;
        boxed += (RR_AT(model, 0x21, uint8_t) & 0xf) == 0xf;               /* a box that is not seen from here has it */
        if (byte == NOT_HERE) RR_AT(model, 0x20, uint8_t) = 0;
    }
    printf("Crossworld: %.1f on %s: %d of its %d models are drawn, %d were hidden as another track's, %d by the game, %d by its boxes (%d in the scene)\n", clock,
           worlds[shown].zone, on, n, ours, others, boxed, all);
    fflush(stdout);
}

/* The first picture of a track took 0.1 s: all its textures and shapes went to the graphics card at once. Now they go a few
 * per frame, from when the portal opens: a model whose byte +0xca has no bit 0 is drawn wherever the camera looks, so
 * those of the next track are, one frame each, while they are behind it: nothing of them is seen. */
#define NEEDS_VIEW 1
/* The graphics card keeps a shape only from the second time it is drawn, and drops it 900 frames after the last: they went
 * by once, as the portal opened, and by the end of the lap their shapes were gone (2026-12-27). So they go by again and again. */
#define WARM_AGAIN 400                  /* frames */
static int warm_most = 12;              /* models per frame, 0 none */

static void warm_back(void) {
    for (int i = 0; i < warm.on; i++) {
        char *model = warm.models[i];
        if (!is_object(model) || !is_a(model, D_MODEL)) continue;
        RR_AT(model, 0xca, uint8_t) |= NEEDS_VIEW, RR_AT(model, 0x20, uint8_t) |= NOT_HERE;
    }
    warm.on = 0;
}

static void warm_up(int world, const float *eye, const float *way) {
    static struct { int frame; unsigned char skip; } ready[MODELS];  /* the frame it went by last, 0 not yet */
    if (warm.world != world) {
        memset(ready, 0, sizeof ready);
        warm.world = world, warm.next = warm.done = 0;
    }
    char *entries = models.scene ? RR_AT(models.scene, 0x20, char *) : 0;
    const int n = entries ? RR_AT(models.scene, 0x10, int32_t) : 0;
    for (int k = 0; k < 1500 && k < n && warm.on < warm_most; k++) {
        if (warm.next >= n) warm.next = 0;
        char *model = RR_AT(entries + 0x48 * (size_t)warm.next++, 0, char *);
        const unsigned at = model ? slot_of(model) : 0;
        if (!model || !models.of[at].model || models.of[at].world != world || ready[at].skip) continue;
        if (ready[at].frame && frame_number - ready[at].frame < WARM_AGAIN) continue;
        if (RR_AT(model, 0x20, uint8_t) != NOT_HERE || !(RR_AT(model, 0xca, uint8_t) & NEEDS_VIEW)) { ready[at].skip = 1; continue; }
        const float *low = &RR_AT(model, 0x70, float), *high = &RR_AT(model, 0x80, float);
        const float wide = hypotf(high[0] - low[0], high[1] - low[1]);
        if (!(wide < 30000)) { ready[at].skip = 1; continue; }           /* a sky */
        if (((low[0] + high[0]) / 2 - eye[0]) * way[0] + ((low[1] + high[1]) / 2 - eye[1]) * way[1] > -wide) continue;     /* not behind: later */
        warm.done += !ready[at].frame;
        ready[at].frame = frame_number;
        RR_AT(model, 0xca, uint8_t) &= (uint8_t)~NEEDS_VIEW, RR_AT(model, 0x20, uint8_t) &= (uint8_t)~NOT_HERE;
        warm.models[warm.on++] = model;
    }
}

static int not_here(const float *place) {
    /* the sky, and the race's own signs (the fruit, the shine of the slide's bar), which are 82 under the origin: a thing of
     * the first track that is left there is too far to be seen from another */
    if (!shown_ready || fabsf(place[0]) + fabsf(place[1]) + fabsf(place[2]) < 500) return 0;
    int w = world_at(place);
    for (int i = 0; i < stray_count; i++)
        if (fabsf(strays[i].place[0] - place[0]) + fabsf(strays[i].place[1] - place[1]) + fabsf(strays[i].place[2] - place[2]) < 30) { w = strays[i].world; break; }
    return w != shown && w != left;
}

static void draw_near(void) {
    static int next;
    char *entries = models.scene ? RR_AT(models.scene, 0x20, char *) : 0;
    const int n = entries ? RR_AT(models.scene, 0x10, int32_t) : 0, some = n / 6 + 1, last = n - 600;
    if (next >= n) next = 0;
    for (int k = 0; k < some + 600; k++) {                          /* some of them each frame, and the newest */
        const int i = k < some ? next + k : last + k - some;
        char *model = i >= 0 && i < n ? RR_AT(entries + 0x48 * (size_t)i, 0, char *) : 0;
        if (!model || models.of[slot_of(model)].model) continue;
        if (RR_AT(model, 0x80, float) - RR_AT(model, 0x70, float) < 20000 && not_here(&RR_AT(model, 0x60, float))) RR_AT(model, 0x20, uint8_t) |= NOT_HERE;
        else RR_AT(model, 0x20, uint8_t) &= (uint8_t)~NOT_HERE;
    }
    next += some;
}

/* An effect (igVfxSpawnedEffect) is on something, whose place is at +0x40. The game asks that if the effect is to be seen:
 * 0 yes, 4 not now (what it is on is hidden), others too far; some are for ever, however far (a sky's clouds). And only so
 * many are kept: `room`, how much nearer it is than too far, squared, says which. Those of the other tracks are not here. */
/* The game starts an effect over when it is to be seen again, and a sky takes a while to fill: the first moments on a
 * track, which the crossing's light hides, are much faster for what was waiting there (+0x28 its speed) */
static int ABI effect_seen(char *on, char *effects, char *effect) {
    const int answer = game.effect_seen(on, effects, effect);
    if (!count || !shown_ready) return answer;
    unsigned i = (unsigned)((uintptr_t)effect >> 4) * 2654435761u >> 16 & (PAUSED - 1), tries = 0;
    while (paused[i].effect && paused[i].effect != effect && ++tries < 32) i = (i + 1) & (PAUSED - 1);
    const int mine = paused[i].effect == effect && paused[i].kind == RR_AT(effect, 0x10, void *);
    float *speed = &RR_AT(effect, 0x28, float);
    if (not_here(&RR_AT(on, 0x40, float))) {
        if (!mine && tries < 32) paused[i].effect = effect, paused[i].kind = RR_AT(effect, 0x10, void *), paused[i].left = 0;
        if (mine && paused[i].left) *speed = paused[i].speed, paused[i].left = 0;
        return answer ? answer : 4;
    }
    if (mine && !answer) {
        if (!paused[i].left) paused[i].speed = *speed, paused[i].left = CATCH_UP + 1;
        if (--paused[i].left) *speed = paused[i].speed * 60;
        else *speed = paused[i].speed, paused[i].kind = 0;
    }
    return answer;
}

static void ABI effect_room(void *effects, uint32_t *cameras, float *room, char *effect) {
    game.effect_room(effects, cameras, room, effect);
    char *on = count ? RR_AT(effect, 0x30, char *) : 0;
    if (on && not_here(&RR_AT(on, 0x40, float))) *room = -3.4028235e+38f;
}

/* ---- the sounds of the other tracks ----
 * Each frame the game asks where each sound is (CSoundInstance: +0x18 what it is on, +0x20 its CSound, +0x60 its place) and
 * sets how loud it is (0x2898c0, +0x88 its fade). What sounds on another track (rain, machines: many are heard wherever
 * one is) is not heard, and the last track's goes away little by little. One with no place that never ends is what
 * is heard all over the race's own track, the only one whose scripts run: not on the others. Not the song, nor the race's own. */
static int has(const char *text, const char *part);
static float track_heard(int w) {
    if (w == shown) return 1;
    return w == left ? fmaxf(0, fminf(1, (left_until - rr_race_clock()) / 0.6f)) : 0;
}

static float sound_heard(char *playing) {
    char *sound = rr_handle_object(&RR_AT(playing, 0x20, void *));
    const float *at = &RR_AT(playing, 0x60, float);
    const int placed = fabsf(at[0]) + fabsf(at[1]) + fabsf(at[2]) >= 500;
    const char *name = sound ? RR_AT(sound, 0x30, const char *) : 0, *group = sound ? RR_AT(sound, 0x78, const char *) : 0;
    const float heard = placed ? track_heard(world_at(at)) : has(name, "amb") || has(group, "amb") ? track_heard(0) : 1;
    return heard;
}

static void ABI sound_volume(char *playing) {
    const float heard = count > 1 && shown_ready ? sound_heard(playing) : 1;
    const float fade = RR_AT(playing, 0x88, float);
    if (heard < 1) RR_AT(playing, 0x88, float) = fade * heard;
    game.sound_volume(playing);
    if (heard < 1) RR_AT(playing, 0x88, float) = fade;
}

/* its entities: the piece's list is not there for the whole race */
static void keep_entities(struct world *w, char *piece) {
    const int n = RR_AT(piece, 0x28, int32_t);
    char **entries = RR_AT(piece, 0x38, char **);
    w->entities = malloc((size_t)(n + 1) * sizeof *w->entities);
    for (int i = 0; w->entities && entries && i < n; i++)
        if (entries[i]) w->entities[w->entity_count++] = RR_AT(entries[i], 0x10, void *);
}

static int world_of_entity(const void *entity);
static char *piece_files(int w);

static float clamp(float v, float low, float high) { return v < low ? low : v > high ? high : v; }

static struct world *world_of_piece(void *piece) {
    for (int i = 1; i < count; i++)
        if (worlds[i].piece == piece) return &worlds[i];
    return 0;
}

/* A track's extent: the points where the mask leaves the karts, all along the road on most tracks but on some only in a few
 * places (Meteor Gorge) or none (Jungle Boogie), and its things, nearly all of them beside the road */
#define WIDEST 90000.0f
static int by_value(const void *a, const void *b) {
    const float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static void extent(struct world *w, char *piece) {
    const int n = RR_AT(piece, 0x28, int32_t);
    char **entries = RR_AT(piece, 0x38, char **);
    float *all = entries && n > 0 ? malloc((size_t)n * sizeof *all) : 0;
    float low[2] = {-44000, -44000}, high[2] = {44000, 44000};
    for (int k = 0; all && k < 2; k++) {
        int many = 0;
        for (int i = 0; i < n; i++) {
            const float *at = entries[i] ? &RR_AT(entries[i], 0x18, float) : 0;
            if (at && (at[0] != 0 || at[1] != 0)) all[many++] = at[k];
        }
        if (many < 100) continue;
        qsort(all, (size_t)many, sizeof *all, by_value);
        low[k] = all[many / 20], high[k] = all[many - 1 - many / 20];
        const float middle = all[many / 2];
        low[k] = fmaxf(low[k], middle - WIDEST / 2), high[k] = fminf(high[k], middle + WIDEST / 2);
    }
    free(all);
    printf("Crossworld: %s: road from %.0f %.0f to %.0f %.0f (%d points), its things from %.0f %.0f to %.0f %.0f\n",
           w->zone, w->low[0], w->low[1], w->high[0], w->high[1], w->road_points, low[0], low[1], high[0], high[1]);
    for (int k = 0; k < 2; k++) {
        if (!w->road_points || low[k] < w->low[k]) w->low[k] = low[k];
        if (!w->road_points || high[k] > w->high[k]) w->high[k] = high[k];
    }
}

static void place(struct world *w) {
    w->placed = 1;
    char *dir = RR_AT(w->piece, 0x58, char *);
    const int again = w->files && w->files == dir && w->mark_of && !memcmp(w->mark_of, w->mark, sizeof w->mark);
    float low[2], high[2], at[3];
    memcpy(low, w->low, sizeof low), memcpy(high, w->high, sizeof high), memcpy(at, w->at, sizeof at);
    memset(w->low, 0, sizeof low), memset(w->high, 0, sizeof high);
    each_object(dir, read_world, w, 0);
    w->files = dir;
    /* the second track to the right of the first one, the third to its left; the others in rows above and below those */
    static const signed char CELL[][2] = {{0, 0}, {1, 0}, {-1, 0}, {1, 1}, {-1, 1}, {1, -1}, {-1, -1}};
    _Static_assert(sizeof CELL / sizeof *CELL >= WORLDS, "a place for each track");
    struct world *first = &worlds[0];
    if (!again) extent(w, w->piece);
    const signed char *cell = CELL[w - worlds];
    const float wide = w->high[0] - w->low[0], half = (w->high[1] - w->low[1]) / 2, right = first->high[0], left = first->low[0];
    if (cell[0] > 0) w->at[0] = right + fminf(APART, EDGE - right - wide) - w->low[0];
    else w->at[0] = left - fminf(APART, EDGE + left - wide) - w->high[0];
    w->at[1] = clamp((first->low[1] + first->high[1]) / 2 + ROW * cell[1], half - EDGE, EDGE - half) - (w->low[1] + w->high[1]) / 2;
    w->at[2] = first->kill - w->kill;                               /* one height to fall out at for them all */
    if (again) memcpy(w->low, low, sizeof low), memcpy(w->high, high, sizeof high), memcpy(w->at, at, sizeof at);
    moved_objects = moved_cameras = 0;
    if (!again) each_object(dir, move_object, w, 0);
    const int n = RR_AT(w->piece, 0x28, int32_t);
    char **entries = RR_AT(w->piece, 0x38, char **);
    keep_entities(w, w->piece);
    int first_entry = 0;
    while (first_entry < n - 1 && !entries[first_entry]) first_entry++;
    float *entry = n > 0 && entries[first_entry] ? &RR_AT(entries[first_entry], 0x18, float) : 0;
    const int there = again && entry && !memcmp(entry, w->entry_mark, sizeof w->entry_mark);
    for (int i = 0; !there && i < n; i++)
        for (int k = 0; entries[i] && k < 3; k++) RR_AT(entries[i], 0x18 + 4 * k, float) += w->at[k];
    if (entry) memcpy(w->entry_mark, entry, sizeof w->entry_mark);
    if (again) printf("Crossworld: %s was already placed%s\n", w->zone, there ? ", its entities too" : ", its entities were not");
    printf("Crossworld: %s at %.0f %.0f %.0f: from %.0f %.0f to %.0f %.0f, %d entities, %d other objects moved (%d cameras), sky %p, falls out at %.0f\n",
           w->zone, w->at[0], w->at[1], w->at[2], w->low[0], w->low[1], w->high[0], w->high[1], n, moved_objects, moved_cameras, w->visual, w->kill);
    fflush(stdout);
}

static void ABI spawn(void *level, char *piece, int n) {
    struct world *w = count ? world_of_piece(piece) : 0;
    char *own = w && !w->placed && !worlds[0].entities ? RR_AT(level, 0x98, char *) : 0;
    if (own && RR_AT(own, 0x28, int32_t) > 0 && RR_AT(own, 0x38, void *)) {        /* the places come from it: the same on every PC */
        keep_entities(&worlds[0], own);
        extent(&worlds[0], own);
    }
    if (w && !w->placed && !worlds[0].entities) printf("Crossworld: %s comes before the race's own track\n", w->zone);
    if (w && !w->placed) place(w);
    if (count && !w && piece != portal.piece && !worlds[0].entities) {
        keep_entities(&worlds[0], piece);
        extent(&worlds[0], piece);
    }
    if (count && worlds[0].entities) runtime_lzma_ahead_at(w ? (int)(w - worlds) + 1 : 1);
    game.spawn(level, piece, n);
}

/* What a track's script makes at a place that is written in the script (0x102fd30): N. Gin Labs' rolling barrel, which rolled
 * where that track is when it is alone. In a place of its own track as it was, it goes to where the track is now. */
static const void *made_from;
static int made_in;
static void look_for_made(void *object, struct world *w) { if (object == made_from) made_in = (int)(w - worlds); }

static void ABI spawn_at(void *kind, const float *at, void *a, void *b, int c, void **out, float x, float y, float z) {
    static struct { const void *kind; int race, world; } known[8];
    static int next;
    float place[3];
    int i = 0;
    if (count > 1 && kind && at) {
        while (i < 8 && !(known[i].kind == kind && known[i].race == seen_races)) i++;
        if (i == 8) {
            i = next++ & 7, made_from = kind, made_in = 0;
            for (int w = 1; w < count && !made_in; w++) each_object(piece_files(w), look_for_made, &worlds[w], 0);
            known[i].kind = kind, known[i].race = seen_races, known[i].world = made_in;
        }
        const struct world *w = &worlds[known[i].world];
        if (w > worlds && at[0] > w->low[0] - 15000 && at[0] < w->high[0] + 15000 && at[1] > w->low[1] - 15000 && at[1] < w->high[1] + 15000 && world_at(at) != w - worlds) {
            for (int k = 0; k < 3; k++) place[k] = at[k] + w->at[k];
            static const void *told;
            if (told != kind) printf("Crossworld: a script of %s makes something at %.0f %.0f %.0f: at %.0f %.0f %.0f\n", w->zone, at[0], at[1], at[2], place[0], place[1], place[2]), fflush(stdout);
            told = kind, at = place;
        }
    }
    game.spawn_at(kind, at, a, b, c, out, x, y, z);
}

/* The game keeps a fixed number of effects at a time (igVfxManager: +0x1ec, and +0x78 what holds them), and of the bolts
 * they hang from (+0x38: by class, what holds each), enough for one track. With three there were often no bolts left for
 * the portal, nor for the racers' own effects. What holds them can grow, by itself, unless it is told not to (+0xc). */
static int effects_room = 4;             /* times the game's: seven tracks have some 2500 */
/* A pool has a mark (+0xc) that keeps it at the size it was made with; without it it takes more memory when it is full.
 * The manager's: the models of the effects made of them, what each effect remembers, in three sizes (0x2b3280), and, one
 * pool per kind, where effects are made (0x2b99c0), the bolts (0x2b9b40) and their blocks of data (0x2b9860) */
static int grows(char *pool) {
    if (!pool || !runtime_memory_is_mapped((uintptr_t)pool, 0x40)) return 0;
    RR_AT(pool, 0xc, uint8_t) = 0;
    return 1;
}

/* What draws an effect (0x2b93c0, "primitives": its sprites, trails and lights) and each thing drawn of it (0x2b4a40,
 * "instances") are in two pools of the same holder (manager +0x50: +0x18 and +0x40). The first are by class too (+0x20), and so
 * is how often an effect gives off something new (+0x28, 0x2b4540). These three stayed at the game's size, and by a race's last
 * laps they were full: a bubble or a mask that worked and could not be seen, a track without some of its lights. */
static char *primitives(char *manager, int instances) {
    char *info = RR_AT(manager, 0x50, char *);
    return info ? RR_AT(info, instances ? 0x40 : 0x18, char *) : 0;
}

static uint32_t taken(char *pool) {
    char *used = RR_AT(pool, 0x20, char *);
    return used ? RR_AT(used, 0x20, uint32_t) : 0;
}

/* Before the game looks for room, which when it is short it makes by ending other effects: the pool takes more memory. The
 * thread is the one that asks for the object next, so nobody else is in it; a pool with a lock is left to the game */
enum { POOL_MOST = 32768 };
static void pool_room(char *pool, int more) {
    char *lock = pool ? RR_AT(pool, 0x38, char *) : 0;
    if (!pool || more <= 0 || more > 4096 || (lock && RR_AT(lock, 0x18, uint8_t))) return;
    for (int i = 0; i < 8 && taken(pool) + (uint32_t)more > RR_AT(pool, 0x10, uint32_t) && RR_AT(pool, 0x10, uint32_t) < POOL_MOST; i++)
        if (!game.pool_more(pool, RR_AT(pool, 0x30, uint16_t), RR_AT(pool, 0x32, uint16_t), 0)) return;
}

static void *ABI new_primitive(char *manager, void *effect, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    if (count) pool_room(primitives(manager, 0), 1);
    return game.new_primitive(manager, effect, a, b, c, d);
}

static void ABI instances_room(char *manager, int more) {
    if (count) pool_room(primitives(manager, 1), more);
    game.instances_room(manager, more);
}

static void let_grow(char *manager) {
    static const int plain[] = {0x190, 0x1a8, 0x1b0, 0x1b8}, held[] = {0x58, 0x60, 0x68}, tables[] = {0x20, 0x28, 0x30, 0x38, 0x40};
    static int told;
    int n = grows(primitives(manager, 0)) + grows(primitives(manager, 1));
    for (int i = 0; i < 4; i++) n += grows(RR_AT(manager, plain[i], char *));
    for (int i = 0; i < 3; i++) {
        char *info = RR_AT(manager, held[i], char *);
        n += info ? grows(RR_AT(info, 0x18, char *)) : 0;
    }
    for (int i = 0; i < 5; i++) {
        char *table = RR_AT(manager, tables[i], char *);
        char **infos = table ? RR_AT(table, 0x18, char **) : 0;
        void **kinds = table ? RR_AT(table, 0x28, void **) : 0;
        const uint64_t many = table ? (RR_AT(table, 0x20, uint64_t) & 0xfffffffffffffull) / sizeof *kinds : 0;
        for (uint64_t k = 0; infos && kinds && k < many && k < 256; k++)
            if (kinds[k] && infos[k] && runtime_memory_is_mapped((uintptr_t)infos[k], 0x20)) n += grows(RR_AT(infos[k], 0x18, char *));
    }
    if (n != told) printf("Crossworld: %d pools of the effects can grow\n", told = n);
}

static void effects_used(const char *when) {
    if (effects_of) let_grow(effects_of);
    char *pool = effects_of ? RR_AT(effects_of, 0x78, char *) : 0, *used = pool ? RR_AT(pool, 0x20, char *) : 0;
    if (used) printf("Crossworld: %s: %u effects of %u (most: %u)", when, RR_AT(used, 0x20, uint32_t), RR_AT(pool, 0x10, uint32_t), RR_AT(pool, 0x14, uint32_t));
    for (int i = 0; used && i < 2; i++) {
        char *of = primitives(effects_of, i);
        if (of) printf(", %u %s of %u (most: %u)", taken(of), i ? "instances" : "primitives", RR_AT(of, 0x10, uint32_t), RR_AT(of, 0x14, uint32_t));
    }
    if (used) printf("\n");
    fflush(stdout);
}

static void ABI effect_pools(char *manager) {
    printf("Crossworld: effects:");
    for (int at = 0x1dc; at <= 0x200; at += 4) printf(" %d", RR_AT(manager, at, int32_t));
    RR_AT(manager, 0x1ec, int32_t) *= effects_room;
    printf("; now %d at a time\n", RR_AT(manager, 0x1ec, int32_t));
    fflush(stdout);
    effects_of = manager;
    game.effect_pools(manager);
}

static char *pool_of(char *table, const void *kind) {
    char **infos = table ? RR_AT(table, 0x18, char **) : 0;
    void **kinds = table ? RR_AT(table, 0x28, void **) : 0;
    const uint64_t n = table ? (RR_AT(table, 0x20, uint64_t) & 0xfffffffffffffull) / sizeof *kinds : 0;
    for (uint64_t i = 0; kind && infos && kinds && i < n; i++)
        if (kinds[i] == kind) return infos[i] ? RR_AT(infos[i], 0x18, char *) : 0;
    return 0;
}

static void *ABI new_bolt(char *manager, void *effect, void *kind) {
    void *bolt = game.new_bolt(manager, effect, kind);
    if (bolt || !count) return bolt;
    char *pool = pool_of(RR_AT(manager, 0x38, char *), kind ? kind : rr_ptr(D_BOLT));
    if (!pool || !RR_AT(pool, 0xc, uint8_t)) return bolt;
    RR_AT(pool, 0xc, uint8_t) = 0;
    bolt = game.new_bolt(manager, effect, kind);
    printf("Crossworld: more than %u bolts (%s) for the effects: %s\n", RR_AT(pool, 0x14, uint32_t), kind ? "another kind" : "the usual kind", bolt ? "there is room now" : "no memory");
    fflush(stdout);
    return bolt;
}

static void *ABI new_object(char *meta, void *pool, int c) {
    if (meta && lab_level[0] && !RR_AT(meta, 0x38, void *)) {
        for (char *m = meta; m; m = RR_AT(m, 0x40, char *))
            printf("Crossworld lab: a class with no code: %p %s, flags %x, %d of them, made by %p\n", (void *)m, RR_AT(m, 0x10, char *) ? RR_AT(m, 0x10, char *) : "?",
                   RR_AT(m, 0x5c, uint16_t), RR_AT(m, 0x30, int32_t), RR_AT(m, 0x38, void *));
        fflush(stdout);
    }
    return game.new_object(meta, pool, c);
}

static void ABI effects_full(char *manager, const char **what) {
    if (!count) { game.effects_full(manager, what); return; }
    let_grow(manager);
    static char last[64];
    const char *of = what && *what ? *what : "?";
    if (strncmp(last, of, sizeof last - 1)) {
        snprintf(last, sizeof last, "%s", of);
        printf("Crossworld: no room for one more effect: %s\n", of);
        fflush(stdout);
    }
    game.effects_full(manager, what);
}

static void ABI statics(void *manager, void *chunk) {
    statics_of = chunk;
    game.statics(manager, chunk);
    statics_of = 0;
}

static void *ABI body(void *out, void *physics, void *info, int mode) {
    for (int i = 1; statics_of && i < count; i++)
        if (RR_AT(worlds[i].piece, 0x58, void *) == statics_of) {
            for (int k = 0; k < 3; k++) RR_AT(info, 0x30 + 4 * k, float) += worlds[i].at[k] * METRES;
            printf("Crossworld: %s's ground is there too\n", worlds[i].zone);
        }
    return game.body(out, physics, info, mode);
}

/* A border no kart goes through (CLevelBorderComponent, a ring in Polar Pass), read from a file of its own that has its place in
 * it: the game puts it there and not where its entity is, so it stood, unseen, on the road of the race's own track */
static int border_of;
static void ABI border(char *component) {
    border_of = count ? world_of_entity(RR_AT(component, 0x18, void *)) : 0;
    game.border(component);
    border_of = 0;
}

static void *ABI solids(void *physics, void *data, const float *place, int c) {
    float moved[16];
    if (!border_of) return game.solids(physics, data, place, c);
    memcpy(moved, place, sizeof moved);
    for (int k = 0; k < 3; k++) moved[12 + k] += worlds[border_of].at[k];
    printf("Crossworld: a border of %s goes with it\n", worlds[border_of].zone);
    return game.solids(physics, data, moved, c);
}

/* ---- the laps ---- */
static int world_of_entity(const void *entity) {
    for (int w = 1; w < count; w++)
        for (int i = 0; i < worlds[w].entity_count; i++)
            if (worlds[w].entities[i] == entity) return w;
    return 0;
}

static int world_of_line(const void *line) {
    for (int i = 0; i < line_count; i++)
        if (lines[i].line == line) return lines[i].world;
    return -1;
}

/* The track a racer is on: that of the section it is driving (+0x18: the transition at its end, +0x20: the one before it) */
static int world_of_racer(char *racer) {
    char *section = racer ? rr_handle_object((void **)(racer + 0x78)) : 0;
    const int w = section ? world_of_line(RR_AT(section, 0x18, void *)) : -1;
    return w < 0 ? shown : w;
}

static int is_lap(char *line) { return RR_AT(RR_AT(line, 0x10, char *), 0x30, uint8_t); }    /* _incrementLap */

/* ---- how the others drive ----
 * For each part of each way the game has how fast it is taken and how far ahead to look (a file per track, _ttrStatsFileName,
 * read by 0xca04e0 into two lists of CTTRStatsManager, +0x28 and +0x30), found by the way's name and the part's
 * number. It reads the race's own track's only, and many tracks name their ways alike: a driver on another track had
 * nobody's or the wrong ones, and one part missing stops the game (0xdd1520). So all the tracks' are read, and whoever asks
 * sees only its track's. */
#define PACES 2
static struct { int from, to; } paces[WORLDS][PACES];
static struct { void **items; int count; } all_paces[PACES];
static int pace_shown = -1;

static void *pace_list(int k) { return RR_AT(rr_ptr(D_PACE), 0x28 + 8 * k, void *); }

static void pace_of(int w) {                                        /* -1: all of them again */
    if (pace_shown >= 0)
        for (int k = 0; k < PACES; k++) RR_AT(pace_list(k), 0x20, void **) = all_paces[k].items, RR_AT(pace_list(k), 0xc, int32_t) = all_paces[k].count;
    for (int k = 0; w >= 0 && k < PACES; k++)
        if (rr_count(pace_list(k)) < paces[w][k].to) w = -1;        /* the race is over: they are empty already */
    pace_shown = w;
    for (int k = 0; w >= 0 && k < PACES; k++) {
        void *list = pace_list(k);
        all_paces[k].items = RR_AT(list, 0x20, void **), all_paces[k].count = rr_count(list);
        RR_AT(list, 0x20, void **) = all_paces[k].items + paces[w][k].from;
        RR_AT(list, 0xc, int32_t) = paces[w][k].to - paces[w][k].from;
    }
}

static void read_paces(void) {                                      /* the game has just read the first track's */
    char *manager = rr_ptr(D_PACE);
    if (!manager || !pace_list(0) || !pace_list(1)) { memset(paces, 0, sizeof paces); return; }
    void *name = RR_AT(manager, 0x40, void *), *file = RR_AT(manager, 0x20, void *);
    for (int w = 0; w < count; w++) {
        for (int k = 0; k < PACES; k++) paces[w][k].from = w ? rr_count(pace_list(k)) : 0;
        if (w && worlds[w].pace) {
            RR_AT(manager, 0x40, void *) = worlds[w].pace, RR_AT(manager, 0x20, void *) = 0;
            game.load_pace(manager);
            pace_files[w] = RR_AT(manager, 0x20, void *);
        }
        for (int k = 0; k < PACES; k++) paces[w][k].to = rr_count(pace_list(k));
        printf("Crossworld: %s: %d ways and %d parts known to the others\n", worlds[w].zone, paces[w][0].to - paces[w][0].from, paces[w][1].to - paces[w][1].from);
    }
    RR_AT(manager, 0x40, void *) = name, RR_AT(manager, 0x20, void *) = file;
}

/* The race ends: the game empties the lists, takes its file off the list of those loaded and lets it go. So must be the added
 * tracks': one left on that list was found there by the next race, its memory given back long ago, and the game stopped. */
static void ABI paces_end(char *manager) {
    pace_of(-1);
    game.paces_end(manager);
    int given = 0;
    for (int w = 0; w < WORLDS; w++) {
        void *file = pace_files[w];
        pace_files[w] = 0;
        if (file) game.unload(game.files(), file, 1, 0), game.release(file), given++;
    }
    if (given) printf("Crossworld: %d tracks' ways given back\n", given);
}

static void ABI way_begins(char *driver, char *line, char lap) {
    const int w = count && line_count ? world_of_line(line) : -1;
    if (w >= 0) pace_of(w);
    game.way_begins(driver, line, lap);
    if (w >= 0) pace_of(-1);
}

static int way_part(uint32_t way, int part) {                       /* that part of the way, or the nearest one before it that is known; -1: none */
    void *list = pace_list(1);
    int best = -1;
    for (int i = 0; i < rr_count(list); i++) {
        const char *one = rr_item(list, i);
        const int at = RR_AT(one, 0x10, int32_t);
        if (RR_AT(one, 0xc, uint32_t) == way && at <= part && at > best) best = at;
    }
    return best;
}

static void ABI way_goes(char *driver, uint32_t way, int part) {
    if (!count || !line_count) { game.way_goes(driver, way, part); return; }
    float p[3];
    game.position(p, RR_AT(driver, 0x18, void *));
    const int here = world_at(p);
    int found = -1;
    for (int i = -1; found != part && i < count; i++) {             /* its track's, else another's: some ways are named alike */
        pace_of(i < 0 ? here : i);
        const int at = way_part(way, part);
        if (at == part || (i < 0 && at >= 0)) { found = at; break; }
    }
    static int said;
    if (found != part && said < 40) {
        said++;
        pace_of(here);
        printf("Crossworld: %s has nothing for part %d of the way %08x (used: %d); it knows", worlds[here].zone, part, way, found);
        for (int i = 0, n = 0; i < rr_count(pace_list(1)) && n < 24; i++)
            if (RR_AT(rr_item(pace_list(1), i), 0xc, uint32_t) == way) printf(" %d", RR_AT(rr_item(pace_list(1), i), 0x10, int32_t)), n++;
        printf("\n");
    }
    if (found >= 0) game.way_goes(driver, way, found);
    pace_of(-1);
}

static void ABI build(char *races) {
    void *list = RR_AT(races, 0x30, void *), *lengths = RR_AT(races, 0x48, void *);
    const int n = rr_count(list);
    char *all[LINES], *one[LINES];
    if (count && n > 0 && n <= LINES) read_paces();
    if (!count || n <= 0 || n > LINES) { game.build(races); return; }
    void **items = RR_AT(list, 0x20, void **);
    memcpy(all, items, (size_t)n * sizeof *all);
    int at[LINES], total = 0, ready = 1;
    line_count = 0;
    for (int i = 0; i < n; i++) {
        at[i] = world_of_entity(RR_AT(all[i], 0x18, void *));
        worlds[at[i]].sections++;
        lines[line_count].line = all[i], lines[line_count++].world = at[i];
        if (!is_lap(all[i])) continue;
        if (worlds[at[i]].line) printf("Crossworld: %s has more than one line: the last one is raced, as in the game\n", worlds[at[i]].zone);
        worlds[at[i]].line = all[i];
    }
    for (int w = 0; w < count; w++) ready &= worlds[w].line != 0;
    for (int w = 0; ready && w < count; w++) {
        int k = 0;
        for (int i = 0; i < n; i++)
            if (at[i] == w) items[k++] = all[i];
        RR_AT(list, 0xc, int32_t) = k;
        RR_AT(races, 0x28, void *) = worlds[w].line;
        const int before = rr_count(lengths);
        if (lab_level[0]) printf("Crossworld lab: %d of %d MiB before %s's sections (%d transitions)\n", level_memory(0), level_memory(1), worlds[w].zone, k);
        fflush(stdout);
        pace_of(w);
        game.build(races);
        pace_of(-1);
        for (int i = 0; i < k; i++) {
            char *t = items[i];
            if (before) RR_AT(t, 0x30, int32_t) += before;
            one[total++] = t;
        }
        const float *p = &RR_AT(worlds[w].line, 0x50, float);
        printf("Crossworld: %s: %d transitions, %d sections, its line at %.0f %.0f %.0f towards %.2f %.2f, number %d\n",
               worlds[w].zone, k, rr_count(lengths) - before, p[0], p[1], p[2], p[3], p[4], RR_AT(worlds[w].line, 0x30, int32_t));
    }
    memcpy(items, ready ? one : all, (size_t)n * sizeof *all);
    RR_AT(list, 0xc, int32_t) = n;
    RR_AT(races, 0x28, void *) = worlds[0].line ? worlds[0].line : RR_AT(races, 0x28, void *);
    if (!ready) {
        printf("Crossworld: a track has no finish line: only the first one is raced\n");
        count = 0;
        game.build(races);
    }
    shown = 0;
    fflush(stdout);
}

static void ABI progress(char *line, char *racer) {
    const int from = count && line && is_lap(line) ? world_of_line(line) : -1;
    if (from < 0 || !racer) { game.progress(line, racer); return; }
    const int laps = RR_AT(rr_ptr(RR_D_RACE_SETTINGS), 0xc, int32_t), done = RR_AT(racer, 0x50, int32_t);
    /* +0x70 _canIncrementLap: 0 after going back over the line */
    const int next = done >= 1 && done < laps && RR_AT(racer, 0x70, uint8_t) && !RR_AT(racer, 0x8c, uint8_t);
    const int to = next ? (from + 1) % count : from;
    game.progress(to == from ? line : worlds[to].line, racer);
    printf("Crossworld: racer in place %d over %s's line: lap %d (%d), section %s%s\n", RR_AT(racer, 0x58, int32_t), worlds[from].zone,
           RR_AT(racer, 0x4c, int32_t), RR_AT(racer, 0x50, int32_t), worlds[to].zone, RR_AT(racer, 0xb0, uint8_t) ? "" : " (another PC's)");
    fflush(stdout);
    if (to != from && RR_AT(racer, 0xb0, uint8_t) && moving < 8) {
        moves[moving].racer = racer;
        moves[moving].from = from;
        moves[moving++].to = to;
    }
}

/* ---- the racers of the other PCs ----
 * Their places come some times a second (told: +0x48 how many it keeps, +0x58 the list, 0x28 bytes each, the oldest first:
 * the place, and at +0x24 when) and the game goes from one to the next, or on from the last. Through a portal: up to the last one before it,
 * and from the first one after it. */
#define TOLD 0x28
#define JUMP 20000.0f
static void ABI told_place(char *told, void *component, uint32_t when, int jump) {
    const int n = count > 1 ? RR_AT(told, 0x48, int32_t) : 0;
    char *list = n > 1 && n < 256 ? RR_AT(told, 0x58, char *) : 0;
    int after = 0;                                                  /* the first one on the other side */
    for (int i = 1; list && !jump && i < n; i++) {
        const float *a = (float *)(list + (i - 1) * TOLD), *b = (float *)(list + i * TOLD);
        if (hypotf(b[0] - a[0], b[1] - a[1]) > JUMP) after = i;
    }
    if (!after) { game.told_place(told, component, when, jump); return; }
    if (when < RR_AT(list, after * TOLD + 0x24, uint32_t)) {
        RR_AT(told, 0x48, int32_t) = after;
        game.told_place(told, component, when, 0);
        RR_AT(told, 0x48, int32_t) = n;
        return;
    }
    memmove(list, list + after * TOLD, (size_t)(n - after) * TOLD);
    RR_AT(told, 0x48, int32_t) = n - after;
    game.told_place(told, component, when, 0);
}

/* The game counts another PC's racer's laps (+0x50) as it sees its kart go over the line, which it may not: it is on the
 * next track all at once. The kart's place tells. */
static void others_laps(void) {
    static struct { char *racer; int ahead; float since; } late[8];
    char *racers = rr_ptr(RR_D_RACER_MANAGER);
    void *list = racers ? RR_AT(racers, 0x10, void *) : 0;
    const float clock = rr_race_clock();
    const int laps = RR_AT(rr_ptr(RR_D_RACE_SETTINGS), 0xc, int32_t);
    for (int i = 0; i < rr_count(list) && i < 8; i++) {
        char *racer = rr_item(list, i);
        void *kart = racer && !RR_AT(racer, 0xb0, uint8_t) && !RR_AT(racer, 0x8c, uint8_t) ? rr_handle_object((void **)(racer + 0x20)) : 0;
        char *section = kart ? rr_handle_object((void **)(racer + 0x78)) : 0;
        const int from = section ? world_of_line(RR_AT(section, 0x18, void *)) : -1, done = racer ? RR_AT(racer, 0x50, int32_t) : 0;
        if (from < 0 || done < 1 || done >= laps) { late[i].racer = 0; continue; }
        float p[3];
        game.position(p, kart);
        const int ahead = (world_at(p) - from + count) % count;
        if (late[i].racer != racer || late[i].ahead != ahead || clock < late[i].since) late[i].racer = racer, late[i].ahead = ahead, late[i].since = clock;
        /* one track behind: its kart is still to come through, as far as is known here */
        if (!ahead || clock - late[i].since < (2 * ahead < count ? 0.1f : 1.5f)) continue;
        if (laps <= count && from + ahead >= count) continue;       /* no way on from the last one */
        printf("Crossworld: another PC's racer is %d track%s further\n", ahead, ahead > 1 ? "s" : "");
        progress(worlds[from].line, racer);
        late[i].racer = 0;
    }
}

/* The player of this PC: in a room its kart is not always the first one */
static void *my_kart(void) {
    char *racers = rr_ptr(RR_D_RACER_MANAGER);
    void *list = racers ? RR_AT(racers, 0x10, void *) : 0;
    for (int i = 0; i < rr_count(list) && i < 8; i++) {
        char *racer = rr_item(list, i);
        if (racer && RR_AT(racer, 0xb0, uint8_t) && !RR_AT(racer, 0x40, uint8_t) && RR_AT(racer, 0x10, void *)) return rr_handle_object((void **)(racer + 0x20));
    }
    return rr_kart_of(0, 0);
}

/* The road by a line, `along` units past it (before it: less than 0): the nearest place of the track's first section
 * (its last one), and where that goes */
static int road(const char *line, float along, float *place, float *way) {
    void *next = RR_AT(line, along < 0 ? 0x40 : 0x38, void *);     /* _nextPositionSegments, _previousPositionSegments */
    const float *at = &RR_AT(line, 0x50, float), *out = &RR_AT(line, 0x5c, float);
    const float ask[3] = {at[0] + along * out[0], at[1] + along * out[1], at[2]};
    for (int i = 0; i < rr_count(next); i++) {
        char *section = rr_item(next, i);
        if (!section || RR_AT(section, 0x64, uint8_t) || !RR_AT(section, 0x10, void *)) continue;     /* _isShortcut */
        game.nearest(RR_AT(section, 0x10, void *), ask, way, place);
        return 1;
    }
    return 0;
}

/* The height of the ground at a place, the nearest to `z` (which has the road's, and keeps it when there is none): the game's own query, made as its starting grid makes it (0xf31b80) */
static struct { float guess, z; int found; } ground;
static void ABI ground_found(void **hits, unsigned n, void *owner) {
    (void)owner;
    for (unsigned i = 0; i < n && i < 16; i++) {
        const float *hit = hits[i];
        if (!hit || !game.is_ground(&hits[i])) continue;
        if (!ground.found || fabsf(hit[2] - ground.guess) < fabsf(ground.z - ground.guess)) ground.z = hit[2], ground.found = 1;
    }
}

static int ground_at(void *kart, float x, float y, float *z) {
    const float from[3] = {x, y, *z + 300}, to[3] = {x, y, *z - 800};
    char *query = game.query_new(rr_ptr(D_QUERIES), 1, (void *)ground_found, kart, 16, 0);
    if (!query) return 0;
    ground.guess = *z, ground.found = 0;
    __atomic_fetch_add(&RR_AT(query, 8, int32_t), 1, __ATOMIC_SEQ_CST);
    game.query_from(query, from);
    game.query_to(query, to);
    uint32_t *flags = &RR_AT(query, 0x98, uint32_t);
    *flags = (*flags & 0x2000ffff) | (*flags & 0xfff0 ? 0x1000000 : 0x41000000) | 0x80000000;
    game.query_start(query);
    game.query_run(query);
    game.release(query);
    if (ground.found) *z = ground.z;
    return ground.found;
}

static void turn_xy(float *v, float c, float s) {
    const float x = v[0], y = v[1];
    v[0] = x * c - y * s, v[1] = x * s + y * c;
}

/* The kart camera (0xc890c0) follows with a delay: what it remembers goes with the kart, so it is seen from the same place */
void *runtime_replay_kart_camera(void);         /* runtime_replay_play.c */
void *runtime_replay_watched_kart(void);
static void move_camera(void *kart, const float *from, const float *to, float turn) {
    char *camera = runtime_replay_kart_camera();
    void *watched = runtime_replay_watched_kart();                  /* 0 in a race of one's own */
    if (lab_level[0]) printf("Crossworld lab: camera %p watches %p, kart %p\n", (void *)camera, watched, kart);
    if (!camera || (watched && watched != kart && rr_racer_of(watched))) return;
    static const int places[] = {0x100, 0x1f4, 0x218, 0x238}, heights[] = {0x108, 0x200, 0x220, 0x240}, ways[] = {0x1dc, 0x1e8, 0x204};
    const float c = cosf(turn), s = sinf(turn);
    for (int i = 0; i < 4; i++) {
        float *p = &RR_AT(camera, places[i], float);
        p[0] -= from[0], p[1] -= from[1];
        turn_xy(p, c, s);
        p[0] += to[0], p[1] += to[1];
        RR_AT(camera, heights[i], float) += to[2] - from[2];
    }
    for (int i = 0; i < 3; i++) turn_xy(&RR_AT(camera, ways[i], float), c, s);      /* where it looks, and its speeds */
    RR_AT(camera, 0x114, float) = remainderf(RR_AT(camera, 0x114, float) + turn, 6.2831853f);
    RR_AT(camera, 0x22c, float) = remainderf(RR_AT(camera, 0x22c, float) + turn, 6.2831853f);
}

/* What the screen shows going through a portal. Its light fills the whole screen: only for the player's own kart. It is
 * brightest a moment after its start: it starts before the line. */
static void flash(void *kart) {
    void *effect = 0;
    portal.flashed = 1;
    if (portal.effects[CROSSING]) game.effect_on(kart, 0, portal.effects[CROSSING], 0, &effect);
    if (effect && lab_level[0]) printf("Crossworld lab: the flash, speed %g, %p\n", RR_AT(effect, 0x28, float), effect);
    if (effect && RR_AT(effect, 0x28, float) == 1) RR_AT(effect, 0x28, float) = flash_speed;
    if (effect) game.release(effect);
}

/* Where something at `p`, at a track's line, goes on another track, and how much it turns: to the right or the left of the
 * road as it was, as high over the ground. Forwards it goes after the other line, `back` before it. */
struct carried { float at[3], turn; float road_in, road_out, ground; int known; };
static int carry(void *owner, const float *p, int from, int to, int back, float aside, float behind, struct carried *c) {
    float road_in[3], way_in[3], road_out[3], way_out[3];
    if (!road(worlds[from].line, 0, road_in, way_in)) return 0;
    const float in = atan2f(way_in[1], way_in[0]), dx = p[0] - road_in[0], dy = p[1] - road_in[1];
    const float past = dx * cosf(in) + dy * sinf(in), side = clamp(dy * cosf(in) - dx * sinf(in), -SIDE, SIDE) + aside;
    if (!road(worlds[to].line, back ? clamp(past, -300, 0) - 60 : clamp(past, 0, 300) + 60 - behind, road_out, way_out)) return 0;
    const float out = atan2f(way_out[1], way_out[0]);
    c->at[0] = road_out[0] - side * sinf(out), c->at[1] = road_out[1] + side * cosf(out), c->at[2] = road_out[2];
    c->ground = road_in[2];
    c->known = ground_at(owner, p[0], p[1], &c->ground) + 2 * ground_at(owner, c->at[0], c->at[1], &c->at[2]);
    c->at[2] += clamp(p[2] - c->ground, 0, 400) + (c->known & 2 ? 2 : 10);
    c->turn = out - in, c->road_in = road_in[2], c->road_out = road_out[2];
    return 1;
}

/* Every ten seconds of the race: how long they took by this PC's clock, and how far the player's kart went */
static void pace_told(const float *p) {
    static float clock, last[3], way;
    static double began;
    static int frames;
    struct timespec now = {0};
    timespec_get(&now, TIME_UTC);
    const double wall = (double)now.tv_sec + 1e-9 * (double)now.tv_nsec;
    const float race = rr_race_clock(), step = hypotf(p[0] - last[0], p[1] - last[1]);
    memcpy(last, p, sizeof last);
    if (race < clock || race <= 0 || race - clock > 30) { clock = race, began = wall, way = 0, frames = 0; return; }
    if (step < 1000) way += step;       /* not through a portal */
    frames++;
    if (race - clock < 10) return;
    printf("Crossworld: %.2f s of race in %.2f s, %.0f frames a second, the kart at %.0f units a second\n", race - clock, wall - began, frames / (wall - began), way / (race - clock));
    fflush(stdout);
    clock = race, began = wall, way = 0, frames = 0;
}

/* Who went through a moment ago, and where to: two karts side by side came out one inside the other, and stood still; and
 * the game takes a kart that jumps for one that went all the way there, through what the other track has below its road,
 * and sent for the mask */
static struct { void *kart; float at[3], clock; } arrived[8];
#define KART_WIDE 260.0f
#define ARRIVING 0.35f

static int just_arrived(const void *kart) {
    for (int i = 0; i < 8; i++)
        if (kart && arrived[i].kart == kart && fabsf(rr_race_clock() - arrived[i].clock) < ARRIVING) return 1;
    return 0;
}

static int room_at(const void *kart, const float *at) {
    for (int i = 0; i < 8; i++) {
        float p[3];
        void *other = rr_kart_of(i, 0);
        if (arrived[i].kart && arrived[i].kart != kart && fabsf(rr_race_clock() - arrived[i].clock) < 0.05f &&
            hypotf(arrived[i].at[0] - at[0], arrived[i].at[1] - at[1]) < KART_WIDE) return 0;
        if (!other || other == kart) continue;
        game.position(p, other);
        if (hypotf(p[0] - at[0], p[1] - at[1]) < KART_WIDE && fabsf(p[2] - at[2]) < 300) return 0;
    }
    return 1;
}

static void ABI taken_back(char *respawn, int why, void *point) {
    void *kart = RR_AT(respawn, 0x18, void *);
    if (count && !RR_AT(respawn, 0x5c, int32_t)) {
        float p[3];
        const int ours = just_arrived(kart);
        game.position(p, kart);
        printf("Crossworld: a kart to be taken back (%d) at %.0f %.0f %.0f%s\n", why, p[0], p[1], p[2], ours ? ": it has just arrived, no" : "");
        fflush(stdout);
        if (ours) return;
    }
    game.taken_back(respawn, why, point);
}

/* One in some hundreds of the others' laps ends against something for good: the mask takes back who has not moved for so long */
#define STILL 6.0f
/* The lab: every solid of an added track that is not where its track is (the physics' table of bodies: +0x30 the place,
 * +0x50 the box it takes, in 65536 steps from edge to edge, +0x88 whose it is) */
static void lost_solids(void) {
    char *bodies = RR_AT(rr_ptr(0x2ac1b58), 0x38, char *);
    const int n = bodies ? RR_AT(bodies, 0x2c, int32_t) & 0x3fffffff : 0;
    int solids = 0, owned = 0, wrong = 0;
    for (int id = 1; id < n; id++) {
        const char *body = RR_AT(bodies, 0x20, char *) + (size_t)id * 0x90;
        const uint16_t *box = &RR_AT(body, 0x50, uint16_t);
        const uintptr_t owner = RR_AT(body, 0x88, uintptr_t) & ~(uintptr_t)3;
        if (!(RR_AT(body, 0x40, uint32_t) & 1) || !owner || (owner & 7)) continue;        /* only what does not move */
        solids++;
        const int w = world_of_entity((void *)owner);
        const float x = (box[0] + box[4]) * 0.5f * 14.35f - 235234, y = (box[1] + box[5]) * 0.5f * 14.43f - 236426;
        if (w > 0) owned++;
        if (w > 0 ? x > worlds[w].low[0] + worlds[w].at[0] - 25000 && x < worlds[w].high[0] + worlds[w].at[0] + 25000 &&
                    y > worlds[w].low[1] + worlds[w].at[1] - 25000 && y < worlds[w].high[1] + worlds[w].at[1] + 25000
                  : RR_AT(body, 0x30, float) != 0 || RR_AT(body, 0x34, float) != 0 || box[0] == 0 || box[4] == 0 || id < 60) continue;
        if (wrong++ < 40)
            printf("Crossworld lab: stray solid %d of %s: at %.0f %.0f, its middle at %.0f %.0f, %.0f by %.0f, filter %x, a %s\n", id, worlds[w].zone, RR_AT(body, 0x30, float) / METRES,
                   RR_AT(body, 0x34, float) / METRES, x, y, (box[4] - box[0]) * 14.35f, (box[5] - box[1]) * 14.43f, RR_AT(body, 0x44, uint32_t), RR_AT((char *)meta_of((void *)owner), 0x10, char *));
    }
    printf("Crossworld lab: %d solids, %d of the added tracks, %d strays\n", solids, owned, wrong);
    fflush(stdout);
}

static void stuck(void) {
    static struct { void *kart; float at[3], since; } was[8];
    char *racers = rr_ptr(RR_D_RACER_MANAGER);
    void *list = racers ? RR_AT(racers, 0x10, void *) : 0;
    const float clock = rr_race_clock();
    static int looked;
    if (clock < 1) looked = 0;
    else if (lab_level[0] && !looked && clock > 4) looked = 1, lost_solids();
    for (int i = 0; i < rr_count(list) && i < 8; i++) {
        char *racer = rr_item(list, i);
        void *kart = racer ? rr_handle_object((void **)(racer + 0x20)) : 0;
        if (!kart) { was[i].kart = 0; continue; }
        float p[3];
        game.position(p, kart);
        const float away = hypotf(hypotf(p[0] - was[i].at[0], p[1] - was[i].at[1]), p[2] - was[i].at[2]);
        if (was[i].kart != kart || clock < was[i].since || clock < 5 || away > 250) {
            was[i].kart = kart, memcpy(was[i].at, p, sizeof p), was[i].since = clock;
            continue;
        }
        if (clock - was[i].since < STILL || RR_AT(racer, 0x8c, uint8_t) || !RR_AT(racer, 0xb0, uint8_t)) continue;
        char *respawn = RR_AT(racer, 0x40, uint8_t) ? rr_component(kart, 0x2ac5948) : 0;       /* CKartRespawnComponent */
        const int w = world_of_racer(racer);
        printf("Crossworld: racer %d has not moved for %.0f s: in %s, at %.0f %.0f %.0f of it, lap %d%s\n", i, STILL, worlds[w].zone, p[0] - worlds[w].at[0],
               p[1] - worlds[w].at[1], p[2] - worlds[w].at[2], RR_AT(racer, 0x50, int32_t), respawn && !RR_AT(respawn, 0x5c, int32_t) ? ": taken back" : "");
        fflush(stdout);
        was[i].since = clock;
        if (respawn && !RR_AT(respawn, 0x5c, int32_t)) game.taken_back(respawn, 0, 0);
    }
}

static void go(char *racer, int from, int to) {
    void *kart = rr_handle_object((void **)(racer + 0x20));
    float p[3], a[3];
    struct carried c;
    if (!kart) return;
    game.position(p, kart);
    game.angles(a, kart);
    if (!carry(kart, p, from, to, 0, 0, 0, &c)) return;
    static const float beside[][2] = {{-1, 0}, {1, 0}, {-2, 0}, {2, 0}, {0, 1}, {-1, 1}, {1, 1}};
    int moved = 0;
    for (int i = 0; i < 7 && !room_at(kart, c.at); i++) {
        struct carried other;
        if (!carry(kart, p, from, to, 0, beside[i][0] * KART_WIDE, beside[i][1] * KART_WIDE, &other) || !(other.known & 2) ||
            fabsf(other.at[2] - c.at[2]) > 150 || !room_at(kart, other.at)) continue;
        c = other, moved = i + 1;
        break;
    }
    const float degrees[3] = {0, 0, (a[2] + c.turn) * 57.29578f};
    void *callback[2] = {0, 0};
    int slot = 0;
    for (int i = 0; i < 8; i++) {
        if (arrived[i].kart == kart) { slot = i; break; }
        if (!arrived[i].kart || arrived[i].clock < arrived[slot].clock) slot = i;
    }
    arrived[slot].kart = kart, arrived[slot].clock = rr_race_clock();
    memcpy(arrived[slot].at, c.at, sizeof c.at);
    game.teleport(0.0f, kart, c.at, degrees, 0, 0, callback);
    if (moved) printf("Crossworld: another kart was there: beside it (%d)\n", moved);
    if (kart == my_kart()) {
        move_camera(kart, p, c.at, c.turn);
        lab_trace = lab_level[0] ? 40 : 0;
        if (!portal.flashed) flash(kart);
    }
    printf("Crossworld: %.0f %.0f %.0f (%.2f), road %.0f, ground %.0f -> %.0f %.0f %.0f (%.2f), road %.0f%s%s\n", p[0], p[1], p[2], a[2],
           c.road_in, c.ground, c.at[0], c.at[1], c.at[2], degrees[2] / 57.29578f, c.road_out,
           c.known & 1 ? "" : ", no ground here", c.known & 2 ? "" : ", no ground there");
}

/* ---- the items ----
 * They go through the portals too, and after a racer who is on another track:
 *   warp orb   follows the road, section by section (0xf10350 gives the next one towards its target), and so it measures
 *              how far its target is: on another track that never ended, and the game stood still. After a track's line
 *              comes the next track's road.
 *   missile    goes straight to its target (0xf2a2e0: where it aims): the portal, for one on another track. As it is
 *              thrown it takes the nearest racer in front (0xf2b210): through the portal too, when it is near.
 *   bomb, a potion in the air and a bubble that was thrown: straight on.
 * Backwards they go to the track before. The PC that has the item moves it, as always (entity +0x3b, bit 0). */
enum { MISSILE, BOMB, POTION, BUBBLE };
static const char *const ITEMS[] = {"missile", "bomb", "potion", "bubble"};
static const int BEFORE[] = {0x74, 0x68, 0x64, 0xa8};         /* where it was a frame ago: from there on it looks for what it hits */
#define PORTAL_WIDE 1600.0f
#define THROWN 7000.0f                  /* a missile is thrown at a racer on the other side from as far as this */
static struct { char *item; float at[3]; int frame; } flying[32];

/* The track on the other side of the portal: of the line itself, or going back over it (-1: none) */
static int beyond(int w, int back) {
    const int laps = RR_AT(rr_ptr(RR_D_RACE_SETTINGS), 0xc, int32_t);
    if (laps > count) return (w + (back ? count - 1 : 1)) % count;
    return back ? w - 1 : w + 1 < count && w + 1 < laps ? w + 1 : -1;
}

/* How far past a track's line, along its road (less than 0: before it); `aside`: how far from its middle */
static float past_line(const float *p, int w, float *aside) {
    const float *line = &RR_AT(worlds[w].line, 0x50, float), x = p[0] - line[0], y = p[1] - line[1];
    if (aside) *aside = fmaxf(fabsf(y * line[3] - x * line[4]), fabsf(p[2] - line[2]) - 1000);
    return x * line[3] + y * line[4];
}

/* ---- by a portal ----
 * What waits on the other side cannot be seen: who goes through was blown up by a TNT left there, or was under Android
 * Alley's train (the user, 2026-12-26). So nothing crushes a kart as it goes through and a moment after (items do hit
 * it: a portal is no refuge from an orb), and nobody leaves anything on the road there. */
#define SHELTER_SECONDS 1.5f
#define SHELTER_BEFORE 900.0f
#define NO_ITEMS_BEFORE 900.0f
#define NO_ITEMS_AFTER 4400.0f

static int by_portal(const float *p, int w, float before, float after) {
    float aside;
    const float past = past_line(p, w, &aside);
    if (aside > PORTAL_WIDE) return 0;
    if (past < 0) return past > -before && beyond(w, 0) >= 0;
    return past < after && (w || RR_AT(rr_ptr(RR_D_RACE_SETTINGS), 0xc, int32_t) > count);
}

int runtime_crossworld_sheltered(void *kart) {
    if (count < 2 || !worlds[0].line || !kart || rr_race_clock() <= 0) return 0;
    for (int i = 0; i < 8; i++) {
        const float ago = rr_race_clock() - arrived[i].clock;
        if (arrived[i].kart == kart && ago >= 0 && ago < SHELTER_SECONDS) return 1;
    }
    char *racer = rr_racer_of(kart);
    if (!racer || RR_AT(racer, 0x8c, uint8_t)) return 0;
    float p[3];
    game.position(p, kart);
    return by_portal(p, world_of_racer(racer), SHELTER_BEFORE, 0);
}

/* A kart may not leave a TNT, a Nitro or a potion on the road there (0xf0b070, a kart uses its item, through
 * runtime_replay.c's gate: 1 = refused, it keeps it), as Tacho's patch does by the portals of Spyro Circuit and Hyper
 * Spaceway. What flies (and a potion thrown forwards) goes through the portal. */
int runtime_crossworld_blocks_item(void *controller) {
    enum { CRATE = 2, BEAKER = 3 };                                 /* EPowerUpType */
    char *kart = count > 1 && worlds[0].line && controller && rr_race_clock() > 0 ? RR_AT(controller, 0x18, char *) : 0;
    char *racer = kart && (RR_AT(kart, 0x3b, uint8_t) & 1) ? rr_racer_of(kart) : 0;
    void *stored = racer && !RR_AT(racer, 0x8c, uint8_t) ? RR_AT(controller, 0x30, void *) : 0;
    if (!stored || !rr_handle_object(&stored)) return 0;
    const int type = rr_item_type(stored);
    if (type != CRATE && (type != BEAKER || RR_AT(controller, 0x28, int32_t) == 0)) return 0;       /* _launchDirection 0: forwards */
    float p[3];
    game.position(p, kart);
    if (!by_portal(p, world_of_racer(racer), NO_ITEMS_BEFORE, NO_ITEMS_AFTER)) return 0;
    static void *told;
    if (told != stored) printf("Crossworld: a racer may not leave its item by a portal of %s\n", worlds[world_of_racer(racer)].zone), fflush(stdout);
    told = stored;
    return 1;
}

/* The game holds a hop's rise down in Turbo Track, by the name of the map it loads (0xe5437f; the controller's
 * _hackTurboTrackClampHopSpeedZ): with that one the first, every hop of the other six was pushed down too. */
static void hops(void) {
    char *racers = rr_ptr(RR_D_RACER_MANAGER);
    void *list = racers ? RR_AT(racers, 0x10, void *) : 0;
    for (int i = 0; i < rr_count(list) && i < 8; i++) {
        char *racer = rr_item(list, i);
        void *kart = racer ? rr_handle_object((void **)(racer + 0x20)) : 0;
        char *controller = kart ? rr_component(kart, RR_D_KART_CONTROLLER_META) : 0;
        if (controller) RR_AT(controller, 0x28c, uint8_t) = !strcmp(worlds[world_of_racer(racer)].zone, "t122_turbo_track");
    }
}

static void set_section(char *bomb, char *section) {
    void **slot = &RR_AT(bomb, 0x60, void *), *old = *slot;
    if (!section || old == section) return;
    __atomic_fetch_add(&RR_AT(section, 8, int32_t), 1, __ATOMIC_SEQ_CST);
    *slot = section;
    if (old) game.release(old);
}

static void item_through(char *item, int kind) {
    char *entity = count && worlds[0].line ? RR_AT(item, 0x18, char *) : 0;
    if (!entity || !(RR_AT(entity, 0x3b, uint8_t) & 1)) return;
    float p[3], was[3];
    game.position(p, entity);
    int k = -1, spare = 0;
    for (int i = 0; i < 32; i++) {
        if (flying[i].item == item && frame_number - flying[i].frame <= 3) k = i;
        if (flying[i].frame < flying[spare].frame) spare = i;
    }
    const int w = world_at(p);
    memcpy(was, k >= 0 ? flying[k].at : p, sizeof was);
    if (k < 0) {                        /* just thrown: from its racer, who can be on the other side of the line */
        void *thrower = rr_handle_object(&RR_AT(item, 0x28, void *));
        float from[3];
        if (thrower) game.position(from, thrower);
        if (thrower && hypotf(from[0] - p[0], from[1] - p[1]) < 2500) memcpy(was, from, sizeof was);
        k = spare, flying[k].item = item;
    }
    memcpy(flying[k].at, p, sizeof p);
    flying[k].frame = frame_number;
    float aside;
    const float now = past_line(p, w, &aside), then = past_line(was, w, 0);
    if (aside > PORTAL_WIDE || (now >= 0) == (then >= 0) || hypotf(p[0] - was[0], p[1] - was[1]) > 3000) return;
    const int back = now < 0, to = beyond(w, back);
    struct carried c;
    if (to < 0) return;
    if (!carry(item, p, w, to, back, 0, 0, &c)) {
        printf("Crossworld: a %s could not go from %s to %s\n", ITEMS[kind], worlds[w].zone, worlds[to].zone), fflush(stdout);
        return;
    }
    float a[3], way[3], turned[3];
    game.angles(a, entity);
    way[0] = cosf(a[1]) * cosf(a[2]), way[1] = cosf(a[1]) * sinf(a[2]), way[2] = -sinf(a[1]);
    turn_xy(way, cosf(c.turn), sinf(c.turn));
    game.to_angles(turned, way);
    float speed[3];
    memcpy(speed, &RR_AT(entity, 0x60, float), sizeof speed);
    game.set_position(entity, c.at);
    game.set_angles(entity, turned);
    turn_xy(speed, cosf(c.turn), sinf(c.turn));
    game.set_velocity(entity, speed);
    memcpy(&RR_AT(item, BEFORE[kind], float), c.at, sizeof c.at);
    memcpy(flying[k].at, c.at, sizeof c.at);
    if (kind == BOMB) {                 /* off the road it follows it would go off */
        void *near_line = RR_AT(worlds[to].line, back ? 0x40 : 0x38, void *);
        set_section(item, rr_count(near_line) ? rr_item(near_line, 0) : 0);
    } else if (kind == POTION) {
        turn_xy(&RR_AT(item, 0x48, float), cosf(c.turn), sinf(c.turn));
        RR_AT(item, 0x90, float) += c.at[2] - p[2];
    }
    void *trail = rr_find_component(entity, rr_ptr(D_TRAIL));
    if (trail) game.trail_cut(trail);
    printf("Crossworld: a %s goes %s from %s to %s: %.0f %.0f %.0f -> %.0f %.0f %.0f\n", ITEMS[kind], back ? "back" : "on", worlds[w].zone,
           worlds[to].zone, p[0], p[1], p[2], c.at[0], c.at[1], c.at[2]);
    fflush(stdout);
}

#define ITEM(kind, name) static void ABI name(char *item, void *a, void *b, void *c) { item_through(item, kind); game.item[kind](item, a, b, c); }
ITEM(MISSILE, missile_flies)
ITEM(BOMB, bomb_rolls)
ITEM(POTION, potion_flies)

/* Each frame of a bubble (0xe359d0: thrown, _shieldState 4, it flies on, 0xe38b00, whose beginning the recorder has) */
static void ABI bubble_frame(char *item, void *a, void *b, void *c) {
    if (RR_AT(item, 0xd0, int32_t) != 4) return;
    item_through(item, BUBBLE);
    game.item[BUBBLE](item, a, b, c);
}

static void ABI missile_aims(float *out, char *missile) {
    game.aim(out, missile);
    char *entity = count && worlds[0].line ? RR_AT(missile, 0x18, char *) : 0;
    if (!entity || !rr_handle_object(&RR_AT(missile, 0xb0, void *))) return;
    float p[3], place[3], way[3];
    game.position(p, entity);
    const int w = world_at(p), t = world_at(out);
    if (w == t) return;
    const int back = beyond(w, 0) != t && beyond(w, 1) == t;
    if (beyond(w, back) < 0 || !road(worlds[w].line, back ? -200 : 200, place, way)) return;
    const float on = back ? -600 : 600;
    out[0] = place[0] + on * way[0], out[1] = place[1] + on * way[1], out[2] = place[2] + 60;
}

/* The game's own rule: nobody of the thrower's team (an entity's tags, +0x78, bits 22 to 33), nobody out of reach */
static int fair_game(const char *kart, const char *thrower) {
    const uint64_t teams = 0xfffull << 22, its = RR_AT(kart, 0x78, uint64_t) & teams, mine = thrower ? RR_AT(thrower, 0x78, uint64_t) & teams : 0;
    const char *state = RR_AT(kart, 0xb0, const char *);
    if (kart == thrower || (mine && its == mine)) return 0;
    return !state || !(RR_AT(RR_AT(state, 0x28, const char *), 0x20, uint8_t) & 2);
}

static void **ABI missile_chooses(void **out, char *missile) {
    void **result = game.choose(out, missile);
    char *entity = count && worlds[0].line ? RR_AT(missile, 0x18, char *) : 0, *racers = rr_ptr(RR_D_RACER_MANAGER);
    if (!entity || !racers) return result;
    float p[3], a[3], q[3], aside, least = THROWN;
    game.position(p, entity);
    const int w = world_at(p);
    void *chosen = rr_handle_object(out), *best = 0;
    if (chosen) {
        game.position(q, chosen);
        if (world_at(q) == w) return result;
    }
    game.angles(a, entity);
    const float *line = &RR_AT(worlds[w].line, 0x50, float), past = past_line(p, w, &aside);
    const float towards = cosf(a[2]) * line[3] + sinf(a[2]) * line[4];
    const int back = towards < 0, to = beyond(w, back);
    if (to >= 0 && fabsf(towards) > 0.5f && aside < 3 * PORTAL_WIDE && (back ? past >= 0 : past <= 0) && fabsf(past) < THROWN) {
        void *list = RR_AT(racers, 0x10, void *);
        const char *thrower = rr_handle_object(&RR_AT(missile, 0x28, void *));
        for (int i = 0; i < rr_count(list); i++) {
            char *racer = rr_item(list, i);
            void *kart = racer && !RR_AT(racer, 0x8c, uint8_t) && !RR_AT(racer, 0xc0, uint8_t) ? rr_handle_object((void **)(racer + 0x20)) : 0;
            if (!kart || world_of_racer(racer) != to || !fair_game(kart, thrower)) continue;
            game.position(q, kart);
            const float there = past_line(q, to, 0) * (back ? -1 : 1);
            if (there > -100 && there < least) least = there, best = kart;
        }
    }
    game.make_handle(out, best);
    printf("Crossworld: a missile thrown in %s at %s%s\n", worlds[w].zone, best ? "a racer in " : "nobody", best ? worlds[to].zone : "");
    fflush(stdout);
    return result;
}

static char *ABI orb_next(char *orb, void **target, char *section) {
    char *line = count && section ? RR_AT(section, 0x18, char *) : 0;
    const int w = line && is_lap(line) ? world_of_line(line) : -1;
    void *kart = w >= 0 ? rr_handle_object(target) : 0;
    char *racer = kart ? rr_racer_of(kart) : 0;
    if (!racer || world_of_racer(racer) == w) return game.orb_next(orb, target, section);
    const int to = (w + 1) % count;
    char other[0x20] = {0};
    RR_AT(other, 0x18, char *) = worlds[to].line;
    char *next = game.orb_next(orb, target, other), *caller = __builtin_return_address(0);
    if (!next || caller < game.orb_update || caller >= game.orb_update + 3495) return next;     /* it only measures */
    float p[3];
    RR_AT(other, 0x10, void *) = RR_AT(next, 0x10, void *);
    game.orb_jump(orb, other);
    game.position(p, RR_AT(orb, 0x18, void *));
    memcpy(&RR_AT(orb, 0x64, float), p, sizeof p);      /* where it goes to: it is reached little by little */
    memcpy(&RR_AT(orb, 0x70, float), p, sizeof p);
    memset(&RR_AT(orb, 0x7c, float), 0, sizeof p);
    printf("Crossworld: a warp orb (%p) goes from %s to %s, at %.0f %.0f %.0f\n", (void *)orb, worlds[w].zone, worlds[to].zone, p[0], p[1], p[2]);
    fflush(stdout);
    return next;
}

/* ---- the minimap ----
 * A track's own script sets the minimap up as the countdown starts (CGuiEventRacingMinimapSetup: +0x18 two corners of
 * the world, +0x28 the picture's size, +0x30 its turn, +0x34 which way it lies, +0x38 the picture's material), each
 * track's on a minimap of its own. Only the race's own is used: the others' set-ups are kept, and given to it when the
 * player gets there. The corners are y, x on a map that lies on its side (ways 0 and 1), else x, y. */
static void map_state(int save) {
    void *icons = RR_AT(map.behavior, 0x10, void *);
    float *mine[] = {&map.turn, &map.mirror}, *its[] = {&RR_AT(map.place, 0x80, float), &RR_AT(map.place, 0x84, float)};
    for (int k = 0; k < 2; k++) *(save ? mine[k] : its[k]) = *(save ? its[k] : mine[k]);
    for (int i = 0; i < rr_count(icons) && i < MAP_ICONS; i++) {
        char *icon = rr_item(icons, i);
        if (!icon) continue;
        if (save) map.icon_turn[i] = RR_AT(icon, 0x80, float), map.icon_mirror[i] = RR_AT(icon, 0x84, float);
        else RR_AT(icon, 0x80, float) = map.icon_turn[i], RR_AT(icon, 0x84, float) = map.icon_mirror[i];
    }
}

static void ABI minimap_event(char *behavior, char *event, char *place) {
    if (count && meta_of(event) == rr_ptr(D_MINIMAP_SETUP)) {
        const float *c = &RR_AT(event, 0x18, float);
        int w = -1;
        for (int i = 0; i < count; i++) {
            const float *own = worlds[i].corners;
            const int its = own && ((!memcmp(c, own, 16)) || (c[0] == own[2] && c[1] == own[3] && c[2] == own[0] && c[3] == own[1]));
            if (its && (w < 0 || (RR_AT(worlds[w].map, 0, void *) && !RR_AT(worlds[i].map, 0, void *)))) w = i;
        }
        const int way = RR_AT(event, 0x34, int32_t), side = way == 0 || way == 1;
        printf("Crossworld: the minimap of %s, from %.0f %.0f to %.0f %.0f, turned %.0f, way %d, on %p\n", w < 0 ? "?" : worlds[w].zone,
               c[0], c[1], c[2], c[3], RR_AT(event, 0x30, float), way, (void *)behavior);
        fflush(stdout);
        if (w >= 0) {
            memcpy(worlds[w].map, event, sizeof worlds[w].map);
            for (int k = 0; k < 4; k++) RR_AT(worlds[w].map, 0x18 + 4 * k, float) += worlds[w].at[(k & 1) ^ side];
        }
        if (w) return;
        map.behavior = behavior, map.place = place;
        map_state(1);
    }
    game.minimap_event(behavior, event, place);
}

/* What is on another track is not on this one's map. An orb's mark keeps the map it was made on: it is given today's. */
static float map_corners[5];
static void ABI racer_icon(char *behavior, char *place) {
    game.racer_icon(behavior, place);
    char *racer = count && worlds[0].line ? rr_handle_object((void **)(behavior + 0x28)) : 0;
    if (!racer) return;
    memcpy(map_corners, behavior + 0x18, 16);
    memcpy(&map_corners[4], behavior + 0x38, 4);
    if (lab_level[0]) {
        static int n;
        char *top = rr_handle_object((void **)(behavior + 0x10));
        if (n++ % 1201 == 0) printf("Crossworld lab: icon %p of %s: flags %x at %.0f %.0f %.0f, turn %.1f %.1f, size %.0f %.0f; corners %.0f %.0f %.0f %.0f, way %d; map %p, %.0f %.0f, flags %x\n",
            (void *)place, worlds[world_of_racer(racer)].zone, RR_AT(place, 0xc, uint32_t), RR_AT(place, 0x60, float), RR_AT(place, 0x64, float), RR_AT(place, 0x68, float),
            RR_AT(place, 0x80, float), RR_AT(place, 0x84, float), RR_AT(place, 0x90, float), RR_AT(place, 0x94, float), map_corners[0], map_corners[1], map_corners[2], map_corners[3],
            RR_AT(behavior, 0x38, int32_t), (void *)top, top ? RR_AT(top, 0x90, float) : -1, top ? RR_AT(top, 0x94, float) : -1, top ? RR_AT(top, 0xc, uint32_t) : 0);
    }
    if (world_of_racer(racer) != shown) RR_AT(place, 0xc, uint32_t) |= 0x1400;
}

static void ABI orb_icon(char *behavior, char *place) {
    if (count && map_corners[0] != map_corners[2]) {
        memcpy(behavior + 0x28, map_corners, 16);
        memcpy(behavior + 0x38, &map_corners[4], 4);
    }
    game.orb_icon(behavior, place);
    char *orb = count && worlds[0].line ? rr_handle_object((void **)(behavior + 0x40)) : 0;
    float p[3];
    if (orb) game.position(p, orb);
    if (!orb || world_at(p) == shown) return;
    for (int at = 0x10; at <= 0x18; at += 8)
        if (RR_AT(behavior, at, char *)) RR_AT(RR_AT(behavior, at, char *), 0xc, uint32_t) |= 0x1400;
}

static void show_minimap(int w) {
    if (!map.behavior || !RR_AT(worlds[w].map, 0, void *)) return;
    map_state(0);
    game.minimap_event(map.behavior, worlds[w].map, map.place);
}

/* ---- the song ----
 * The game's music (0xb2c880, with a CGameSoundMusicSettings) has a song playing and one ready: +0x10 of what it is asked
 * makes a song the one ready, and +0x30 (_flipStreams) changes one for the other. A race asks for its track's song so, and
 * for its last lap's (its script, "Final lap!"), the masks' too, and the change back when they end: what is asked for
 * with no song is the change, and on another track, or after one, it has to be to that track's. With neither song nor
 * change it is only how loud the song's pairs are (runtime_own_songs.c), at the start and on the last lap. */
enum { SONG = 0, LAST_LAP = 9 };        /* _traversalStream and _combatStream: where in a world's songs */

static int on_last_lap(char *racer) { return RR_AT(racer, 0x50, int32_t) >= RR_AT(rr_ptr(RR_D_RACE_SETTINGS), 0xc, int32_t); }

static void *song_of(int w, int last_lap) {
    void **songs = worlds[w].songs;
    return !songs ? 0 : last_lap && songs[LAST_LAP] ? songs[LAST_LAP] : songs[SONG];
}

static void ABI song_asked(void *music, char *settings) {
    char *racer = count && settings ? rr_racer_of(my_kart()) : 0, copy[0x78];
    if (racer && !RR_AT(racer, 0x8c, uint8_t)) {
        const int w = world_of_racer(racer), last = on_last_lap(racer);
        void *song = RR_AT(settings, 0x10, void *);
        const int none = !song && !rr_count(RR_AT(settings, 0x18, void *)), change = none && RR_AT(settings, 0x30, uint8_t);
        printf("Crossworld: music asked for in %s, lap %d: %p, mix %d %p, change %d%s\n", worlds[w].zone, RR_AT(racer, 0x50, int32_t), song,
               RR_AT(settings, 0x38, int32_t), RR_AT(settings, 0x40, void *), RR_AT(settings, 0x30, uint8_t), none ? "" : ", as asked");
        if (none && (w || RR_AT(racer, 0x50, int32_t) > 1) && (!change || song_of(w, last))) {
            memcpy(copy, settings, sizeof copy);
            if (change) {
                RR_AT(copy, 0x10, void *) = song_on = song_of(w, last);
                if (last) song_due = 0;
            }
            runtime_own_songs_mix(copy, worlds[w].zone);
            settings = copy;
        }
        fflush(stdout);
    }
    game.song(music, settings);
}

static void play_song(int w, int last_lap) {
    char *music = rr_ptr(D_MUSIC), *model = 0;
    for (int at = 0xa8; music && !model && at <= 0xb8; at += 8) model = RR_AT(music, at, char *);
    void *song = song_of(w, last_lap);
    if (!song || !model) { printf("Crossworld: no song for %s\n", worlds[w].zone); return; }
    if (song == song_on) return;                                    /* the game's script came first */
    song_on = song;
    char settings[0x78];                                            /* the game keeps a copy of them */
    memcpy(settings, model, sizeof settings);
    RR_AT(settings, 0x10, void *) = song;
    memset(settings + 0x18, 0, 0x18);                               /* no other song, no stingers */
    RR_AT(settings, 0x30, uint8_t) = 1;                             /* _flipStreams */
    RR_AT(settings, 0x34, float) = 0.4f;                            /* _fadeTime */
    RR_AT(settings, 0x48, uint8_t) = 0;                             /* at once */
    RR_AT(settings, 0x5c, int32_t) = 0;
    RR_AT(settings, 0x60, uint8_t) = 0;
    runtime_own_songs_mix(settings, worlds[w].zone);
    game.play_song(settings);
}

/* ---- the portal ---- */
static char *piece_files(int w) {                                   /* a track's files, the race's own too */
    char *piece = w ? worlds[w].piece : level_now ? RR_AT(level_now, 0x98, char *) : 0;
    return piece ? RR_AT(piece, 0x58, char *) : 0;
}

static void find_effects(char *dir, int depth) {
    if (!dir || depth > 8 || RR_AT(dir, 0x28, int32_t) != 2) return;
    char **files = RR_AT(dir, 0x88, char **), *table = RR_AT(dir, 0x68, char *);
    file_pair *names = table ? RR_AT(table, 0x38, file_pair *) : 0;
    for (int i = 0; files && names && i < RR_AT(dir, 0x78, int32_t); i++) {
        if (!files[i] || !names[i][0] || !names[i][1]) continue;
        if (!strcmp(names[i][0], "pkg")) find_effects(files[i], depth + 1);
        if (strcmp(names[i][0], "effect") || !is_a(files[i], D_DIRECTORY)) continue;
        void *list = RR_AT(files[i], 0x28, void *);
        for (int e = 0; e < EFFECTS; e++)
            for (int k = 0; !portal.effects[e] && has(names[i][1], EFFECT_FILES[e]) && k < rr_count(list); k++)
                if (is_a(rr_item(list, k), D_EFFECT)) portal.effects[e] = rr_item(list, k);
    }
}

/* Hyper Spaceway has the picture of where a portal goes on a model of its map's, a bowl behind the portal, and its effects are
 * what turns in front of it. Here a copy of its second portal's effect draws that model and nothing else (a copy: with that
 * track in the race, its own portals stay as they are). The effect's first part's list (+0x70, _updateStack) ends with a
 * track, a size, a colour and a CVfxDrawModelOperator (+0x18 the model's name, +0x40 the model). The size becomes an
 * igVfxSizeOperator (+0x14 wide, deep, high) of another part's. */
static void *memory_of(void *object) {                              /* the pool it is in */
    char *memory = rr_ptr(D_MEMORY), *pools = memory && RR_AT(memory, 0x6c, uint8_t) ? RR_AT(memory, 0x38, char *) : 0;
    return pools ? RR_AT(pools, 0x20, void **)[RR_AT(object, 8, uint32_t) >> 22] : 0;
}

static struct { _Alignas(16) char effect[0x50], part[0x78], list[0x28], size[0x20], draw[0x50]; void *parts[1], *items[4]; } disc;
static void *copy_of(void *to, const void *from, size_t size) {
    memcpy(to, from, size);
    RR_AT(to, 8, uint32_t) = (RR_AT(to, 8, uint32_t) & ~0x3fffffu) | 0x10000;       /* held for ever, and no handle to it yet */
    return to;
}

static void *picture_effect(char *effect) {
    char *first = effect && rr_count(effect) > 1 ? rr_item(effect, 0) : 0, *second = first ? rr_item(effect, 1) : 0;
    char *list = first ? RR_AT(first, 0x70, char *) : 0, *start = second ? RR_AT(second, 0x68, char *) : 0, *size = 0;
    const int n = rr_count(list);
    char *draw = n >= 4 ? rr_item(list, n - 1) : 0;
    for (int i = 0; i < rr_count(start); i++)
        if (rr_item(start, i) && meta_of(rr_item(start, i)) == rr_ptr(D_EFFECT_SIZE)) size = rr_item(start, i);
    if (!draw || !size || meta_of(draw) != rr_ptr(D_EFFECT_MODEL)) return 0;
    void *model = game.model_by_name(PICTURE_MODEL, memory_of(effect));
    if (!model) return 0;
    disc.items[0] = rr_item(list, n - 4), disc.items[1] = copy_of(disc.size, size, sizeof disc.size), disc.items[2] = rr_item(list, n - 2);
    disc.items[3] = draw = copy_of(disc.draw, draw, sizeof disc.draw);
    memcpy(&RR_AT(disc.size, 0x14, float), picture_size, sizeof picture_size);
    RR_AT(disc.size, 0xc, uint32_t) |= 8;                           /* one of the list's, not of the start's */
    RR_AT(draw, 0x18, char *) = game.string(rr_ptr(D_STRINGS), PICTURE_MODEL);
    RR_AT(draw, 0x40, void *) = 0;
    game.make_handle(&RR_AT(draw, 0x40, void *), model);
    copy_of(disc.list, list, sizeof disc.list);
    RR_AT(disc.list, 0xc, int32_t) = 4, RR_AT(disc.list, 0x20, void **) = disc.items;
    disc.parts[0] = copy_of(disc.part, first, sizeof disc.part);
    RR_AT(disc.part, 0x70, void *) = disc.list;
    copy_of(disc.effect, effect, sizeof disc.effect);
    RR_AT(disc.effect, 0xc, int32_t) = 1, RR_AT(disc.effect, 0x20, void **) = disc.parts;
    return disc.effect;
}

/* The ring without its first part, a ball that shows a place of Crash 3 and would hide the picture */
static struct { _Alignas(16) char effect[0x50]; void *parts[16]; } rim;
static void *ring_effect(char *effect) {
    const int n = effect ? rr_count(effect) : 0;
    if (n < 2 || n > (int)(sizeof rim.parts / sizeof *rim.parts)) return effect;
    for (int i = 1; i < n; i++) rim.parts[i - 1] = rr_item(effect, i);
    copy_of(rim.effect, effect, sizeof rim.effect);
    RR_AT(rim.effect, 0xc, int32_t) = n - 1, RR_AT(rim.effect, 0x20, void **) = rim.parts;
    return rim.effect;
}

/* A picture as the materials use it: made for the GPU (0x13d4d50), it begins with its T# */
static char *texture_of(void *image) {
    char texture[0x38] = {0};
    RR_AT(texture, 0x18, int32_t) = 1;                              /* _usage, as theirs */
    RR_AT(texture, 0x20, void *) = image;
    game.make_texture(texture);
    return RR_AT(texture, 0x30, char *);
}

/* The tracks' pictures, and the textures of the portal's material that show where it goes */
static void find_pictures(char *dir, int depth) {
    if (!dir || depth > 8 || RR_AT(dir, 0x28, int32_t) != 2) return;
    char **files = RR_AT(dir, 0x88, char **), *table = RR_AT(dir, 0x68, char *);
    file_pair *names = table ? RR_AT(table, 0x38, file_pair *) : 0;
    for (int i = 0; files && names && i < RR_AT(dir, 0x78, int32_t); i++) {
        if (!files[i] || !names[i][0] || !names[i][1]) continue;
        if (!strcmp(names[i][0], "pkg")) find_pictures(files[i], depth + 1);
        const char *at = !strcmp(names[i][0], "texture") ? strstr(names[i][1], PICTURE_FILE) : 0;
        const int material = !strcmp(names[i][0], "material_instances") && has(names[i][1], "t255_portal");
        if (!(at || material) || !is_a(files[i], D_DIRECTORY)) continue;
        void *list = RR_AT(files[i], 0x28, void *);
        for (int k = 0; k < rr_count(list); k++) {
            char *object = rr_item(list, k), *set = material && object && is_a(object, D_MATERIAL) ? RR_AT(object, 0x58, char *) : 0, name[64];
            for (int w = 0; at && w < count; w++) {
                const size_t n = strlen(picture_of(worlds[w].zone, name, sizeof name));
                if (object && !worlds[w].picture && !strncasecmp(at + sizeof PICTURE_FILE - 1, name, n) && at[sizeof PICTURE_FILE - 1 + n] == '`' && is_a(object, D_IMAGE))
                    worlds[w].picture = texture_of(object);
            }
            for (int t = 0; set && t < RR_AT(set, 0x10, int32_t) && t < 64; t++) {
                char *texture = RR_AT(set, 0x20, char **)[t], *image = texture && is_a(texture, D_TEXTURE) ? rr_handle_object((void **)(texture + 0x28)) : 0;
                char *drawn_as = image && has(RR_AT(image, 0x10, const char *), "fxt_portal_dest_01") ? RR_AT(texture, 0x30, char *) : 0;
                for (int s = 0; s < portal.screen_count; s++) if (portal.screens[s] == drawn_as) drawn_as = 0;
                if (!drawn_as || portal.screen_count >= 4) continue;
                memcpy(portal.own[portal.screen_count], drawn_as, TEXTURE);
                portal.screens[portal.screen_count++] = drawn_as;
            }
        }
    }
}

static void set_picture(const char *picture) {                      /* 0: its own */
    for (int i = 0; i < portal.screen_count; i++) memcpy(portal.screens[i], picture ? picture : portal.own[i], TEXTURE);
}

static void look_for_pictures(void) {
    if (portal.piece) find_pictures(RR_AT(portal.piece, 0x58, char *), 0);
    if (portal.pictures) find_pictures(RR_AT(portal.pictures, 0x58, char *), 0);
    for (int i = 0; !portal.piece && i < count; i++) find_pictures(piece_files(i), 0);
    int have = 0;
    for (int i = 0; i < count; i++) {
        have += worlds[i].picture != 0;
        if (!worlds[i].picture) printf("Crossworld: no picture of %s\n", worlds[i].zone);
    }
    void *shows = have == count && portal.screen_count ? picture_effect(portal.effects[PICTURE]) : 0;
    if (shows) portal.effects[PICTURE] = shows, portal.effects[RING] = ring_effect(portal.effects[RING]), portal.has_picture = 1;
    printf("Crossworld: %d pictures of %d tracks, %d screens, shown by %p\n", have, count, portal.screen_count, shows);
}

static void close_portal(void) {
    for (int i = 0; i < SHOWN; i++) {
        void *object = portal.shown[i] ? rr_handle_object(&portal.shown[i]) : 0;
        if (object) game.effect_end(object, 1);
        if (portal.shown[i]) game.make_handle(&portal.shown[i], 0);
    }
    if (portal.has_picture) set_picture(0);
    portal.at = -1;
}

static void open_portal(int w) {
    float way[3], road_at[3];
    if (!road(worlds[w].line, 0, road_at, way)) return;
    portal.at = w, portal.flashed = 0, portal.gain = 0;
    memcpy(portal.place, road_at, sizeof road_at);
    portal.place[2] += look[RING][1];
    if (portal.has_picture) set_picture(worlds[(w + 1) % count].picture);
    const float turn = atan2f(way[1], way[0]) * 57.29578f;
    for (int i = 0; i < SHOWN; i++) {
        void *object = 0;
        if (!portal.effects[i] || look[i][0] <= 0 || (portal.has_picture ? i == TUNNEL : i == SWIRL || i == PICTURE)) continue;
        const float at[3] = {road_at[0], road_at[1], road_at[2] + look[i][1]};
        game.effect_at(0, i == PICTURE ? PICTURE_LEAN : 0, turn + look[i][2], look[i][0], portal.effects[i], at, &object);
        game.make_handle(&portal.shown[i], object);
        if (object) game.release(object);
    }
    printf("Crossworld: %s's portal is open at %.0f %.0f %.0f, turned %.0f (tunnel %p, ring %p, picture %p of %s)\n", worlds[w].zone,
           portal.place[0], portal.place[1], portal.place[2], turn, portal.shown[TUNNEL], portal.shown[RING], portal.shown[PICTURE],
           portal.has_picture ? worlds[(w + 1) % count].zone : "nothing");
    effects_used("a portal opens");
}

/* Its sound: 48 kHz, two channels, 16 bits, played over and over; the game's thread says how loud */
static const int16_t (*loop)[2];
static unsigned loop_length;
static _Atomic float loop_loud;

static void load_loop(void) {
    extern const int16_t crossworld_portal[][2], crossworld_portal_end[][2];       /* bank.S */
    const size_t length = ((uintptr_t)crossworld_portal_end - (uintptr_t)crossworld_portal) / 4;
    if (length > 1024) loop = crossworld_portal, loop_length = (unsigned)length;
}

void runtime_crossworld_sound(float *stereo, unsigned frames) {
    static float now;
    static unsigned at;
    const float want = atomic_load_explicit(&loop_loud, memory_order_relaxed);
    if (!loop || (want <= 0 && now < 0.0001f)) { now = 0; return; }
    for (unsigned i = 0; i < frames; i++) {
        now += (want - now) * 0.0008f;                              /* some 25 ms */
        stereo[2 * i] += (float)loop[at][0] / 32768.0f * now;
        stereo[2 * i + 1] += (float)loop[at][1] / 32768.0f * now;
        if (++at == loop_length) at = 0;
    }
}

/* ---- the screen near a portal ---- */
static void bend_picture(char *pass) {
    void *bundles = RR_AT(pass, 0x60, void *);
    for (int i = 0; bend.on && i < rr_count(bundles); i++) {
        char *bundle = rr_item(bundles, i);
        if (!bundle || meta_of(bundle) != rr_ptr(D_LENS)) continue;
        memcpy(bundle + 0x20, bend.lens, sizeof bend.lens);
        memcpy(bundle + 0x30, bend.curve, sizeof bend.curve);
        RR_AT(bundle, 0x18, uint8_t) = 1;
    }
}
static void ABI compose_0(void *pass) { game.compose[0](pass); bend_picture(pass); }
static void ABI compose_1(void *pass) { game.compose[1](pass); bend_picture(pass); }

/* `much`: 0 nothing, above 0 what is at `x`, `y` (parts of the picture) swells, below 0 it shrinks */
static void bend_at(float x, float y, float much, float shape, float twist) {
    if (fabsf(much) < 0.004f && fabsf(twist) < 0.004f) { bend.on = 0; return; }
    const float wide = 16.0f / 9.0f, across = fmaxf(x, 1 - x) * wide, down = fmaxf(y, 1 - y);
    const float size = hypotf(across, down) * (1.02f + fabsf(shape)), all = 1 / (1 + fmaxf(-much, 0) + 0.16f * fabsf(twist));
    /* all * (1 - much * (1 - r^2)^2): 1 and flat at the picture's furthest corner, never more */
    const float lens[4] = {size / wide * (1 + shape), size * (1 - shape), x, y}, curve[4] = {all * (1 - much), all * 2 * much, -all * much, twist};
    memcpy(bend.lens, lens, sizeof lens);
    memcpy(bend.curve, curve, sizeof curve);
    bend.on = 1;
}

/* On the way to the line: a road can go by near it, under it or behind a wall, long before */
static int last_stretch(char *racer, int here) {
    void *section = rr_handle_object((void **)(racer + 0x78));
    for (int i = 0; section && i < line_count; i++) {
        if (lines[i].world != here || !is_lap(lines[i].line)) continue;
        void *before = RR_AT(lines[i].line, 0x40, void *);          /* _previousPositionSegments */
        for (int k = 0; k < rr_count(before); k++)
            if (rr_item(before, k) == section) return 1;
    }
    return 0;
}

static void bend_tick(float step, int coming) {
    const char *camera = runtime_replay_kart_camera();
    float x = 0.5f, y = 0.45f;
    bend_time += step;
    if (bend_after > 0) {                                           /* through: it springs back */
        const float t = BEND_AFTER - bend_after;
        bend_after -= step;
        const float rest = clamp(1 - t / BEND_AFTER, 0, 1), eased = rest * rest * rest;
        bend_at(x, y, -0.3f * eased, 0, -0.5f * twist_most * eased);
        return;
    }
    float much = 0, twist = 0;
    if (portal.at >= 0 && camera && coming) {
        const float *at = &RR_AT(camera, 0x100, float), *angles = &RR_AT(camera, 0x10c, float);
        const float d[3] = {portal.place[0] - at[0], portal.place[1] - at[1], portal.place[2] - at[2]};
        const float c = cosf(angles[2]), s = sinf(angles[2]), cp = cosf(angles[1]), sp = sinf(angles[1]), level = d[0] * c + d[1] * s;
        const float deep = level * cp - d[2] * sp, right = d[0] * s - d[1] * c, up = d[2] * cp + level * sp;
        if (deep > 60) {
            x = 0.5f + 0.5f * right / (deep * bend_view * 16.0f / 9.0f), y = 0.5f - 0.5f * up / (deep * bend_view);
            const float out = fmaxf(fabsf(x - 0.5f), fabsf(y - 0.5f)), close = clamp(1 - deep / BEND_FROM, 0, 1);
            const float seen = clamp((0.75f - out) / 0.25f, 0, 1), pull = portal.ahead < -200 ? 0 : clamp(1 - portal.distance / fmaxf(portal.speed * TWIST_BEFORE, 600), 0, 1);
            much = portal.ahead < -200 ? 0 : close * close * (3 - 2 * close) * seen;
            twist = twist_most * pull * pull * seen;
            x = clamp(x, 0.1f, 0.9f), y = clamp(y, 0.27f, 0.8f);
        }
    }
    bend_at(x, y, much * bend_most * (1 + 0.16f * sinf(bend_time * 17)), much * 0.13f * sinf(bend_time * 11), twist);
}

/* The player's `racer` on track `here` */
static void portal_tick(char *racer, const float *kart, int here) {
    const float clock = rr_race_clock(), step = clamp(clock - portal.clock, 0, 0.1f);
    const int laps = RR_AT(rr_ptr(RR_D_RACE_SETTINGS), 0xc, int32_t), lap = RR_AT(racer, 0x50, int32_t);
    const int more = lap >= 1 && lap < laps && !RR_AT(racer, 0x8c, uint8_t);
    portal.clock = clock;
    if (!portal.effects[RING]) {
        if (!portal.looked && clock > 0) {
            portal.looked = 1;
            if (portal.piece) find_effects(RR_AT(portal.piece, 0x58, char *), 0);
            for (int i = 0; i < count; i++) find_effects(piece_files(i), 0);
            look_for_pictures();
            printf("Crossworld: the portal's effects: tunnel %p, ring %p, crossing %p\n", portal.effects[TUNNEL], portal.effects[RING], portal.effects[CROSSING]);
            fflush(stdout);
        }
    }
    if (portal.at >= 0 && (portal.at != here || !more)) {
        if (more) portal.after = PORTAL_AFTER, bend_after = BEND_AFTER;             /* just crossed */
        close_portal();
    }
    const float *line = &RR_AT(worlds[here].line, 0x50, float), away = hypotf(kart[0] - line[0], kart[1] - line[1]);
    if (portal.lap != lap) portal.lap = lap, portal.farthest = 0;
    portal.farthest = fmaxf(portal.farthest, away);
    /* put back at the start of the lap after a fall, before the line too: there is nothing to go through yet */
    const char *section = rr_handle_object((void **)(racer + 0x78));
    const int starting = section && RR_AT(section, 0x20, char *) == worlds[here].line && away < PORTAL_AGAIN;
    if (starting) portal.farthest = away;
    if (portal.at >= 0 && starting) close_portal();
    if (portal.at < 0 && more && !starting && (away > PORTAL_FAR || (away > PORTAL_NEAR && away < portal.farthest - 1500))) open_portal(here);
    const float ahead = (line[0] - kart[0]) * line[3] + (line[1] - kart[1]) * line[4];
    if (step > 0) portal.speed += (clamp((portal.ahead - ahead) / step, 0, 5000) - portal.speed) * clamp(step * 8, 0, 1);     /* one frame's own is not to be trusted */
    const float speed = portal.speed;
    const int coming = last_stretch(racer, here);
    const float aside = fabsf((line[1] - kart[1]) * line[3] - (line[0] - kart[0]) * line[4]);
    if (portal.at >= 0 && !portal.flashed && coming && fabsf(kart[2] - portal.place[2]) < 1200 && aside < ROAD_HALF && ahead > 0 && speed > 300 && ahead < speed * PORTAL_BEFORE) {
        flash(my_kart());
        printf("Crossworld: %.0f before the line at %.0f a second: the crossing starts\n", ahead, speed);
    }
    portal.ahead = ahead;
    portal.distance = hypotf(hypotf(fmaxf(ahead, 0), fmaxf(aside - 1000, 0)), fmaxf(fabsf(kart[2] - portal.place[2]) - 1200, 0));
    float loud = 0;
    if (portal.at >= 0) {
        const float d = hypotf(hypotf(kart[0] - portal.place[0], kart[1] - portal.place[1]), kart[2] - portal.place[2]);
        portal.gain = clamp(portal.gain + step / 2.5f, 0, 1);       /* it does not start at once, when it opens near */
        loud = portal.gain * clamp((PORTAL_HEARD - d) / 8000, 0, 1) / (1 + powf(d / PORTAL_HALF, 1.5f));
    }
    if (portal.after > 0) {
        const float left = portal.after / PORTAL_AFTER;
        loud = fmaxf(loud, left * left);
        portal.after -= step;
    }
    bend_tick(step, coming);
    atomic_store_explicit(&loop_loud, step > 0 ? loud * PORTAL_LOUD * blower_fx() : 0, memory_order_relaxed);
}

/* ---- tests: a race started by itself ---- */
typedef void ABI set_mode_fn(void *game, int mode);
typedef void ABI set_map_fn(const char *level);
typedef void ABI void_fn(void);
typedef void ABI apply_choice_fn(void *choice, int index);
typedef void ABI player_count_fn(void *settings, int players);
typedef void *ABI player_at_fn(void *players, int index);
typedef void ABI customization_fn(char **back, int on);
static struct {
    set_mode_fn *set_mode;
    set_map_fn *set_map;
    void_fn *load_map;
    apply_choice_fn *apply_choice;
    player_count_fn *player_count;
    player_at_fn *player_at;
    customization_fn *customization;
    give_fn *give;
} lab_game;

static void *lab_player(void) {
    char *players = rr_ptr(D_PLAYERS);
    return players ? lab_game.player_at(RR_AT(players, 0x10, void *), 0) : 0;
}

static void *find(size_t usa);

/* The list's next track, round and round */
static void lab_turn(void) {
    static int turn;
    int many = 1;
    if (!lab_list[0]) return;
    for (const char *q = lab_list; *q; q++) many += *q == ',';
    const char *at = lab_list;
    for (int n = turn++ % many; n > 0; n--) at = strchr(at, ',') + 1;
    snprintf(lab_level, sizeof lab_level, "octane/%.*s/%.*s", (int)strcspn(at, ","), at, (int)strcspn(at, ","), at);
}

static void lab_tick(void) {
    static int step, wait, retried;
    char *g = rr_ptr(RR_D_GAME), *settings = rr_ptr(RR_D_RACE_SETTINGS), *frame = rr_ptr(RR_D_FRAME);
    const char *level = rr_current_level();
    if (!lab_level[0] || !g || !settings) return;
    if (wait > 0) { wait--; return; }
    void *player = lab_player();
    if (step == 0) {
        static int seen;
        if (!level || !player || strncmp(level, "octane/t", 8) == 0) { seen = 0; return; }
        if (++seen < 120) return;
        seen = 0;
        lab_turn();
        printf("Crossworld lab: in %s, asking for %s\n", level, lab_level);
        lab_game.set_mode(g, 1);
        RR_AT(settings, 0x10, uint8_t) = 1;         /* _wantAI */
        RR_AT(settings, 0x14, int32_t) = 7;         /* _desiredAICount */
        RR_AT(settings, 0x20, int32_t) = 1;
        RR_AT(settings, 0xc, int32_t) = 3;
        lab_game.player_count(settings, 1);
        lab_game.set_map(lab_level);
        char *back = game.string(rr_ptr(D_STRINGS), "Octane_MainMenu_RaceSetting");
        lab_game.customization(&back, 1);
        game.string_release(rr_ptr(D_STRINGS), back - 0x10);
        step = 1, wait = 240;
    } else if (step == 1) {
        const int index = player ? RR_AT(player, 0xb4, int32_t) : -1;
        char *entities = rr_ptr(D_PLAYER_ENTITIES), *entry = entities && (uint32_t)index < 8 ? entities + 0x10 + 0x78 * index : 0;
        static int tries;
        if (lab_races && !tries) tries = 1;
        if (!(entry && RR_AT(entry, 0x38, void *) && !RR_AT(entry, 4, int32_t)) && tries++ < 900) return;
        char *save = RR_AT(g, 0xdb0, char *);
        void *choices = save ? RR_AT(save, 0x10, void *) : 0;
        if (rr_count(choices) && rr_item(choices, 0)) lab_game.apply_choice(rr_item(choices, 0), 0);
        if (player) RR_AT(g, 0x4c, int32_t) = RR_AT(player, 0x84, int32_t);
        if (lab_laps > 0) RR_AT(settings, 0xc, int32_t) = lab_laps;
        lab_game.load_map();
        step = 2, tries = 0, retried = 0;
        printf("Crossworld lab: loading, race %d\n", ++lab_races);
    }
    static float clock_was;
    if (step == 3 && rr_race_clock() < clock_was - 5) step = 2;                 /* another race, from the menu after this one */
    clock_was = rr_race_clock();
    if (step == 3 && lab_retry > 0 && !retried && clock_was > lab_retry) {
        void (ABI *retry)(void) = 0;
        void *f = find(0x1046880);
        memcpy(&retry, &f, sizeof f);
        retried = 1;
        pools_told("retry");
        if (retry) retry();
    } else if (step == 3 && lab_quit > 0 && clock_was > lab_quit && (retried || lab_retry <= 0)) {
        pools_told("quit");
        lab_turn();
        printf("Crossworld lab: on to %s, race %d\n", lab_level, ++lab_races);
        lab_game.set_map(lab_level);
        lab_game.load_map();
        step = 2, clock_was = 0, wait = 240;
        return;
    }
    if (step == 2 && clock_was > 1.0f) {
        char *racers = rr_ptr(RR_D_RACER_MANAGER);
        void *list = racers ? RR_AT(racers, 0x10, void *) : 0;
        for (int i = 0; i < rr_count(list); i++) {
            char *racer = rr_item(list, i);
            if (racer && !RR_AT(racer, 0x40, uint8_t) && lab_stand == 0) game.hand_over(racer);
        }
        printf("Crossworld lab: racing, %d racers\n", rr_count(list));
        step = 3;
    } else if (step == 3 && frame && lab_speed != 1.0f) RR_AT(frame, 0x2c, float) = lab_near ? 1.0f : lab_speed;
    /* every racer has the item, one after another */
    if (step == 3 && lab_item >= 0) {
        static int turn;
        char *racers = rr_ptr(RR_D_RACER_MANAGER), *racer = 0;
        void *list = racers ? RR_AT(racers, 0x10, void *) : 0;
        if (rr_count(list)) racer = rr_item(list, ++turn % rr_count(list));
        void *kart = racer ? rr_handle_object((void **)(racer + 0x20)) : 0;
        char *controller = kart ? rr_component(kart, RR_D_POWER_UP_META) : 0;
        void *held = controller ? rr_handle_object((void **)(controller + 0x30)) : 0;
        if (kart == rr_kart_of(0, 0) && rr_race_clock() < lab_out) controller = 0;       /* never while the mask has it: it would stay there */
        if (controller && !held && !RR_AT(controller, 0x40, uint8_t)) lab_game.give(controller, lab_item > 12 ? turn / 8 % 13 : lab_item, 0, 0, 0, 0.0f);
    }
    fflush(stdout);
}

/* BB_CROSSWORLD_FALL and _STAND; with a normal race too, to compare */
static void lab_falls(void *kart, const float *p, int here) {
    static int fallen, falling = -1, stood;
    static float since, traced;
    const float clock = rr_race_clock();
    if (lab_stand != 0 && count && clock > 2 && !stood) {
        float at[3], way[3];
        void *callback[2] = {0, 0};
        stood = 1;
        if (road(worlds[here].line, lab_stand, at, way)) {
            const float degrees[3] = {0, 0, atan2f(way[1], way[0]) * 57.29578f};
            at[2] += 30;
            game.teleport(0.0f, kart, at, degrees, 0, 0, callback);
            printf("Crossworld lab: waits at %.0f %.0f %.0f, %.0f from the line\n", at[0], at[1], at[2], lab_stand);
        }
    }
    if (lab_fall <= 0 || clock < 1) return;
    if (falling != here) falling = here, fallen = 0, since = clock + (here ? 0 : 3);
    if (!fallen && clock - since > lab_fall) {
        const float deep[3] = {p[0], p[1], p[2] - lab_deep};
        game.set_position(kart, deep);
        fallen = 1, traced = clock, lab_out = clock + 4;
        printf("Crossworld lab: %.2f falls out of %s at %.0f %.0f %.0f\n", clock, worlds[here].zone, p[0], p[1], p[2]);
    } else if (fallen && fallen < 13 && clock - traced > 0.5f) {
        fallen++, traced = clock;
        printf("Crossworld lab: %.2f after the fall: %.0f %.0f %.0f, in %s by its place, %s by its road\n", clock, p[0], p[1], p[2], worlds[world_at(p)].zone, worlds[here].zone);
        if (fallen == 13) fallen = 0, since = clock;                /* and again */
    }
}

/* The karts are on the grid while the rest loads, with the game's time stopped (the frame's +0x28). As it goes on the game
 * takes from two to seven steps of the physics in that one frame, each as long as the last frame before the time stopped
 * (+0x24, which nobody writes meanwhile), and the karts are not held by the ground in them: seven of a slow frame and they
 * were under it, all of them, before the lights (Neo Cortex City, 2026-12-26). So that time is next to nothing until then. */
static int let_go, lab_nofix;
int runtime_crossworld_starting(void) { return count > 1 && let_go > 0 && !lab_nofix; }     /* and a second and a half more */
static void letting_go(void) {
    char *frame = rr_ptr(RR_D_FRAME);
    if (count < 2 || !frame || rr_race_clock() > 0) let_go = 0;
    else if (RR_AT(frame, 0x28, uint8_t)) {
        let_go = 90;
        if (!lab_nofix && rr_kart_of(0, 0)) RR_AT(frame, 0x24, float) = 9.0f / 8192;
    }
    else if (let_go > 0) let_go--;
}

/* The lab: BB_CROSSWORLD_SLOW, a letter per race: a, six frames of 0.25 s as the karts are let go; b, the same without the above */
static void lab_slow(void) {
    static int live;
    const char *how = getenv("BB_CROSSWORLD_SLOW"), *frame = rr_ptr(RR_D_FRAME);
    if (!how || !*how || !lab_races || !frame || count < 2) return;
    const char c = how[(lab_races - 1) % (int)strlen(how)];
    lab_nofix = c == 'b';
    live = RR_AT(frame, 0x28, uint8_t) || rr_race_clock() > 0 ? 0 : live + 1;
    if (!live || live > 6 || (c != 'a' && c != 'b')) return;
    struct timespec t = {0, 250000000};
    nanosleep(&t, 0);
}

/* The game's thread, every frame */
void runtime_crossworld_tick(void) {
    if (!installed) return;
    frame_number++;
    letting_go();
    if (lab_level[0]) lab_slow();
    lab_tick();
    if (!count && lab_level[0] && rr_race_clock() > 0 && rr_kart_of(0, 0)) {
        float p[3];
        game.position(p, rr_kart_of(0, 0));
        lab_falls(rr_kart_of(0, 0), p, 0);
    }
    if (!count) { memset(arrived, 0, sizeof arrived); moving = 0, bend.on = 0, bend_after = 0; atomic_store_explicit(&loop_loud, 0, memory_order_relaxed); return; }
    for (int i = 0; i < moving; i++) go(moves[i].racer, moves[i].from, moves[i].to);
    if (moving) fflush(stdout);
    moving = 0;
    warm_back();
    if (worlds[0].line && models.seen < (rr_race_clock() > 0 ? 2 : 1)) {        /* and again as the race starts: what came late */
        models.seen++;
        tag_models();
        printf("Crossworld: the level's memory: %d of %d MiB; %d things nearer another track\n", level_memory(0), level_memory(1), stray_count);
#ifdef _WIN32
        printf("Crossworld: %u MiB of the game's memory are really there\n", (unsigned)(runtime_memory_committed() >> 20));
#endif
        draw_only(shown);
        shown_ready = 1;
        pools_told(models.seen > 1 ? "the race begins" : "loaded");
        if (models.seen == 1) texts_told("loaded"), printf("Crossworld: %d boxes, %d things kept out of another track's\n", box_count, box_others);
        fflush(stdout);
    }
    {
        static int told;                                            /* once loaded, and 5 s into the race */
        const int now = !shown_ready ? 0 : rr_race_clock() > 5 ? 2 : 1;
        if (now > told) models_told(now > 1 ? "racing" : "loaded");
        told = now;
    }
    if (left >= 0 && rr_race_clock() > left_until) left = -1;
    if (shown_ready) draw_near(), track_told();
    if (worlds[0].line) stuck(), others_laps(), hops();
    void *kart = my_kart();
    char *racer = kart ? rr_racer_of(kart) : 0;
    if (!racer || !worlds[0].line) { bend.on = 0; return; }
    float p[3];
    game.position(p, kart);
    const int here = world_of_racer(racer);
    portal_tick(racer, p, here);
    pace_told(p);
    if (lab_level[0]) {
        static float since;
        const float *line = &RR_AT(worlds[here].line, 0x50, float), clock = rr_race_clock();
        if (here != shown) since = clock;
        static int told, ended;
        if (ended != RR_AT(racer, 0x8c, uint8_t) && (ended = RR_AT(racer, 0x8c, uint8_t)))
            printf("Crossworld lab: the player has finished, in place %d, lap %d, at %.1f\n", RR_AT(racer, 0x58, int32_t), RR_AT(racer, 0x50, int32_t), clock), fflush(stdout);
        const float *view = runtime_replay_kart_camera();
        if (view && clock > 2 && !told && ++told)
            for (int i = 0x2c; i < 0xa4; i++) printf("%s+%x %g", i % 8 ? " " : "\nCrossworld lab: ", 4 * i, view[i]);
        if (bend.on && ++told % 12 == 0) printf("Crossworld lab: %.2f bent at %.2f %.2f, %.2f, the line %.0f ahead\n", clock, bend.lens[2], bend.lens[3], 1 - bend.curve[0], portal.ahead);
        lab_falls(kart, p, here);
        lab_near = (portal.at >= 0 && hypotf(p[0] - line[0], p[1] - line[1]) < 2500) || (here && clock - since < 2);
        char *camera = lab_trace ? runtime_replay_kart_camera() : 0;
        if (lab_trace) lab_trace--;
        if (camera) printf("Crossworld lab: %.3f kart %.0f %.0f %.0f, camera %.0f %.0f %.0f (%.2f %.2f), follows %.0f %.0f %.0f towards %.2f %.2f\n", clock, p[0], p[1], p[2],
                           RR_AT(camera, 0x100, float) - p[0], RR_AT(camera, 0x104, float) - p[1], RR_AT(camera, 0x108, float) - p[2],
                           RR_AT(camera, 0x10c, float), RR_AT(camera, 0x114, float), RR_AT(camera, 0x1f4, float) - p[0], RR_AT(camera, 0x1f8, float) - p[1],
                           RR_AT(camera, 0x200, float) - p[2], RR_AT(camera, 0x1e8, float), RR_AT(camera, 0x1ec, float));
    }
    if (song_due > 0 && rr_race_clock() > song_due) song_due = 0, play_song(here, 1);
    if (here != shown) {
        const double began = now_ms();
        draw_only(here);
        const double drawn = now_ms();
        if (worlds[here].visual) game.show_visual(rr_ptr(D_VISUALS), worlds[here].visual);
        show_minimap(here);
        if (!on_last_lap(racer)) play_song(here, 0);
        else if (song_on != song_of(here, 1)) song_due = rr_race_clock() + 1.2f;       /* the game's script asks for it */
        left = shown, left_until = rr_race_clock() + 0.6f, shown = here;
        printf("Crossworld: the crossing took %.1f ms here: %.1f its models, %.1f the rest\n", now_ms() - began, drawn - began, now_ms() - drawn);
        printf("Crossworld: the player is in %s now, %d of its models were ready\n", worlds[here].zone, warm.world == here ? warm.done : 0);
        warm.world = -1;
        fflush(stdout);
    }
    const char *camera = portal.at == here && warm_most > 0 ? runtime_replay_kart_camera() : 0;
    if (camera) warm_up((here + 1) % count, &RR_AT(camera, 0x100, float), &RR_AT(camera, 0x1e8, float));
}

/* ---- install ---- */
/* The hooked functions' first 6 bytes, whole instructions, are gone under the jump: this runs them and goes on */
static const unsigned char ENTRY[6] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57};         /* push rbp; mov rbp, rsp; push r15 */
void *rr_original(const unsigned char *first, void *cont) {
    static unsigned char *page;
    static size_t used;
#ifdef _WIN32
    if (!page) page = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
#else
    if (!page) {
        page = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (page == MAP_FAILED) page = NULL;
    }
#endif
    if (!page || used + 32 > 4096) return NULL;
    unsigned char *p = page + used;
    used += 32;
    memcpy(p, first, 6);
    memcpy(p + 6, "\xff\x25\0\0\0\0", 6);
    memcpy(p + 12, &cont, sizeof cont);
    return p;
}

static int hook(size_t usa, void (*mine)(void), void *native) {
    void *cont;
    /* One that the online hooks took before (runtime_online_mode.c jump_to: jmp [rip + 0] and the address; the respawn's,
     * runtime_recovery_effects.h, only with online on): this goes in front of it, and `native` is theirs */
    static const unsigned char TAKEN[6] = {0xff, 0x25, 0, 0, 0, 0};
    for (size_t shift = 0; shift <= 0x10; shift += 0x10) {
        const unsigned char *at = rr_game(usa - shift);
        void *theirs;
        if (memcmp(at, TAKEN, sizeof TAKEN)) continue;
        memcpy(&theirs, at + sizeof TAKEN, sizeof theirs);
        if (!rr_hook_bytes(usa - shift, TAKEN, mine, &cont)) break;
        memcpy(native, &theirs, sizeof theirs);
        return 1;
    }
    if (!rr_hook_entry(usa, mine, &cont)) {
        printf("Crossworld: 0x%zx is not the expected code\n", usa);
        return 0;
    }
    void *run = rr_original(ENTRY, cont);
    memcpy(native, &run, sizeof run);
    return run != NULL;
}

static const unsigned char PACES_END[16] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xfb, 0x48, 0x8b, 0x43, 0x48, 0x83, 0x78};
/* The same for a function that begins in another way: `first`, `size` bytes of it, the first 6 whole instructions */
static int hook_first(size_t usa, const unsigned char *first, size_t size, void (*mine)(void), void *native) {
    for (size_t shift = 0; shift <= 0x10; shift += 0x10) {
        void *cont;
        if (memcmp(rr_game(usa - shift), first, size) || !rr_hook_bytes(usa - shift, first, mine, &cont)) continue;
        void *run = rr_original(first, cont);
        memcpy(native, &run, sizeof run);
        return run != NULL;
    }
    printf("Crossworld: 0x%zx is not the expected code\n", usa);
    return 0;
}

static int hook_other(size_t usa, const unsigned char *first, void (*mine)(void), void *native) { return hook_first(usa, first, 16, mine, native); }

/* the function at USA `usa` (EU 1.21: there or 0x10 lower) */
static void *find(size_t usa) {
    if (!memcmp(rr_game(usa), "\x55\x48\x89\xe5", 4)) return rr_game(usa);
    if (!memcmp(rr_game(usa - 0x10), "\x55\x48\x89\xe5", 4)) return rr_game(usa - 0x10);
    return NULL;
}

static int hook_bubble(void) {
    static const unsigned char CODE[10] = {0x83, 0xbf, 0xd0, 0, 0, 0, 4, 0x75, 5, 0xe9};    /* cmp [rdi+0xd0], 4; jne; jmp 0xe38b00 */
    for (size_t shift = 0; shift <= 0x10; shift += 0x10) {
        unsigned char *at = (unsigned char *)rr_game(0xe359d0 - shift);
        int32_t far_away;
        void *cont;
        if (memcmp(at, CODE, sizeof CODE)) continue;
        memcpy(&far_away, at + sizeof CODE, sizeof far_away);
        game.item[BUBBLE] = (item_fn *)(at + sizeof CODE + 4 + far_away);
        return rr_hook_bytes(0xe359d0 - shift, CODE, (void (*)(void))bubble_frame, &cont);
    }
    printf("Crossworld: 0xe359d0 is not the expected code\n");
    return 0;
}

static int arcade_start(void) {
    void *set_mode = find(0xfdeb70);
    for (size_t shift = 0; set_mode && shift <= 0x10; shift += 0x10) {
        const unsigned char *at = rr_game(0x119577c - shift);
        unsigned char there[6];
        int32_t far_away;
        void *cont;
        memcpy(there, at, sizeof there), memcpy(&far_away, at + 1, sizeof far_away);
        if (at[0] != 0xe9 || at + 5 + far_away != (const unsigned char *)set_mode) continue;
        memcpy(&set_next_mode, &set_mode, sizeof set_mode);
        return rr_hook_bytes(0x119577c - shift, there, (void (*)(void))choose_mode, &cont);
    }
    puts("Crossworld: 0x119577c is not the expected code: off");
    return 0;
}

/* After runtime_replay_start (its helpers) */
int runtime_crossworld_start(unsigned char *image, size_t size) {
    (void)image;
    const char *want = getenv("BB_CROSSWORLD"), *lab = getenv("BB_CROSSWORLD_LAB"), *speed = getenv("BB_CROSSWORLD_SPEED");
    if (size < 0x2bee66d) return 0;
    /* Before anything that can turn the mode off: the menu's button is there anyway, and is a single race then */
    if (!arcade_start()) return 0;
    if (want && !strcmp(want, "0")) return 0;
    if (!want) want = "";
    at_random = !strcmp(want, "random");
    for (const char *p = want; !at_random && *p && drawn_count < WORLDS - 1;) {
        const size_t n = strcspn(p, ",");
        if (n && n < sizeof *drawn) snprintf(drawn[drawn_count++], sizeof *drawn, "%.*s", (int)n, p);
        p += n + (p[n] == ',');
    }
    tests_list = drawn_count > 0;
    if (lab && *lab) snprintf(lab_level, sizeof lab_level, "octane/%s/%s", lab, lab);
    if (lab && strchr(lab, ',')) snprintf(lab_list, sizeof lab_list, "%s", lab);
    if (speed && atof(speed) > 0) lab_speed = (float)atof(speed);
    const char *numbers = getenv("BB_CROSSWORLD_ITEM");
    if (numbers && *numbers) lab_item = atoi(numbers);
    if ((numbers = getenv("BB_CROSSWORLD_FALL"))) sscanf(numbers, "%f,%f", &lab_fall, &lab_deep);
    if ((numbers = getenv("BB_CROSSWORLD_EFFECTS")) && atoi(numbers) > 0) effects_room = atoi(numbers);
    if ((numbers = getenv("BB_CROSSWORLD_LAPS"))) lab_laps = atoi(numbers);
    if ((numbers = getenv("BB_CROSSWORLD_WARM"))) warm_most = atoi(numbers) < 0 ? 0 : atoi(numbers) > 64 ? 64 : atoi(numbers);
    if ((numbers = getenv("BB_CROSSWORLD_RETRY"))) lab_retry = (float)atof(numbers);
    if ((numbers = getenv("BB_CROSSWORLD_QUIT"))) lab_quit = (float)atof(numbers);
    if ((numbers = getenv("BB_CROSSWORLD_STAND"))) lab_stand = (float)atof(numbers);
    numbers = getenv("BB_CROSSWORLD_LOOK");
    for (int i = 0; numbers && *numbers && i < SHOWN * 3 + 3; i++) {
        *(i < SHOWN * 3 ? &look[i / 3][i % 3] : &picture_size[i - SHOWN * 3]) = (float)atof(numbers);
        numbers += strcspn(numbers, ",");
        numbers += *numbers == ',';
    }
    if ((numbers = getenv("BB_CROSSWORLD_BEND"))) sscanf(numbers, "%f,%f,%f,%f,%f,%f", &bend_most, &bend_view, &twist_most, &bend_out, &flash_before, &flash_speed);
    struct { size_t usa; void *to; } need[] = {
        {0xa85710, &game.body}, {0x11b8900, &game.new_piece}, {0x14a6f20, &game.set_count}, {0x1574080, &game.string},
        {0x1518e30, &game.string_release}, {0x3dc720, &game.position}, {0x3dcfb0, &game.angles}, {0x101bb80, &game.teleport},
        {0xae2740, &game.show_visual}, {0x102e320, &game.zone_by_name}, {0xff32e0, &game.hand_over}, {0xe490c0, &game.nearest},
        {0x1073690, &game.effect_at}, {0x1073350, &game.effect_on}, {0x1073f60, &game.effect_end}, {0x14bea20, &game.make_handle},
        {0x149d260, &game.release}, {0xb542a0, &game.play_song}, {0x13d4d50, &game.make_texture}, {0xb6d890, &game.model_by_name},
        {0xa888b0, &game.query_new}, {0xa86dc0, &game.query_from}, {0xa86f00, &game.query_to},
        {0xa873c0, &game.query_start}, {0xa87040, &game.query_run},
        {0xfdeb70, &lab_game.set_mode}, {0x1045e90, &lab_game.set_map}, {0x1046580, &lab_game.load_map},
        {0xc1d8e0, &lab_game.apply_choice}, {0xc2e400, &lab_game.player_count}, {0xe1e7a0, &lab_game.customization}, {0xe366b0, &lab_game.give},
        {0x3dc8e0, &game.set_position}, {0x3dd380, &game.set_angles}, {0x148c430, &game.to_angles},
        {0x14ade10, &game.pool_more}, {0xf105d0, &game.orb_jump}, {0xf0e4f0, &game.orb_update}, {0xe0c2d0, &game.trail_cut}, {0xca04e0, &game.load_pace}, {0x22d0e0, &game.files}, {0x14fb600, &game.unload}, {0xad4940, &game.run_pieces},
        {0xb93140, &level_there},
    };
    for (size_t i = 0; i < sizeof need / sizeof *need; i++) {
        void *f = find(need[i].usa);
        if (!f) { printf("Crossworld: 0x%zx is not the expected code: off\n", need[i].usa); return 0; }
        memcpy(need[i].to, &f, sizeof f);
    }
    lab_game.player_at = (player_at_fn *)rr_game(0xc02600);
    for (size_t shift = 0; shift <= 0x10 && !game.is_ground; shift += 0x10)
        if (!memcmp(rr_game(0xc23fc0 - shift), "\x48\x8b\x0f\x48\x85\xc9\x74\x6b", 8)) game.is_ground = (is_ground_fn *)rr_game(0xc23fc0 - shift);
    if (!game.is_ground) { puts("Crossworld: 0xc23fc0 is not the expected code: off"); return 0; }
    for (size_t shift = 0; shift <= 0x10 && !game.set_velocity; shift += 0x10)      /* vmovss xmm0, [rsi]; vsubss xmm0, [rdi+0x60] */
        if (!memcmp(rr_game(0xbb5060 - shift), "\xc5\xfa\x10\x06\xc5\xfa\x5c\x47\x60", 9)) game.set_velocity = (set3_fn *)rr_game(0xbb5060 - shift);
    if (!game.set_velocity) { puts("Crossworld: 0xbb5060 is not the expected code: off"); return 0; }
    static const unsigned char RESTART[16] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xfb, 0xc6, 0x43, 0x68, 0x00, 0x48, 0x8b};
    static const unsigned char RESTARTING[16] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0xbe, 1, 0, 0, 0, 0xba, 1, 0, 0, 0};
    int ok = 0;
    for (size_t shift = 0; shift <= 0x10 && !ok; shift += 0x10)
        ok = rr_redirect_call(rr_game(0xa8e2af - shift), (unsigned char *)game.body, (void (*)(void))body);
    if (!ok) { puts("Crossworld: the ground's body is not made where expected: off"); return 0; }
    ok = 0;
    for (size_t shift = 0; shift <= 0x10 && !ok; shift += 0x10) {
        const unsigned char *loads = rr_game(0x10468f3 - shift);    /* call 0x9b1fc0, whose beginning other parts of the port may have taken */
        int32_t far_away;
        memcpy(&far_away, loads + 1, sizeof far_away);
        const unsigned char *to = loads + 5 + far_away;
        if (loads[0] != 0xe8 || to != (const unsigned char *)rr_game(0x9b1fc0)) continue;
        memcpy(&load_named, &to, sizeof to);
        ok = rr_redirect_call(rr_game(0x1046939 - shift), (unsigned char *)level_there, (void (*)(void))retry_level);
    }
    if (!ok) { puts("Crossworld: Retry is not where expected: off"); return 0; }
    if (!hook(0xad1d10, (void (*)(void))level_loaded, &game.level_loaded) || !hook(0xade980, (void (*)(void))spawn, &game.spawn) ||
        !hook(0xd1aee0, (void (*)(void))border, &game.border) || !hook(0xa85530, (void (*)(void))solids, &game.solids) ||
        !hook(0xa8db50, (void (*)(void))statics, &game.statics) || !hook(0xade1c0, (void (*)(void))box_takes, &game.box_takes) || !hook(0xe9c820, (void (*)(void))build, &game.build) ||
        !hook(0xe9a060, (void (*)(void))progress, &game.progress) ||
        !hook(0x9d2ec0, (void (*)(void))minimap_event, &game.minimap_event) ||
        !hook(0x22d640, (void (*)(void))package, &game.package) ||
        !hook(0x34aec0, (void (*)(void))add_model, &game.add_model) ||
        !hook_other(0xc5af10, PACES_END, (void (*)(void))paces_end, &game.paces_end) ||
        !hook(0x2898c0, (void (*)(void))sound_volume, &game.sound_volume) ||
        !hook(0x2ad1d0, (void (*)(void))effect_seen, &game.effect_seen) ||
        !hook(0x2b79e0, (void (*)(void))effect_room, &game.effect_room) ||
        !hook(0x2b8280, (void (*)(void))effect_pools, &game.effect_pools) || !hook(0x2b9270, (void (*)(void))effects_full, &game.effects_full) ||
        (lab_level[0] && !hook(0x14a0e30, (void (*)(void))new_object, &game.new_object)) ||
        !hook(0xee60d0, (void (*)(void))told_place, &game.told_place) ||
        !hook(0x2b9b40, (void (*)(void))new_bolt, &game.new_bolt) ||
        !hook(0x2b93c0, (void (*)(void))new_primitive, &game.new_primitive) || !hook(0x2ba340, (void (*)(void))instances_room, &game.instances_room) ||
        !hook(0xe7dd00, (void (*)(void))taken_back, &game.taken_back) ||
        !hook(0xb173e0, (void (*)(void))compose_0, &game.compose[0]) || !hook(0xb17b50, (void (*)(void))compose_1, &game.compose[1]) ||
        !hook(0xf10350, (void (*)(void))orb_next, &game.orb_next) || !hook(0xf2a2e0, (void (*)(void))missile_aims, &game.aim) ||
        !hook(0xf2b210, (void (*)(void))missile_chooses, &game.choose) || !hook(0xf28bc0, (void (*)(void))missile_flies, &game.item[MISSILE]) ||
        !hook(0xf1b990, (void (*)(void))bomb_rolls, &game.item[BOMB]) || !hook(0xf16c60, (void (*)(void))potion_flies, &game.item[POTION]) ||
        !hook_bubble() ||
        !hook(0x9d1d80, (void (*)(void))racer_icon, &game.racer_icon) || !hook(0x9d28f0, (void (*)(void))orb_icon, &game.orb_icon) ||
        !hook_other(0xad4b70, RESTART, (void (*)(void))restart, &game.restart) ||
        !hook_other(0xad5330, RESTARTING, (void (*)(void))restarting, &game.restarting) ||
        !hook(0xe0ea70, (void (*)(void))way_begins, &game.way_begins) || !hook(0xdd1520, (void (*)(void))way_goes, &game.way_goes) ||
        !hook(0xb2c880, (void (*)(void))song_asked, &game.song)) return 0;
    /* without it only the things that a script makes at a written place are missing (the rest of its first 16 bytes is an
     * address, another one in each edition) */
    hook_first(0x102fd30, (const unsigned char *)"\x55\x48\x89\xe5\x41\x56\x53\x48\x83\xec\x40\x4c\x8b\x35", 14, (void (*)(void))spawn_at, &game.spawn_at);
#ifdef _WIN32
    FlushInstructionCache(GetCurrentProcess(), NULL, 0);
#endif
    installed = 1;
    load_loop();
    printf("Crossworld: ready%s%s%s\n", at_random ? ", every race, at random" : tests_list ? ", every race, these tracks" : "", lab_level[0] ? ", starting in " : "", lab_level);
    return 1;
}
