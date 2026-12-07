// The game window and the host main thread's event loop (the guest runs on its own threads). The window is created
// before the guest starts so the renderer can attach to it from the game's graphics thread.
//   MHGU_HIDDEN=1     no visible window (test runs; controls then come only from MHGU_INPUT)
// Display mode, size and the 3D resolution come from the settings (runtime/config.c, mhgurecomp.ini).
#include <stdlib.h>

#include <SDL3/SDL.h>

#include "config.h"
#include "app_actions.h"
#include "overlay.h"
#include "hle/chat.h"
#include "mods.h"
#include "net/net.h"
#include "rt.h"

static int launch_argc;
static char **launch_argv;
static SDL_AtomicInt requested_action, action_failed, requested_exit_menu;
void ui_capture_launch_args(int argc, char **argv) { launch_argc = argc; launch_argv = argv; }
void ui_request_action(bool restart) { SDL_SetAtomicInt(&requested_action, restart ? 2 : 1); }
void ui_request_exit_menu(void) { SDL_SetAtomicInt(&requested_exit_menu, 1); }
bool ui_action_failed(void) { return SDL_SetAtomicInt(&action_failed, 0) != 0; }
static bool restart_application(void) {
    char exe[4096], wait[80];
    if (!plat_exe_path(exe, sizeof exe)) return false;
    const char **args = calloc((size_t)launch_argc + 3, sizeof *args);
    if (!args) return false;
    int n = 0;
    args[n++] = exe;
    for (int i = 1; i < launch_argc; ++i)
        if (strncmp(launch_argv[i], "--recomp-wait=", 14)) args[n++] = launch_argv[i];
    snprintf(wait, sizeof wait, "--recomp-wait=%lu", plat_process_id());
    args[n++] = wait;
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)args);
    SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_INHERITED);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_INHERITED);
    SDL_Process *child = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    free(args);
    if (!child) { LOG("[ui] restart failed: %s\n", SDL_GetError()); return false; }
    LOG("[ui] restart child %lld waiting for %lu\n", (long long)SDL_GetNumberProperty(
        SDL_GetProcessProperties(child), SDL_PROP_PROCESS_PID_NUMBER, 0), plat_process_id());
    SDL_DestroyProcess(child);
    return true;
}

volatile uint64_t g_present_count;
static SDL_Window *window;

SDL_Window *ui_window(void) { return window; }

static SDL_AtomicInt save_picker_open;
static SDL_SpinLock save_picker_lock;
static char picked_save_folder[sizeof g_config.save_location];
static void SDLCALL save_folder_chosen(void *userdata, const char *const *files, int filter) {
    (void)userdata; (void)filter;
    if (!files) LOG("[ui] save folder picker failed: %s\n", SDL_GetError());
    else if (files[0]) {
        SDL_LockSpinlock(&save_picker_lock);
        if (SDL_strlcpy(picked_save_folder, files[0], sizeof picked_save_folder) >= sizeof picked_save_folder) {
            picked_save_folder[0] = 0;
            LOG("[ui] selected save folder is too long\n");
        }
        SDL_UnlockSpinlock(&save_picker_lock);
    }
    SDL_SetAtomicInt(&save_picker_open, 0);
}
static void SDLCALL show_save_folder_picker(void *unused) {
    (void)unused;
    SDL_ShowOpenFolderDialog(save_folder_chosen, NULL, window,
                             *g_config.save_location ? g_config.save_location : NULL, false);
}
bool ui_pick_save_folder(void) {
    if (!SDL_CompareAndSwapAtomicInt(&save_picker_open, 0, 1)) return true;
    if (SDL_RunOnMainThread(show_save_folder_picker, NULL, false)) return true;
    SDL_SetAtomicInt(&save_picker_open, 0);
    return false;
}
bool ui_take_save_folder(char *out, size_t size) {
    SDL_LockSpinlock(&save_picker_lock);
    bool picked = *picked_save_folder != 0;
    if (picked) SDL_strlcpy(out, picked_save_folder, size);
    picked_save_folder[0] = 0;
    SDL_UnlockSpinlock(&save_picker_lock);
    return picked;
}

