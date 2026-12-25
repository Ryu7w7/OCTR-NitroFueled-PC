#ifndef RUNTIME_REPLAY_H
#define RUNTIME_REPLAY_H

/* Native race replays (spectator build): the recorder. Files keep the format of Erluinzo's Replay Mode
 * (github.com/Erluinzo/ctrnf-replay-mode, MIT), so they play in it and in OCTR's own player. */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define RR_MAGIC "CTRRPLAY"
#define RR_VERSION 5
#define RR_RACERS 8
#define RR_RATE 60
#define RR_MAX_FRAMES (RR_RATE * 60 * 31)
#define RR_KEEP_AUTO 50

struct rr_racer {
    char name[32];
    char driver[32];
    char kart[32];
    int8_t player_id;           /* -1: AI */
    uint8_t kind;               /* RR_* below; 0 = empty slot */
    uint8_t finished;           /* finish rank (1..8), 0 = did not finish */
    uint8_t look_filled;
    uint16_t look[6];           /* [0] wheels [1] paint [2] decal [3] sticker [4] ? [5] outfit index + 1 */
    float finish_time;
};
_Static_assert(sizeof(struct rr_racer) == 116, "racer layout");
enum { RR_EMPTY, RR_LOCAL, RR_REMOTE, RR_AI };

/* A track of the port that changed its level's name (Neo City, 19/12/2026): the recordings and ghosts made with the other
 * name play on the one this launch has (BB_CONTENT_FILES). Same length both. 1: level was changed. */
static inline int rr_level_now(char *level) {
    static const char *const NAMES[2] = {"t929_neo_bowser_city", "t929_neo_cortex_city"};
    const char *files = getenv("BB_CONTENT_FILES");
    for (int i = 0; files && i < 2; i++) {
        const char *other = NAMES[!i];
        char archive[64] = "archives/";
        const size_t n = strlen(other);
        if (!strstr(level, NAMES[i]) || strstr(files, NAMES[i]) || !strstr(files, strcat(strcat(archive, other), ".pak=")))
            continue;
        for (char *at = level; (at = strstr(at, NAMES[i])); at += n) memcpy(at, other, n);
        return 1;
    }
    return 0;
}

struct rr_header {
    char magic[8];
    uint32_t version, header_size, frame_size, frames;
    float go_time;              /* recording time of GO, s (-1 not yet) */
    float duration;
    int32_t mode;
    int32_t laps;
    char level[64];
    char player[32];
    uint8_t date[8];            /* year - 2000, month, day, hour, minute, second (UTC) */
    struct rr_racer racer[RR_RACERS];
    uint32_t packed;
    char track[40];
    uint8_t mirror;
    uint8_t no_crates;          /* a race without item crates (Time Trial, Itemless); 0 in older files */
    uint8_t reserved[18];
};

#define RR_POSITION 16.0f
#define RR_VELOCITY 4.0f
#define RR_STEER 16384.0f
struct rr_sample {
    int32_t position[3];
    int16_t velocity[3];
    int16_t angles[3];
    uint16_t flags;
    uint8_t rank;
    uint8_t lap;
    uint32_t buttons;
    int16_t steer;
    int8_t item;
    uint8_t item_count;
    uint16_t reserves;
    uint16_t boost_speed;
    uint8_t wumpa;
    uint8_t drift_state;
    uint8_t damage;
    uint8_t juiced;
    uint16_t slide_timer;
    uint16_t air_time;
    uint16_t ghost_bits;
    uint8_t respawn;
    uint8_t item_uses;
};
_Static_assert(sizeof(struct rr_sample) == 52, "sample layout");
enum { RS_PRESENT = 1, RS_FINISHED = 2, RS_ON_GROUND = 4, RS_BOOSTING = 8, RS_DRIFTING = 16, RS_HONK = 32,
       RS_SHUFFLING = 64, RS_WRONG_WAY = 128, RS_PAD_BOOST = 256, RS_DRIFT_BOOST = 512, RS_TNT = 1024, RS_SHIELD = 2048 };
