#pragma once
#include <stdbool.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
void ui_capture_launch_args(int argc, char **argv);
void ui_request_exit_menu(void);
void ui_request_action(bool restart); // Called after the in-game confirmation, handled on the host thread.
bool ui_pick_save_folder(void);
bool ui_take_save_folder(char *out, size_t size);
bool ui_action_failed(void);          // Take and clear a failed restart notification.
#ifdef __cplusplus
}
#endif
