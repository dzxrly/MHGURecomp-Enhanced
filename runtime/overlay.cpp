#include "platform.h"
#include "pause.h"
// Forge's ImGui overlay: its "forge" window (About, Loaded Plugins, Plugin UI: each plugin's settings) and whatever
// plugins draw every frame. On the console Forge draws it with its own NVN renderer onto the image about to be shown;
// here Dear ImGui's Vulkan backend draws it into the window image, over the game (runtime/nvn/vulkan/device.c).
//
// Threads:
//   - the game's thread builds the frame (runtime/forge.c's frame update, after the plugins' forge_onUpdate): the
//     plugins' ImGui code runs there (their calls: runtime/forge_imgui.c); texture uploads too, under the Vulkan lock
//   - the render thread draws a copy of the last frame's draw lists (taken under a lock of its own, so it never
//     waits for plugin code)
//   - the host's main thread passes input on: while the menu is open, keyboard and mouse go to ImGui, and the
//     controller moves through the menu (runtime/host_input.c then gives the game none)
// The menu opens and closes with the key of Forge's config (nativeNX/forge/config.ini [menu] key; Insert by default).
#include <algorithm>
#include <atomic>
#include <cfloat>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "forge_canvas.h"
// stb_truetype's own copy (ImGui's is static to imgui_draw.cpp): a font file is checked with it before ImGui gets it,
// since ImGui stops the program on one it can't read (font_add)
namespace font_check {
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#include "imstb_truetype.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
#undef STB_TRUETYPE_IMPLEMENTATION
#undef STBTT_STATIC
}  // namespace font_check
#ifndef MHGU_NULL_BACKEND
#include "backends/imgui_impl_vulkan.h"
#else  // (no renderer: no overlay)
struct ImGui_ImplVulkan_InitInfo { int unused; };
static void ImGui_ImplVulkan_NewFrame() {}
static void ImGui_ImplVulkan_UpdateTexture(ImTextureData *) {}
#endif

#include "config.h"
#include "hdr_stats.h"
#include "forge.h"
#include "menu_confirm.h"
#include "overlay.h"
#include "hle/chat.h"
#include "settings_panel.h"
#include "settings_locale.h"
#include "settings_input.h"
#include "log.h"

#define LOG(...) rt_log(__VA_ARGS__)

extern "C" {
void vk_lock(void);
void vk_unlock(void);
SDL_Window *ui_window(void);
bool host_input_mouse_free(void);
bool romfs_mods_progress(int *done, int *total);
}

static std::atomic<bool> g_enabled, g_ready, g_open;
static std::atomic<bool> g_settings_open, g_forge_open, g_forge_over;
static bool g_pad_fresh;
static std::mutex g_frame_lock;
static std::atomic<bool> g_gamepad_input;
static SettingsInput g_settings_input;
static float g_font_size;
static ImGuiStyle g_base_style;  // (unscaled; scaled copies follow the window's height)
static float g_scale;

// ------------------------------------------------------------------ input (main thread -> game thread)
struct Ev {
    enum { POS, BUTTON, WHEEL, KEY, TEXT, FOCUS, CLEAR } kind;
    bool down;
    int button;
    float x, y;
    ImGuiKey key;
    SDL_Keymod mods;
    char text[32];
};
static std::mutex g_in_lock;
static std::vector<Ev> g_in;
static OverlayPad g_pad;

static void queue(const Ev &e) {
    std::lock_guard<std::mutex> l(g_in_lock);
    if (g_in.size() < 4096) g_in.push_back(e);
}

static ImGuiKey key_of(SDL_Scancode sc, SDL_Keycode kc) {
    if (kc >= SDLK_A && kc <= SDLK_Z) return (ImGuiKey)(ImGuiKey_A + (int)(kc - SDLK_A));  // (letters as labelled)
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return (ImGuiKey)(ImGuiKey_A + (sc - SDL_SCANCODE_A));
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return (ImGuiKey)(ImGuiKey_1 + (sc - SDL_SCANCODE_1));
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return (ImGuiKey)(ImGuiKey_F1 + (sc - SDL_SCANCODE_F1));
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) return (ImGuiKey)(ImGuiKey_Keypad1 + (sc - SDL_SCANCODE_KP_1));
    switch (sc) {
    case SDL_SCANCODE_0: return ImGuiKey_0;
    case SDL_SCANCODE_TAB: return ImGuiKey_Tab;
    case SDL_SCANCODE_LEFT: return ImGuiKey_LeftArrow;
    case SDL_SCANCODE_RIGHT: return ImGuiKey_RightArrow;
    case SDL_SCANCODE_UP: return ImGuiKey_UpArrow;
    case SDL_SCANCODE_DOWN: return ImGuiKey_DownArrow;
    case SDL_SCANCODE_PAGEUP: return ImGuiKey_PageUp;
    case SDL_SCANCODE_PAGEDOWN: return ImGuiKey_PageDown;
    case SDL_SCANCODE_HOME: return ImGuiKey_Home;
    case SDL_SCANCODE_END: return ImGuiKey_End;
    case SDL_SCANCODE_INSERT: return ImGuiKey_Insert;
    case SDL_SCANCODE_DELETE: return ImGuiKey_Delete;
    case SDL_SCANCODE_BACKSPACE: return ImGuiKey_Backspace;
    case SDL_SCANCODE_SPACE: return ImGuiKey_Space;
    case SDL_SCANCODE_RETURN: return ImGuiKey_Enter;
    case SDL_SCANCODE_ESCAPE: return ImGuiKey_Escape;
    case SDL_SCANCODE_APOSTROPHE: return ImGuiKey_Apostrophe;
    case SDL_SCANCODE_COMMA: return ImGuiKey_Comma;
    case SDL_SCANCODE_MINUS: return ImGuiKey_Minus;
    case SDL_SCANCODE_PERIOD: return ImGuiKey_Period;
    case SDL_SCANCODE_SLASH: return ImGuiKey_Slash;
    case SDL_SCANCODE_SEMICOLON: return ImGuiKey_Semicolon;
    case SDL_SCANCODE_EQUALS: return ImGuiKey_Equal;
    case SDL_SCANCODE_LEFTBRACKET: return ImGuiKey_LeftBracket;
    case SDL_SCANCODE_BACKSLASH: return ImGuiKey_Backslash;
    case SDL_SCANCODE_RIGHTBRACKET: return ImGuiKey_RightBracket;
    case SDL_SCANCODE_GRAVE: return ImGuiKey_GraveAccent;
    case SDL_SCANCODE_CAPSLOCK: return ImGuiKey_CapsLock;
    case SDL_SCANCODE_SCROLLLOCK: return ImGuiKey_ScrollLock;
    case SDL_SCANCODE_NUMLOCKCLEAR: return ImGuiKey_NumLock;
    case SDL_SCANCODE_PRINTSCREEN: return ImGuiKey_PrintScreen;
    case SDL_SCANCODE_PAUSE: return ImGuiKey_Pause;
    case SDL_SCANCODE_KP_0: return ImGuiKey_Keypad0;
    case SDL_SCANCODE_KP_PERIOD: return ImGuiKey_KeypadDecimal;
    case SDL_SCANCODE_KP_DIVIDE: return ImGuiKey_KeypadDivide;
    case SDL_SCANCODE_KP_MULTIPLY: return ImGuiKey_KeypadMultiply;
    case SDL_SCANCODE_KP_MINUS: return ImGuiKey_KeypadSubtract;
    case SDL_SCANCODE_KP_PLUS: return ImGuiKey_KeypadAdd;
    case SDL_SCANCODE_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDL_SCANCODE_KP_EQUALS: return ImGuiKey_KeypadEqual;
    case SDL_SCANCODE_LCTRL: return ImGuiKey_LeftCtrl;
    case SDL_SCANCODE_LSHIFT: return ImGuiKey_LeftShift;
    case SDL_SCANCODE_LALT: return ImGuiKey_LeftAlt;
    case SDL_SCANCODE_LGUI: return ImGuiKey_LeftSuper;
    case SDL_SCANCODE_RCTRL: return ImGuiKey_RightCtrl;
    case SDL_SCANCODE_RSHIFT: return ImGuiKey_RightShift;
    case SDL_SCANCODE_RALT: return ImGuiKey_RightAlt;
    case SDL_SCANCODE_RGUI: return ImGuiKey_RightSuper;
    case SDL_SCANCODE_APPLICATION: return ImGuiKey_Menu;
    default: return ImGuiKey_None;
    }
}

static void set_open(bool open) {
    g_forge_open = open;
    if (!open) g_forge_over = false;
    g_open = open || g_settings_open;
    SDL_Window *w = ui_window();
    if (g_open) SDL_ShowCursor();  // (full screen hides it: runtime/ui.c)
    else if (w && !host_input_mouse_free() && (SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN)) SDL_HideCursor();
    Ev e = {};
    e.kind = Ev::CLEAR;  // (keys and buttons held as it opens or closes: released)
    queue(e);
    LOG("[overlay] forge %s, settings %s\n", open ? "open" : "closed", g_settings_open ? "open" : "closed");
}

static std::atomic<int> g_face_positions[4] = {1, 0, 3, 2};
void overlay_face_positions(const int positions[4]) {
    for (int i = 0; i < 4; ++i) g_face_positions[i] = positions[i];
}
int overlay_face_position(int semantic) { return g_face_positions[semantic & 3]; }
void overlay_request_close(void) {
    settings_panel_request_close();
    g_forge_over = false;
    g_settings_open = true;
    set_open(g_forge_open);
}
bool overlay_settings_dirty(void) { return settings_panel_dirty(); }
void overlay_toggle_settings(void) {
    if (!g_enabled) return;
    if (g_forge_over) { set_open(false); return; }
    if (g_settings_open) { settings_panel_request_back(); return; }
    g_settings_open = true;
    set_open(g_forge_open);
}

void overlay_menu_chord(void) {
    if (!g_enabled) return;
    if (g_forge_open && !g_settings_open) { set_open(false); return; }
    overlay_toggle_settings();
}

static bool is_menu_key(const SDL_KeyboardEvent &k) {
    int key = config_live_forge_key();
    if (!key)
        return false;
    if ((int)k.scancode == key)
        return true;
    if (k.mod & SDL_KMOD_NUM)
        return false;
    static const struct { SDL_Scancode pad, nav; } pads[] = {
        {SDL_SCANCODE_KP_0, SDL_SCANCODE_INSERT},   {SDL_SCANCODE_KP_PERIOD, SDL_SCANCODE_DELETE},
        {SDL_SCANCODE_KP_7, SDL_SCANCODE_HOME},     {SDL_SCANCODE_KP_1, SDL_SCANCODE_END},
        {SDL_SCANCODE_KP_9, SDL_SCANCODE_PAGEUP},   {SDL_SCANCODE_KP_3, SDL_SCANCODE_PAGEDOWN},
        {SDL_SCANCODE_KP_8, SDL_SCANCODE_UP},       {SDL_SCANCODE_KP_2, SDL_SCANCODE_DOWN},
        {SDL_SCANCODE_KP_4, SDL_SCANCODE_LEFT},     {SDL_SCANCODE_KP_6, SDL_SCANCODE_RIGHT},
    };
    for (const auto &p : pads)
        if (k.scancode == p.pad)
            return (int)p.nav == key;
    return false;
}

