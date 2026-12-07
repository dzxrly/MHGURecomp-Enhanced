#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    BIND_MOVE_UP, BIND_MOVE_DOWN, BIND_MOVE_LEFT, BIND_MOVE_RIGHT, BIND_WALK,
    BIND_A, BIND_B, BIND_X, BIND_Y, BIND_L, BIND_R, BIND_ZL, BIND_ZR, BIND_PLUS, BIND_MINUS,
    BIND_DPAD_UP, BIND_DPAD_DOWN, BIND_DPAD_LEFT, BIND_DPAD_RIGHT, BIND_LSTICK, BIND_RSTICK,
    BIND_ITEM_LEFT, BIND_ITEM_RIGHT, BINDS
};
#define BIND_KEYS 2
#define KEY_MOUSE 0x1000
#define KEY_WHEEL_UP (KEY_MOUSE + 0x10)
#define KEY_WHEEL_DOWN (KEY_MOUSE + 0x11)

int forge_bind_row(const char *name);
const char *forge_bind_name(int bind);
const char *config_key_name(int code);
bool config_parse_keys(const char *value, int keys[BIND_KEYS]);
void config_format_keys(const int keys[BIND_KEYS], char *buf, size_t size);
void config_mod_bind(int bind, const int keys[BIND_KEYS]);
bool config_mod_keys(int bind, int keys[BIND_KEYS]);
int config_player_bind(int bind, int slot);

#ifdef __cplusplus
}
#endif
