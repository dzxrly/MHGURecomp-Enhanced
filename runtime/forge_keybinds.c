// Session-only Forge overrides for Enhanced's keyboard and mouse presets.
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "config.h"
#include "forge_keybinds.h"
#include "keymap.h"

static const char *const rows[BINDS] = {
    "MoveUp", "MoveDown", "MoveLeft", "MoveRight", "Walk", "A", "B", "X", "Y", "L", "R", "ZL", "ZR", "Plus",
    "Minus", "DpadUp", "DpadDown", "DpadLeft", "DpadRight", "LeftStickClick", "RightStickClick", "ItemLeft", "ItemRight"
};
static SDL_SpinLock binding_lock;
static bool override[BINDS];
static int bindings[BINDS][BIND_KEYS];

int forge_bind_row(const char *name) {
    for (int i = 0; i < BINDS; i++) if (!strcasecmp(name, rows[i])) return i;
    return -1;
}

const char *forge_bind_name(int bind) { return rows[bind]; }

void config_mod_bind(int bind, const int keys[BIND_KEYS]) {
    SDL_LockSpinlock(&binding_lock);
    override[bind] = keys != NULL;
    if (keys) memcpy(bindings[bind], keys, sizeof bindings[bind]);
    SDL_UnlockSpinlock(&binding_lock);
}

bool config_mod_keys(int bind, int keys[BIND_KEYS]) {
    SDL_LockSpinlock(&binding_lock);
    bool overridden = override[bind];
    if (overridden) memcpy(keys, bindings[bind], sizeof bindings[bind]);
    SDL_UnlockSpinlock(&binding_lock);
    return overridden;
}

static const struct { int code; const char *name; } key_names[] = {
    {SDL_SCANCODE_COMMA, "Comma"}, {SDL_SCANCODE_KP_COMMA, "Keypad Comma"}, {SDL_SCANCODE_SEMICOLON, "Semicolon"},
    {SDL_SCANCODE_KP_HASH, "Keypad Hash"}, {KEY_MOUSE + SDL_BUTTON_LEFT, "Mouse Left"},
    {KEY_MOUSE + SDL_BUTTON_RIGHT, "Mouse Right"}, {KEY_MOUSE + SDL_BUTTON_MIDDLE, "Mouse Middle"},
    {KEY_MOUSE + SDL_BUTTON_X1, "Mouse 4"}, {KEY_MOUSE + SDL_BUTTON_X2, "Mouse 5"}, {KEY_WHEEL_UP, "Wheel Up"},
    {KEY_WHEEL_DOWN, "Wheel Down"},
};
const char *config_key_name(int code) {
    for (size_t i = 0; i < sizeof key_names / sizeof *key_names; i++)
        if (key_names[i].code == code) return key_names[i].name;
    const char *n = code > 0 && code < SDL_SCANCODE_COUNT ? SDL_GetScancodeName((SDL_Scancode)code) : "";
    return n && !strpbrk(n, ",;#") ? n : "";
}
static int config_key_code(const char *name) {
    if (!*name) return 0;
    for (size_t i = 0; i < sizeof key_names / sizeof *key_names; i++)
        if (!strcasecmp(key_names[i].name, name)) return key_names[i].code;
    SDL_Scancode sc = SDL_GetScancodeFromName(name);
    return sc != SDL_SCANCODE_UNKNOWN && *config_key_name((int)sc) ? (int)sc : 0;
}
// One of a [Keybinds] row's keys: a key or button with a name, not one the recomp keeps for itself (keymap.h)
static bool bind_key_valid(int code) { return !code || (*config_key_name(code) && !key_reserved(code)); }

bool config_parse_keys(const char *value, int keys[BIND_KEYS]) {  // names separated by ',' ("Return, Keypad Enter"), or None
    int got[BIND_KEYS] = {0}, n = 0;
    if (strcasecmp(value, "None") && *value)
        for (const char *p = value;; p++) {
            size_t len = strcspn(p, ",");
            char one[64];
            snprintf(one, sizeof one, "%.*s", (int)len, p);
            char *a = one, *b = one + strlen(one);
            while (isspace((unsigned char)*a)) a++;
            while (b > a && isspace((unsigned char)b[-1])) *--b = 0;
            int code = config_key_code(a);
            if (!code || !bind_key_valid(code) || n == BIND_KEYS) return false;
            if (!n || got[0] != code) got[n++] = code;
            p += len;
            if (!*p) break;
        }
    memcpy(keys, got, sizeof got);
    return true;
}

void config_format_keys(const int keys[BIND_KEYS], char *buf, size_t size) {
    size_t n = 0;
    if (size) *buf = 0;
    for (int i = 0; i < BIND_KEYS; i++)
        if (keys[i] && n < size) n += (size_t)snprintf(buf + n, size - n, "%s%s", n ? ", " : "", config_key_name(keys[i]));
    if (!n) snprintf(buf, size, "None");
}