bool overlay_event(const SDL_Event *e) {
    if (!g_enabled) return false;
    settings_input_event(&g_settings_input, e);
    if (g_settings_input.gamepad != g_gamepad_input.load()) g_gamepad_input = g_settings_input.gamepad;
    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && settings_panel_key((int)e->key.scancode)) return true;
    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && e->key.scancode == SDL_SCANCODE_F1) {
        overlay_toggle_settings();
        return true;
    }
    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && is_menu_key(e->key)) {
        set_open(!g_forge_open);
        return true;
    }
    if (!g_open) return false;
    SDL_Window *w = ui_window();
    float density = w ? SDL_GetWindowPixelDensity(w) : 1.0f;  // (ImGui works in the image's pixels)
    Ev v = {};
    switch (e->type) {
    case SDL_EVENT_MOUSE_MOTION:
        v.kind = Ev::POS, v.x = e->motion.x * density, v.y = e->motion.y * density;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
        static const int map[] = {-1, ImGuiMouseButton_Left, ImGuiMouseButton_Middle, ImGuiMouseButton_Right, 3, 4};
        if (e->button.button >= 6 || map[e->button.button] < 0) return true;
        v.kind = Ev::BUTTON, v.button = map[e->button.button], v.down = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        v.x = e->button.x * density, v.y = e->button.y * density;
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        v.kind = Ev::WHEEL, v.x = -e->wheel.x, v.y = e->wheel.y;
        break;
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: {
        v.kind = Ev::KEY, v.down = e->type == SDL_EVENT_KEY_DOWN, v.mods = e->key.mod;
        v.key = key_of(e->key.scancode, e->key.key);
        queue(v);
        // the port's own keys still work (screenshots, Alt+Enter full screen)
        bool port_key = (e->key.scancode >= SDL_SCANCODE_F1 && e->key.scancode <= SDL_SCANCODE_F12) ||
                        ((e->key.scancode == SDL_SCANCODE_RETURN || e->key.scancode == SDL_SCANCODE_KP_ENTER) &&
                         (e->key.mod & SDL_KMOD_ALT));
        return !port_key;
    }
    case SDL_EVENT_TEXT_INPUT:
        v.kind = Ev::TEXT;
        SDL_strlcpy(v.text, e->text.text, sizeof v.text);
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST: case SDL_EVENT_WINDOW_FOCUS_GAINED:
        v.kind = Ev::FOCUS, v.down = e->type == SDL_EVENT_WINDOW_FOCUS_GAINED;
        queue(v);
        return false;  // (the game's input sees it too)
    default:
        return false;
    }
    queue(v);
    return true;
}

void overlay_pad(const OverlayPad *p) {
    std::lock_guard<std::mutex> l(g_in_lock);
    g_pad = *p;
    g_pad_fresh = true;
}

bool overlay_enabled(void) { return g_enabled; }
bool overlay_uses_gamepad(void) { return g_gamepad_input; }
bool overlay_menu_open(void) { return g_open; }

static void apply_input(ImGuiIO &io) {
    std::vector<Ev> evs;
    OverlayPad pad;
    bool fresh;
    {
        std::lock_guard<std::mutex> l(g_in_lock);
        evs.swap(g_in);
        pad = g_pad;
        fresh = g_pad_fresh;
        g_pad_fresh = false;
    }
    for (const Ev &e : evs) {
        switch (e.kind) {
        case Ev::POS: io.AddMousePosEvent(e.x, e.y); break;
        case Ev::BUTTON:
            io.AddMousePosEvent(e.x, e.y);
            io.AddMouseButtonEvent(e.button, e.down);
            break;
        case Ev::WHEEL: io.AddMouseWheelEvent(e.x, e.y); break;
        case Ev::KEY:
            io.AddKeyEvent(ImGuiMod_Ctrl, (e.mods & SDL_KMOD_CTRL) != 0);
            io.AddKeyEvent(ImGuiMod_Shift, (e.mods & SDL_KMOD_SHIFT) != 0);
            io.AddKeyEvent(ImGuiMod_Alt, (e.mods & SDL_KMOD_ALT) != 0);
            io.AddKeyEvent(ImGuiMod_Super, (e.mods & SDL_KMOD_GUI) != 0);
            if (e.key != ImGuiKey_None) io.AddKeyEvent(e.key, e.down);
            break;
        case Ev::TEXT: io.AddInputCharactersUTF8(e.text); break;
        case Ev::FOCUS: io.AddFocusEvent(e.down); break;
        case Ev::CLEAR:
            io.ClearInputKeys();
            io.ClearInputMouse();
            pad = {};
            fresh = false;
            break;
        }
    }
    // the controller (as Forge maps it: A activates, B cancels, the left stick and the d-pad move)
    if (!g_open) pad = {};
    // Apply only to settings. Forge retains its existing semantic A/B mapping.
    bool settings = g_settings_open && !g_forge_over;
    if (settings) {
        int a = overlay_face_position(0), b = overlay_face_position(1);
        int confirm, cancel;
        menu_confirm_buttons(config_live_menu_confirm(), a, b, pad.a, pad.b, &confirm, &cancel);
        pad.a = confirm; pad.b = cancel;
    }
    static int last_policy = -1, was_owner;
    static bool wait_release;
    int owner = settings ? 1 : g_forge_open ? 2 : 0;
    if (owner && owner != was_owner) wait_release = true;
    was_owner = owner;
    int policy = settings ? config_live_menu_confirm() : MENU_CONFIRM_ORIGINAL;
    if (last_policy >= 0 && policy != last_policy) wait_release = true;
    last_policy = policy;
    if (wait_release) {
        if (fresh && !pad.a && !pad.b) wait_release = false;
        pad.a = pad.b = false;
    }
    io.AddKeyEvent(ImGuiKey_GamepadFaceDown, pad.a);
    io.AddKeyEvent(ImGuiKey_GamepadFaceRight, pad.b);
    io.AddKeyEvent(ImGuiKey_GamepadFaceUp, pad.x);
    io.AddKeyEvent(ImGuiKey_GamepadFaceLeft, pad.y);
    io.AddKeyEvent(ImGuiKey_GamepadDpadUp, pad.up);
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown, pad.down);
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, pad.left);
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, pad.right);
    io.AddKeyEvent(ImGuiKey_GamepadL1, pad.l);
    io.AddKeyEvent(ImGuiKey_GamepadR1, pad.r);
    io.AddKeyEvent(ImGuiKey_GamepadStart, pad.plus);
    io.AddKeyEvent(ImGuiKey_GamepadBack, pad.minus);
    auto axis = [&](ImGuiKey k, float v) { io.AddKeyAnalogEvent(k, v > 0.2f, std::min(v, 1.0f)); };
    axis(ImGuiKey_GamepadLStickLeft, -pad.lx);
    axis(ImGuiKey_GamepadLStickRight, pad.lx);
    axis(ImGuiKey_GamepadLStickUp, pad.ly);
    axis(ImGuiKey_GamepadLStickDown, -pad.ly);
}

// ------------------------------------------------------------------ setup
static void forge_style(ImGuiStyle &style) {  // Forge's own (source/forge/graphics.cpp, Graphics::setupStyle)
    style.WindowPadding = {12.0f, 12.0f};
    style.WindowRounding = 2.0f;
    style.WindowBorderSize = 1.0f;
    style.WindowMinSize = {20.0f, 20.0f};
    style.WindowTitleAlign = {0.5f, 0.5f};
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.ChildRounding = 0.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupRounding = 0.0f;
    style.PopupBorderSize = 1.0f;
    style.FramePadding = {6.0f, 6.0f};
    style.FrameRounding = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.ItemSpacing = {12.0f, 6.0f};
    style.ItemInnerSpacing = {6.0f, 3.0f};
    style.CellPadding = {12.0f, 6.0f};
    style.IndentSpacing = 20.0f;
    style.ColumnsMinSpacing = 6.0f;
    style.ScrollbarSize = 12.0f;
    style.ScrollbarRounding = 0.0f;
    style.GrabMinSize = 12.0f;
    style.GrabRounding = 1.0f;
    style.TabRounding = 0.0f;
    style.TabBorderSize = 0.0f;
    style.TabCloseButtonMinWidthUnselected = 0.0f;
    style.ColorButtonPosition = ImGuiDir_Right;
    style.ButtonTextAlign = {0.5f, 0.5f};
    style.SelectableTextAlign = {0.0f, 0.0f};
    const ImVec4 bg = {0.078f, 0.086f, 0.102f, 1.0f}, dark = {0.047f, 0.055f, 0.071f, 1.0f},
                 frame = {0.118f, 0.133f, 0.149f, 1.0f}, line = {0.157f, 0.169f, 0.192f, 1.0f},
                 hover = {0.196f, 0.176f, 0.545f, 1.0f}, active = {0.235f, 0.216f, 0.596f, 1.0f},
                 accent = {0.498f, 0.514f, 1.0f, 1.0f}, bar = {0.098f, 0.106f, 0.122f, 1.0f},
                 dim = {0.196f, 0.176f, 0.545f, 0.502f}, sep = {0.157f, 0.184f, 0.251f, 1.0f};
    ImVec4 *c = style.Colors;
    c[ImGuiCol_Text] = {1.0f, 1.0f, 1.0f, 1.0f};
    c[ImGuiCol_TextDisabled] = {0.275f, 0.318f, 0.451f, 1.0f};
    c[ImGuiCol_WindowBg] = c[ImGuiCol_ChildBg] = c[ImGuiCol_PopupBg] = c[ImGuiCol_BorderShadow] = bg;
    c[ImGuiCol_Border] = line;
    c[ImGuiCol_FrameBg] = frame;
    c[ImGuiCol_FrameBgHovered] = line;
    c[ImGuiCol_FrameBgActive] = active;
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = dark;
    c[ImGuiCol_TitleBgCollapsed] = bg;
    c[ImGuiCol_MenuBarBg] = bar;
    c[ImGuiCol_ScrollbarBg] = dark;
    c[ImGuiCol_ScrollbarGrab] = c[ImGuiCol_ScrollbarGrabActive] = frame;
    c[ImGuiCol_ScrollbarGrabHovered] = line;
    c[ImGuiCol_CheckMark] = c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_SliderGrabActive] = {0.537f, 0.553f, 1.0f, 1.0f};
    c[ImGuiCol_Button] = {0.257f, 0.267f, 0.554f, 1.0f};
    c[ImGuiCol_ButtonHovered] = c[ImGuiCol_HeaderHovered] = c[ImGuiCol_ResizeGripHovered] = hover;
    c[ImGuiCol_ButtonActive] = c[ImGuiCol_HeaderActive] = c[ImGuiCol_ResizeGripActive] = active;
    c[ImGuiCol_Header] = c[ImGuiCol_ResizeGrip] = frame;
    c[ImGuiCol_Separator] = c[ImGuiCol_SeparatorHovered] = c[ImGuiCol_SeparatorActive] = sep;
    c[ImGuiCol_Tab] = c[ImGuiCol_TabDimmed] = dark;
    c[ImGuiCol_TabHovered] = frame;
    c[ImGuiCol_TabSelected] = bar;
    c[ImGuiCol_TabDimmedSelected] = bg;
    c[ImGuiCol_PlotLines] = {0.522f, 0.600f, 0.702f, 1.0f};
    c[ImGuiCol_PlotLinesHovered] = {0.039f, 0.980f, 0.980f, 1.0f};
    c[ImGuiCol_PlotHistogram] = {1.0f, 0.290f, 0.596f, 1.0f};
    c[ImGuiCol_PlotHistogramHovered] = {0.996f, 0.475f, 0.698f, 1.0f};
    c[ImGuiCol_TableHeaderBg] = c[ImGuiCol_TableBorderStrong] = dark;
    c[ImGuiCol_TableBorderLight] = {0.0f, 0.0f, 0.0f, 1.0f};
    c[ImGuiCol_TableRowBg] = frame;
    c[ImGuiCol_TableRowBgAlt] = bar;
    c[ImGuiCol_TextSelectedBg] = active;
    c[ImGuiCol_DragDropTarget] = c[ImGuiCol_NavCursor] = c[ImGuiCol_NavWindowingHighlight] = accent;
    c[ImGuiCol_NavWindowingDimBg] = c[ImGuiCol_ModalWindowDimBg] = dim;
}

