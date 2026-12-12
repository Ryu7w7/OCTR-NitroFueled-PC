#ifndef RUNTIME_CHAT_H
#define RUNTIME_CHAT_H

/* The text chat of a room (runtime_chat.c), never during a race: a private room's in the lobby and on the results, a
 * public room's in the lobby only. */

#ifdef __cplusplus
extern "C" {
#endif

#define RC_LINES 40
#define RC_NICK 17
#define RC_TEXT 644  /* 160 letters of up to 4 bytes */
#define RC_SEND 324  /* what the menu lets a player type (the server keeps 160 letters) */

enum { RC_STATUS_OK, RC_STATUS_WAIT, RC_STATUS_REFUSED, RC_STATUS_FAILED };

typedef struct {
    unsigned id;
    char nick[RC_NICK];
    char text[RC_TEXT];
} RcLine;

void runtime_chat_start(void);
/* Off: nothing shown or sent (a host still tells the server who is in its room, for the others). */
void runtime_chat_set_enabled(int on);
/* The public lobbies' chat, a choice of its own. */
void runtime_chat_set_public(int on);
/* 1 where the chat works now (in a public lobby, once the server says this player is in the room). */
int runtime_chat_available(void);
/* The chat during the races too (on by default); off, it waits for the end of the race as before. */
void runtime_chat_set_in_race(int on);
/* 1 while a race runs and this player has not finished it (the chat box keeps small then). */
int runtime_chat_racing(void);
unsigned runtime_chat_serial(void);
/* The newest lines, oldest first, without the muted players'. The serial changes with them. */
unsigned runtime_chat_view(RcLine *out, int max, int *count, int *status);
int runtime_chat_send(const char *text);
/* Data for the other players of the room through the same channel, never shown as a line: it starts with this tag.
 * Sent even with the chat off (a host polls then too); a guest gets it while its chat is on. */
#define RC_TEAM_POINTS_TAG "~octr-team-points~ "
int runtime_chat_send_data(const char *text);
/* runtime_online_mode.c: the host's team points heard ("<teams> <p0> <p1> <p2> <p3>"). */
void runtime_online_team_points_heard(const char *nick, const char *data);
/* The host's track draw (runtime_online_mode.c): "<serial> <count> <next> <track>...". */
#define RC_TEAM_DRAW_TAG "~octr-team-draw~ "
void runtime_online_team_draw_heard(const char *nick, const char *data);
/* runtime_online_mode.c: the room's members by name, as the game lists them (the host's roster for the server). */
int runtime_online_room_members(char names[][24], int max);
/* Kept between games (chat_muted.txt, next to the saves). */
void runtime_chat_mute(const char *nick, int muted);
int runtime_chat_muted(const char *nick);
/* Whether this nickname hosts the room on screen (runtime_room_host.c): a crown before its name. */
int runtime_room_host_is(const char *nick);
/* A public/Ranked race's host changed mid-race (runtime_public_itemless.c): 1 once, with the new
 * host's nickname; *self 1 when it is this game. */
int runtime_public_itemless_take_host_change(char name[24], int *self);

#ifdef __cplusplus
}
#endif

#endif
