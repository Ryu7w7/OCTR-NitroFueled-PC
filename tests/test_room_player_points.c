/* Each player's points in a room (src/room_player_points.h): leaving, coming back, the line to the room. */
#include "room_player_points.h"
#include <assert.h>

/* All of a player's points; -1 = not in the table */
static int rpp_get(const RoomPlayerPoints *t, const char *name) {
    const int i = name ? rpp_find(t, name) : -1;
    return i < 0 ? -1 : rpp_total(t, i);
}

/* The host's table to a guest, through lines as the chat carries them (cut at the server's limit). */
static int send_all(const RoomPlayerPoints *host, unsigned draw, RoomPlayerPoints *guest) {
    int lines = 0;
    for (int from = 0; from < host->count; ++lines) {
        char line[256] = "~octr-team-points~ 4 1000 1000 1000 1000";
        const int next = rpp_pack(host, from, draw, line, sizeof line);
        assert(next > from && strlen(line) <= RPP_LINE);
        int v[5];   /* an older game still reads its five numbers */
        assert(sscanf(line + strlen("~octr-team-points~ "), "%d %d %d %d %d", v, v + 1, v + 2, v + 3, v + 4) == 5 && v[0] == 4 && v[4] == 1000);
        unsigned heard;
        int first;
        const char *names;
        assert(rpp_part(line, &heard, &first, &names) && heard == draw && first == !from);
        rpp_apply(guest, first, names);
        from = next;
    }
    return lines;
}

static void same(const RoomPlayerPoints *a, const RoomPlayerPoints *b) {
    assert(a->count == b->count);
    for (int i = 0; i < a->count; ++i) {
        const int j = rpp_find(b, a->player[i].name);
        assert(j >= 0 && !memcmp(a->player[i].points, b->player[j].points, sizeof a->player[i].points));
    }
}

int main(void) {
    static RoomPlayerPoints host, guest;
    char names[128];
    assert(rpp_get(&host, "Ana") == -1 && !rpp_any(&host) && rpp_best(&host, names, sizeof names) == 0);

    /* two races */
    rpp_add(&host, "Ana", 0, 10); rpp_add(&host, "Beto", 0, 8); rpp_add(&host, "Caro", 0, 6);
    rpp_add(&host, "Beto", 0, 10); rpp_add(&host, "Ana", 0, 6); rpp_add(&host, "Caro", 0, 0);
    assert(rpp_get(&host, "Ana") == 16 && rpp_get(&host, "Beto") == 18 && rpp_get(&host, "Caro") == 6);

    /* Beto leaves for a race (he is not in its results), Dani takes the place: from 0, not Beto's */
    rpp_add(&host, "Dani", 0, 10); rpp_add(&host, "Ana", 0, 8);
    assert(rpp_get(&host, "Beto") == 18 && rpp_get(&host, "Dani") == 10);

    /* Beto comes back with an empty table: the host's gives him everything, then he goes on adding */
    assert(send_all(&host, 7, &guest) == 1);
    same(&host, &guest);
    rpp_add(&host, "beto", 0, 5); rpp_add(&guest, "BETO", 0, 5);      /* the letters' case is no other player */
    assert(rpp_get(&host, "Beto") == 23);
    same(&host, &guest);

    /* the host leaves: the guest's table goes on as the room's */
    static RoomPlayerPoints late;
    send_all(&guest, 7, &late);
    same(&host, &late);

    /* the same line twice changes nothing; an old value is put right */
    send_all(&host, 7, &guest);
    same(&host, &guest);
    rpp_set(&guest, "Ana", (const int[RPP_TEAMS]){1});
    send_all(&host, 7, &guest);
    same(&host, &guest);

    /* a guest who comes from another room: its names do not stay */
    rpp_add(&guest, "DeOtraSala", 0, 9);
    send_all(&host, 7, &guest);
    same(&host, &guest);

    /* tacho 10 for the red team and tac 8 for the blue one; tac goes over to the red: his 8 stay the blue team's */
    static RoomPlayerPoints two, other;
    rpp_add(&two, "tacho", 1, 10); rpp_add(&two, "tac", 0, 8);
    rpp_add(&two, "tacho", 1, 10); rpp_add(&two, "tac", 1, 8);
    const int tac = rpp_find(&two, "tac"), tacho = rpp_find(&two, "tacho");
    assert(two.player[tac].points[0] == 8 && two.player[tac].points[1] == 8 && two.player[tacho].points[1] == 20 && rpp_get(&two, "tac") == 16);
    assert(two.player[tac].points[1] + two.player[tacho].points[1] == 28);     /* what the red team's bar says */
    char line[RPP_LINE + 1] = "2 8 28 0 0";
    assert(rpp_pack(&two, 0, 5, line, sizeof line) == 2 && !strcmp(line, "2 8 28 0 0 | 5= tacho:0,20 tac:8,8"));
    send_all(&two, 5, &other);
    same(&two, &other);
    assert(rpp_best(&other, names, sizeof names) == 20 && !strcmp(names, "tacho"));
    rpp_add(&two, "tac", 3, 2);         /* four teams */
    send_all(&two, 5, &other);
    same(&two, &other);

    /* the best, and a tie */
    assert(rpp_best(&host, names, sizeof names) == 24 && !strcmp(names, "Ana"));
    rpp_add(&host, "Beto", 0, 1);
    assert(rpp_best(&host, names, sizeof names) == 24 && !strcmp(names, "Ana, Beto"));

    /* a new draw */
    rpp_clear(&host);
    assert(!rpp_any(&host) && rpp_get(&host, "Ana") == -1);

    /* a full table of the longest nicknames: several lines, nothing lost, no more than the table holds */
    rpp_clear(&guest);
    for (int i = 0; i < RPP_MAX + 3; ++i) {
        char name[32];
        snprintf(name, sizeof name, "Jugador_Largo_%02d", i);
        rpp_add(&host, name, 0, 1000 + i);
    }
    assert(host.count == RPP_MAX && send_all(&host, 1, &guest) > 1);
    same(&host, &guest);

    /* what is not a nickname, and lines that are not ours */
    rpp_clear(&guest);
    rpp_add(&guest, "", 0, 5); rpp_add(&guest, "a b", 0, 5); rpp_add(&guest, "a:b", 0, 5); rpp_add(&guest, "a_name_far_too_long_for_a_nickname", 0, 5);
    rpp_apply(&guest, 0, " x y: :3 z:-4 w:5x v:999999999 u:1, t:1,,2 s:1,2,3,4,5 r:,3 ok:7 ");
    assert(guest.count == 1 && rpp_get(&guest, "ok") == 7);
    unsigned draw;
    const char *rest;
    int first;
    assert(!rpp_part("2 10 8 0 0", &draw, &first, &rest) && !rpp_part("2 10 8 0 0 | x", &draw, &first, &rest) && !rpp_part(NULL, &draw, &first, &rest));
    puts("Room player points: all checks passed");
    return 0;
}