#define FONT_MAX (64u << 20)  // (the largest font file read: Noto Sans CJK's .ttc is about 20 MB)
static void *font_load_io(SDL_IOStream *io, size_t *n, const char *path) {
    if (!io) return nullptr;
    Sint64 size = SDL_GetIOSize(io);
    if (size > (Sint64)FONT_MAX) {
        LOG("[overlay] %s: a font file larger than %u MB, not read\n", path, FONT_MAX >> 20);
        SDL_CloseIO(io);
        return nullptr;
    }
    return SDL_LoadFile_IO(io, n, true);
}

// A font file checked before ImGui's stb_truetype reads it. stb_truetype follows the offsets in a font with no bounds
// (its header says not to give it untrusted fonts), and a mod's font may be anything. Checked here: the size, the
// table directory (every table inside the file), the tables stbtt_InitFont needs at the sizes it reads them, every
// glyph's place in glyf (loca) and every cmap subtable's, and stbtt_InitFont itself. CFF (.otf) outlines are read
// through stb_truetype's bounded buffers, which our copy of it (imstb_truetype.h, "MHGU") gives the CFF table's own
// length (stock: 512 MB) and lets refuse damaged INDEXes and dicts instead of asserting: the table being inside the
// file is what that needs. (Refused from mods for a day in 0.23.3: WishFinder and the Skill Simulator ship Noto CJK
// .otf subsets.) Not checked: each glyph's own outline; ImGui gets the file with FONT_PAD zero bytes after it, which covers what
// stb_truetype reads past a glyph index's metrics (hmtx) when the cmap names glyphs the font doesn't have.
// Returns NULL if the font passes, else what is wrong with it.
#define FONT_PAD (256u << 10)
static uint32_t be16(const unsigned char *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static const char *font_problem(const unsigned char *d, size_t n, int font_no, bool from_mod) {
    if (n < 12) return "too short";
    if (n > FONT_MAX) return "too large";
    size_t off = 0;
    if (!memcmp(d, "ttcf", 4)) {
        if (font_no < 0 || 12 + 4 * ((size_t)font_no + 1) > n || (uint32_t)font_no >= be32(d + 8)) return "no such face";
        off = be32(d + 12 + 4 * (size_t)font_no);
    } else if (font_no != 0) {
        return "no such face";
    }
    if (off + 12 > n) return "its table directory is outside the file";
    uint32_t version = be32(d + off);
    if (version != 0x00010000 && version != 0x74727565 && version != 0x4F54544F)  // (1.0, 'true', 'OTTO')
        return "not a TrueType / OpenType font";
    size_t nt = be16(d + off + 4);
    if (!nt || off + 12 + 16 * nt > n) return "its table directory is outside the file";
    struct Table { char tag[5]; size_t at, len; bool found; };
    Table t[] = {{"cmap"}, {"head"}, {"hhea"}, {"hmtx"}, {"maxp"}, {"loca"}, {"glyf"}, {"CFF "}};
    enum { CMAP, HEAD, HHEA, HMTX, MAXP, LOCA, GLYF, CFF };
    for (size_t i = 0; i < nt; i++) {
        const unsigned char *r = d + off + 12 + 16 * i;
        size_t at = be32(r + 8), len = be32(r + 12);
        if (at > n || len > n - at) return "a table is outside the file";
        for (Table &e : t)  // (the first of a tag, as stb_truetype takes)
            if (!e.found && !memcmp(r, e.tag, 4)) e.at = at, e.len = len, e.found = true;
    }
    for (int k : {CMAP, HEAD, HHEA, HMTX, MAXP})
        if (!t[k].found) return "a table it needs is missing";
    if (!t[GLYF].found && !t[CFF].found) return "no glyphs (glyf / CFF)";
    if (!t[GLYF].found && t[CFF].len < 4) return "its CFF table is too short";
    if (t[HEAD].len < 54 || t[HHEA].len < 36 || t[MAXP].len < 6 || t[CMAP].len < 4) return "a table is too short";
    size_t glyphs = be16(d + t[MAXP].at + 4), metrics = be16(d + t[HHEA].at + 34);
    if (!metrics || metrics > glyphs || 4 * metrics + 2 * (glyphs - metrics) > t[HMTX].len)
        return "its metrics (hmtx) don't cover its glyphs";
    // the cmap's subtables (stb_truetype picks one of them)
    const unsigned char *cmap = d + t[CMAP].at;
    size_t subtables = be16(cmap + 2);
    if (4 + 8 * subtables > t[CMAP].len) return "its cmap is too short";
    for (size_t i = 0; i < subtables; i++) {
        size_t at = be32(cmap + 4 + 8 * i + 4);
        if (at + 8 > t[CMAP].len) return "a cmap subtable is outside the cmap";
        uint32_t format = be16(cmap + at);
        size_t len = format == 8 || format == 10 || format == 12 || format == 13 ? be32(cmap + at + 4)
                   : format == 14 ? be32(cmap + at + 2) : be16(cmap + at + 2);
        if (from_mod && len > t[CMAP].len - at) return "a cmap subtable is outside the cmap";
    }
    if (t[GLYF].found) {  // (TrueType outlines: every glyph's place in glyf, from loca)
        uint32_t format = be16(d + t[HEAD].at + 50);
        if (!t[LOCA].found || format > 1) return "no glyph index (loca)";
        size_t size = format ? 4 : 2;
        if ((glyphs + 1) * size > t[LOCA].len) return "its glyph index (loca) is too short";
        const unsigned char *loca = d + t[LOCA].at;
        for (size_t g = 0; g < glyphs; g++) {
            size_t a = format ? be32(loca + 4 * g) : 2 * be16(loca + 2 * g);
            size_t b = format ? be32(loca + 4 * g + 4) : 2 * be16(loca + 2 * g + 2);
            if (a > t[GLYF].len || b > t[GLYF].len || (a != b && a + 10 > t[GLYF].len)) return "a glyph is outside glyf";
        }
    }
    font_check::stbtt_fontinfo info;
    if (!font_check::stbtt_InitFont(&info, d, (int)off)) return "stb_truetype can't read it";
    return nullptr;
}

// The font for ImGui: a copy in ImGui's memory (the atlas keeps it for the glyphs it loads later, and frees it with
// IM_FREE), FONT_PAD zero bytes after it (font_problem)
static void *font_for_imgui(const void *file, size_t n) {
    unsigned char *owned = (unsigned char *)IM_ALLOC(n + FONT_PAD);
    memcpy(owned, file, n);
    memset(owned + n, 0, FONT_PAD);
    return owned;
}

// A plugin's font (runtime/forge_imgui.c: AddFontFromFileTTF / AddFontFromMemoryTTF), checked as a mod's is, and the
// copy for ImGui (font_for_imgui); NULL, logged, if it is not one ImGui can read
extern "C" void *overlay_font_copy(const void *data, size_t n, int font_no, const char *what) {
    if (const char *why = font_problem((const unsigned char *)data, n, font_no, true)) {
        LOG("[forge] a plugin's font %s: not one ImGui can read: %s\n", what, why);
        return nullptr;
    }
    return font_for_imgui(data, n);
}

// The Forge font and the bundled multilingual font, both opened with UTF-8 paths.
static ImFont *font_add(const char *path, ImFontConfig cfg, bool from_mod) {
    size_t n = 0;
    void *file = font_load_io(SDL_IOFromFile(path, "rb"), &n, path);
    if (!file) return nullptr;
    if (const char *why = font_problem((const unsigned char *)file, n, 0, from_mod)) {
        LOG("[overlay] %s: not a font ImGui can read: %s\n", path, why);
        SDL_free(file);
        return nullptr;
    }
    void *owned = font_for_imgui(file, n);
    SDL_free(file);
    const char *name = path;  // (the file's name, as AddFontFromFileTTF names a font)
    for (const char *s = path; *s; s++)
        if (*s == '/' || *s == '\\') name = s + 1;
    snprintf(cfg.Name, sizeof cfg.Name, "%s", name);
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(owned, (int)n, cfg.SizePixels, &cfg);
}

// ------------------------------------------------------------------ forge_imgui.ini
// Window positions and table layouts (the overlay's and the plugins'), in the game folder beside mhgurecomp.ini.
// ImGui doesn't read it itself (io.IniFilename NULL): its reader trusts the file (a [Table] header's column count sizes
// memory with no check), and a settings file is something mod packs share. Read here instead, at most 1 MiB with no NUL
// in it, and ImGui gets text rebuilt from what parses: [Window] and [Table] sections, every value in range, a table's
// columns 1-512 (IMGUI_TABLE_MAX_COLUMNS); anything else in the file is left out. Plugins' LoadIniSettingsFromMemory /
// FromDisk go through the same (overlay_ini_load). Written here when ImGui asks (io.WantSaveIniSettings), as ImGui did.
#define INI_PATH "forge_imgui.ini"
#define INI_MAX (1u << 20)

static bool ini_lit(const char *&p, const char *lit) {
    size_t n = strlen(lit);
    if (strncmp(p, lit, n)) return false;
    p += n;
    return true;
}
static bool ini_int(const char *&p, long lo, long hi, long *v) {  // (decimal, at most 9 digits)
    const char *s = p + (*p == '-');
    long x = 0;
    int digits = 0;
    for (; *s >= '0' && *s <= '9'; s++, digits++) {
        if (digits == 9) return false;
        x = x * 10 + (*s - '0');
    }
    if (!digits) return false;
    if (*p == '-') x = -x;
    if (x < lo || x > hi) return false;
    *v = x, p = s;
    return true;
}
static bool ini_hex(const char *&p, uint32_t *v) {
    uint32_t x = 0;
    int digits = 0;
    for (;; p++, digits++) {
        int d = *p >= '0' && *p <= '9' ? *p - '0' : *p >= 'a' && *p <= 'f' ? *p - 'a' + 10 : *p >= 'A' && *p <= 'F' ? *p - 'A' + 10 : -1;
        if (d < 0) break;
        x = x << 4 | (uint32_t)d;
    }
    *v = x;
    return digits >= 1 && digits <= 8;
}
static bool ini_float(const char *&p, float lo, float hi, float *v) {
    if (!(*p == '-' || *p == '.' || (*p >= '0' && *p <= '9'))) return false;  // (no "inf", "nan", hex floats)
    char *e;
    float f = strtof(p, &e);
    if (e == p || !(f >= lo && f <= hi)) return false;
    *v = f, p = e;
    return true;
}

static std::string ini_filter(const char *data, size_t n) {
    std::string out;
    if (n > INI_MAX || memchr(data, 0, n)) {
        LOG("[overlay] ImGui settings %s: not read\n", n > INI_MAX ? "larger than 1 MiB" : "with a NUL byte in them");
        return out;
    }
    enum { NONE, WINDOW, TABLE } section = NONE;
    long columns = 0;
    char buf[192];
    for (size_t i = 0; i < n;) {
        size_t j = i;
        while (j < n && data[j] != '\n') j++;
        std::string line(data + i, j - i);
        i = j + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        const char *p = line.c_str();
        long a, b;
        float f;
        uint32_t id;
        if (*p == '[') {  // a section: [Window][name] or [Table][0x<id>,<columns>]
            section = NONE;
            if (ini_lit(p, "[Window][") && line.size() > 10 && line.size() <= 1024 && line.back() == ']') {
                bool printable = true;
                for (unsigned char ch : line) printable &= ch >= 0x20 && ch != 0x7f;
                if (printable) out += "\n" + line + "\n", section = WINDOW;
            } else if (ini_lit(p, "[Table][0x") && ini_hex(p, &id) && ini_lit(p, ",") && ini_int(p, 1, 512, &columns) &&
                       !strcmp(p, "]")) {
                snprintf(buf, sizeof buf, "\n[Table][0x%08X,%ld]\n", id, columns);
                out += buf, section = TABLE;
            }
            continue;
        }
        const char *q = p;
        if (section == WINDOW) {
            if (ini_lit(q = p, "Pos=") && ini_int(q, -32768, 32767, &a) && ini_lit(q, ",") && ini_int(q, -32768, 32767, &b) && !*q)
                snprintf(buf, sizeof buf, "Pos=%ld,%ld\n", a, b), out += buf;
            else if (ini_lit(q = p, "Size=") && ini_int(q, 0, 32767, &a) && ini_lit(q, ",") && ini_int(q, 0, 32767, &b) && !*q)
                snprintf(buf, sizeof buf, "Size=%ld,%ld\n", a, b), out += buf;
            else if (ini_lit(q = p, "Collapsed=") && ini_int(q, 0, 1, &a) && !*q)
                snprintf(buf, sizeof buf, "Collapsed=%ld\n", a), out += buf;
            else if (ini_lit(q = p, "IsChild=") && ini_int(q, 0, 1, &a) && !*q)
                snprintf(buf, sizeof buf, "IsChild=%ld\n", a), out += buf;
        } else if (section == TABLE) {
            if (ini_lit(q = p, "RefScale=") && ini_float(q, 0.01f, 100.0f, &f) && !*q) {
                snprintf(buf, sizeof buf, "RefScale=%g\n", f), out += buf;
                continue;
            }
            // Column <n> [UserID=<hex>] [Width=<px> | Weight=<w>] [Visible=0|1] [Order=<n>] [Sort=<n>v|^]
            long column, width = -1, visible = -1, order = -1, sort = -1;
            float weight = -1;
            uint32_t user = 0;
            char dir = 0;
            if (!ini_lit(q = p, "Column") || (*q != ' ' && *q != '\t')) continue;
            while (*q == ' ' || *q == '\t') q++;
            if (!ini_int(q, 0, columns - 1, &column)) continue;
            bool ok = true;
            while (ok) {
                while (*q == ' ' || *q == '\t') q++;
                if (!*q) break;
                if (ini_lit(q, "UserID=")) ini_lit(q, "0x"), ok = ini_hex(q, &user);
                else if (ini_lit(q, "Width=")) ok = ini_int(q, 0, 100000, &width), weight = -1;
                else if (ini_lit(q, "Weight=")) ok = ini_float(q, 0.0f, 1e6f, &weight), width = -1;
                else if (ini_lit(q, "Visible=")) ok = ini_int(q, 0, 1, &visible);
                else if (ini_lit(q, "Order=")) ok = ini_int(q, 0, columns - 1, &order);
                else if (ini_lit(q, "Sort=")) {  // (ImGui keeps sort orders in a 64-bit mask)
                    ok = ini_int(q, 0, std::min(columns, 64L) - 1, &sort) && (*q == 'v' || *q == '^');
                    if (ok) dir = *q++;
                } else {
                    ok = false;
                }
                ok &= !*q || *q == ' ' || *q == '\t';
            }
            if (!ok) continue;
            std::string s = "Column " + std::to_string(column);
            if (user) snprintf(buf, sizeof buf, " UserID=0x%08X", user), s += buf;
            if (width >= 0) s += " Width=" + std::to_string(width);
            if (weight >= 0) snprintf(buf, sizeof buf, " Weight=%.4f", weight), s += buf;
            if (visible >= 0) s += " Visible=" + std::to_string(visible);
            if (order >= 0) s += " Order=" + std::to_string(order);
            if (sort >= 0) s += " Sort=" + std::to_string(sort) + dir;
            out += s + "\n";
        }
    }
    return out;
}

// (the caller holds ImGui's frame: g_frame_lock, or a plugin's call within the frame)
extern "C" void overlay_ini_load(const char *data, size_t n) {
    std::string s = ini_filter(data, n);
    ImGui::LoadIniSettingsFromMemory(s.c_str(), s.size());
}

static void ini_read(void) {
    FILE *f = fopen(INI_PATH, "rb");
    if (!f) return;
    std::string data;
    char buf[65536];
    size_t got;
    while (data.size() <= INI_MAX && (got = fread(buf, 1, sizeof buf, f)) > 0) data.append(buf, got);
    fclose(f);
    overlay_ini_load(data.data(), data.size());
}

static void ini_save_if_wanted(void) {  // (after the frame's Render)
    ImGuiIO &io = ImGui::GetIO();
    if (!io.WantSaveIniSettings) return;
    io.WantSaveIniSettings = false;
    size_t n = 0;
    const char *s = ImGui::SaveIniSettingsToMemory(&n);
    if (FILE *f = fopen(INI_PATH, "wt")) {
        fwrite(s, 1, n, f);
        fclose(f);
    }
}

void overlay_init(const char *font_path, float font_size) {
#ifdef MHGU_NULL_BACKEND
    return;
#endif
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;  // (forge_imgui.ini: read and written above)
    io.LogFilename = nullptr;  // (ImGui's log goes to no file: plugins' LogToFile opens nothing)
    // A link a plugin draws (TextLinkOpenURL) opens nothing: the OS would open whatever it names
    ImGui::GetPlatformIO().Platform_OpenInShellFn = [](ImGuiContext *, const char *path) {
        LOG("[forge] a plugin's link to %.200s: not opened\n", path ? path : "");
        return false;
    };
    ini_read();
    ImGui::GetPlatformIO().Platform_GetClipboardTextFn = [](ImGuiContext *) -> const char * {
        static std::string text;
        char *value = nullptr;
        // The overlay runs on the game thread; SDL clipboard access belongs to the UI thread.
        if (!SDL_RunOnMainThread([](void *out) { *(char **)out = SDL_GetClipboardText(); }, &value, true))
            LOG("[overlay] cannot read clipboard: %s\n", SDL_GetError());
        text = value ? value : "";
        SDL_free(value);
        return text.c_str();
    };
    ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext *, const char *text) {
        if (!SDL_RunOnMainThread([](void *value) {
                if (!SDL_SetClipboardText((const char *)value))
                    LOG("[overlay] cannot write clipboard: %s\n", SDL_GetError());
            }, (void *)text, true))
            LOG("[overlay] cannot access clipboard: %s\n", SDL_GetError());
    };
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.BackendPlatformName = "mhgurecomp";
    g_font_size = font_size > 0 ? font_size : 12.0f;
    ImFontConfig cfg;
    cfg.SizePixels = g_font_size;
    cfg.Flags |= ImFontFlags_NoLoadError;
    char utf8_font[1400];
    ImFont *font = font_path ? font_add(plat_utf8_path(font_path, utf8_font, sizeof utf8_font), cfg, true) : nullptr;
    const bool custom_font = font != nullptr;
    // Keep a Forge font's glyphs first, then fill its gaps with the bundled font. ImGui's texture-aware
    // backend rasterizes only the glyphs used; no fixed Chinese range or full CJK atlas is needed.
    std::vector<std::string> font_paths;
    if (const char *base = SDL_GetBasePath()) {
        font_paths.emplace_back(std::string(base) + "fonts/NotoSansCJKsc-Regular.otf");
        font_paths.emplace_back(std::string(base) + "../third_party/noto/NotoSansCJKsc-Regular.otf");
    }
    font_paths.emplace_back("third_party/noto/NotoSansCJKsc-Regular.otf");
    ImFontConfig fallback = cfg;
    fallback.MergeMode = custom_font;
    std::string multilingual_font;
    for (const std::string &path : font_paths) {
        if (ImFont *loaded = font_add(path.c_str(), fallback, false)) {
            font = loaded;
            multilingual_font = path;
            break;
        }
    }
    if (!font) io.Fonts->AddFontDefaultVector(&cfg);
    if (multilingual_font.empty())
        LOG("[overlay] multilingual font unavailable: restore fonts/NotoSansCJKsc-Regular.otf from the release\n");
    else
        LOG("[overlay] multilingual font: %s%s\n", multilingual_font.c_str(), custom_font ? " (merged with Forge font)" : "");
    ImGui::StyleColorsDark();
    forge_style(ImGui::GetStyle());
    ImGui::GetStyle().FontSizeBase = g_font_size;
    g_base_style = ImGui::GetStyle();
    g_enabled = true;
    LOG("[forge] ImGui %s overlay: %s opens the menu (font %s, %.0f px)\n", IMGUI_VERSION,
        SDL_GetScancodeName((SDL_Scancode)config_live_forge_key()),
        custom_font ? font_path : (!multilingual_font.empty() ? multilingual_font.c_str() : "ImGui's"), g_font_size);
}

