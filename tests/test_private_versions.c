/* Warped, and a track that older versions do not have, ask that the whole private room has this version.
 * Build with GCC -std=gnu11 -O2 -w -fwhole-program -pthread -Isrc (what is not used here is not linked). */
#include "../src/runtime_public_itemless.c"
#include <assert.h>

static int guest, difficulty, cup, teams, speed, warped, newer;
int runtime_room_mode_following(void) { return guest; }
int runtime_private_difficulty_modified(void) { return difficulty; }
int runtime_online_mode_private_cup(void) { return cup; }
int runtime_online_mode_private_teams(void) { return teams; }
int runtime_speed_mode_enabled(void) { return speed; }
int runtime_crossworld_mode_enabled(void) { return warped; }
int runtime_online_mode_private_newer_track(void) { return newer; }

int main(void) {
    assert(!private_feature());
    newer = 1;
    assert(!strcmp(private_feature(), "track"));
    speed = 1;          /* these already ask for one version */
    assert(!strcmp(private_feature(), "itemless"));
    speed = 0; teams = 1;
    assert(!strcmp(private_feature(), "teams"));
    teams = 0; warped = 1;
    assert(!strcmp(private_feature(), "warped"));
    guest = 1;          /* only the host asks */
    assert(!private_feature());
    guest = 0; cup = 1;
    assert(!strcmp(private_feature(), "cup"));
    puts("private room versions: all passed");
    return 0;
}
