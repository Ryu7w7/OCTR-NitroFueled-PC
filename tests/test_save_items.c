/* The save's item list loses the Grand Prix items the server did not give (src/runtime_save_inventory.c). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
int runtime_save_items_drop(uint16_t *ids, int count, const uint16_t *locked, int locked_count);

int main(void) {
    uint16_t ids[] = {3, 977, 12, 972 | 0x4000, 977, 40};
    const uint16_t locked[] = {977, 972};
    const int kept = runtime_save_items_drop(ids, 6, locked, 2);
    assert(kept == 3 && ids[0] == 3 && ids[1] == 12 && ids[2] == 40);
    uint16_t none[] = {1, 2};
    assert(runtime_save_items_drop(none, 2, locked, 0) == 2 && runtime_save_items_drop(none, 0, locked, 2) == 0);
    puts("save items: ok");
    return 0;
}