// ------------------------------------------------------------------ notices (any thread -> game thread)
// A few seconds at the top of the screen, menus open or not (runtime/net/ldn.c: the hub server's failures, friends).
// Drawn on the foreground draw list: over every window, taking no input or focus. They queue: one at a time, each for
// its own time from when it is first drawn (NOTICE_MS unless given; a loading screen doesn't use it up), the same one
// not twice in the queue, at most NOTICES_MAX waiting (the oldest waiting one goes).
struct Notice {
    std::string title, text;
    uint64_t shown;  // when it was first drawn (SDL_GetTicksNS); 0: not yet
    uint64_t ns;     // how long it stays, fade-out included
};
static std::mutex g_notice_lock;
static std::deque<Notice> g_notices;
static const uint32_t NOTICE_MS = 7000;
static const size_t NOTICES_MAX = 6;

static Notice notice_make(const char *title, const char *text, uint32_t ms) {
    return Notice{title ? title : "", text ? text : "", 0, (uint64_t)std::max<uint32_t>(ms, 1000) * 1000000ull};
}

void overlay_notice(const char *title, const char *text) { overlay_notice_for(title, text, NOTICE_MS); }
void overlay_notice_for(const char *title, const char *text, uint32_t ms) {
    std::lock_guard<std::mutex> l(g_notice_lock);
    Notice n = notice_make(title, text, ms);
    for (const Notice &q : g_notices)
        if (q.title == n.title && q.text == n.text) return;
    if (g_notices.size() >= NOTICES_MAX) g_notices.erase(g_notices.begin() + 1);  // (not the one on screen)
    g_notices.push_back(std::move(n));
}

