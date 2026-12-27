#include "../runtime/nvn/vulkan/hud_layout.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
    // The body and every cap position must keep the same anchor as the bar grows.
    // 100 points ends at x 742, 110 at 806, and 150 at 1062 in the 1280x720 canvas.
    const float bar_x[] = {102, 742, 799, 800, 806, 1062};
    for (unsigned i = 0; i < sizeof bar_x / sizeof *bar_x; ++i) {
        assert(hud_status_is_top_left(bar_x[i], 20));
        assert(hud_status_is_top_left(bar_x[i], 33));
    }
    // Clock, weapon gauges and party status remain on the upper left.
    assert(hud_status_is_top_left(64, 50));
    assert(hud_status_is_top_left(108, 84));
    assert(hud_status_is_top_left(100, 175));
    // Expanded ammo rows and their R prompt must stay with the bottom-right selector.
    assert(!hud_status_is_top_left(1024, 440));
    assert(!hud_status_is_top_left(1118, 548));
    assert(!hud_status_is_top_left(1024, 555));
    assert(!hud_status_is_top_left(1153, 617));
    assert(!hud_status_is_top_left(1085, 649));

    unsigned rows = 0;
    bool loading = false;
    assert(!hud_note_loading_row(&rows, -30, 200, &loading));
    assert(!hud_note_loading_row(&rows, 650, 168, &loading));  // Reticle crossing a backdrop row
    assert(!rows && !loading);
    assert(hud_note_loading_row(&rows, -30, 168, &loading));  // First backdrop tile
    assert(hud_note_loading_row(&rows, 549, 168.2f, &loading));  // Another tile, same row
    assert(!loading);
    assert(hud_note_loading_row(&rows, 549, 433, &loading));
    assert(loading);
    assert(!hud_note_loading_row(&rows, 549, 400, &loading) && loading);

    rows = 0;
    loading = false;
    assert(hud_note_loading_row(&rows, 0, 570, &loading) && !loading);  // New pass

    puts("HUD layout: long bars, item/ammo selector and loading backdrop OK");
}
