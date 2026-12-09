#ifndef BB_CUSTOM_CUPS_H
#define BB_CUSTOM_CUPS_H
#include <stddef.h>
/* Custom Cups: a player-made name and four race tracks, played as a private online Cup.
 * This module has no game pointers: it reads and writes the saved Cups (custom_cups.txt next to
 * BB_CONFIG) and encodes a Cup for the private settings message (runtime_online_mode.c). */
#define CUSTOM_CUP_MAX 32
#define CUSTOM_CUP_NAME 24
#define CUSTOM_CUP_PATH 96
/* The settings message's map string for a custom Cup. A SacredFire without custom Cups finds no
 * game Cup starting with this string and refuses it, as it refuses any unknown Cup. */
#define CUSTOM_CUP_WIRE_TAG "OCTRCUP1|"
#define CUSTOM_CUP_WIRE_MAX 256
#define CUSTOM_CUP_TRACKS_MAX 96

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char name[CUSTOM_CUP_NAME + 1];
    char tracks[4][CUSTOM_CUP_PATH]; /* full map paths, e.g. octane/t111_crash_cove/t111_crash_cove */
} CustomCup;

/* A track as written in the file or the message: a full map path, or the short id of
 * octane/<id>/<id>. 1 and the full path in out, or 0 when it is not a valid track name. */
int custom_cup_track_path(const char *track, char out[CUSTOM_CUP_PATH]);
/* The name as shown: printable ASCII without '|', spaces trimmed, at most CUSTOM_CUP_NAME. */
void custom_cup_clean_name(const char *name, char out[CUSTOM_CUP_NAME + 1]);
/* "name|track|track|track|track": 1 and the Cup, or 0. Four different tracks are required: the
 * private Cup finds the race's index by its map, so a repeated track would restart the Cup. */
int custom_cup_parse_line(const char *line, CustomCup *cup);
/* The message string for cup (short ids where possible): its length, or 0 when it does not fit. */
size_t custom_cup_encode(const CustomCup *cup, char *out, size_t size);
/* 1 and the Cup for a custom Cup message, 0 for any other map string, -1 for a malformed one. */
int custom_cup_decode(const char *wire, CustomCup *cup);
int custom_cup_equal(const CustomCup *a, const CustomCup *b);

/* custom_cups.txt next to BB_CONFIG (or the working folder): the number of Cups read into cups. */
int runtime_custom_cups_load(CustomCup *cups, int max);
/* Writes cups to that file (a temporary file, then renamed): 1 on success. */
int runtime_custom_cups_save(const CustomCup *cups, int count);
/* The file's path, for messages. */
const char *runtime_custom_cups_path(void);
/* Changes with every save in this process (any thread): readers reload the file when it moved. */
unsigned runtime_custom_cups_generation(void);

/* runtime_online_mode.c: the host of a private room in CUP mode plays cup (copied), or a game
 * Cup again with NULL. Any thread; applied on the game's thread at the lobby's next update. */
int runtime_online_mode_request_custom_cup(const CustomCup *cup);

typedef struct {
    char path[CUSTOM_CUP_PATH];
    char name[48]; /* the game's name for it (its language), or the path's id */
} CustomCupTrack;
/* The race tracks of the game's Cups, by name, as the game's thread last listed them (any
 * thread): the number copied, 0 before the game has loaded its Cups. */
int runtime_online_mode_cup_tracks(CustomCupTrack *tracks, int max);
/* The room's state as the lobby last saw it (any thread): 1 when this player hosts a private
 * room in CUP mode and can choose; *active and *cup the custom Cup played there, if any. */
int runtime_online_mode_custom_cup_state(int *active, CustomCup *cup);

#ifdef __cplusplus
}
#endif
#endif