// The window's size when windowed: the settings' size (or the last windowed size), no larger than the desktop's free
// area with the window frame.
static int win_w, win_h;
static Config window_settings;
static void fit_desktop(SDL_DisplayID display, int *w, int *h) {
    SDL_Rect r;
    if (!SDL_GetDisplayUsableBounds(display ? display : SDL_GetPrimaryDisplay(), &r)) return;
    int top = 0, left = 0, bottom = 0, right = 0;
    if (window) SDL_GetWindowBordersSize(window, &top, &left, &bottom, &right);
    if (!top) top = 32, left = right = bottom = 8;  // (not known before the window exists: typical Windows 10 frame)
    r.w -= left + right, r.h -= top + bottom;
    if (*w <= r.w && *h <= r.h) return;
    int fw = r.w, fh = r.w * *h / *w;
    if (fh > r.h) fh = r.h, fw = r.h * *w / *h;
    LOG("[ui] %dx%d does not fit the desktop: window %dx%d\n", *w, *h, fw, fh);
    *w = fw, *h = fh;
}

// Where the window was when the game last closed, so it opens there again, on that monitor (issue #425): window.txt
// beside mhgurecomp.ini, "x y maximized w h resolution-w resolution-h full mode", x and y the desktop position of the
// window's inside (SDL's), w and h its size, full whether it was closed full screen (Mode's: load_place). Only the windowed place is kept: full screen and maximized keep the place they
// leave to, and follow the window to another monitor (Win+Shift+arrow) by moving it to the middle of that one, so full
// screen opens on the monitor it was last on too. The size dragged to is kept while Resolution is the one it was kept
// with (a new Resolution in the settings wins). Written a second after the window stops moving and when the game closes. Not on
// Android (one screen) nor Wayland (a program can't place its windows there), nor with MHGU_HIDDEN.
#ifndef __ANDROID__
#define PLACE_FILE "window.txt"
static int win_x = SDL_WINDOWPOS_UNDEFINED, win_y;
static bool win_max, win_full, place_kept;
static bool place_gone;  // (the kept place is on a monitor that is gone: kept for when it is back, until the window moves)
static Uint64 place_dirty;  // (when it changed, unsaved: SDL_GetTicks; 0 = saved)

static void save_place(void) {
    if (!place_dirty) return;
    place_dirty = 0;
    FILE *f = fopen(PLACE_FILE, "w");
    if (!f) return;
    fprintf(f, "%d %d %d %d %d %d %d %d %d\n", win_x, win_y, win_max, win_w, win_h, window_settings.width, window_settings.height,
            win_full, window_settings.display_mode);
    fclose(f);
}

// (and whether the game closed full screen or in a window - F11, Alt+Enter - so it starts that way, while Mode is still
// the one it was kept with: a new Mode in the settings wins). The file is written again in every session, so the Mode
// and Resolution in it are always the last ones the game ran with: a Mode set back later does not find an old state.
// Not with MHGU_WINDOW (a test run's window, which must not take the player's place nor leave its own).
static void load_place(void) {
    win_full = g_config.display_mode != DISPLAY_WINDOWED;
    if (getenv("MHGU_HIDDEN") || getenv("MHGU_WINDOW") || !SDL_strcmp(SDL_GetCurrentVideoDriver(), "wayland")) return;
    place_kept = true;
    place_dirty = SDL_GetTicks() | 1;
    FILE *f = fopen(PLACE_FILE, "r");
    int x, y, max, w, h, rw, rh, full, mode;
    int n = f ? fscanf(f, "%d %d %d %d %d %d %d %d %d", &x, &y, &max, &w, &h, &rw, &rh, &full, &mode) : 0;
    if (f) fclose(f);
    if (n == 9 && mode == g_config.display_mode) {
        if (win_full != (full != 0)) LOG("[ui] %s, as the game was closed (%s)\n", full ? "full screen" : "windowed", PLACE_FILE);
        win_full = full != 0;
    }
    if (n < 3 || x == SDL_WINDOWPOS_UNDEFINED) return;
    win_x = x, win_y = y, win_max = max;
    // (the size it was dragged to, while Resolution is still the one it was kept with: a new Resolution wins)
    if (n >= 7 && rw == g_config.width && rh == g_config.height && w >= 160 && h >= 90) win_w = w, win_h = h;
}

