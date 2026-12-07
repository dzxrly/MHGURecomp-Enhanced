// Forge's ImGui overlay (runtime/overlay.cpp): its menu window with the plugins' settings, drawn over the game.
// C and C++.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include <SDL3/SDL.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

// From runtime/forge.c once plugins are loaded: font (a .ttf; NULL: ImGui's own), its size in pixels at 720 lines
// (scaled with the window), the key that opens the menu (SDL scancode = HID usage, as Forge's config has it).
void overlay_init(const char *font_path, float font_size);
bool overlay_enabled(void);
bool overlay_menu_open(void);
bool overlay_settings_dirty(void);
bool overlay_uses_gamepad(void); // Last meaningful input; controls only the host settings hints.
void overlay_request_close(void); // Close / Alt+F4 routes to controller confirmation inside settings.
void overlay_face_positions(const int positions[4]);
int overlay_face_position(int semantic); // A, B, X, Y -> physical south/east/west/north.
void overlay_menu_chord(void);
void overlay_toggle_settings(void); // host main thread: F1 or Start + Back
// Any thread: queue a notice over the game for seven seconds, with its title on its own line.
void overlay_notice(const char *title, const char *text);
void overlay_notice_for(const char *title, const char *text, uint32_t ms);
void overlay_notice_replace(const char *title, const char *text, uint32_t ms);  // as it, replacing any with the same title
// Render thread: the overlay frame being drawn has a notice; hold: frames built from now on leave notices out (a
// screenshot taken without one)
bool overlay_notice_drawn(void);
void overlay_notice_hold(bool hold);

// Host main thread: an event for ImGui while the menu is open (true: taken, not for the game) - and the menu key.
bool overlay_event(const SDL_Event *e);
// Host main thread, while the menu is open: the controller, which moves through the menu instead of the game.
typedef struct { bool a, b, x, y, up, down, left, right, l, r, plus, minus; float lx, ly; } OverlayPad;
void overlay_pad(const OverlayPad *p);

// The game's thread, once a frame (after the plugins' forge_onUpdate): the overlay's frame, plugins' UI included.
void overlay_frame(void *cpu);

// Render thread, inside the window image's render pass (runtime/nvn/vulkan/device.c, under the Vulkan lock).
typedef struct {
    VkInstance inst;
    VkPhysicalDevice phys;
    VkDevice dev;
    uint32_t qfam;
    VkQueue queue;
    VkPipelineCache cache;
    VkRenderPass pass;
    uint32_t width, height;
} OverlayTarget;
void overlay_draw(VkCommandBuffer cb, const OverlayTarget *t);
bool overlay_busy(void);  // a draw snapshot needs the HDR composition path
void overlay_loading(VkCommandBuffer cb, const OverlayTarget *t);

// Forge 2.0 texture IDs are distinct from the descriptors used by Dear ImGui's Vulkan backend.
uint64_t overlay_user_texture_add(uint32_t texture, const void *view);
bool overlay_user_texture_remove(uint64_t id);
void overlay_user_texture_invalidate(uint32_t texture);
void overlay_user_textures_prepare(VkImageView (*view_of)(uint32_t texture, const void *view));

#ifdef __cplusplus
}
#endif
