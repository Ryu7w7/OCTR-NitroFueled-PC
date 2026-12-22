/* Another player's wheels, paint or sticker that this game does not have.
 *
 * The port's content adds some at the end of the game's lists, and another player's come as places in those lists
 * (runtime_online_mode.c peer_customization): one without that content, or with an older one, does not have them all.
 * It sees the first ones instead, and only its own view changes. The decals' list depends on the kart: left alone.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* system: the game's CSystemData, +0x110 its kart customization: +0x10 paints, +0x20 stickers, +0x28 wheels, each a
 * list with its count at +0xc. Returns how many places were changed. */
int runtime_known_look(const unsigned char *system, unsigned char *message) {
    static const struct { size_t field, list; const char *name; } parts[] = {
        {0x74, 0x28, "wheels"}, {0x78, 0x10, "paint"}, {0x80, 0x20, "sticker"}};
    const unsigned char *looks = NULL;
    int changed = 0, slot;
    if (!system || !message) return 0;
    memcpy(&looks, system + 0x110, sizeof looks);
    if (!looks) return 0;
    memcpy(&slot, message + 0xb0, sizeof slot);
    for (size_t i = 0; i < sizeof parts / sizeof *parts; ++i) {
        const unsigned char *list;
        int32_t place, count;
        memcpy(&list, looks + parts[i].list, sizeof list);
        if (!list) continue;
        memcpy(&count, list + 0xc, sizeof count);
        memcpy(&place, message + parts[i].field, sizeof place);
        if (place < count || place <= 0) continue;
        printf("Native Online: player %d's %s %d are not in this game (it has %d); shown with the first ones\n",
               slot, parts[i].name, place, count);
        fflush(stdout);
        place = 0;
        memcpy(message + parts[i].field, &place, sizeof place);
        ++changed;
    }
    return changed;
}
