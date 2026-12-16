/* Custom Cups without the game: track names, the saved file and the settings message. */
#include "runtime_custom_cups.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void tracks_and_names(void) {
    char path[CUSTOM_CUP_PATH];
    assert(custom_cup_track_path("t111_crash_cove", path));
    assert(!strcmp(path, "octane/t111_crash_cove/t111_crash_cove"));
    assert(custom_cup_track_path("octane/t914_retro_sewer_speedway/t914_retro_sewer_speedway", path));
    assert(!strcmp(path, "octane/t914_retro_sewer_speedway/t914_retro_sewer_speedway"));
    const char *bad[] = {"", "has space", "a|b", "../t111", "/abs", "end/", "a//b", "t111\xe9"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) assert(!custom_cup_track_path(bad[i], path));
    char name[CUSTOM_CUP_NAME + 1];
    custom_cup_clean_name("  Fede |  Cup\t\x01  ", name);
    assert(!strcmp(name, "Fede Cup"));
    custom_cup_clean_name("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123", name);
    assert(!strcmp(name, "ABCDEFGHIJKLMNOPQRSTUVWX"));
}

static void lines(void) {
    CustomCup cup;
    assert(custom_cup_parse_line("Fede Cup|t111_crash_cove| t134_dingo_canyon |t142_dragon_mines|"
                                 "octane/t114_sewer_speedway/t114_sewer_speedway\r\n", &cup));
    assert(!strcmp(cup.name, "Fede Cup"));
    assert(!strcmp(cup.tracks[1], "octane/t134_dingo_canyon/t134_dingo_canyon"));
    assert(!strcmp(cup.tracks[3], "octane/t114_sewer_speedway/t114_sewer_speedway"));
    /* Five fields, four different valid tracks, a name. */
    assert(!custom_cup_parse_line("Fede Cup|a|b|c", &cup));
    assert(!custom_cup_parse_line("Fede Cup|a|b|c|d|e", &cup));
    assert(!custom_cup_parse_line("Fede Cup|a|b|a|d", &cup));
    assert(!custom_cup_parse_line("Fede Cup|a|b|c|d e", &cup));
    assert(!custom_cup_parse_line(" |a|b|c|d", &cup));
}

static void messages(void) {
    CustomCup cup, back;
    assert(custom_cup_parse_line("Fede Cup|t111_crash_cove|t134_dingo_canyon|t142_dragon_mines|"
                                 "custom/track_one", &cup));
    char wire[CUSTOM_CUP_WIRE_MAX];
    assert(custom_cup_encode(&cup, wire, sizeof wire));
    assert(!strcmp(wire, "OCTRCUP1|Fede Cup|t111_crash_cove|t134_dingo_canyon|t142_dragon_mines|custom/track_one"));
    assert(custom_cup_decode(wire, &back) == 1 && custom_cup_equal(&cup, &back));
    /* A game Cup's first track is not a custom Cup; a broken custom Cup is refused. */
    assert(custom_cup_decode("octane/t111_crash_cove/t111_crash_cove", &back) == 0);
    assert(custom_cup_decode(NULL, &back) == 0);
    assert(custom_cup_decode("OCTRCUP1|Fede Cup|a|b|c", &back) == -1);
    assert(custom_cup_decode("OCTRCUP1|Fede Cup|a|b|a|c", &back) == -1);
    assert(custom_cup_decode("OCTRCUP1||a|b|c|d", &back) == -1);
    /* The longest name with four long paths still fits; a buffer that is too small does not. */
    char long_path[CUSTOM_CUP_PATH];
    memset(long_path, 'x', 40);
    long_path[40] = 0;
    for (int i = 0; i < 4; ++i) {
        snprintf(cup.tracks[i], CUSTOM_CUP_PATH, "mods/%c%s", 'a' + i, long_path);
    }
    memset(cup.name, 'N', CUSTOM_CUP_NAME);
    cup.name[CUSTOM_CUP_NAME] = 0;
    assert(custom_cup_encode(&cup, wire, sizeof wire));
    assert(custom_cup_decode(wire, &back) == 1 && custom_cup_equal(&cup, &back));
    assert(!custom_cup_encode(&cup, wire, 32));
}

static void file(void) {
    char config[256];
    snprintf(config, sizeof config, "%s/bbport.ini", getenv("TEST_TMP") ? getenv("TEST_TMP") : ".");
    setenv("BB_CONFIG", config, 1);
    remove(runtime_custom_cups_path());
    CustomCup cups[CUSTOM_CUP_MAX];
    assert(runtime_custom_cups_load(cups, CUSTOM_CUP_MAX) == 0);
    assert(custom_cup_parse_line("One|a|b|c|d", &cups[0]));
    assert(custom_cup_parse_line("Two|t111_crash_cove|b|c|d", &cups[1]));
    assert(runtime_custom_cups_save(cups, 2));
    /* Saving again replaces the file. */
    assert(runtime_custom_cups_save(cups, 2));
    FILE *f = fopen(runtime_custom_cups_path(), "a");
    assert(f);
    fputs("\n# a comment\nnot a cup\n", f);
    fclose(f);
    CustomCup loaded[CUSTOM_CUP_MAX];
    assert(runtime_custom_cups_load(loaded, CUSTOM_CUP_MAX) == 2);
    assert(custom_cup_equal(&loaded[0], &cups[0]) && custom_cup_equal(&loaded[1], &cups[1]));
    assert(runtime_custom_cups_load(loaded, 1) == 1);
    remove(runtime_custom_cups_path());
}

int main(void) {
    tracks_and_names();
    lines();
    messages();
    file();
    puts("custom cups: ok");
    return 0;
}
