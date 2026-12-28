/* The texts of the race times the port writes itself, and the laps' exact times inside a recording. */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "../src/runtime_replay.h"
#include "../src/runtime_time_text.h"

int runtime_time_thousandths = 1;

static const char *text(float seconds) {
    static char out[24];
    race_time_text(out, sizeof out, seconds);
    return out;
}

/* the recorder gives a frame's bit, the player reads it; the times the player got */
static int through(const int32_t *ends, const int *known, int frames, uint32_t *got, int cap) {
    struct rr_lap_writer w = {0};
    struct rr_lap_reader r = {0};
    int n = 0;
    for (int i = 0; i < frames; i++) {
        uint32_t ticks;
        const uint16_t bit = rr_lap_write(&w, ends, known[i]);
        assert(!(bit & ~RS_LAP_TIME));
        if (rr_lap_read(&r, (uint16_t)(bit | RS_PRESENT | RS_PRESSED), &ticks) && n < cap) got[n++] = ticks;
    }
    return n;
}

int main(void) {
    assert(!strcmp(text(89.5315f), "1:29:531") && !strcmp(text(28.0f), "0:28:000") && !strcmp(text(-1.0f), "0:00:000"));
    assert(!strcmp(text(605.25f), "10:05:250") && !strcmp(race_time_none(), "--:--:---"));
    runtime_time_thousandths = 0;
    assert(!strcmp(text(89.5315f), "1:29:53") && !strcmp(race_time_none(), "--:--:--"));

    const int32_t ends[] = {261324, 497828, 733429, 5000000, 0};
    int known[600];
    uint32_t got[8];
    for (int i = 0; i < 600; i++) known[i] = i < 10 ? 0 : i < 200 ? 1 : i < 400 ? 2 : 3;
    assert(through(ends, known, 600, got, 8) == 3 && got[0] == 261324 && got[1] == 497828 && got[2] == 733429);
    for (int i = 0; i < 600; i++) known[i] = 4;       /* several known at once: one after another */
    assert(through(ends, known, 600, got, 8) == 4 && got[2] == 733429 && got[3] == 5000000);
    for (int i = 0; i < 600; i++) known[i] = 5;       /* one the game does not know: 0, the next ones keep their place */
    assert(through(ends, known, 600, got, 8) == 5 && got[4] == 0);
    assert(through(ends, known, 20, got, 8) == 0);    /* cut short: nothing */

    struct rr_lap_reader old = {0};                   /* an older recording has none */
    uint32_t ticks;
    for (int i = 0; i < 600; i++) assert(!rr_lap_read(&old, 0x7fff, &ticks));
    puts("lap times: ok");
}
