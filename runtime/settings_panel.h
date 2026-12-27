#pragma once
#include <stdbool.h>
// Called only by the overlay's game-thread frame builder.
void settings_panel(bool *open);

void settings_panel_request_close(void); // Thread-safe request; consumed by the game frame.
bool settings_panel_confirming(void);

bool settings_panel_take_forge(void);
void settings_panel_before_frame(bool open); // Own navigation keys before ImGui NewFrame.
void settings_panel_request_back(void); // F1 / chord: same one-level back route.
bool settings_panel_dirty(void); // Atomic for the host close-event handler.
int settings_panel_theme(void); // THEME_*: current menu preview or saved theme.
int settings_panel_forge_scale(void); // [Application] ForgeMenuScale, in percent: as set in the menu while it is open, else saved (game frame).
bool settings_panel_key(int scancode); // Choosing the chat key: takes the key pressed (host event thread).

#ifdef __cplusplus
extern "C" {
#endif
typedef struct { char value[160], label[96]; bool in_use; } HostPad;
int host_input_controllers(HostPad *out, int max);
bool settings_panel_controller_capture(void);
void settings_panel_controller(const char *value);
#ifdef __cplusplus
}
#endif