// The monitor the kept place is on: the one nearest the window's middle, when it shows enough of the window (none when
// that monitor was unplugged or the monitors were moved around: the window then opens where the system puts it).
static SDL_DisplayID place_display(void) {
    if (win_x == SDL_WINDOWPOS_UNDEFINED) return 0;
    SDL_Rect r = {win_x, win_y, win_w, win_h}, u, in;
    SDL_DisplayID d = SDL_GetDisplayForRect(&r);
    if (!d || !SDL_GetDisplayUsableBounds(d, &u) || !SDL_GetRectIntersection(&r, &u, &in)) return 0;
    return d;
}

// The kept place, as it was: a window the player left hanging off an edge stays so (Windows allows it). Only moved
// when its title bar would be out of reach on monitor d's free area (the taskbar's side excepted): less than 16
// pixels of it below the top, or less than 128 of its width on the monitor. (The title bar's height is not known
// before the window exists, so not "all of it below the top": a window at the very top came back a pixel lower.)
static void keep_on(SDL_DisplayID d) {
    SDL_Rect u;
    if (!SDL_GetDisplayUsableBounds(d, &u)) return;
    win_x = SDL_clamp(win_x, u.x + 128 - win_w, u.x + u.w - 128);
    win_y = SDL_clamp(win_y, u.y + 16, u.y + u.h - 64);
}

// (the window's events, on this thread)
static void track_place(const SDL_Event *e) {
    if (!place_kept || !window) return;
    if (e->type != SDL_EVENT_WINDOW_MOVED && e->type != SDL_EVENT_WINDOW_RESIZED && e->type != SDL_EVENT_WINDOW_MAXIMIZED &&
        e->type != SDL_EVENT_WINDOW_RESTORED && e->type != SDL_EVENT_WINDOW_DISPLAY_CHANGED)
        return;
    SDL_WindowFlags f = SDL_GetWindowFlags(window);
    if (f & SDL_WINDOW_MINIMIZED) return;
    bool full = f & SDL_WINDOW_FULLSCREEN, max = f & SDL_WINDOW_MAXIMIZED;
    if (!full && max != win_max) win_max = max, place_dirty = SDL_GetTicks();
    if (e->type == SDL_EVENT_WINDOW_MOVED && !full && !max && (win_x != e->window.data1 || win_y != e->window.data2))
        win_x = e->window.data1, win_y = e->window.data2, place_gone = false, place_dirty = SDL_GetTicks();
    if (e->type == SDL_EVENT_WINDOW_RESIZED && !full && !max && (win_w != e->window.data1 || win_h != e->window.data2))
        win_w = e->window.data1, win_h = e->window.data2, place_dirty = SDL_GetTicks();
    if (e->type == SDL_EVENT_WINDOW_DISPLAY_CHANGED && (full || max)) {
        SDL_DisplayID d = (SDL_DisplayID)e->window.data1;
        SDL_Rect u;
        if (place_display() != d && SDL_GetDisplayUsableBounds(d, &u)) {
            win_x = u.x + (u.w - win_w) / 2, win_y = u.y + (u.h - win_h) / 2;
            place_gone = false, place_dirty = SDL_GetTicks();
        }
    }
}
#endif

