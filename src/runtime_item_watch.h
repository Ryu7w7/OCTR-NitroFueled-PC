#ifndef RUNTIME_ITEM_WATCH_H
#define RUNTIME_ITEM_WATCH_H

/* What this game saw of the items in an online race, for RyuNET. Nothing is decided here. */

#include <stddef.h>
#include <stdint.h>

#define ITEM_WATCH_RACERS 8
#define ITEM_WATCH_TYPES 13
#define ITEM_WATCH_USES 192
#define ITEM_WATCH_MASK 4           /* EPowerUpType; the strong ones: this, 5 the clock and 7 the Warp Orb */
#define ITEM_WATCH_STRONG 24
#define ITEM_WATCH_EARLY_SENDS 6    /* reports before the end of a race, at most */

struct item_watch_racer {
    uint16_t uses, by_type[ITEM_WATCH_TYPES];
    float at[ITEM_WATCH_USES];      /* seconds after GO of the first uses */
    int8_t type[ITEM_WATCH_USES];
    float watched;                  /* seconds of race seen, until its finish */
    float mask_total, mask_run, mask_longest, mask_first;   /* mask_first: seconds after GO, once mask_seen */
    uint8_t mask_seen;
    uint8_t held;                   /* places, a bit each */
    uint8_t strong_count;
    struct { int8_t type; uint8_t held; float at; } strong[ITEM_WATCH_STRONG];
};
struct item_watch {
    struct item_watch_racer racer[ITEM_WATCH_RACERS];
    int urgent;                     /* sent before the race ends */
    int sent;
    float sent_at;                  /* the recording's time */
};

/* A power-up of the racer, in that place now (1..8, 0 unknown), appeared `at` seconds after GO (0 before it) */
void item_watch_use(struct item_watch *w, int racer, int type, int place, float at);
/* One frame of `dt` seconds of the race for a racer still in it */
void item_watch_frame(struct item_watch *w, int racer, int mask_on, int place, float at, float dt);
/* The most uses in any `window` seconds; picks: a triple's missiles or bombs count as one */
int item_watch_burst(const struct item_watch_racer *r, float window, int picks);

struct rr_header;
/* During the race: sends it when it is urgent, now and then */
void item_watch_tick(struct item_watch *w, const struct rr_header *header);
/* The race ended: sends it (a thread of its own). Does nothing offline or without items. */
void item_watch_end(const struct item_watch *w, const struct rr_header *header);
/* The report's text; its length, 0 when it does not fit or there is nobody else to tell of */
size_t item_watch_json(char *out, size_t size, const struct item_watch *w, const struct rr_header *header, int private_room);

/* Offline-only options of the game stay off in online races. start: before the game runs;
 * tick: every frame of a race. */
void item_watch_codes_start(unsigned char *image, size_t size);
void item_watch_codes_tick(int online_race);

#endif
