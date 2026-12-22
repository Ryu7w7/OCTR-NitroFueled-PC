#ifndef ROOM_PLAYER_POINTS_H
#define ROOM_PLAYER_POINTS_H

/* Each player's own points in a private room with teams (Tacho): the race awards the team sums are made of, kept by
 * nickname, so a player who leaves has them again on coming back and nobody takes over another one's. Every game in the
 * room adds up the races it sees; the host's table is the one that counts and goes to the others after the teams' sums in
 * the same data line of the room chat (runtime_chat.h RC_TEAM_POINTS_TAG): "<teams> <p0> <p1> <p2> <p3> | <draw>= <name>:<points>...".
 * Games before this read the five numbers and stop there. The server keeps 160 letters a line: a long table takes more
 * lines, each with its own names; "=" is only on the first, which starts the table again (another room's names go). No locking here (runtime_online_mode.c has the lock). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define RPP_SAME(a, b) (!_stricmp(a, b))
#else
#include <strings.h>
#define RPP_SAME(a, b) (!strcasecmp(a, b))
#endif

#define RPP_MAX 24                /* players of one draw, those who left too */
#define RPP_NAME 24
#define RPP_LINE 160              /* the server's limit (chat.go chatMaxRunes); nicknames are plain letters */

typedef struct {
    struct { char name[RPP_NAME]; int points; } player[RPP_MAX];
    int count;
    unsigned revision;            /* goes up with every change */
} RoomPlayerPoints;

/* A nickname as it travels: no spaces, no ':'. */
static int rpp_name_ok(const char *name) {
    size_t n = 0;
    for (; name && name[n]; ++n)
        if ((unsigned char)name[n] <= ' ' || name[n] == ':' || name[n] == '|' || name[n] == 0x7f) return 0;
    return n > 0 && n < RPP_NAME;
}

static int rpp_find(const RoomPlayerPoints *t, const char *name) {
    for (int i = 0; i < t->count; ++i) if (RPP_SAME(t->player[i].name, name)) return i;
    return -1;
}

/* -1 = not in the table */
static int rpp_get(const RoomPlayerPoints *t, const char *name) {
    const int i = name ? rpp_find(t, name) : -1;
    return i < 0 ? -1 : t->player[i].points;
}

static void rpp_set(RoomPlayerPoints *t, const char *name, int points) {
    if (!rpp_name_ok(name) || points < 0 || points > 100000) return;
    int i = rpp_find(t, name);
    if (i < 0) {
        if (t->count >= RPP_MAX) return;
        i = t->count++;
        snprintf(t->player[i].name, RPP_NAME, "%s", name);
        t->player[i].points = -1;
    }
    if (t->player[i].points == points) return;
    t->player[i].points = points;
    ++t->revision;
}

/* One race's award (0 too: the player is in the table from then on). */
static void rpp_add(RoomPlayerPoints *t, const char *name, int award) {
    const int before = rpp_get(t, name);
    rpp_set(t, name, (before < 0 ? 0 : before) + award);
}

static void rpp_clear(RoomPlayerPoints *t) {
    if (!t->count) return;
    t->count = 0;
    ++t->revision;
}

static int rpp_any(const RoomPlayerPoints *t) {
    for (int i = 0; i < t->count; ++i) if (t->player[i].points > 0) return 1;
    return 0;
}

/* " | <draw>= name:points ..." from player `from` on, after what `line` already has (it stays under RPP_LINE).
 * The next player to send, or the count once all are in. */
static int rpp_pack(const RoomPlayerPoints *t, int from, unsigned draw, char *line, size_t size) {
    if (size > RPP_LINE + 1) size = RPP_LINE + 1;
    size_t used = strlen(line);
    if (from >= t->count || used >= size) return t->count;
    used += (size_t)snprintf(line + used, size - used, from ? " | %u" : " | %u=", draw);
    int i = from;
    for (; i < t->count; ++i) {
        char one[RPP_NAME + 12];
        const int n = snprintf(one, sizeof one, " %s:%d", t->player[i].name, t->player[i].points);
        if (used + (size_t)n >= size) break;
        memcpy(line + used, one, (size_t)n + 1);
        used += (size_t)n;
    }
    return i;
}

/* A line's draw number and where its names start; 0 = it has none (an older host's). */
static int rpp_part(const char *line, unsigned *draw, int *first, const char **names) {
    const char *bar = line ? strchr(line, '|') : NULL;
    char *end;
    if (!bar) return 0;
    const unsigned long v = strtoul(bar + 1, &end, 10);
    if (end == bar + 1) return 0;
    *draw = (unsigned)v;
    *first = *end == '=';
    *names = end + *first;
    return 1;
}

static void rpp_apply(RoomPlayerPoints *t, int first, const char *names) {
    if (first) rpp_clear(t);
    char one[RPP_NAME + 12];
    while (*names) {
        while (*names == ' ') ++names;
        const size_t n = strcspn(names, " ");
        if (!n) break;
        if (n < sizeof one) {
            memcpy(one, names, n);
            one[n] = 0;
            char *colon = strrchr(one, ':'), *end;
            if (colon) {
                *colon = 0;
                const long points = strtol(colon + 1, &end, 10);
                if (end != colon + 1 && !*end && points >= 0 && points <= 100000) rpp_set(t, one, (int)points);
            }
        }
        names += n;
    }
}

/* The most points: the names (a tie: all of them, ", " between), 0 = nobody has any. */
static int rpp_best(const RoomPlayerPoints *t, char *names, size_t size) {
    int most = 0;
    size_t used = 0;
    if (size) names[0] = 0;
    for (int i = 0; i < t->count; ++i) if (t->player[i].points > most) most = t->player[i].points;
    for (int i = 0; most > 0 && i < t->count && used < size; ++i)
        if (t->player[i].points == most)
            used += (size_t)snprintf(names + used, size - used, "%s%s", used ? ", " : "", t->player[i].name);
    return most;
}

#endif