// Full screen as the settings say (exclusive: the monitor mode closest to Resolution; else borderless desktop), or
// windowed. The cursor only shows in a window, or over a menu or the chat box (they show it only as they open, so it
// stays shown when full screen comes while one is open: F11, Alt+Enter).
static void set_fullscreen(bool on) {
    bool was = SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN;
    bool maximized = SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED;
    if (on && !was && !maximized) SDL_GetWindowSize(window, &win_w, &win_h);
    if (on && window_settings.display_mode == DISPLAY_FULLSCREEN) {
        SDL_DisplayMode m;
        SDL_DisplayID d = SDL_GetDisplayForWindow(window);
        if (SDL_GetClosestFullscreenDisplayMode(d, window_settings.width, window_settings.height, 0.0f, false, &m)) {
            SDL_SetWindowFullscreenMode(window, &m);
            LOG("[ui] fullscreen %dx%d @ %.0f Hz\n", m.w, m.h, m.refresh_rate);
        } else {
            SDL_SetWindowFullscreenMode(window, NULL);
            LOG("[ui] no fullscreen mode near %dx%d (%s): borderless instead\n", window_settings.width, window_settings.height,
                SDL_GetError());
        }
    } else if (on) {
        SDL_SetWindowFullscreenMode(window, NULL);
    }
    SDL_SetWindowFullscreen(window, on);
#ifndef __ANDROID__
    if (place_kept && win_full != on) win_full = on, place_dirty = SDL_GetTicks();  // (to start this way next time)
#endif
    if (!on && was) {  // (SDL restores the frame's size as the client size after an exclusive mode: set it again)
        SDL_SyncWindow(window);
        SDL_DisplayID d = SDL_GetDisplayForWindow(window);
        fit_desktop(d, &win_w, &win_h);
        SDL_SetWindowSize(window, win_w, win_h);
#ifndef __ANDROID__
        // (back where it was windowed, when that was on this monitor. Not checked against the monitor's free area: just
        // out of an exclusive mode, Windows still gives that mode's, 1440x1920 for a 1440x3440 monitor, which would
        // move the window. The place was on the desktop when it was kept.)
        SDL_Rect r = {win_x, win_y, win_w, win_h};
        if (place_kept && !place_gone && d && win_x != SDL_WINDOWPOS_UNDEFINED && SDL_GetDisplayForRect(&r) == d)
            SDL_SetWindowPosition(window, win_x, win_y);
        else
#endif
            SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED_DISPLAY(d), SDL_WINDOWPOS_CENTERED_DISPLAY(d));
    }
    if (on && !overlay_menu_open() && !chat_active() && !host_input_mouse_free()) SDL_HideCursor(); else SDL_ShowCursor();
}

void ui_init(void) {
    if (!SDL_Init(SDL_INIT_VIDEO)) FATAL("SDL_Init: %s\n", SDL_GetError());
    config_load();
    if (g_config.ask_input && !getenv("MHGU_HIDDEN") && !getenv("MHGU_CONTROL")) {
        Config choice = config_editable();
        bool ask = true;
        if (!plat_choose_input(&choice.input_mode, &ask)) rt_exit(EXIT_NORMAL);
        choice.ask_input = ask;
        char error[512];
        if (!config_save(&choice, error, sizeof error)) { plat_error_box(error); rt_exit(EXIT_CANT_START); }
        g_config.input_mode = choice.input_mode;
        g_config.ask_input = choice.ask_input;
        config_runtime_init(&g_config);
    }
    // Initial background input policy. SDL documents this hint as changeable at runtime.
    // Subsequent saved changes are consumed by the host thread in ui_run().
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, g_config.background_input ? "1" : "0");
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) FATAL("SDL_InitSubSystem: %s\n", SDL_GetError());
    win_w = g_config.width, win_h = g_config.height;
    window_settings = g_config;
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifndef MHGU_NULL_BACKEND
    flags |= SDL_WINDOW_VULKAN;