// As overlay_notice_for, but a notice with the same title is replaced (screenshots taken one after another: the
// latest one's, not a queue of them). One on screen keeps its place and shows the new text for its full time again.
void overlay_notice_replace(const char *title, const char *text, uint32_t ms) {
    std::lock_guard<std::mutex> l(g_notice_lock);
    Notice n = notice_make(title, text, ms);
    if (!g_notices.empty() && g_notices.front().title == n.title && g_notices.front().shown) {
        Notice &f = g_notices.front();
        uint64_t now = SDL_GetTicksNS(), in = 150000000ull;  // (already faded in: no new fade-in)
        f.text = n.text, f.ns = n.ns, f.shown = std::max<uint64_t>(now > in ? now - in : 1, 1);
        return;
    }
    for (auto it = g_notices.begin(); it != g_notices.end();)
        it = it->title == n.title ? g_notices.erase(it) : it + 1;
    if (g_notices.size() >= NOTICES_MAX) g_notices.erase(g_notices.begin() + 1);
    g_notices.push_back(std::move(n));
}

static bool notice_due(uint64_t now) {
    std::lock_guard<std::mutex> l(g_notice_lock);
    if (!g_notices.empty() && g_notices.front().shown && now - g_notices.front().shown >= g_notices.front().ns) g_notices.pop_front();
    return !g_notices.empty();
}

static void draw_performance_overlay(const PerformanceOverlay &cfg, float scale) {
    int status, max_multiplier, rendered, presented;
    config_fg_status(&status, &max_multiplier, &rendered, &presented);
    const char *sr = config_upscaling_active() ? "on" : "off";
    char label[64];
    if (rendered > 0 && status == FG_STATUS_ACTIVE && presented < 0)
        std::snprintf(label, sizeof label, "-- / %d - SR %s", rendered, sr);
    else if (rendered > 0)
        std::snprintf(label, sizeof label, "%d / %d - SR %s", status == FG_STATUS_ACTIVE ? presented : rendered, rendered, sr);
    else
        std::snprintf(label, sizeof label, "-- / -- - SR %s", sr);

    ImGuiViewport *vp = ImGui::GetMainViewport();
    ImFont *font = ImGui::GetFont();
    scale = std::min(scale, vp->WorkSize.x / 320.0f);
    const float size = 17 * scale, pad = 8 * scale, margin = 12 * scale;
    ImVec2 measured = font->CalcTextSizeA(size, FLT_MAX, 0, label);
    const float width = measured.x + 2 * pad, height = measured.y + 2 * pad;
    const bool right = cfg.corner == PERF_TOP_RIGHT || cfg.corner == PERF_BOTTOM_RIGHT;
    const bool bottom = cfg.corner == PERF_BOTTOM_LEFT || cfg.corner == PERF_BOTTOM_RIGHT;
    const ImVec2 p(vp->WorkPos.x + (right ? vp->WorkSize.x - margin - width : margin),
                   vp->WorkPos.y + (bottom ? vp->WorkSize.y - margin - height : margin));
    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    draw->AddRectFilled(p, ImVec2(p.x + width, p.y + height),
                        IM_COL32(12, 15, 20, (100 - cfg.transparency) * 255 / 100), 5 * scale);
    ImVec2 text(p.x + pad, p.y + pad);
    draw->AddText(font, size, ImVec2(text.x + scale, text.y + scale), IM_COL32(0, 0, 0, 224), label);
    draw->AddText(font, size, text, IM_COL32_WHITE, label);
}

static void draw_notice(uint64_t now, float scale) {
    std::string title, text;
    uint64_t at, duration;
    {
        std::lock_guard<std::mutex> l(g_notice_lock);
        if (g_notices.empty()) return;
        Notice &n = g_notices.front();
        if (!n.shown) n.shown = std::max<uint64_t>(now, 1);
        title = n.title, text = n.text, at = n.shown, duration = n.ns;
    }
    float age = (now - at) / 1e9f, alpha = std::clamp(std::min(age / .15f, (duration / 1e9f - age) / .5f), 0.f, 1.f);
    auto color = [alpha](float r, float g, float b, float a) {
        return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a * alpha));
    };
    ImGuiViewport *vp = ImGui::GetMainViewport();
    ImFont *font = ImGui::GetFont();
    float size = ImGui::GetFontSize() * 1.25f, pad = 10 * scale, bar = 4 * scale, gap = 3 * scale;
    float wrap = std::min(vp->WorkSize.x * .6f, 620 * scale);
    ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, wrap, title.c_str());
    ImVec2 xs = font->CalcTextSizeA(size, FLT_MAX, wrap, text.c_str());
    float w = std::max(ts.x, xs.x) + bar + 2 * pad, h = ts.y + gap + xs.y + 2 * pad;
    ImVec2 p0(vp->WorkPos.x + (vp->WorkSize.x - w) * .5f, vp->WorkPos.y + 20 * scale), p1(p0.x + w, p0.y + h);
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(p0, p1, color(.025f, .04f, .065f, .92f), 6 * scale);
    dl->AddRectFilled(p0, ImVec2(p0.x + bar, p1.y), color(1, .72f, .3f, 1), 6 * scale, ImDrawFlags_RoundCornersLeft);
    ImVec2 at_text(p0.x + bar + pad, p0.y + pad);
    dl->AddText(font, size, at_text, color(1, .8f, .45f, 1), title.c_str(), nullptr, wrap);
    dl->AddText(font, size, ImVec2(at_text.x, at_text.y + ts.y + gap), color(.96f, .97f, 1, 1), text.c_str(), nullptr, wrap);
}

// The line of chat being typed ("/", runtime/hle/chat.c): where the player dragged it (at first above the game's
// chat window), wrapped
static void draw_chat(const char *line, uint64_t now, float scale) {
    ImGuiViewport *vp = ImGui::GetMainViewport();
    ImFont *font = ImGui::GetFont();
    float size = ImGui::GetFontSize() * 1.25f, pad = 8 * scale, bar = 4 * scale;
    std::string text = std::string("Chat: ") + line + ((now / 500000000ull) & 1 ? "_" : " ");
    float wrap = std::min(vp->WorkSize.x * .45f, 560 * scale);  // (a long line wraps; the box grows upwards)
    ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, wrap, text.c_str());
    float w = std::max(ts.x, 320 * scale) + bar + 2 * pad, h = ts.y + 2 * pad;
    float left, low;
    chat_position(&left, &low);
    float bottom = vp->WorkPos.y + vp->WorkSize.y * low;
    ImVec2 p0(vp->WorkPos.x + vp->WorkSize.x * left, bottom - h), p1(p0.x + w, bottom);
    chat_set_box((p0.x - vp->WorkPos.x) / vp->WorkSize.x, (p0.y - vp->WorkPos.y) / vp->WorkSize.y,
                 (p1.x - vp->WorkPos.x) / vp->WorkSize.x, (p1.y - vp->WorkPos.y) / vp->WorkSize.y);
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    // In the settings menu's colours ([Application] Theme, runtime/settings_panel.cpp theme()): Blue and Gold a panel
    // with a bar at its left, Hunter the game's window with a red and green rule along its top and bottom
    int theme = settings_panel_theme();
    if (theme == THEME_HUNTER) {
        float line = 2 * scale;
        dl->AddRectFilled(p0, p1, IM_COL32(50, 25, 24, 236));
        dl->AddRect(p0, p1, IM_COL32(0, 0, 0, 255), 0, 0, 2 * scale);
        dl->AddRectFilled(p0, ImVec2(p1.x, p0.y + line), IM_COL32(176, 34, 30, 255));
        dl->AddRectFilled(ImVec2(p0.x, p0.y + line), ImVec2(p1.x, p0.y + line * 1.7f), IM_COL32(80, 142, 54, 255));
        dl->AddRectFilled(ImVec2(p0.x, p1.y - line * 1.7f), ImVec2(p1.x, p1.y - line), IM_COL32(80, 142, 54, 255));
        dl->AddRectFilled(ImVec2(p0.x, p1.y - line), p1, IM_COL32(176, 34, 30, 255));
    } else {
        bool gold = theme == THEME_GOLD;
        dl->AddRectFilled(p0, p1, gold ? IM_COL32(34, 25, 19, 240) : IM_COL32(6, 10, 17, 235), 6 * scale);
        dl->AddRectFilled(p0, ImVec2(p0.x + bar, p1.y), gold ? IM_COL32(213, 162, 79, 255) : IM_COL32(111, 216, 255, 255),
                          6 * scale, ImDrawFlags_RoundCornersLeft);
    }
    ImU32 ink = theme == THEME_GOLD ? IM_COL32(242, 216, 170, 255) : IM_COL32(244, 247, 252, 255);
    dl->AddText(font, size, ImVec2(p0.x + bar + pad, p0.y + pad), ink, text.c_str(), nullptr, wrap);
}

// ------------------------------------------------------------------ frames (game thread)
extern "C" bool shader_prewarm_progress(uint64_t *done, uint64_t *total);

static uint64_t loading_start, loading_fade;
static float loading_alpha(uint64_t now) {
    if (!config_loading_indicator()) return 0;
    if (!loading_start) loading_start = now;
    if (!loading_fade && now - loading_start >= 1000000000ull &&
        !shader_prewarm_progress(nullptr, nullptr)) loading_fade = now;
    return loading_fade ? std::max(0.0f, 1.0f - (now - loading_fade) / 400000000.0f) : 1.0f;
}

// Pause/Suspend (runtime/pause.h): the held picture dimmed, PAUSED in the middle. Behind every window (the settings
// menu, Forge's), which stay usable meanwhile.
static void draw_paused() {
    ImGuiViewport *vp = ImGui::GetMainViewport();
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    ImVec2 p0 = vp->Pos, p1(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y);
    dl->AddRectFilled(p0, p1, IM_COL32(0, 0, 0, 140));
    const char *text = settings_text(config_language(), "PAUSED");
    ImFont *font = ImGui::GetFont();
    float size = std::max(vp->Size.y * .075f, 24.f);  // (a fixed share of the window's height)
    ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0, text);
    ImVec2 at(p0.x + (vp->Size.x - ts.x) * .5f, p0.y + (vp->Size.y - ts.y) * .5f);
    float sh = std::max(size * .05f, 1.f);
    dl->AddText(font, size, ImVec2(at.x + sh, at.y + sh), IM_COL32(0, 0, 0, 200), text);
    dl->AddText(font, size, at, IM_COL32(255, 255, 255, 255), text);
}