/* flags bits 12-13: the direction of the racer's last item use + 1 (power-up controller +0x28 _launchDirection: 0
 * forward, 1 neutral, 2 backward), 0 not known (older files, other PCs' karts) */
#define RS_LAUNCH_SHIFT 12
#define RS_LAUNCH_MASK (3u << RS_LAUNCH_SHIFT)
/* flags bit 14: the item button with nothing stored (a bubble up: it throws it) */
#define RS_PRESSED (1u << 14)
/* flags bit 15: the racer's finished laps as the game timed them, one bit a frame. For each lap a 1, then the 24 bits
 * (highest first) of the race time at its end, in 1/8192 s: a frame only knows it to 1/60 s. 0 in older files. */
#define RS_LAP_TIME (1u << 15)
#define RR_LAP_BITS 24
/* the reader of those bits; 1 when one more time is complete (*ticks) */
struct rr_lap_reader { uint32_t value; uint8_t left; };
static inline int rr_lap_read(struct rr_lap_reader *r, uint16_t flags, uint32_t *ticks) {
    const uint32_t bit = !!(flags & RS_LAP_TIME);
    if (!r->left) {
        if (bit) r->left = RR_LAP_BITS, r->value = 0;
        return 0;
    }
    r->value = r->value << 1 | bit;
    if (--r->left) return 0;
    *ticks = r->value;
    return 1;
}
/* the writer: `laps` times are known (ends[]); the bit of this frame */
struct rr_lap_writer { uint32_t word; uint8_t left, sent; };
static inline uint16_t rr_lap_write(struct rr_lap_writer *w, const int32_t *ends, int laps) {
    if (!w->left && w->sent < laps && w->sent < 16) {
        const int32_t end = ends[w->sent++];
        w->word = 1u << RR_LAP_BITS | (end > 0 && end < 1 << RR_LAP_BITS ? (uint32_t)end : 0);
        w->left = RR_LAP_BITS + 1;
    }
    if (!w->left) return 0;
    return w->word >> --w->left & 1 ? RS_LAP_TIME : 0;
}

struct rr_frame {
    float time;
    float race_time;
    struct rr_sample racer[RR_RACERS];
};

/* Installs the recorder's hooks (probe.c, before the game runs). 1 = recording, 0 = not this game. */
int runtime_replay_start(unsigned char *image, size_t size);

/* The race being recorded, for the live stream: its id (counts up), header, frames that will not change any
 * more, and whether it ended. 0 before the first race. */
int runtime_replay_live_state(uint32_t *race_id, struct rr_header *header, uint32_t *frames, int *ended);
/* Packs frames [from, to) of race race_id (each against the two before it); the bytes, 0 when that race is
 * gone or the frames are not there yet. */
size_t runtime_replay_live_pack(uint32_t race_id, uint32_t from, uint32_t to, uint8_t *out, size_t cap);
/* The live viewer (runtime_replay_play.c): plays a friend's race while it is sent (runtime_spectate.c). */
int runtime_replay_play_live(const struct rr_header *header, const uint8_t *packed, size_t size, uint32_t frames);
int runtime_replay_live_append(const struct rr_header *header, const uint8_t *packed, size_t size, uint32_t frames, int ended);
/* 1 while the race given to runtime_replay_play_live has not started yet (no appending), -1 when it was refused */
int runtime_replay_live_swap(void);
uint32_t runtime_replay_live_count(void);   /* frames the viewer has, 0 when no live replay is on */
/* 1 when a replay is over on screen: runtime_replay_play_live then plays the next race in its place */
int runtime_replay_can_chain(void);

/* Packing of the replay file (shared with the player and the live stream). */
uint8_t *rr_pack_frame(uint8_t *out, const struct rr_frame *f, const struct rr_frame *p1, const struct rr_frame *p2);
int rr_unpack_frame(struct rr_frame *f, const struct rr_frame *p1, const struct rr_frame *p2,
                    const uint8_t **in, const uint8_t *end, int version);

/* The level loaded now (its zone's name), 0 none (runtime_replay.c). */
const char *rr_current_level(void);

#endif