#endif
    if (getenv("MHGU_HIDDEN")) flags |= SDL_WINDOW_HIDDEN;
    SDL_PropertiesID props = SDL_CreateProperties();
#ifndef __ANDROID__
    load_place();
    SDL_DisplayID display = place_display();
    fit_desktop(display, &win_w, &win_h);
    if (display) {
        keep_on(display);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, win_x);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, win_y);
        if (win_max) flags |= SDL_WINDOW_MAXIMIZED;
    } else if (win_x != SDL_WINDOWPOS_UNDEFINED) {
        place_gone = true;
        win_max = false;
    }
#else
    fit_desktop(0, &win_w, &win_h);
#endif
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "Monster Hunter Generations Ultimate");
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, win_w);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, win_h);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, flags);
    window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (!window) {
        rt_blame(EXIT_CANT_START);
        FATAL("SDL_CreateWindow: %s\n", SDL_GetError());
    }
#ifndef __ANDROID__
    if (place_kept && win_x == SDL_WINDOWPOS_UNDEFINED) SDL_GetWindowPosition(window, &win_x, &win_y);
    if (win_full) set_fullscreen(true);
#else
    if (g_config.display_mode != DISPLAY_WINDOWED) set_fullscreen(true);
#endif
}

// Alt+Enter: windowed <-> the full-screen mode of the settings (Windowed in the settings: borderless).
void ui_toggle_fullscreen(void) {
    set_fullscreen(!(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
}

int ui_run(void) {
    int background = config_live_background_input();
    uint64_t graphics_revision = 0;
    for (;;) {
        Config wanted;
        if (config_graphics_snapshot(&wanted, &graphics_revision)) {
            uint32_t render[2], output[2]; float aspect, anchor;
            config_graphics_resolve(&wanted, render, output, &aspect, &anchor);
            if (wanted.display_mode != window_settings.display_mode || wanted.width != window_settings.width || wanted.height != window_settings.height) {
                if (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) set_fullscreen(false);
                window_settings = wanted;
                win_w = wanted.width; win_h = wanted.height;
                fit_desktop(SDL_GetDisplayForWindow(window), &win_w, &win_h);
                SDL_SetWindowSize(window, win_w, win_h);
                if (wanted.display_mode != DISPLAY_WINDOWED) set_fullscreen(true);
                LOG("[graphics] window applied: mode %d, %dx%d\n", wanted.display_mode, wanted.width, wanted.height);
            }
        }
        int wanted_background = config_live_background_input();
        if (wanted_background != background) {
            SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, wanted_background ? "1" : "0");
            background = wanted_background;
        }
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 4)) {
            do {
                if (e.type == SDL_EVENT_QUIT) {
                    ldn_log_state();
                    if (!config_confirm_exit() && !overlay_settings_dirty()) {
                        LOG("window closed\n");
#ifndef __ANDROID__
                        save_place();
#endif
                        rt_exit(EXIT_NORMAL);
                    }
                    overlay_request_close();
                    continue;
                }
#ifndef __ANDROID__
                track_place(&e);
#endif
                host_input_event(&e);
            } while (SDL_PollEvent(&e));
        }
        if (SDL_SetAtomicInt(&requested_exit_menu, 0)) overlay_request_close();
        int action = SDL_SetAtomicInt(&requested_action, 0);
        if (action == 1) {
#ifndef __ANDROID__
            save_place();
#endif
            rt_exit(EXIT_NORMAL);
        }
        if (action == 2) {
#ifndef __ANDROID__
            save_place();
#endif
            if (restart_application()) rt_exit(EXIT_RESTART);
            SDL_SetAtomicInt(&action_failed, 1);
        }
#ifndef __ANDROID__
        if (place_dirty && SDL_GetTicks() - place_dirty >= 1000) save_place();
#endif
        host_input_update();
        cheats_frame();
    }
}