static void draw_loading(uint64_t now, float scale, float alpha) {
    auto color = [alpha](float r, float g, float b, float a) {
        return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a * alpha));
    };
    int lang = config_language();
    const char *title = settings_text(lang, "Loading");
    char progress[128] = "";
    uint64_t done, total;
    int mods_done, mods_total;
    if (romfs_mods_progress(&mods_done, &mods_total)) {
        if (mods_total)
            snprintf(progress, sizeof progress, "%s  %d / %d", settings_text(lang, "Loading mods"), mods_done, mods_total);
        else
            snprintf(progress, sizeof progress, "%s  %d", settings_text(lang, "Scanning mods"), mods_done);
    } else if (shader_prewarm_progress(&done, &total) && total)
        snprintf(progress, sizeof progress, "%s  %llu / %llu", settings_text(lang, "Compiling shaders"),
                 (unsigned long long)done, (unsigned long long)total);
    ImVec2 title_size = ImGui::CalcTextSize(title), detail = ImGui::CalcTextSize(progress);
    float pad = 10 * scale, radius = 7 * scale;
    ImGuiViewport *vp = ImGui::GetMainViewport();
    ImVec2 end(vp->WorkPos.x + vp->WorkSize.x - pad * 2, vp->WorkPos.y + vp->WorkSize.y - pad * 2);
    ImVec2 start(end.x - std::max(title_size.x, detail.x) - pad * 3 - radius * 2,
                 end.y - title_size.y - (progress[0] ? detail.y : 0) - pad * 2);
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(start, end, color(.025f, .04f, .065f, .85f), 6 * scale);
    float angle = (float)(now % 1000000000ull) * (6.2831853f / 1e9f);
    dl->PathArcTo(ImVec2(start.x + pad + radius, (start.y + end.y) * .5f), radius, angle, angle + 4.712389f, 24);
    dl->PathStroke(color(1, .72f, .3f, 1), ImDrawFlags_None, 2 * scale);
    ImVec2 text(start.x + pad * 2 + radius * 2, start.y + pad);
    dl->AddText(text, color(.96f, .97f, 1, 1), title);
    if (progress[0]) dl->AddText(ImVec2(text.x, text.y + title_size.y), color(.72f, .76f, .84f, 1), progress);
}

// ------------------------------------------------------------------ HDR analysis ([HDR] Analysis)
// Lilium's HDR analysis, roughly: the picture's nits and gamut in the top left, a waveform (brightness by screen
// column, log scale) in the bottom right, from what the GPU measured (nvn/vulkan/hdr.c vk_hdr_analyze). Drawn at UI
// brightness and not measured itself.
static HdrStats g_hdr_stats;
static void draw_hdr_analysis(const HdrStats &st, float scale) {
    ImGuiIO &io = ImGui::GetIO();
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    const char *title = settings_text(config_language(), "HDR analysis");
    PerformanceOverlay perf = config_performance_overlay();
    float top = perf.enabled && perf.corner == PERF_TOP_LEFT ? 70 * scale : 10 * scale;
    ImGui::SetNextWindowPos(ImVec2(10 * scale, top), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.6f);
    if (ImGui::Begin("HDR analysis##stats", nullptr, flags)) {
        ImGui::Text("%s (%s)", title, st.pq ? "HDR10" : "scRGB");
        ImGui::Text("        %10s %10s", "nits", "CLL");
        ImGui::Text("max     %10.2f %10.2f", st.max_nits, st.max_cll);
        ImGui::Text("avg     %10.2f %10.2f", st.avg_nits, st.avg_cll);
        ImGui::Text("min     %10.4f", st.min_nits);
        ImGui::Text("centre  %10.2f %10.2f", st.center_nits, st.center_cll);
        ImGui::Text("BT.709  %9.3f%%", st.bt709);
        ImGui::Text("DCI-P3  %9.3f%%", st.p3);
        ImGui::Text("BT.2020 %9.3f%%", st.bt2020);
        if (st.outside > 0) ImGui::Text("outside %9.3f%%", st.outside);
        ImGui::Text("peak %.0f  game %.0f  UI %.0f", st.peak, st.game, st.ui);
    }
    ImGui::End();
    // the centre's spot
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImVec2 c(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
    float r = 6 * scale;
    dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), IM_COL32(255, 255, 255, 160), 1.0f);
    dl->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r), IM_COL32(255, 255, 255, 160), 1.0f);
    // the waveform
    float gw = io.DisplaySize.x * 0.34f, gh = io.DisplaySize.y * 0.30f, label = ImGui::CalcTextSize("10000").x + 8 * scale;
    ImVec2 p1(io.DisplaySize.x - 10 * scale, io.DisplaySize.y - 10 * scale), p0(p1.x - gw, p1.y - gh);
    dl->AddRectFilled(ImVec2(p0.x - label, p0.y - 4 * scale), ImVec2(p1.x + 4 * scale, p1.y + 4 * scale), IM_COL32(0, 0, 0, 170));
    auto y_of = [&](float nits) {
        float v = (log10f(fmaxf(nits, 1e-6f)) - HDR_WF_LO) / (HDR_WF_HI - HDR_WF_LO);
        return p1.y - fminf(fmaxf(v, 0.f), 1.f) * gh;
    };
    static const float marks[] = {0.01f, 0.05f, 0.25f, 1, 2.5f, 10, 25, 100, 400, 1000, 4000, 10000};
    for (float m : marks) {
        float y = y_of(m);
        dl->AddLine(ImVec2(p0.x, y), ImVec2(p1.x, y), IM_COL32(255, 255, 255, 40));
        char t[16];
        snprintf(t, sizeof t, m < 1 ? "%.2f" : m < 10 && m != floorf(m) ? "%.1f" : "%.0f", m);
        dl->AddText(ImVec2(p0.x - label + 2 * scale, y - ImGui::GetFontSize() * 0.5f), IM_COL32(200, 200, 200, 255), t);
    }
    float cw = gw / HDR_WF_W, ch = gh / HDR_WF_H, lmax = logf(1.0f + (float)st.wf_max);
    for (int row = 0; row < HDR_WF_H; row++)
        for (int col = 0; col < HDR_WF_W; col++) {
            uint32_t v = st.wf[row][col];
            if (!v) continue;
            float a = lmax > 0 ? logf(1.0f + (float)v) / lmax : 1.0f;
            int alpha = (int)(60 + 195 * a);
            ImVec2 q0(p0.x + col * cw, p1.y - (row + 1) * ch);
            dl->AddRectFilled(q0, ImVec2(q0.x + cw + 0.5f, q0.y + ch + 0.5f), IM_COL32(255, 255, 255, alpha));
        }
    float yp = y_of(st.peak), yg = y_of(st.game);  // (the peak: red; the game's white: yellow)
    dl->AddLine(ImVec2(p0.x, yp), ImVec2(p1.x, yp), IM_COL32(255, 60, 60, 220), 1.5f);
    dl->AddLine(ImVec2(p0.x, yg), ImVec2(p1.x, yg), IM_COL32(255, 210, 60, 160), 1.0f);
}

static std::mutex g_snap_lock;  // the copy the render thread draws
static ImDrawData g_snap;
static bool g_snap_notice;  // (under g_snap_lock) g_snap draws a notice
static std::atomic<bool> g_notice_hold;  // notices left out of the frames built (overlay_notice_hold)
static std::atomic<uint32_t> g_disp_w, g_disp_h;
static bool g_plugins_init;
static uint64_t g_last_ns;

// The Forge window at [Application] ForgeMenuScale (k: 1 = 100%): the style's sizes and its fonts, for the window, the
// plugins' settings in it and the popups they open. Not for the rest of the frame: the settings menu has a scale of its
// own, and what plugins draw over the game (forge_onImGuiFreeRender) is placed to the game's picture. FontScaleDpi
// rather than a pushed font size, so that a plugin's own PushFont sizes grow too.
struct ForgeStyle { ImGuiStyle before, scaled; };
static void forge_scale_begin(ForgeStyle &f, float k) {
    ImGuiStyle &style = ImGui::GetStyle();
    f.before = style;
    style.ScaleAllSizes(k);
    style.FontScaleDpi *= k;
    ImGui::UpdateCurrentFontSize(0.0f);
    f.scaled = style;
}
// Back to the sizes before, but for what a plugin has changed in the style itself meanwhile (igGetStyle), which stays
static void forge_scale_end(const ForgeStyle &f) {
    static_assert(sizeof(ImGuiStyle) % 4 == 0, "the style is compared in words");
    char *now = (char *)&ImGui::GetStyle();
    const char *before = (const char *)&f.before, *scaled = (const char *)&f.scaled;
    for (size_t i = 0; i < sizeof(ImGuiStyle); i += 4)
        if (!memcmp(now + i, scaled + i, 4)) memcpy(now + i, before + i, 4);
    ImGui::UpdateCurrentFontSize(0.0f);
}

// The Forge window's size follows the scale when it changes, within the screen. The size wanted is kept beside the one
// that fitted, so that a scale tried and taken back gives the window its size back.
static float g_forge_k;  // the scale the window's size is for (0: no frame yet)
static void forge_window_rescale(float k) {  // (in the window)
    static ImVec2 wanted, given;
    if (k == g_forge_k) return;
    ImGuiWindow *w = ImGui::GetCurrentWindow();
    ImVec2 from = w->SizeFull.x == given.x && w->SizeFull.y == given.y ? wanted : w->SizeFull;
    ImVec2 screen = ImGui::GetIO().DisplaySize;
    wanted = ImVec2(from.x * k / g_forge_k, from.y * k / g_forge_k);
    given.x = (float)(int)(std::min(wanted.x, std::max(screen.x - w->Pos.x, screen.x * 0.5f)) + 0.5f);
    given.y = (float)(int)(std::min(wanted.y, std::max(screen.y - w->Pos.y, screen.y * 0.5f)) + 0.5f);
    ImGui::SetWindowSize(given);
    g_forge_k = k;
}

static void snap_clear(void) {
    for (ImDrawList *l : g_snap.CmdLists) IM_DELETE(l);
    g_snap.CmdLists.resize(0);
    g_snap.CmdListsCount = g_snap.TotalIdxCount = g_snap.TotalVtxCount = 0;
    g_snap.Valid = false;
    g_snap_notice = false;
}

// The screenshot key's picture is taken without a notice on it (the last one's "Screenshot saved"): device.c holds
// the shot while the frame drawn has one, and asks for the frames built from now on to leave notices out.
void overlay_notice_hold(bool hold) { g_notice_hold = hold; }
bool overlay_notice_drawn(void) {
    std::lock_guard<std::mutex> l(g_snap_lock);
    return g_snap.Valid && g_snap_notice;
}

static std::vector<ImDrawList *> active_draw_lists(ImGuiContext &g) {
    std::vector<ImDrawList *> lists;
    for (ImGuiWindow *window : g.Windows)
        if (window->LastFrameActive == g.FrameCount) lists.push_back(window->DrawList);
    for (ImGuiViewportP *viewport : g.Viewports)
        for (int i = 0; i < 2; i++)
            if (viewport->BgFgDrawLists[i] && viewport->BgFgDrawListsLastTimeActive[i] == (float)g.Time)
                lists.push_back(viewport->BgFgDrawLists[i]);
    return lists;
}

