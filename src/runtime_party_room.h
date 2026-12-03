/* Closed rooms and kicks for private rooms and groups (the RyuNET party session, server/party_session.go).
 *
 * The owner of a session (its host) chooses Open (any friend may join with the Friends tab's Join, an
 * invitation or Discord) or Closed (only players it invited, within the invitation's 5 minutes), and may kick
 * a player: the server drops them and refuses them for 10 seconds. Before an invitation or
 * a Join reaches the game, the port asks the server whether the player may join (runtime_services.c), so a
 * refused player never starts joining; a kicked player's own game sees itself in the session's "kicked" list
 * and leaves the room the game's way (runtime_public_itemless_kicked). */
#ifndef RUNTIME_PARTY_ROOM_H
#define RUNTIME_PARTY_ROOM_H

#ifdef __cplusplus
extern "C" {
#endif

/* Why the server refused a join (runtime_party_server_admit). */
enum { PARTY_REFUSED_KICKED = 1, PARTY_REFUSED_CLOSED = 2, PARTY_REFUSED_FULL = 3 };

/* May this player join session sid? 0 yes (or no answer: the game's own join decides), else PARTY_REFUSED_*.
 * Blocking (a request): never on the game's or the menu's thread. */
int runtime_party_server_admit(const char *sid);
/* runtime_party_server_join (runtime.h) answers 1 joined, 0 no answer or not enabled, -PARTY_REFUSED_* refused:
 * then the game's own join is answered 403 (runtime_services.c), whichever way the game came. */
/* The player's choice for their own rooms (kept in the settings): 1 closed. Sent to the server now when they
 * own a session, and with every session they create. Any thread. */
void runtime_party_server_set_closed(int closed);
/* 1 while this player owns the session they are in (their group or private room); *closed as the server last
 * said. Any thread. */
int runtime_party_server_room_host(int *closed);
/* The owner kicks who (a nickname from the room's roster). 1 sent. Any thread. */
int runtime_party_server_kick(const char *who);
/* 1 for 12 s after this player was kicked (the server refuses it for 10 s): the host takeover must not send it
 * back to that room meanwhile. */
int runtime_party_server_kicked_recently(void);

/* The kicked player's game leaves the host's party and the room's screen (runtime_public_itemless.c). Game
 * thread, never during a race. */
void runtime_public_itemless_kicked(void);
/* Each frame on the game's thread: the second step of a kick (closing the room's screen), and leaving a room
 * the server refused (runtime_public_itemless_refused). */
void runtime_public_itemless_kicked_tick(void);
/* 1: the server just refused this player's join (closed group, kick cooldown, full). The game joins the host's
 * party over P2P all the same, so for 30 s, once it is on that room's screen, it leaves as a kicked player does.
 * 0: a join was accepted (forget it). Any thread. */
void runtime_public_itemless_refused(int refused);

#ifdef __cplusplus
}
#endif

#endif
