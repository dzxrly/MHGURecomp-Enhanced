#include <stdint.h>

// Generated code exposes these hooks for upstream's action bindings. Enhanced supplies the guest pad state directly.
uint32_t input_view_window_press(uint32_t bits) { return bits; }

uint32_t input_view_weapon_held(uint32_t player, uint32_t held) {
    (void)player;
    return held;
}