// Forge's world overlays use the game's viewport, which keeps its boot render dimensions when host upscaling or
// live graphics changes resize the picture. Give FreeRender that same canvas, then map only its new geometry to
// the presented picture. The host's settings and the plugins' settings windows stay in window pixels.
static void forge_free_render(void *cpu, uint32_t width, uint32_t height) {
    ImGuiContext &g = *ImGui::GetCurrentContext();
    ImGuiIO &io = g.IO;
    auto map = forge_canvas::compute((float)width, (float)height, g_render_aspect,
                                     (float)g_render_size[0], (float)g_render_size[1]);
    struct Mark { ImDrawList *list; forge_canvas::Checkpoint before; };
    std::vector<Mark> marks;
    for (ImDrawList *list : active_draw_lists(g)) marks.push_back({list, forge_canvas::checkpoint(list)});

    ImGuiViewportP *viewport = g.Viewports[0];
    ImVec2 old_size = viewport->Size, old_work_size = viewport->WorkSize, old_work_pos = viewport->WorkPos;
    ImVec2 old_display = io.DisplaySize, old_mouse = io.MousePos, old_delta = io.MouseDelta;
    ImVec2 old_clicks[IM_ARRAYSIZE(io.MouseClickedPos)];
    for (int i = 0; i < IM_ARRAYSIZE(old_clicks); i++) {
        old_clicks[i] = io.MouseClickedPos[i];
        io.MouseClickedPos[i] = ImVec2((old_clicks[i].x - map.ox) / map.sx, (old_clicks[i].y - map.oy) / map.sy);
    }
    io.DisplaySize = viewport->Size = viewport->WorkSize = ImVec2((float)g_render_size[0], (float)g_render_size[1]);
    viewport->WorkPos = viewport->Pos;
    io.MousePos = ImVec2((old_mouse.x - map.ox) / map.sx, (old_mouse.y - map.oy) / map.sy);
    io.MouseDelta = ImVec2(old_delta.x / map.sx, old_delta.y / map.sy);
    bool clipped[2] = {};
    for (int i = 0; i < 2; i++)
        if (viewport->BgFgDrawLists[i] && viewport->BgFgDrawListsLastTimeActive[i] == (float)g.Time) {
            viewport->BgFgDrawLists[i]->PushClipRect(viewport->Pos,
                ImVec2(viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y), false);
            clipped[i] = true;
        }
    float old_dpi = g.Style.FontScaleDpi;
    g.Style.FontScaleDpi /= map.sy;
    ImGui::PushFont(g.Font, g.FontSizeBase);
    forge_imgui_run(cpu, FORGE_IMGUI_FREE_RENDER);  // flush the plugin's direct guest vertex edits before mapping
    g.Style.FontScaleDpi = old_dpi;
    ImGui::PopFont();

    viewport->Size = old_size; viewport->WorkSize = old_work_size; viewport->WorkPos = old_work_pos;
    io.DisplaySize = old_display; io.MousePos = old_mouse; io.MouseDelta = old_delta;
    for (int i = 0; i < IM_ARRAYSIZE(old_clicks); i++) io.MouseClickedPos[i] = old_clicks[i];
    for (int i = 0; i < 2; i++)
        if (viewport->BgFgDrawLists[i] && viewport->BgFgDrawListsLastTimeActive[i] == (float)g.Time) {
            ImDrawList *list = viewport->BgFgDrawLists[i];
            list->PopClipRect();
            if (!clipped[i]) list->PushClipRect(viewport->Pos,
                ImVec2(viewport->Pos.x + old_size.x, viewport->Pos.y + old_size.y), false);
        }
    for (ImDrawList *list : active_draw_lists(g)) {
        auto before = forge_canvas::Checkpoint{};
        for (const Mark &mark : marks) if (mark.list == list) { before = mark.before; break; }
        forge_canvas::transform(list, before, map);
    }
}

#ifndef MHGU_NULL_BACKEND
static VkDevice overlay_device;
// This mirrors the texture data in the pinned ImGui Vulkan backend.
struct VulkanOverlayTexture { VkDeviceMemory memory; VkImage image; VkImageView view; VkDescriptorSet set; };
static bool retry_texture(ImTextureData *texture) {
    if (!texture->BackendUserData || texture->TexID != ImTextureID_Invalid) return false;
    VulkanOverlayTexture data;
    memcpy(&data, texture->BackendUserData, sizeof data);
    if (data.set) return false;
    vkDestroyImageView(overlay_device, data.view, nullptr);
    vkDestroyImage(overlay_device, data.image, nullptr);
    vkFreeMemory(overlay_device, data.memory, nullptr);
    IM_FREE(texture->BackendUserData);
    texture->BackendUserData = nullptr;
    texture->SetStatus(ImTextureStatus_WantCreate);
    return true;
}
#else
static bool retry_texture(ImTextureData *) { return false; }
#endif

// Plugins reach ImGui's textures (their mirrors, runtime/forge_imgui.c) and draw with texture references of their own.
// A texture's update rectangle is kept inside it (the backend copies that rectangle of its pixels), and a draw naming a
// texture by a bare ID (no ImTextureData) must name one of ImGui's textures or a plugin's registered one (a tag):
// anything else would reach the Vulkan driver as a descriptor set handle. Such a draw is left out (an empty clip, as
// draw_overlay_snapshot does).
static void tex_update_rect_clamp(ImTextureData *tex) {
    ImTextureRect &r = tex->UpdateRect;
    int w = tex->Width > 0 ? tex->Width : 0, h = tex->Height > 0 ? tex->Height : 0;
    if (r.x > w) r.x = (unsigned short)w;
    if (r.y > h) r.y = (unsigned short)h;
    if (r.x + r.w > w) r.w = (unsigned short)(w - r.x);
    if (r.y + r.h > h) r.h = (unsigned short)(h - r.y);
}
static constexpr uint64_t UserTextureTag = 0x7E57000000000000ull;
static constexpr uint64_t UserTextureTagMask = 0xFFFF000000000000ull;
static void snap_texids_check(void) {
    std::vector<ImTextureID> known;
    for (ImTextureData *tex : ImGui::GetPlatformIO().Textures)
        if (tex->TexID != ImTextureID_Invalid) known.push_back(tex->TexID);
    for (ImDrawList *list : g_snap.CmdLists)
        for (ImDrawCmd &cmd : list->CmdBuffer) {
            if (cmd.UserCallback || cmd.TexRef._TexData || (cmd.TexRef._TexID & UserTextureTagMask) == UserTextureTag) continue;
            if (std::find(known.begin(), known.end(), cmd.TexRef._TexID) != known.end()) continue;
            static bool told;
            if (!told) told = true, LOG("[forge] a plugin draws with texture %llx, which is none of ImGui's: left out\n",
                                        (unsigned long long)cmd.TexRef._TexID);
            cmd.ClipRect = ImVec4(0, 0, 0, 0);
        }
}

static bool update_textures(ImDrawData *draw) {
    bool retry = false;
    if (draw->Textures)
        for (ImTextureData *texture : *draw->Textures) {
            if (texture->Status == ImTextureStatus_OK) continue;
            bool create = texture->Status == ImTextureStatus_WantCreate;
            tex_update_rect_clamp(texture);
            ImGui_ImplVulkan_UpdateTexture(texture);
            if (create) retry |= retry_texture(texture);
        }
    return !retry;
}

void overlay_frame(void *cpu) {
    if (!g_ready) return;
    std::lock_guard<std::mutex> frame(g_frame_lock);
    if (!g_settings_open) { bool closed = false; settings_panel(&closed); }
    bool open = g_open, free_render = forge_plugins_have(FORGE_IMGUI_FREE_RENDER);
    uint64_t now = SDL_GetTicksNS();
    bool notice = !g_notice_hold && notice_due(now);
    bool paused = pause_held();
    const PerformanceOverlay performance = config_performance_overlay();
    char line[256];
    bool chat = chat_composing(line, sizeof line);
    ImGuiIO &io = ImGui::GetIO();
    float loading = loading_alpha(now);
#ifndef MHGU_NULL_BACKEND
    bool hdr_stats = vk_hdr_stats(&g_hdr_stats);
#else
    bool hdr_stats = false;
#endif
    if (!open && !free_render && !notice && !chat && !performance.enabled && !loading && !paused && !hdr_stats) {  // (nothing to draw)
        std::lock_guard<std::mutex> l(g_snap_lock);
        if (g_snap.Valid) snap_clear();
        apply_input(io);  // (keep the queue short)
        g_last_ns = 0;
        return;
    }
    uint32_t w = g_disp_w, h = g_disp_h;
    if (!w || !h) return;
    io.DisplaySize = ImVec2((float)w, (float)h);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    float scale = std::max(1.0f, h / 720.0f);  // (Forge's sizes are for the console's 720p screen)
    if (scale != g_scale) {
        ImGuiStyle &style = ImGui::GetStyle();
        style = g_base_style;
        style.ScaleAllSizes(scale);
        style.FontScaleDpi = scale;
        g_scale = scale;
    }
    io.DeltaTime = g_last_ns ? std::clamp((now - g_last_ns) / 1e9f, 1e-4f, 0.1f) : 1.0f / 30;
    g_last_ns = now;
    apply_input(io);
    if (!g_forge_k) g_forge_k = settings_panel_forge_scale() / 100.0f;

    if (!g_plugins_init) {  // (Forge: right after its context is made)
        g_plugins_init = true;
        forge_imgui_init(cpu);
    }
    ImGui_ImplVulkan_NewFrame();
    ImGuiContext &g = *ImGui::GetCurrentContext();
    bool forge_idle = g_forge_open && !g.ActiveId && g.OpenPopupStack.empty() &&
                      g.NavWindow && g.NavWindow == g.NavWindow->RootWindow && !strcmp(g.NavWindow->Name, "forge");
    bool under = g_forge_over;
    if (!under) settings_panel_before_frame(g_settings_open);
    ImGui::NewFrame();
    if (!under) {
        bool settings = g_settings_open;
        settings_panel(&settings);
        if (settings_panel_confirming()) settings = true;
        if (settings != g_settings_open) { g_settings_open = settings; set_open(g_forge_open); }
        if (settings_panel_take_forge() && g_settings_open) {
            g_forge_over = true;
            set_open(true);
            ImGui::SetNextWindowFocus();
        }
    }
    if (g_forge_open) {
        bool cancel = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
        bool keep = !(cancel && (forge_idle || ImGui::IsKeyDown(ImGuiKey_GamepadStart)));
        float k = settings_panel_forge_scale() / 100.0f;
        ForgeStyle normal;
        if (k != 1) forge_scale_begin(normal, k);
        ImGui::SetNextWindowPos(ImVec2(40 * scale, 40 * scale), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(std::min(420 * scale * g_forge_k, w - 80 * scale),
                                        std::min(360 * scale * g_forge_k, h - 80 * scale)), ImGuiCond_FirstUseEver);
        bool shown = ImGui::Begin("forge", &keep);
        forge_window_rescale(k);
        if (shown) {
            if (ImGui::CollapsingHeader("About Forge")) {
                ImGui::Text("Version: %s", FORGE_VERSION_STRING);
                ImGui::SeparatorText("Developers");
                ImGui::BulletText("Fexty");
                ImGui::BulletText("jeffi2287");

                ImGui::SeparatorText("Libraries Used");
                ImGui::BulletText("devkitARM/libnx (32-bit)");
                ImGui::BulletText("NNSDK");
                ImGui::BulletText("switch-tools");
                ImGui::BulletText("iniparser");
                ImGui::BulletText("Dear ImGui");
            }
            if (ImGui::CollapsingHeader("Loaded Plugins")) {
                const char *names[16];
                int n = forge_plugin_titles(names, 16);
                for (int i = 0; i < n; i++) ImGui::BulletText("%s", names[i]);
            }
            if (ImGui::CollapsingHeader("Plugin UI")) forge_imgui_run(cpu, FORGE_IMGUI_RENDER);
        }
        ImGui::End();
        if (k != 1) forge_scale_end(normal);
        if (!keep) set_open(false);
    }
    if (paused) draw_paused();
    if (free_render) forge_free_render(cpu, w, h);
    if (performance.enabled) draw_performance_overlay(performance, scale);
    if (hdr_stats) draw_hdr_analysis(g_hdr_stats, scale);
    if (notice) draw_notice(now, scale);
    if (chat) draw_chat(line, now, scale);
    if (loading) draw_loading(now, scale, loading);
    ImGui::Render();
    ini_save_if_wanted();

    ImDrawData *dd = ImGui::GetDrawData();
    bool textures_ready = true;
    if (dd->Textures && std::any_of(dd->Textures->begin(), dd->Textures->end(),
                                   [](const ImTextureData *tex) { return tex->Status != ImTextureStatus_OK; })) {
        vk_lock();
        textures_ready = update_textures(dd);
        vk_unlock();
    }
    std::lock_guard<std::mutex> l(g_snap_lock);
    snap_clear();
    if (!textures_ready) return;
    for (ImDrawList *list : dd->CmdLists) g_snap.CmdLists.push_back(list->CloneOutput());
    snap_texids_check();
    g_snap.CmdListsCount = dd->CmdListsCount;
    g_snap.TotalIdxCount = dd->TotalIdxCount;
    g_snap.TotalVtxCount = dd->TotalVtxCount;
    g_snap.DisplayPos = dd->DisplayPos;
    g_snap.DisplaySize = dd->DisplaySize;
    g_snap.FramebufferScale = dd->FramebufferScale;
    g_snap.Textures = nullptr;  // (done above)
    g_snap.Valid = true;
    g_snap_notice = notice;
}

// ------------------------------------------------------------------ drawing (render thread)
static VkRenderPass g_pass;

// Registered guest textures receive opaque IDs. A new registration in the same slot gets a new ID
// so draw data already captured by the game thread cannot accidentally use the replacement.
static constexpr unsigned UserTextureCount = 256;

struct UserTexture {
    uint64_t id;
    uint32_t texture;
    bool has_view;
    alignas(uint32_t) uint8_t view[0x28];
    VkImageView prepared;
    VkImageView descriptor_view;
    VkDescriptorSet descriptor;
    uint64_t last_use;
};
struct RetiredTextureDescriptor {
    VkDescriptorSet descriptor;
    uint64_t last_use;
};
static std::mutex user_texture_lock;
static UserTexture user_textures[UserTextureCount];
static uint64_t user_texture_generation;
static std::vector<RetiredTextureDescriptor> retired_texture_descriptors;

static void retire_texture_descriptor(UserTexture &texture) {
    if (texture.descriptor) retired_texture_descriptors.push_back({texture.descriptor, texture.last_use});
    texture.descriptor = VK_NULL_HANDLE;
    texture.descriptor_view = VK_NULL_HANDLE;
    texture.last_use = 0;
}

uint64_t overlay_user_texture_add(uint32_t texture, const void *view) {
    std::lock_guard<std::mutex> lock(user_texture_lock);
    for (unsigned i = 0; i < UserTextureCount; i++) {
        UserTexture &entry = user_textures[i];
        if (entry.id) continue;
        uint64_t generation = (++user_texture_generation << 8) & ~UserTextureTagMask;
        entry.id = UserTextureTag | generation | i;
        entry.texture = texture;
        entry.has_view = view != nullptr;
        if (view) memcpy(entry.view, view, sizeof entry.view);
        return entry.id;
    }
    return 0;
}

static UserTexture *find_user_texture(uint64_t id) {
    if ((id & UserTextureTagMask) != UserTextureTag) return nullptr;
    UserTexture &entry = user_textures[id & (UserTextureCount - 1)];
    return entry.id == id ? &entry : nullptr;
}

bool overlay_user_texture_remove(uint64_t id) {
    std::lock_guard<std::mutex> lock(user_texture_lock);
    UserTexture *texture = find_user_texture(id);
    if (!texture) return false;
    retire_texture_descriptor(*texture);
    *texture = {};
    return true;
}

void overlay_user_texture_invalidate(uint32_t texture) {
    std::lock_guard<std::mutex> lock(user_texture_lock);
    for (UserTexture &entry : user_textures) {
        if (entry.texture != texture || !entry.id) continue;
        retire_texture_descriptor(entry);
        entry.texture = 0;
        entry.prepared = VK_NULL_HANDLE;
    }
}

void overlay_user_textures_prepare(VkImageView (*view_of)(uint32_t texture, const void *view)) {
    std::lock_guard<std::mutex> lock(user_texture_lock);
    for (UserTexture &entry : user_textures) {
        if (!entry.texture) continue;
        entry.prepared = view_of(entry.texture, entry.has_view ? entry.view : nullptr);
    }
}

#ifndef MHGU_NULL_BACKEND
extern "C" uint64_t vk_pending_seq(void);
extern "C" uint64_t vk_completed_seq(void);

static void reset_user_texture_descriptors() {
    std::lock_guard<std::mutex> lock(user_texture_lock);
    // ImGui shuts down its own descriptor pool on a render pass change.
    retired_texture_descriptors.clear();
    for (UserTexture &entry : user_textures) {
        entry.descriptor = VK_NULL_HANDLE;
        entry.descriptor_view = VK_NULL_HANDLE;
        entry.last_use = 0;
    }
}

static void draw_overlay_snapshot(VkCommandBuffer cb) {
    struct Remapped { ImDrawCmd *cmd; ImTextureID id; ImVec4 clip; };
    std::vector<Remapped> remapped;
    {
        std::lock_guard<std::mutex> lock(user_texture_lock);
        if (!retired_texture_descriptors.empty()) {
            uint64_t done = vk_completed_seq();
            size_t keep = 0;
            for (const auto &retired : retired_texture_descriptors) {
                if (retired.last_use <= done) ImGui_ImplVulkan_RemoveTexture(retired.descriptor);
                else retired_texture_descriptors[keep++] = retired;
            }
            retired_texture_descriptors.resize(keep);
        }
        for (ImDrawList *list : g_snap.CmdLists)
            for (ImDrawCmd &cmd : list->CmdBuffer) {
                uint64_t id = cmd.TexRef._TexID;
                if (cmd.UserCallback || cmd.TexRef._TexData || (id & UserTextureTagMask) != UserTextureTag) continue;
                remapped.push_back({&cmd, cmd.TexRef._TexID, cmd.ClipRect});
                UserTexture *texture = find_user_texture(id);
                if (texture && texture->prepared && texture->prepared != texture->descriptor_view) {
                    retire_texture_descriptor(*texture);
                    texture->descriptor = ImGui_ImplVulkan_AddTexture(texture->prepared, VK_IMAGE_LAYOUT_GENERAL);
                    if (texture->descriptor) texture->descriptor_view = texture->prepared;
                }
                if (texture && texture->prepared && texture->descriptor) {
                    texture->last_use = vk_pending_seq();
                    cmd.TexRef._TexID = (ImTextureID)(uintptr_t)texture->descriptor;
                } else {
                    cmd.ClipRect = ImVec4(0, 0, 0, 0);
                }
            }
    }
    ImGui_ImplVulkan_RenderDrawData(&g_snap, cb);
    for (const auto &entry : remapped) {
        entry.cmd->TexRef._TexID = entry.id;
        entry.cmd->ClipRect = entry.clip;
    }
}
#endif

static void vk_check(VkResult r) {
    if (r < 0) LOG("[forge] ImGui Vulkan error %d\n", (int)r);
}

#ifndef MHGU_NULL_BACKEND
static bool backend_ready(const OverlayTarget *t) {
    if (!g_enabled) return false;
    g_disp_w = t->width, g_disp_h = t->height;
    if (t->pass != g_pass) {  // (the window's render pass: made once, again only if the window's format changes)
        if (g_pass) {
            g_ready = false;
            reset_user_texture_descriptors();
            ImGui_ImplVulkan_Shutdown();
        }
        ImGui_ImplVulkan_InitInfo info = {};
        info.ApiVersion = VK_API_VERSION_1_2;
        info.Instance = t->inst;
        info.PhysicalDevice = t->phys;
        info.Device = t->dev;
        info.QueueFamily = t->qfam;
        info.Queue = t->queue;
        info.PipelineCache = t->cache;
        info.DescriptorPoolSize = 1024;
        info.MinImageCount = 2;
        info.ImageCount = 8;  // (vertex buffers in turn: more than the frames ever in flight)
        info.PipelineInfoMain.RenderPass = t->pass;
        info.PipelineInfoMain.Subpass = 0;
        info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
        info.CheckVkResultFn = vk_check;
        if (!ImGui_ImplVulkan_Init(&info)) {
            LOG("[forge] ImGui's Vulkan renderer did not start: no overlay\n");
            g_enabled = false;
            return false;
        }
        g_pass = t->pass;
        overlay_device = t->dev;
        g_ready = true;
    }
    return true;
}
#endif

void overlay_loading(VkCommandBuffer cb, const OverlayTarget *t) {
#ifndef MHGU_NULL_BACKEND
    // The normal ImGui frame takes the Vulkan lock for texture uploads.
    std::unique_lock<std::mutex> frame(g_frame_lock, std::try_to_lock);
    if (!frame.owns_lock() || !backend_ready(t)) return;
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)t->width, (float)t->height);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    io.DeltaTime = 1.0f / 30;
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    draw_loading(SDL_GetTicksNS(), std::max(1.0f, t->height / 720.0f), 1);
    ImGui::Render();
    ini_save_if_wanted();
    ImDrawData *dd = ImGui::GetDrawData();
    if (update_textures(dd)) ImGui_ImplVulkan_RenderDrawData(dd, cb);
#else
    (void)cb; (void)t;
#endif
}

void overlay_draw(VkCommandBuffer cb, const OverlayTarget *t) {
#ifndef MHGU_NULL_BACKEND
    if (!backend_ready(t)) return;
    std::lock_guard<std::mutex> l(g_snap_lock);
    if (g_snap.Valid && g_snap.CmdListsCount) draw_overlay_snapshot(cb);
#endif
}

bool overlay_busy(void) {
#ifndef MHGU_NULL_BACKEND
    if (!g_enabled) return false;
    std::lock_guard<std::mutex> l(g_snap_lock);
    return g_snap.Valid && g_snap.CmdListsCount;  // callbacks can draw even without ImGui vertices
#else
    return false;
#endif
}
