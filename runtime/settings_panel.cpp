#include "settings_panel.h"
#include "forge.h"
#include "config.h"
#include "menu_confirm.h"
#include "settings_locale.h"
#include "settings_icons.h"
#include "app_actions.h"
#include "cheats.h"
#include "item_box.h"
#include "item_box_model.h"
#include "overlay.h"
#include "keymap.h"
#include "forge_keybinds.h"
#include "platform.h"
#include "modorder.h"
#include "net/net.h"
#include "imgui_internal.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <strings.h>
#include <thread>
#include <vector>

namespace {
enum class View { Main, Keyboard, CloseChanges, Exit, Restart, Reset, Move, Conflicts, KeyCapture, PadPick, Changelog };
enum class Command { None, Save };
struct Row {
    std::string id, title, value;
    std::string key, help;  // its ini key (config.c g_settings; its help: config_help), or a help text of its own
    bool enabled = true, cold = false, action = false, warn = false;
    bool header = false, current = false;  // a section title (not a row to select); the choice a dropdown has now
    bool menu = false;                     // Confirm opens a dropdown of its choices
    std::function<void(int)> adjust;
    std::function<void()> activate;
};
struct Target {
    std::string id;
    ImVec2 center;
    bool enabled;
};
struct Origin {
    View view;
    std::string focus;
    float scroll;
};
// A row's choices, listed in a window of their own under it (or above it, near the bottom) while it is open: the
// controller moves in the list, Confirm picks, Back or a click elsewhere closes it
struct Dropdown {
    bool open = false, hovered = false, anchored = false;
    std::string row;  // the row it belongs to
    std::vector<std::string> names;
    int selected = 0;
    std::function<void(int)> set;
    ImRect anchor;  // that row on the screen, this frame (draw_rows)
};
struct Keyboard {
    std::string title, original, buffer;
    size_t cursor = 0, capacity = 255;
    bool upper = false, select_all = false;
    std::function<bool(const std::string &, std::string &)> commit;
    bool item_quantity = false;
    bool plain_input = false, input_focus = false;
};
struct State {
    Config draft = {}, saved = {};
    bool editing = false, floating = false, advanced = false, focus_request = true, saved_notice = false;
    bool aspect_custom = false;
    int page = 0;
    View view = View::Main;
    Command command = Command::None;
    std::string focus, error;
    std::string help_row, hovered;  // the row whose help shows (the one focused or pointed at last); the one pointed at
    float help_height = 0;          // room for the longest help of the tab (last frame's)
    std::vector<Target> targets;
    std::vector<Origin> origins;
    Dropdown dropdown;
    Keyboard keyboard;
    uint64_t quest_keys[HP_QUESTS_MAX] = {}, next_quest_key = 1;
    bool restore_scroll = false;
    float scroll = 0, guide_height = 0;
    int focus_scroll_frames = 0;
    ImVec2 move_start = {}, move_position = {};
    // The mouse: dragging the top of the menu moves it, the grip at its bottom right corner sizes it (custom_size,
    // 0: as tall as its rows, as wide as it is by default); either one detaches it
    ImVec2 custom_size = {}, drag_mouse = {}, drag_from = {};
    int dragging = 0;  // 1 moving, 2 sizing
    bool dragged = false;  // (the press moved the menu: the tab under it is not chosen when it lets go)
    float header_bottom = 0;  // (the top part that moves the menu, from the window's top: last frame's)
    bool position_override = false;
} s;
std::atomic<bool> request_exit, request_back, is_dirty, is_confirming, is_capturing;
bool forge_requested;
static char *capture_field;
static size_t capture_size;
static const char *capture_title;
static std::atomic<bool> capture_controller{false};
static SDL_SpinLock controller_lock;
static char controller_choice[160];
std::atomic<int> captured_key{-1}; // (the key pressed while the chat key is being chosen; -1: none yet)
const char *tr(const char *text) { return settings_text(config_resolve_language(s.draft.language), text); }
std::string fmt(const char *text, ...) {
    char buffer[512];
    va_list args;
    va_start(args, text);
    vsnprintf(buffer, sizeof buffer, tr(text), args);
    va_end(args);
    return buffer;
}
// The menu's colours ([Application] Theme, applied as it is picked): Blue, the original look; Gold, a warm panel
// where rows light up with a gold bar at their left instead of a frame, and tabs that are only their names,
// underlined; and Hunter, after the game's own windows (the item pouch) - a maroon panel with a red and green rule at
// its top and bottom, gold corners, rows split by lines and the focused one filled gold.
struct Theme {
    ImU32 panel, edge, row, row_hover, row_focus, tab, tab_active, accent, accent_bright, text, text_dim, text_off,
        warn, divider, popup;
    bool bar;         // the focused row: lit with a bar at its left (else framed)
    float rounding;   // of the window, the rows and the tabs
    bool game;        // Hunter: the game's window frame (draw_frame), lines between the rows, a filled header
    ImU32 header;     // (game: the header band's colour)
};
const Theme &theme() {
    static const Theme blue = {IM_COL32(6, 10, 17, 250),     IM_COL32(110, 217, 255, 255), IM_COL32(23, 33, 48, 255),
                               IM_COL32(38, 71, 99, 255),    IM_COL32(41, 82, 117, 255),   IM_COL32(15, 23, 36, 255),
                               IM_COL32(46, 102, 143, 255),  IM_COL32(111, 216, 255, 255), IM_COL32(111, 216, 255, 255),
                               IM_COL32(244, 247, 252, 255), IM_COL32(178, 192, 208, 255), IM_COL32(132, 145, 160, 255),
                               IM_COL32(255, 184, 145, 255), IM_COL32(52, 72, 94, 255),    IM_COL32(13, 20, 31, 255),
                               false,                        3.f};
    static const Theme gold = {IM_COL32(34, 25, 19, 248),    IM_COL32(139, 97, 40, 255),   IM_COL32(251, 236, 206, 10),
                               IM_COL32(229, 195, 126, 28),  IM_COL32(213, 162, 79, 64),   IM_COL32(0, 0, 0, 0),
                               IM_COL32(0, 0, 0, 0),         IM_COL32(213, 162, 79, 255),  IM_COL32(247, 226, 162, 255),
                               IM_COL32(242, 216, 170, 255), IM_COL32(175, 150, 128, 255), IM_COL32(124, 107, 90, 255),
                               IM_COL32(210, 106, 80, 255),  IM_COL32(139, 97, 40, 90),    IM_COL32(42, 31, 23, 252),
                               true,                         6.f};
    static const Theme hunter = {IM_COL32(50, 25, 24, 236),    IM_COL32(0, 0, 0, 255),       IM_COL32(0, 0, 0, 0),
                                 IM_COL32(255, 255, 255, 20),  IM_COL32(176, 145, 24, 235),  IM_COL32(0, 0, 0, 0),
                                 IM_COL32(0, 0, 0, 0),         IM_COL32(236, 212, 44, 255),  IM_COL32(255, 232, 84, 255),
                                 IM_COL32(242, 238, 232, 255), IM_COL32(196, 176, 166, 255), IM_COL32(132, 112, 106, 255),
                                 IM_COL32(255, 96, 72, 255),   IM_COL32(96, 88, 88, 255),    IM_COL32(56, 28, 27, 250),
                                 false,                        0.f,                          true,
                                 IM_COL32(108, 46, 46, 255)};
    return s.draft.menu_theme == THEME_BLUE ? blue : s.draft.menu_theme == THEME_HUNTER ? hunter : gold;
}
ImVec4 vec(ImU32 c) { return ImGui::ColorConvertU32ToFloat4(c); }
// The Mods tab: the mods folder's state (modorder.h), which is saved with the rest of the settings
constexpr int PAGES = 9, MODS_PAGE = 5, CHEATS_PAGE = 6, APP_PAGE = 7, ITEMS_PAGE = 8;

struct Items {
    std::string search, notice;
    bool owned_only = false;
    int page = 0;
    uint64_t session = 0;
} items;
struct ScanResult {
    std::vector<std::string> names;  // (the order ModConflict's indexes are in)
    ModScan scan = {};
    std::atomic<bool> done{false};
    ~ScanResult() { modscan_free(&scan); }
};
struct Mods {
    std::vector<ModEntry> draft, saved, boot;
    bool boot_set = false;
    std::shared_ptr<ScanResult> scan;
} mods;
std::string mod_title(const std::string &name) {
    char buffer[512];
    return plat_utf8_path(name.c_str(), buffer, sizeof buffer);
}

bool same_mods(const std::vector<ModEntry> &a, const std::vector<ModEntry> &b) {
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].on != b[i].on || strcmp(a[i].name, b[i].name))
            return false;
    return true;
}
bool mods_dirty() { return !same_mods(mods.draft, mods.saved); }
// The Cheats tab: each cheat on or off (cheats.h), applied while the game runs when the settings are saved
struct Cheats {
    std::vector<char> draft, saved;
} cheat_tab;
bool cheats_dirty() { return cheat_tab.draft != cheat_tab.saved; }
void load_cheats() {
    cheat_tab.draft.assign(cheats_count(), 0);
    for (int i = 0; i < cheats_count(); ++i)
        cheat_tab.draft[i] = cheats_on(i);
    cheat_tab.saved = cheat_tab.draft;
}
bool mods_restart() { return !same_mods(mods.saved, mods.boot); }
void load_mods() {
    ModEntry all[MODS_MAX];
    int n = mods_installed(all, MODS_MAX);
    mods.draft.assign(all, all + n);
    mods.saved = mods.draft;
    if (!mods.boot_set) {
        mods.boot = mods.draft;
        mods.boot_set = true;
    }
    mods.scan.reset();
}
void start_scan() {
    auto result = std::make_shared<ScanResult>();
    for (const auto &m : mods.draft)
        result->names.push_back(m.name);
    std::sort(result->names.begin(), result->names.end(),
              [](const std::string &a, const std::string &b) { return strcasecmp(a.c_str(), b.c_str()) < 0; });
    mods.scan = result;
    std::thread([result]() {
        std::vector<std::array<char, 128>> names;
        for (const auto &n : result->names) {
            names.emplace_back();
            snprintf(names.back().data(), 128, "%s", n.c_str());
        }
        modscan_run(reinterpret_cast<const char(*)[128]>(names.data()), (int)names.size(), &result->scan);
        result->done = true;
    }).detach();
}
int mod_index(const std::string &name) {
    for (int i = 0; i < (int)mods.draft.size(); ++i)
        if (name == mods.draft[i].name)
            return i;
    return -1;
}
bool dirty();
struct GuideLayout {
    ImVec2 offset[4];
    float icon_width[4];
    bool keyboard = false;
    float height = 0;
};
GuideLayout guide_layout(float width) {
    GuideLayout layout;
    layout.keyboard = !overlay_uses_gamepad();
    float f = ImGui::GetFontSize(), x = 0, y = 0;
    const char *labels[] = {"Navigation", "Confirm", "Back", "Save"};
    const int icons[] = {SettingsIcons::Dpad, SettingsIcons::Confirm, SettingsIcons::Back, SettingsIcons::Save};
    for (int i = 0; i < (s.page == ITEMS_PAGE ? 3 : 4); i++) {
        layout.icon_width[i] = layout.keyboard ? SettingsIcons::keyboard_width(f, icons[i]) : f;
        float item_width = layout.icon_width[i] + f * .4f + ImGui::CalcTextSize(tr(labels[i])).x;
        if (x && x + item_width > width) {
            x = 0;
            y += f + ImGui::GetStyle().ItemSpacing.y;
        }
        layout.offset[i] = ImVec2(x, y);
        x += item_width + f;
    }
    layout.height = y + f;
    return layout;
}
void draw_guides(ImGuiWindow *window, const GuideLayout &layout, float top) {
    auto *draw = window->DrawList;
    ImVec2 start(window->InnerRect.Min.x + ImGui::GetStyle().WindowPadding.x, top);
    ImU32 background = ImGui::GetColorU32(ImGuiCol_WindowBg) | IM_COL32_A_MASK;
    draw->AddRectFilled(ImVec2(window->InnerRect.Min.x, top - ImGui::GetStyle().ItemSpacing.y),
                        ImVec2(window->InnerRect.Max.x, top + layout.height), background);
    const int icons[] = {SettingsIcons::Dpad, SettingsIcons::Confirm, SettingsIcons::Back, SettingsIcons::Save};
    const char *labels[] = {"Navigation", "Confirm", "Back", "Save"};
    float f = ImGui::GetFontSize();
    for (int i = 0; i < (s.page == ITEMS_PAGE ? 3 : 4); i++) {
        ImVec2 pos(start.x + layout.offset[i].x, start.y + layout.offset[i].y);
        if (layout.keyboard)
            SettingsIcons::keyboard(draw, pos, f, icons[i]);
        else
            SettingsIcons::draw(draw, pos, f, s.draft.button_icons, icons[i],
                                i == 3 ? 3 : menu_confirm_position(config_live_menu_confirm(), overlay_face_position(0),
                                                      overlay_face_position(1), i == 2));
        draw->AddText(ImVec2(pos.x + layout.icon_width[i] + f * .4f, pos.y), i == 3 && !dirty() ? theme().text_off : ImGui::GetColorU32(ImGuiCol_Text), tr(labels[i]));
    }
}
bool confirmation() {
    return s.view == View::CloseChanges || s.view == View::Exit || s.view == View::Restart ||
           s.view == View::Reset;
}
bool equal(const Config &a, const Config &b) {
#define SAME(f)                                                                                              \
    if (a.f != b.f)                                                                                          \
    return false
    SAME(display_mode);
    SAME(width);
    SAME(height);
    SAME(render_w);
    SAME(render_h);
    SAME(fps);
    SAME(frame_generation);
    SAME(dlss_frames);
    SAME(performance_overlay.enabled);
    SAME(performance_overlay.corner);
    SAME(performance_overlay.transparency);
    SAME(fsr);
    SAME(fsr_upscaler);
    SAME(fsr_quality);
    SAME(fsr_sharpness);
    SAME(fsr_objmotion);
    SAME(fsr_reactive);
    SAME(fsr_animsurf);
    SAME(dlss_nr);
    SAME(nr_intensity);
    SAME(nr_runtime);
    SAME(nr_preset);
    SAME(nr_style);
    SAME(nr_structure);
    SAME(nr_tone);
    SAME(nr_skin);
    SAME(nr_auto_mask);
    SAME(nr_layers);
    SAME(ask_input);
    SAME(menu_chord);
    SAME(share_urgent);
    SAME(share_deviant);
    SAME(lag_compensation);
    SAME(ldn_direct);
    SAME(ldn_autokick);
    SAME(ldn_friend_status);
    SAME(discord);
    SAME(discord_hunter);
    SAME(ldn_ryu_serve);
    SAME(ldn_ryu_serve_port);
    SAME(ldn_room_serve);
    SAME(ldn_room_serve_port);
    SAME(ldn_room_host);
    SAME(ldn_friend_requests);
    SAME(ldn_friend_online_notices);
    SAME(ldn_friend_hub_notices);
    SAME(jit);
    SAME(loading_indicator);
    SAME(vsync);
    SAME(shader_prewarm);
    SAME(draw_distance);
    SAME(aniso);
    SAME(smooth_gradients);
    SAME(fix_kerning);
    SAME(bold_text);
    SAME(compat_mode);
    SAME(aniso);
    SAME(hdr);
    SAME(hdr_peak);
    SAME(hdr_game);
    SAME(hdr_ui);
    SAME(hdr_tonemap);
    SAME(hdr_gamma);
    SAME(hdr_exposure);
    SAME(hdr_highlights);
    SAME(hdr_shadows);
    SAME(hdr_contrast);
    SAME(hdr_saturation);
    SAME(hdr_highlight_saturation);
    SAME(hdr_flare);
    SAME(hdr_bloom);
    SAME(hdr_scene);
    SAME(hdr_format);
    SAME(hdr_analysis);
    SAME(msaa);
    SAME(fxaa);
    SAME(fxaa_mode);
    SAME(face_buttons);
    SAME(ldn_port);
    SAME(sync_small_monsters);
    SAME(bonus_content);
    SAME(village_in_hub);
    SAME(mouse_sensitivity);
    SAME(aspect_ratio);
    SAME(fov);
    SAME(ui_anchor);
    SAME(background_input);
    SAME(combo_window);
    SAME(volume);
    SAME(fix_walk_cycle);
    SAME(stick_deadzone[0]);
    SAME(stick_deadzone[1]);
    SAME(stick_camera_smoothing);
    SAME(title_back_exit);
    SAME(quest_hold_send);
    SAME(backups_on);
    SAME(save_backups);
    SAME(mute_in_background);
    SAME(audio_output);
    SAME(button_icons);
    SAME(menu_theme);
    SAME(language);
    SAME(menu_scale);
    SAME(forge_scale);
    SAME(menu_confirm);
    SAME(confirm_exit);
    SAME(updates);
    SAME(hp.village);
    SAME(hp.quests);
#undef SAME
    if (strcmp(a.ldn_join, b.ldn_join) || strcmp(a.ldn_server, b.ldn_server) || strcmp(a.ldn_key, b.ldn_key) ||
        strcmp(a.chat_key, b.chat_key) || strcmp(a.save_location, b.save_location))
        return false;
    if (strcmp(a.ldn_ryu_servers, b.ldn_ryu_servers) || strcmp(a.ldn_ryu_host, b.ldn_ryu_host) ||
        strcmp(a.ldn_ryu_pass, b.ldn_ryu_pass) || strcmp(a.ldn_room_server, b.ldn_room_server) ||
        strcmp(a.ldn_room_pass, b.ldn_room_pass) || strcmp(a.ldn_room_nick, b.ldn_room_nick) ||
        strcmp(a.audio_device, b.audio_device) || strcmp(a.controller, b.controller) ||
        strcmp(a.pause_key, b.pause_key) || strcmp(a.forge_key, b.forge_key) ||
        strcmp(a.backup_location, b.backup_location))
        return false;
    for (int n = 0; n < 4; ++n)
        if (a.hp.scale[n] != b.hp.scale[n])
            return false;
    for (int i = 0; i < a.hp.quests; ++i) {
        if (a.hp.quest[i].quest != b.hp.quest[i].quest)
            return false;
        for (int n = 0; n < 4; ++n)
            if (a.hp.quest[i].scale[n] != b.hp.quest[i].scale[n])
                return false;
    }
    return true;
}
bool dirty() { return !equal(s.draft, s.saved) || mods_dirty() || cheats_dirty(); }
bool pending_text() {
    // A quantity is submitted only by its explicit Apply action, never by saving host settings.
    if (s.keyboard.item_quantity) return false;
    bool editing = s.view == View::Keyboard;
    for (const auto &o : s.origins)
        editing |= o.view == View::Keyboard;
    return editing && s.keyboard.buffer != s.keyboard.original;
}
std::string quest_id(int index) { return "quest." + std::to_string(s.quest_keys[index]); }
void quest_keys() {
    for (int i = 0; i < s.draft.hp.quests; ++i)
        s.quest_keys[i] = s.next_quest_key++;
}
void focus(const std::string &id) {
    s.focus = id;
    s.focus_request = true;
}
void close_dropdown() {
    if (!s.dropdown.open)
        return;
    s.dropdown.open = false;
    focus(s.dropdown.row);
}
void push(View view, const std::string &first) {
    s.dropdown.open = false;
    auto *root = ImGui::FindWindowByName("Settings##main");
    s.origins.push_back({s.view, s.focus, root ? root->Scroll.y : 0});
    s.view = view;
    focus(first);
    s.error.clear();
    s.restore_scroll = true;
    s.scroll = 0;
    ImGui::ClearActiveID();
}
void pop() {
    s.dropdown.open = false;
    if (s.origins.empty()) {
        s.view = View::Main;
        s.focus.clear();
    } else {
        auto o = s.origins.back();
        s.origins.pop_back();
        s.view = o.view;
        focus(o.focus);
        s.scroll = o.scroll;
    }
    s.restore_scroll = true;
    s.error.clear();
    ImGui::ClearActiveID();
}
void first_page(int page) {
    s.dropdown.open = false;
    s.page = page;
    s.view = View::Main;
    s.origins.clear();
    s.focus.clear();
    s.focus_request = true;
    s.restore_scroll = true;
    s.scroll = 0;
    s.error.clear();
}
void discard() {
    s.draft = s.saved;
    s.aspect_custom = false;
    mods.draft = mods.saved;
    cheat_tab.draft = cheat_tab.saved;
    quest_keys();
    s.error.clear();
    s.saved_notice = false;
}
void ask_back(bool *open) {
    if (s.dropdown.open)
        close_dropdown();
    else if (s.view != View::Main) {
        if (s.view == View::Move) {
            s.move_position = s.move_start;
            s.position_override = true;
        }
        pop();
    } else if (dirty())
        push(View::CloseChanges, "dialog.cancel");
    else
        *open = false;
}
void keyboard(const std::string &title, const std::string &initial, size_t cap,
              std::function<bool(const std::string &, std::string &)> commit) {
    s.keyboard = {title, initial, initial, initial.size(), cap, false, false, std::move(commit)};
    push(View::Keyboard, "key.0");
}
void insert(const std::string &text) {
    if (s.keyboard.select_all) {
        s.keyboard.buffer.clear();
        s.keyboard.cursor = 0;
        s.keyboard.select_all = false;
    }
    if (s.keyboard.buffer.size() + text.size() > s.keyboard.capacity)
        return;
    s.keyboard.buffer.insert(s.keyboard.cursor, text);
    s.keyboard.cursor += text.size();
    s.error.clear();
}
void erase_previous() {
    if (s.keyboard.select_all) {
        s.keyboard.buffer.clear();
        s.keyboard.cursor = 0;
        s.keyboard.select_all = false;
        return;
    }
    if (!s.keyboard.cursor)
        return;
    size_t begin = s.keyboard.cursor - 1;
    while (begin && (static_cast<unsigned char>(s.keyboard.buffer[begin]) & 0xc0) == 0x80)
        --begin;
    s.keyboard.buffer.erase(begin, s.keyboard.cursor - begin);
    s.keyboard.cursor = begin;
    s.error.clear();
}
bool accept_keyboard() {
    if (!s.keyboard.commit(s.keyboard.buffer, s.error))
        return false;
    pop();
    return true;
}
// The row's choices in a dropdown under it; selected: the one it has now (-1: none of them)
void choices(const Row &row, std::vector<std::string> names, int selected, std::function<void(int)> set) {
    int first = std::clamp(selected, 0, (int)names.size() - 1);
    s.dropdown = {true, false, false, row.id, std::move(names), selected, std::move(set), {}};
    focus("choice." + std::to_string(first));
}
// What the settings table (config.c g_settings) says of a setting: does it need a restart, a number's range. ini():
// the key a row is for (its restart mark and its help)
const char *ini(const char *key) { return key; }
bool cold(const char *key) { return key && config_restart_key(key); }
float lo(const char *key) { float a = 0, b = 0; config_range(key, &a, &b); return a; }
float hi(const char *key) { float a = 0, b = 0; config_range(key, &a, &b); return b; }
void keyed(Row &r, const char *key) {
    r.key = key ? key : "";
    r.cold = cold(key);
}
void add_bool(std::vector<Row> &rows, const char *id, const char *name, int *value, const char *key = nullptr) {
    Row r;
    r.id = id;
    r.title = tr(name);
    keyed(r, key);
    r.value = tr(*value ? "On" : "Off");
    r.adjust = [value](int d) { *value = d > 0 ? 1 : 0; };
    r.activate = [value]() { *value = !*value; };
    rows.push_back(std::move(r));
}
void add_choice(std::vector<Row> &rows, const char *id, const char *name, int selected,
                const std::vector<std::string> &names, std::function<void(int)> set, const char *key = nullptr) {
    Row r;
    r.id = id;
    r.title = tr(name);
    r.value = names[std::clamp(selected, 0, (int)names.size() - 1)];
    keyed(r, key);
    r.adjust = [selected, names, set](int d) {
        int count = (int)names.size();
        set(selected < 0 ? (d > 0 ? 0 : count - 1) : (selected + d + count) % count);
    };
    Row copy = r;
    r.menu = true;
    r.activate = [copy, names, selected, set]() { choices(copy, names, selected, set); };
    rows.push_back(std::move(r));
}
void add_number(std::vector<Row> &rows, const std::string &id, const std::string &name,
                std::function<double()> get, std::function<void(double)> set, double low, double high,
                double step, bool integral, const char *key = nullptr,
                std::function<bool(double, std::string &)> check = {}) {
    char text[64];
    snprintf(text, sizeof text, integral ? "%.0f" : "%.2f", get());
    Row r;
    r.id = id;
    r.title = name;
    r.value = text;
    keyed(r, key);
    r.adjust = [get, set, low, high, step, check](int d) {
        double v = std::clamp(get() + d * step, low, high);
        std::string error;
        for (int attempts = 0; attempts <= HP_QUESTS_MAX; ++attempts) {
            if (!check || check(v, error)) {
                set(v);
                break;
            }
            double next = std::clamp(v + d * step, low, high);
            if (next == v)
                break;
            v = next;
        }
    };
    rows.push_back(std::move(r));
}
void number(std::vector<Row> &r, const char *id, const char *name, int *p, int low, int high, int step = 1,
            const char *key = nullptr) {
    add_number(
        r, id, tr(name), [p]() { return (double)*p; }, [p](double v) { *p = (int)v; }, low, high, step, true,
        key);
}
// The largest window the screens can show (the Resolution rows' range): the displays' desktop sizes and fullscreen
// modes (DSR / VSR ones included), at most the file's 16384; 16384 when no display is known
void screen_max(int &w, int &h) {
    static int mw, mh;
    if (!mw) {
        int n = 0;
        SDL_DisplayID *ids = SDL_GetDisplays(&n);
        for (int i = 0; ids && i < n; ++i) {
            if (const SDL_DisplayMode *d = SDL_GetDesktopDisplayMode(ids[i]))
                mw = std::max(mw, d->w), mh = std::max(mh, d->h);
            int m = 0;
            SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes(ids[i], &m);
            for (int k = 0; modes && k < m; ++k)
                mw = std::max(mw, modes[k]->w), mh = std::max(mh, modes[k]->h);
            SDL_free(modes);
        }
        SDL_free(ids);
        if (mw < 320 || mh < 180)
            mw = mh = 16384;
        mw = std::min(mw, 16384), mh = std::min(mh, 16384);
    }
    w = mw, h = mh;
}
void number(std::vector<Row> &r, const std::string &id, const std::string &name, float *p, float low,
            float high, float step, const char *key = nullptr) {
    add_number(
        r, id, name, [p]() { return (double)*p; }, [p](double v) { *p = (float)v; }, low, high, step, false,
        key);
}
// A section's title between the rows (not selectable)
void header(std::vector<Row> &rows, const std::string &id, const std::string &title) {
    Row r;
    r.id = id;
    r.title = title;
    r.header = true;
    r.enabled = false;
    rows.push_back(std::move(r));
}
void action(std::vector<Row> &rows, const std::string &id, const std::string &name, std::function<void()> fn,
            bool enabled = true) {
    Row r;
    r.id = id;
    r.title = name;
    r.action = true;
    r.activate = std::move(fn);
    r.enabled = enabled;
    rows.push_back(std::move(r));
}
// This version's release notes (Application: What's new): update/changelog.txt, which the updater writes when it installs
// a release (updater/updater.c save_changelog), as plain text after the version on its first line. Empty: there are
// none, or they are another version's (a release installed by hand). Read once: only the updater changes the file.
const std::string &changelog() {
    static std::string notes;
    static bool read = false;
    if (!read) {
        read = true;
        size_t n = 0;
        char *data = (char *)SDL_LoadFile("update/changelog.txt", &n);
        if (data) {
            std::string all(data, n);
            SDL_free(data);
            size_t nl = all.find('\n');
            std::string version = all.substr(0, nl);
            if (!version.empty() && version.back() == '\r')
                version.pop_back();
            if (nl != std::string::npos && version == MHGU_VERSION)
                notes = all.substr(nl + 1);
        }
    }
    return notes;
}
// The notes in a box under the view's title, at most room high: it scrolls with the mouse wheel, up / down (the D-pad,
// the left stick, the arrow keys) and Page Up / Page Down. "- " lines are bullets, indented by their leading spaces.
void changelog_box(float room) {
    const std::string &notes = changelog();
    float font = ImGui::GetFontSize();
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, std::max(room, font * 6)));
    if (ImGui::BeginChild("##changelog", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_NoNav)) {
        for (size_t i = 0; i < notes.size();) {
            size_t j = notes.find('\n', i);
            if (j == std::string::npos)
                j = notes.size();
            std::string line = notes.substr(i, j - i);
            i = j + 1;
            size_t lead = line.find_first_not_of(" \t");
            if (lead == std::string::npos) {
                ImGui::Dummy(ImVec2(1, font * .4f));
                continue;
            }
            int spaces = 0;
            for (size_t k = 0; k < lead; ++k)
                spaces += line[k] == '\t' ? 4 : 1;
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (spaces + 2) / 4 * font * 1.5f);
            if (!line.compare(lead, 2, "- ")) {
                ImGui::Bullet();  // (it stays on the line: the text wraps under its own first word)
                ImGui::TextWrapped("%s", line.c_str() + lead + 2);
            } else
                ImGui::TextWrapped("%s", line.c_str() + lead);
        }
        float dy = 0, step = font * 25 * ImGui::GetIO().DeltaTime;
        if (ImGui::IsKeyDown(ImGuiKey_DownArrow) || ImGui::IsKeyDown(ImGuiKey_GamepadDpadDown) ||
            ImGui::IsKeyDown(ImGuiKey_GamepadLStickDown))
            dy += step;
        if (ImGui::IsKeyDown(ImGuiKey_UpArrow) || ImGui::IsKeyDown(ImGuiKey_GamepadDpadUp) ||
            ImGui::IsKeyDown(ImGuiKey_GamepadLStickUp))
            dy -= step;
        if (ImGui::IsKeyPressed(ImGuiKey_PageDown))
            dy += ImGui::GetWindowHeight() * .9f;
        if (ImGui::IsKeyPressed(ImGuiKey_PageUp))
            dy -= ImGui::GetWindowHeight() * .9f;
        if (dy)
            ImGui::SetScrollY(std::clamp(ImGui::GetScrollY() + dy, 0.f, ImGui::GetScrollMaxY()));
    }
    ImGui::EndChild();
}
// A text setting (a char array of the draft, size bytes) typed on the on-screen keyboard; shown: its row's value
void text(std::vector<Row> &rows, const char *id, const char *name, char *field, size_t size, const std::string &shown,
          const char *key) {
    size_t at = (size_t)(field - (char *)&s.draft);
    Row r;
    r.id = id;
    r.title = tr(name);
    r.value = shown;
    keyed(r, key);
    r.activate = [name, at, size]() {
        keyboard(tr(name), (char *)&s.draft + at, size - 1, [at, size](const std::string &typed, std::string &error) {
            Config temp = s.draft;
            SDL_strlcpy((char *)&temp + at, typed.c_str(), size);
            char why[512];
            if (!config_validate(&temp, why, sizeof why)) {
                error = tr(why);
                return false;
            }
            s.draft = temp;
            return true;
        });
    };
    rows.push_back(std::move(r));
}
// The hub server and key being edited, checked on request (runtime/net/ldn.c); the value: the server's last known
// state, from the check or from the game's own searches and hubs
void hub_check(std::vector<Row> &rows) {
    int ms = -1, hubs = -1;
    std::string state;
    switch (ldn_hub_status(s.draft.ldn_server, s.draft.ldn_key, &ms, &hubs)) {
    case HUB_CHECKING: state = tr("Checking..."); break;
    case HUB_OFF: state = tr("Off"); break;
    case HUB_ONLINE:
        state = hubs >= 0 ? fmt("Online, %d ms, %d hub(s)", ms, hubs) : ms >= 0 ? fmt("Online, %d ms", ms) : tr("Online");
        break;
    case HUB_NOT_FOUND: state = tr("Not found"); break;
    case HUB_UNREACHABLE: state = tr("Unreachable"); break;
    case HUB_LOST: state = tr("Connection lost"); break;
    case HUB_NO_ANSWER: state = tr("No answer"); break;
    case HUB_BUSY: state = tr("Busy"); break;
    case HUB_VERSION: state = tr("Other version"); break;
    case HUB_REFUSED: state = tr("Refused"); break;
    default: state = tr("Not checked"); break;
    }
    Row r;
    r.id = "server.check";
    r.title = tr("Check hub server");
    r.help = tr("Asks the hub server above whether it answers, with the matchmaking key above: how long it takes, and how many hubs it lists.");
    r.value = state;
    r.activate = []() { ldn_hub_check(s.draft.ldn_server, s.draft.ldn_key); };
    rows.push_back(std::move(r));
}

void network_friends(std::vector<Row> &rows) {
    header(rows, "invite.header", tr("Session codes"));
    char code[24] = "";
    if (ldn_session_code(code, sizeof code)) {
        action(rows, "invite.copy", tr("Copy session code"), [value = std::string(code)]() {
            SDL_SetClipboardText(value.c_str());
        });
        rows.back().value = code;
    }
    action(rows, "invite.join", tr("Join by code"), []() {
        keyboard(tr("Join by code"), "", 24, [](const std::string &typed, std::string &error) {
            if (ldn_join_code(typed.c_str(), s.draft.ldn_server)) return true;
            error = tr("Enter a valid session code and enable a hub server.");
            return false;
        });
    });

    rows.back().help = tr("Enter a hub's session code. The game joins when you're in town. If that fails, the hub appears first in Join Hub for 10 minutes.");
    char looked_up[24];
    switch (ldn_invite_state(looked_up, sizeof looked_up)) {
    case LDN_INVITE_SEARCHING: rows.back().value = tr("Looking up code"); break;
    case LDN_INVITE_READY: rows.back().value = looked_up; break;
    case LDN_INVITE_NOT_FOUND: rows.back().value = tr("No hub has that code"); break;
    case LDN_INVITE_FAILED: rows.back().value = tr("Could not look up the code"); break;
    case LDN_INVITE_OLD_SERVER: rows.back().value = tr("The hub server is older than this game."); break;
    }

    header(rows, "friends.header", tr("Friends"));
    add_choice(rows, "friends.status", "Your status", s.draft.ldn_friend_status,
               {tr("Online"), tr("Do not disturb"), tr("Appear offline")},
               [](int value) { s.draft.ldn_friend_status = value; }, ini("FriendStatus"));
    add_bool(rows, "friends.requests", tr("Friend requests"), &s.draft.ldn_friend_requests, ini("FriendRequests"));
    add_bool(rows, "friends.online", tr("Friend online notices"), &s.draft.ldn_friend_online_notices, ini("FriendOnlineNotices"));
    add_bool(rows, "friends.hosting", tr("Friend hub notices"), &s.draft.ldn_friend_hub_notices, ini("FriendHubNotices"));
    std::string own_code;
    for (const char *p = code; *p; ++p) if (*p != '-') own_code += *p;
    ldn_my_friend_code(code, sizeof code);
    action(rows, "friends.copy", tr("Copy my friend code"), [value = std::string(code)]() {
        SDL_SetClipboardText(value.c_str());
    });
    rows.back().value = code;
    action(rows, "friends.add", tr("Add a friend"), []() {
        keyboard(tr("Add a friend"), "", 64, [](const std::string &typed, std::string &error) {
            if (const char *why = ldn_friend_add(typed.c_str())) { error = tr(why); return false; }
            return true;
        });
    });

    LdnRequest requests[LDN_FRIENDS_MAX];
    int request_count = ldn_friend_requests(requests, LDN_FRIENDS_MAX);
    for (int i = 0; i < request_count; ++i) {
        std::string id = requests[i].code, name = *requests[i].name ? requests[i].name : requests[i].code;
        action(rows, "friends.accept." + id, fmt("Accept friend request from %s", name.c_str()), [id]() {
            ldn_friend_request_answer(id.c_str(), true);
            focus("friends.add");
        });
        action(rows, "friends.reject." + id, fmt("Decline friend request from %s", name.c_str()), [id]() {
            ldn_friend_request_answer(id.c_str(), false);
            focus("friends.add");
        });
    }

    LdnHunter hunters[LDN_FRIENDS_MAX];
    int hunter_count = ldn_hub_hunters(hunters, LDN_FRIENDS_MAX);
    for (int i = 0; i < hunter_count; ++i) {
        if (hunters[i].state != LDN_HUNTER_ADD) continue;
        std::string id = hunters[i].code, name = *hunters[i].name ? hunters[i].name : hunters[i].code;
        action(rows, "friends.hunter." + id, fmt("Add %s as a friend", name.c_str()), [id]() {
            if (const char *why = ldn_friend_add(id.c_str())) s.error = tr(why);
            focus("friends.add");
        });
    }

    LdnFriend friends[LDN_FRIENDS_MAX];
    int count = ldn_friends(friends, LDN_FRIENDS_MAX, nullptr);
    bool can_invite = ldn_can_invite();
    for (int i = 0; i < count; ++i) {
        const auto &f = friends[i];
        std::string id = f.code, name = *f.name ? f.name : f.code;
        if (*f.hub && SDL_strcasecmp(f.hub, own_code.c_str())) {
            action(rows, "friends.join." + id,
                   fmt(f.invites_us ? "Accept %s's hub invite" : "Join %s's hub", name.c_str()),
                   [join = std::string(f.hub)]() {
                       if (!ldn_join_code(join.c_str(), nullptr)) s.error = tr("Enable a hub server to join by code.");
                   });
        } else if (!*f.hub && can_invite && f.mutual && f.state != LDN_FRIEND_OFFLINE && f.state != LDN_FRIEND_UNKNOWN) {
            action(rows, "friends.invite." + id, fmt("Invite %s to your hub", name.c_str()), [id]() {
                if (const char *why = ldn_friend_invite(id.c_str())) s.error = tr(why);
            });
            if (f.invited) rows.back().value = tr("Invited to your hub");
        }
        action(rows, "friends.remove." + id, fmt("Remove %s", name.c_str()), [id]() {
            ldn_friend_remove(id.c_str());
            focus("friends.add");
        });
        rows.back().value = tr(f.state == LDN_FRIEND_HOSTING ? "Hosting" : f.state == LDN_FRIEND_IN_HUB ? "In a hub" :
                               f.state == LDN_FRIEND_ONLINE ? "Online" : f.state == LDN_FRIEND_BUSY ? "Do not disturb" :
                               f.state == LDN_FRIEND_OFFLINE ? "Offline" : "Unknown");
    }
}
// The key that opens a line of chat; red when the keyboard controls already use it (keymap.h)
void shortcut_row(std::vector<Row> &rows, const char *id, const char *label, const char *key_name,
                  const char *title, char *field, size_t size) {
    Row r;
    r.id = id;
    r.title = tr(label);
    keyed(r, key_name);
    SDL_Scancode key = SDL_GetScancodeFromName(field);
    r.value = key != SDL_SCANCODE_UNKNOWN ? field : tr("None");
    const char *use = key != SDL_SCANCODE_UNKNOWN ? key_in_use((int)key) : nullptr;
    if (key != SDL_SCANCODE_UNKNOWN && key == SDL_GetScancodeFromName(s.draft.forge_key) && field != s.draft.forge_key)
        use = "Forge menu";
    if (key != SDL_SCANCODE_UNKNOWN && key == SDL_GetScancodeFromName(s.draft.pause_key) && field != s.draft.pause_key)
        use = "Pause/Suspend";
    if (use && strcmp(use, label)) {
        r.value += std::string(" (") + tr("in use:") + " " + tr(use) + ")";
        r.warn = true;
    }
    r.activate = [field, size, title]() {
        capture_field = field;
        capture_size = size;
        capture_title = title;
        captured_key = -1;
        push(View::KeyCapture, "capture.cancel");
    };
    rows.push_back(std::move(r));
}
void controller_row(std::vector<Row> &rows) {
    HostPad pads[8];
    int count = host_input_controllers(pads, 8);
    std::vector<std::string> labels{tr("Auto")}, values{"Auto"};
    const char *current = s.draft.controller;
    auto controller_id = [](const std::string &value) {
        size_t first = value.find(' ');
        return first == std::string::npos ? value : value.substr(0, value.find(' ', first + 1));
    };
    int selected = !*current || !SDL_strcasecmp(current, "Auto") ? 0 : -1;
    for (int i = 0; i < count; i++) {
        values.emplace_back(pads[i].value);
        labels.emplace_back(pads[i].label);
        if (controller_id(current) == controller_id(pads[i].value)) selected = i + 1;
    }
    if (selected < 0) {
        selected = (int)values.size();
        values.emplace_back(current);
        labels.push_back(std::string(current) + " (" + tr("not connected") + ")");
    }
    labels.emplace_back(tr("Press a button on it"));
    add_choice(rows, "controller", "Controller", selected, labels, [values](int index) {
        if (index == (int)values.size()) {
            SDL_LockSpinlock(&controller_lock);
            controller_choice[0] = 0;
            SDL_UnlockSpinlock(&controller_lock);
            push(View::PadPick, "padpick.cancel");
        } else {
            SDL_strlcpy(s.draft.controller, values[index].c_str(), sizeof s.draft.controller);
        }
    }, ini("Controller"));
}

void audio_device_row(std::vector<Row> &rows) {
    int count = 0;
    SDL_AudioDeviceID *ids = SDL_GetAudioPlaybackDevices(&count);
    std::vector<std::string> labels{tr("Default")}, values{""};
    const char *current = s.draft.audio_device;
    int selected = !*current || !SDL_strcasecmp(current, "Default") ? 0 : -1;
    for (int i = 0; ids && i < count; i++) {
        const char *name = SDL_GetAudioDeviceName(ids[i]);
        if (!name) continue;
        values.emplace_back(name);
        labels.emplace_back(name);
        if (!strcmp(current, name)) selected = (int)values.size() - 1;
    }
    SDL_free(ids);
    if (selected < 0) {
        selected = (int)values.size();
        values.emplace_back(current);
        labels.push_back(std::string(current) + " (" + tr("not connected") + ")");
    }
    add_choice(rows, "audio.device", "Playback device", selected, labels, [values](int index) {
        SDL_strlcpy(s.draft.audio_device, values[index].c_str(), sizeof s.draft.audio_device);
    }, ini("Device"));
}

void forge_binding_rows(std::vector<Row> &rows) {
    for (int bind = 0; bind < BINDS; bind++) {
        int keys[BIND_KEYS];
        if (!config_mod_keys(bind, keys)) continue;
        char mod[96], player[96];
        config_format_keys(keys, mod, sizeof mod);
        for (int slot = 0; slot < BIND_KEYS; slot++) keys[slot] = config_player_bind(bind, slot);
        config_format_keys(keys, player, sizeof player);
        Row r;
        r.id = std::string("forge.binding.") + forge_bind_name(bind);
        r.title = forge_bind_name(bind);
        r.value = fmt("%s (mod: %s)", player, mod);
        r.warn = true;
        rows.push_back(std::move(r));
    }
}

void reset_section() {
    Config f = config_defaults(), &c = s.draft;
    switch (s.page) {
    case 0:
        s.aspect_custom = false;
        c.display_mode = f.display_mode;
        c.width = f.width;
        c.height = f.height;
        c.render_w = f.render_w;
        c.render_h = f.render_h;
        c.aspect_ratio = f.aspect_ratio;
        c.fov = f.fov;
        c.ui_anchor = f.ui_anchor;
        c.fsr = f.fsr;
        c.fsr_upscaler = f.fsr_upscaler;
        c.frame_generation = f.frame_generation;
        c.dlss_frames = f.dlss_frames;
        c.performance_overlay = f.performance_overlay;
        c.fsr_quality = f.fsr_quality;
        c.fsr_sharpness = f.fsr_sharpness;
        c.fsr_objmotion = f.fsr_objmotion;
        c.fsr_reactive = f.fsr_reactive;
        c.fsr_animsurf = f.fsr_animsurf;
        c.dlss_nr = f.dlss_nr;
        c.nr_intensity = f.nr_intensity;
        c.nr_preset = f.nr_preset;
        c.nr_style = f.nr_style;
        c.nr_structure = f.nr_structure;
        c.nr_tone = f.nr_tone;
        c.nr_skin = f.nr_skin;
        c.nr_auto_mask = f.nr_auto_mask;
        c.nr_layers = f.nr_layers;
        c.fps = f.fps;
        c.vsync = f.vsync;
        c.shader_prewarm = f.shader_prewarm;
        c.loading_indicator = f.loading_indicator;
        c.aniso = f.aniso;
        c.hdr = f.hdr;
        c.hdr_peak = f.hdr_peak;
        c.hdr_game = f.hdr_game;
        c.hdr_ui = f.hdr_ui;
        c.hdr_tonemap = f.hdr_tonemap;
        c.hdr_gamma = f.hdr_gamma;
        c.hdr_exposure = f.hdr_exposure;
        c.hdr_highlights = f.hdr_highlights;
        c.hdr_shadows = f.hdr_shadows;
        c.hdr_contrast = f.hdr_contrast;
        c.hdr_saturation = f.hdr_saturation;
        c.hdr_highlight_saturation = f.hdr_highlight_saturation;
        c.hdr_flare = f.hdr_flare;
        c.hdr_bloom = f.hdr_bloom;
        c.hdr_scene = f.hdr_scene;
        c.hdr_format = f.hdr_format;
        c.hdr_analysis = f.hdr_analysis;
        c.draw_distance = f.draw_distance;
        c.smooth_gradients = f.smooth_gradients;
        c.fix_kerning = f.fix_kerning;
        c.fix_walk_cycle = f.fix_walk_cycle;
        c.bold_text = f.bold_text;
        c.compat_mode = f.compat_mode;
        c.msaa = f.msaa;
        c.fxaa = f.fxaa;
        c.fxaa_mode = f.fxaa_mode;
        break;
    case 1:
        c.volume = f.volume;
        c.mute_in_background = f.mute_in_background;
        c.audio_output = f.audio_output;
        SDL_strlcpy(c.audio_device, f.audio_device, sizeof c.audio_device);
        break;
    case 2:
        c.face_buttons = f.face_buttons;
        c.menu_confirm = f.menu_confirm;
        c.button_icons = f.button_icons;
        c.background_input = f.background_input;
        c.combo_window = f.combo_window;
        c.menu_chord = f.menu_chord;
        c.mouse_sensitivity = f.mouse_sensitivity;
        SDL_strlcpy(c.chat_key, f.chat_key, sizeof c.chat_key);
        SDL_strlcpy(c.pause_key, f.pause_key, sizeof c.pause_key);
        SDL_strlcpy(c.forge_key, f.forge_key, sizeof c.forge_key);
        SDL_strlcpy(c.controller, f.controller, sizeof c.controller);
        c.stick_deadzone[0] = f.stick_deadzone[0];
        c.stick_deadzone[1] = f.stick_deadzone[1];
        c.stick_camera_smoothing = f.stick_camera_smoothing;
        c.title_back_exit = f.title_back_exit;
        c.quest_hold_send = f.quest_hold_send;
        break;
    case 3:
        c.ldn_port = f.ldn_port;
        SDL_strlcpy(c.ldn_join, f.ldn_join, sizeof c.ldn_join);
        SDL_strlcpy(c.ldn_server, f.ldn_server, sizeof c.ldn_server);
        SDL_strlcpy(c.ldn_key, f.ldn_key, sizeof c.ldn_key);
        c.sync_small_monsters = f.sync_small_monsters;
        c.share_urgent = f.share_urgent;
        c.share_deviant = f.share_deviant;
        c.lag_compensation = f.lag_compensation;
        c.ldn_direct = f.ldn_direct;
        c.ldn_autokick = f.ldn_autokick;
        c.ldn_friend_status = f.ldn_friend_status;
        c.discord = f.discord;
        c.discord_hunter = f.discord_hunter;
        c.ldn_ryu_serve = f.ldn_ryu_serve;
        c.ldn_ryu_serve_port = f.ldn_ryu_serve_port;
        c.ldn_room_serve = f.ldn_room_serve;
        c.ldn_room_serve_port = f.ldn_room_serve_port;
        c.ldn_room_host = f.ldn_room_host;
        SDL_strlcpy(c.ldn_ryu_servers, f.ldn_ryu_servers, sizeof c.ldn_ryu_servers);
        SDL_strlcpy(c.ldn_ryu_host, f.ldn_ryu_host, sizeof c.ldn_ryu_host);
        SDL_strlcpy(c.ldn_ryu_pass, f.ldn_ryu_pass, sizeof c.ldn_ryu_pass);
        SDL_strlcpy(c.ldn_room_server, f.ldn_room_server, sizeof c.ldn_room_server);
        SDL_strlcpy(c.ldn_room_pass, f.ldn_room_pass, sizeof c.ldn_room_pass);
        SDL_strlcpy(c.ldn_room_nick, f.ldn_room_nick, sizeof c.ldn_room_nick);
        c.ldn_friend_requests = f.ldn_friend_requests;
        c.ldn_friend_online_notices = f.ldn_friend_online_notices;
        c.ldn_friend_hub_notices = f.ldn_friend_hub_notices;
        c.village_in_hub = f.village_in_hub;
        break;
    case 4:
        c.hp = f.hp;
        c.jit = f.jit;
        quest_keys();
        break;
    case MODS_PAGE:
        for (auto &m : mods.draft)
            m.on = m.name[0] != '_';
        std::sort(mods.draft.begin(), mods.draft.end(),
                  [](const ModEntry &a, const ModEntry &b) { return strcasecmp(a.name, b.name) < 0; });
        c.forge_scale = f.forge_scale;
        break;
    case CHEATS_PAGE:
        for (int i = 0; i < (int)cheat_tab.draft.size(); ++i)
            cheat_tab.draft[i] = 1;
        break;
    case APP_PAGE:
        c.backups_on = f.backups_on;
        c.save_backups = f.save_backups;
        SDL_strlcpy(c.backup_location, f.backup_location, sizeof c.backup_location);
        c.language = f.language;
        c.menu_theme = f.menu_theme;
        c.menu_scale = f.menu_scale;
        c.confirm_exit = f.confirm_exit;
        c.updates = f.updates;
        SDL_strlcpy(c.save_location, f.save_location, sizeof c.save_location);
        c.bonus_content = f.bonus_content;
        break;
    }
    pop();
}
// Suggested order: the mods that replace each other's files keep their places among the mods that are on, with the
// ones that change the most files first and the small tweaks last, so a tweak wins over an overhaul.
std::vector<ModEntry> suggested_mods() {
    std::vector<ModEntry> order = mods.draft;
    auto result = mods.scan;
    if (!result || !result->done)
        return order;
    std::vector<int> slots;
    std::vector<std::string> involved;
    for (int i = 0; i < (int)order.size(); ++i) {
        if (!order[i].on)
            continue;
        for (int k = 0; k < result->scan.nconflicts; ++k) {
            const ModConflict &c = result->scan.conflicts[k];
            if (!c.replaced)
                continue;
            const std::string &a = result->names[c.a], &b = result->names[c.b];
            int ia = mod_index(a), ib = mod_index(b);
            if (ia >= 0 && ib >= 0 && mods.draft[ia].on && mods.draft[ib].on && (order[i].name == a || order[i].name == b)) {
                slots.push_back(i);
                involved.push_back(order[i].name);
                break;
            }
        }
    }
    auto files = [&](const std::string &name) {
        auto at = std::find(result->names.begin(), result->names.end(), name);
        return at == result->names.end() ? 0 : result->scan.files[at - result->names.begin()];
    };
    std::stable_sort(involved.begin(), involved.end(),
                     [&](const std::string &a, const std::string &b) { return files(a) > files(b); });
    for (size_t k = 0; k < slots.size(); ++k)
        snprintf(order[slots[k]].name, sizeof order[slots[k]].name, "%s", involved[k].c_str());
    return order;
}
// One row per pair of mods that are on and change the same file or archive entry; selecting it picks the one used
void conflict_rows(std::vector<Row> &r) {
    auto result = mods.scan;
    if (!result || !result->done)
        return;
    for (int k = 0; k < result->scan.nconflicts; ++k) {
        const ModConflict &c = result->scan.conflicts[k];
        if (!c.replaced)  // (archives whose changes are combined are not a problem)
            continue;
        int ia = mod_index(result->names[c.a]), ib = mod_index(result->names[c.b]);
        if (ia < 0 || ib < 0 || !mods.draft[ia].on || !mods.draft[ib].on)
            continue;
        if (ia > ib)
            std::swap(ia, ib);
        std::string a = mods.draft[ia].name, b = mods.draft[ib].name;
        std::string first = mod_title(a), second = mod_title(b);
        std::string text = fmt("%s and %s both change %d file(s); %s is used", first.c_str(), second.c_str(), c.replaced,
                               second.c_str());
        action(r, "mods.conflict." + std::to_string(k), text, []() {});
        {  // select it to choose which of the two is used: that one moves below the other
            Row &row = r.back();
            Row copy = row;
            copy.title = tr("Which mod is used?");
            row.menu = true;
            row.activate = [copy, a, b, first, second]() {
                choices(copy, {fmt("Use %s", first.c_str()), fmt("Use %s", second.c_str())}, 1, [a, b](int v) {
                    int ia = mod_index(a), ib = mod_index(b), win = v ? ib : ia, lose = v ? ia : ib;
                    if (ia < 0 || ib < 0 || win > lose)
                        return;
                    ModEntry moved = mods.draft[win];
                    mods.draft.erase(mods.draft.begin() + win);
                    mods.draft.insert(mods.draft.begin() + lose, moved);  // (the loser is now one place earlier)
                    s.saved_notice = false;
                });
            };
        }
    }
}
void cheat_rows(std::vector<Row> &r) {
    if (cheat_tab.draft.empty())
        action(r, "cheats.none", tr("No cheats found in the cheats folder"), []() {});
    for (int i = 0; i < (int)cheat_tab.draft.size(); ++i) {
        Row row;
        row.id = "cheat." + std::to_string(i);
        row.title = cheats_name(i);
        row.help = cheats_file(i);
        if (cheats_master(i)) {
            row.value = tr("Always on");
            row.enabled = false;
        } else {
            row.value = tr(cheat_tab.draft[i] ? "On" : "Off");
            row.adjust = [i](int d) {
                cheat_tab.draft[i] = d > 0;
                s.saved_notice = false;
            };
            row.activate = [i]() {
                cheat_tab.draft[i] = !cheat_tab.draft[i];
                s.saved_notice = false;
            };
        }
        r.push_back(std::move(row));
    }
}
void mods_rows(std::vector<Row> &r) {
    const char *plugin;
    bool available = forge_plugin_titles(&plugin, 1) > 0 || forge_plugins_have(FORGE_IMGUI_RENDER);
    action(r, "mods.forge", tr("Open Forge menu"), []() { forge_requested = true; }, available);
    r.back().help = tr("Open Forge plugin settings. Press Start and Back to return.");
    if (!mods.scan)
        start_scan();
    auto result = mods.scan;  // (the scan thread fills it; `done` says when)
    if (mods.draft.empty())
        action(r, "mods.none", tr("No mods found in the mods folder"), []() {});
    for (int i = 0; i < (int)mods.draft.size(); ++i) {
        std::string name = mods.draft[i].name;
        bool on = mods.draft[i].on, clash = false;
        if (on && result->done)
            for (int k = 0; k < result->scan.nconflicts && !clash; ++k) {
                const ModConflict &c = result->scan.conflicts[k];
                if (!c.replaced || (result->names[c.a] != name && result->names[c.b] != name))
                    continue;
                int other = mod_index(result->names[result->names[c.a] == name ? c.b : c.a]);
                clash = other >= 0 && mods.draft[other].on;
            }
        Row row;
        row.id = "mod." + name;
        row.title = mod_title(name);
        row.value = std::string(tr(on ? "On" : "Off")) + (clash ? " !" : "");
        row.cold = true;
        auto set_on = [name](bool v) {
            int at = mod_index(name);
            if (at >= 0 && mods.draft[at].on != v) {
                mods.draft[at].on = v;
                s.saved_notice = false;
            }
        };
        row.adjust = [set_on](int d) { set_on(d > 0); };
        Row copy = row;
        row.menu = true;
        row.activate = [copy, name, on, set_on]() {
            auto move = [name](int d) {
                int at = mod_index(name), to = at + d;
                if (at >= 0 && to >= 0 && to < (int)mods.draft.size()) {
                    std::swap(mods.draft[at], mods.draft[to]);
                    s.saved_notice = false;
                }
            };
            choices(copy, {tr(on ? "Turn off" : "Turn on"), tr("Move up"), tr("Move down")}, -1,
                    [set_on, move, on](int v) {
                        if (v == 0)
                            set_on(!on);
                        else
                            move(v == 1 ? -1 : 1);
                    });
        };
        r.push_back(std::move(row));
    }
    if (!result->done) {
        action(r, "mods.scanning", tr("Checking for conflicts..."), []() {});
    } else {
        std::vector<Row> found;
        conflict_rows(found);
        if (found.empty())
            action(r, "mods.clear", tr("No conflicts found"), []() {});
        else {
            action(r, "mods.conflicts", fmt("Mods change the same files (%d): select to review", (int)found.size()),
                   []() { push(View::Conflicts, ""); });
            r.back().value = "!";
        }
    }
    auto order = suggested_mods();
    action(
        r, "mods.suggest", tr("Apply suggested order"),
        [order]() {
            mods.draft = order;
            s.saved_notice = false;
        },
        !same_mods(order, mods.draft));
    action(r, "mods.rescan", tr("Rescan mods"), []() {
        std::vector<ModEntry> now(MODS_MAX);
        int n = mods_installed(now.data(), MODS_MAX);
        // new folders join the end (on), gone ones leave; the order and the switches of the rest stay
        std::vector<ModEntry> next;
        for (const auto &m : mods.draft)
            for (int i = 0; i < n; ++i)
                if (!strcmp(now[i].name, m.name)) {
                    next.push_back(m);
                    break;
                }
        mods.draft = next;
        for (int i = 0; i < n; ++i)
            if (mod_index(now[i].name) < 0) {
                now[i].on = true;  // (as at start: a mod added later loads)
                mods.draft.push_back(now[i]);
            }
        mods.scan.reset();
    });
    number(r, "mods.forge.scale", "Forge menu scale (%)", &s.draft.forge_scale, (int)lo("ForgeMenuScale"), (int)hi("ForgeMenuScale"), 10, ini("ForgeMenuScale"));
}
void antialiasing_rows(std::vector<Row> &r) {
    enum Method { Off, Fxaa, Msaa, MsaaFxaa, Fsr3, Fsr4, Dlss, Xess };
    Config &c = s.draft;
    bool nr = !c.hdr && c.dlss_nr && config_neural_gpu_supported();
    bool fg = !c.hdr && (c.frame_generation == FG_FSR || (c.frame_generation == FG_DLSS && config_dlss_fg_supported()));
    bool allow_msaa = !nr && !fg;
    bool msaa = c.msaa > 1 && allow_msaa;
    bool temporal = !c.hdr && c.fsr;
    int current = temporal ? Fsr3 + c.fsr_upscaler : msaa ? (c.fxaa ? MsaaFxaa : Msaa) : c.fxaa ? Fxaa : Off;
    std::vector<int> methods = {Off, Fxaa};
    std::vector<std::string> names = {tr("Off"), "FXAA"};
    if (allow_msaa) {
        methods.insert(methods.end(), {Msaa, MsaaFxaa});
        names.insert(names.end(), {"MSAA", tr("MSAA + FXAA")});
    }
    bool dlss = !c.hdr && config_dlss_sr_supported();
    if (!c.hdr) {
        methods.insert(methods.end(), {Fsr3, Fsr4});
        names.insert(names.end(), {"FSR 3.1", "FSR 4"});
        if (dlss) {
            methods.push_back(Dlss);
            names.emplace_back("DLSS SR / DLAA");
        }
        methods.push_back(Xess);
        names.emplace_back(tr("XeSS SR"));
    }
    auto choice = std::find(methods.begin(), methods.end(), current);
    int selected = choice != methods.end() ? (int)(choice - methods.begin()) : -1;
    add_choice(r, "aa.method", "Anti-aliasing / upscaling", selected, names, [methods](int v) {
        Config &c = s.draft;
        int method = methods[v];
        if (!c.hdr) c.fsr = method >= Fsr3;
        if (method >= Fsr3) {
            c.fsr_upscaler = method - Fsr3;
        } else {
            c.fxaa = method == Fxaa || method == MsaaFxaa;
            c.msaa = method == Msaa || method == MsaaFxaa ? (c.msaa > 1 ? c.msaa : 4) : 1;
        }
    });
    r.back().help = tr("Choose anti-aliasing or temporal upscaling. MSAA is unavailable with neural rendering or frame generation.");
    if (c.hdr) {
        r.back().help = tr("HDR pauses temporal upscaling, neural rendering and frame generation. Their settings are kept.");
    } else if (!dlss) {
        r.back().help += std::string("\n") + tr("DLSS SR / DLAA is unavailable on this system.");
        if (current == Dlss) {
            r.back().value = tr("Unavailable");
            r.back().warn = true;
        }
    }
    const char *fallback = config_graphics_reason();
    if (temporal && c.fsr_upscaler == FSR_UP_4 && fallback &&
        !strcmp(config_graphics_status(false), "FSR 3.1")) {
        r.back().value = tr("FSR 4 (FSR 3.1 in use)");
        r.back().help = tr(fallback);
        r.back().warn = true;
    }
    if (msaa && !temporal)
        add_choice(r, "msaa", "MSAA samples", c.msaa == 8 ? 2 : c.msaa == 4 ? 1 : 0,
                   {"2x", "4x", "8x"}, [](int v) { s.draft.msaa = 2 << v; }, ini("MSAA"));
    if (c.fxaa && !temporal)
        add_choice(r, "fxaamode", "FXAA mode", c.fxaa_mode, {tr("Original"), "3.11"},
                   [](int v) { s.draft.fxaa_mode = v; }, ini("FXAAMode"));
    if (temporal && (dlss || current != Dlss)) {
        if (c.fsr_upscaler == FSR_UP_DLSS)
            add_choice(r, "fsr.quality", "Upscaling quality", FSR_ULTRA_PERFORMANCE - c.fsr_quality,
                       {tr("Ultra performance"), tr("Performance"), tr("Balanced"), tr("Quality"), "DLAA"},
                       [](int v) { s.draft.fsr_quality = FSR_ULTRA_PERFORMANCE - v; }, ini("UpscaleQuality"));
        else {
            add_choice(r, "fsr.quality", "Upscaling quality", c.fsr_quality,
                       {tr("Native AA"), tr("Quality"), tr("Balanced"), tr("Performance"), tr("Ultra performance")},
                       [](int v) { s.draft.fsr_quality = v; }, ini("UpscaleQuality"));
            if (c.fsr_upscaler != FSR_UP_XESS) {
                number(r, "fsr.sharpness", tr("Sharpness"), &c.fsr_sharpness, lo("Sharpness"), hi("Sharpness"), .05f, ini("Sharpness"));
                number(r, "fsr.reactive", tr("Reactive mask"), &c.fsr_reactive, lo("Reactive"), hi("Reactive"), .05f, ini("Reactive"));
            }
        }
        add_bool(r, "fsr.surfaces", "Animated surfaces", &c.fsr_animsurf, ini("AnimSurf"));
    }
    if ((c.fsr && (dlss || current != Dlss)) || nr || fg)
        add_bool(r, "fsr.motion", "Object motion", &c.fsr_objmotion, ini("ObjectMotion"));
}
void aspect_rows(std::vector<Row> &r) {
    static constexpr float ratios[] = {0, 16.f / 10, 16.f / 9, 21.f / 9, 64.f / 27,
                                       43.f / 18, 24.f / 10, 32.f / 10, 32.f / 9};
    constexpr int custom = (int)std::size(ratios);
    Config &c = s.draft;
    int selected = custom;
    if (!s.aspect_custom || !c.aspect_ratio)
        for (int i = 0; i < custom; i++)
            if (fabsf(c.aspect_ratio - ratios[i]) < .0001f) { selected = i; break; }
    add_choice(r, "aspect.auto", "Aspect ratio", selected,
               {tr("Auto"), "16:10", "16:9", "21:9", tr("64:27 (2560x1080)"),
                tr("43:18 (3440x1440)"), tr("24:10 (3840x1600)"), "32:10", "32:9", tr("Custom")},
               [](int v) {
                   s.aspect_custom = v == custom;
                   if (v != custom) s.draft.aspect_ratio = ratios[v];
                   else if (!s.draft.aspect_ratio)
                       s.draft.aspect_ratio = s.draft.width && s.draft.height ?
                           (float)s.draft.width / s.draft.height : g_render_aspect;
               }, ini("AspectRatio"));
    r.back().help = tr("Auto follows the selected screen resolution. Resolution-labelled presets use the exact pixel ratio. Save applies immediately.");
    if (selected == custom) {
        s.aspect_custom = true;
        number(r, "aspect", tr("Custom aspect ratio"), &c.aspect_ratio, lo("AspectRatio"), hi("AspectRatio"), .05f, ini("AspectRatio"));
    }
}
std::string item_box_summary(const ItemBoxSnapshot *box) {
    unsigned total = 0;
    for (unsigned quantity : box->totals) total += quantity;
    unsigned free_slots = box->capacity - box->used_slots;
    unsigned empty_room = free_slots * 99;
    unsigned stack_room = box->used_slots * 99 - total;
    return fmt("Character %d: %s", box->slot + 1, box->character) + "\n" +
        fmt("Slots: %u / %u used; %u free", box->used_slots, box->capacity, free_slots) + "\n" +
        fmt("Items: %u / %u; room for %u more", total, box->capacity * 99, empty_room + stack_room) + "\n" +
        fmt("Room: %u in empty slots + %u in existing stacks of matching items", empty_room, stack_room);
}
void item_rows(std::vector<Row> &r) {
    const ItemBoxSnapshot *box = item_box_snapshot();
    if (!box->ready) {
        action(r, "items.unavailable", tr(box->reason), []() {}, false);
        return;
    }
    Row search;
    search.id = "items.search";
    search.title = tr("Search items");
    search.value = items.search.empty() ? tr("All items") : items.search;
    search.help = tr("Search the game's item names or an item ID. Items you do not own show zero.");
    search.activate = []() {
        keyboard(tr("Search items"), items.search, 160, [](const std::string &value, std::string &) {
            items.search = value;
            items.page = 0;
            return true;
        });
        s.keyboard.plain_input = s.keyboard.input_focus = true;
    };
    r.push_back(std::move(search));
    Row owned;
    owned.id = "items.owned";
    owned.title = tr("Only owned items");
    owned.value = tr(items.owned_only ? "On" : "Off");
    owned.activate = []() { items.owned_only = !items.owned_only; items.page = 0; };
    owned.adjust = [](int d) { items.owned_only = d > 0; items.page = 0; };
    r.push_back(std::move(owned));
    std::vector<unsigned> matches;
    for (unsigned id = 1; id < box->catalog_count && id < ITEM_BOX_ITEM_COUNT; ++id) {
        const ItemBoxEntry &entry = box->catalog[id];
        if ((!entry.addable && !box->totals[id]) || (items.owned_only && !box->totals[id])) continue;
        const std::string number = std::to_string(id);
        if (!items.search.empty() && !SDL_strcasestr(entry.name, items.search.c_str()) &&
            number != items.search) continue;
        matches.push_back(id);
    }
    constexpr int per_page = 100;
    int pages = std::max(1, ((int)matches.size() + per_page - 1) / per_page);
    items.page = std::clamp(items.page, 0, pages - 1);
    if (pages > 1) {
        Row page;
        page.id = "items.page";
        page.title = tr("Results page");
        page.value = fmt("%d / %d", items.page + 1, pages);
        page.adjust = [pages](int d) { items.page = std::clamp(items.page + d, 0, pages - 1); };
        page.activate = [pages]() { items.page = (items.page + 1) % pages; };
        r.push_back(std::move(page));
    }
    if (matches.empty()) action(r, "items.empty", tr("No matching items"), []() {}, false);
    const int last = std::min((int)matches.size(), (items.page + 1) * per_page);
    for (int i = items.page * per_page; i < last; ++i) {
        unsigned id = matches[i];
        const ItemBoxEntry &entry = box->catalog[id];
        Row row;
        row.id = "item." + std::to_string(id);
        row.title = entry.name;
        row.value = std::to_string(box->totals[id]);
        row.help = std::string(entry.description) + "\n" + tr("Select to enter the total quantity. Applying changes the current game immediately.");
        row.enabled = entry.addable;
        row.activate = [id]() {
            const ItemBoxSnapshot *current = item_box_snapshot();
            if (!current->ready || id >= current->catalog_count || !current->catalog[id].addable) return;
            uint64_t session = current->session, revision = current->revision;
            unsigned capacity = current->capacity;
            uint32_t original = current->totals[id];
            keyboard(fmt("Total quantity: %s", current->catalog[id].name), std::to_string(original), 32,
                     [id, session, revision, capacity, original](const std::string &value, std::string &error) {
                uint32_t total;
                if (const char *why = item_box_quantity(value.c_str(), original, capacity, &total)) {
                    error = tr(why);
                    return false;
                }
                ItemBoxChange change = {(uint16_t)id, (uint32_t)total};
                char why[256];
                if (!item_box_apply(session, revision, &change, 1, why, sizeof why)) {
                    error = tr(why);
                    return false;
                }
                items.notice = "Quantity applied. Save in the game to keep this change.";
                return true;
            });
            s.keyboard.item_quantity = true;
            s.keyboard.plain_input = s.keyboard.input_focus = true;
            s.keyboard.select_all = true;
            items.notice.clear();
        };
        r.push_back(std::move(row));
    }
}
std::vector<Row> main_rows() {
    std::vector<Row> r;
    Config &c = s.draft;
    if (s.page == ITEMS_PAGE) {
        item_rows(r);
        return r;
    }
    switch (s.page) {
    case 0: {
        add_choice(
            r, "display.mode", "Window mode", c.display_mode,
            {tr("Windowed"), tr("Fullscreen"), tr("Borderless")}, [](int v) { c.display_mode = v; }, ini("Mode"));
        add_choice(
            r, "display.auto", "Screen resolution", !c.width ? 0 : 1, {tr("Desktop"), tr("Custom")},
            [](int v) {
                s.draft.width = v ? 1920 : 0;
                s.draft.height = v ? 1080 : 0;
            },
            ini("Resolution"));
        if (c.width) {
            int sw, sh;
            screen_max(sw, sh);
            number(r, "display.width", "Width", &c.width, 320, sw, 80, ini("Resolution"));
            number(r, "display.height", "Height", &c.height, 180, sh, 45, ini("Resolution"));
        }
        add_choice(
            r, "render.auto", "Render resolution", !c.render_w ? 0 : 1, {tr("Auto"), tr("Custom")},
            [](int v) {
                s.draft.render_w = v ? 1920 : 0;
                s.draft.render_h = v ? 1080 : 0;
            },
            ini("RenderResolution"));
        if (c.render_w) {
            number(r, "render.width", "Width", &c.render_w, 320, 16384, 80, ini("RenderResolution"));
            number(r, "render.height", "Height", &c.render_h, 180, 16384, 45, ini("RenderResolution"));
        }
        aspect_rows(r);
        number(r, "fov", tr("Field of view"), &c.fov, lo("FOV"), hi("FOV"), .05f, ini("FOV"));
        add_choice(
            r, "anchor", "HUD anchor", c.ui_anchor - 1, {"16:9", "21:9", "32:9", tr("Edges")},
            [](int v) { c.ui_anchor = v + 1; }, ini("UIAnchor"));
        number(r, "fps", "Frame rate limit", &c.fps, (int)lo("FPS"), (int)hi("FPS"), 1, ini("FPS"));
        r.back().help = tr("Limits real game frames before frame generation.");
        {  // left / right: one frame per second more or less; Confirm: the common ones
            static const int presets[] = {30, 60, 90, 120, 150, 240};
            r.back().menu = true;
            Row copy = r.back();
            r.back().activate = [copy]() {
                std::vector<std::string> names;
                int now = -1;
                for (int i = 0; i < (int)std::size(presets); i++) {
                    names.push_back(std::to_string(presets[i]));
                    if (presets[i] <= s.draft.fps)
                        now = presets[i] == s.draft.fps ? i : -1 - i;  // (not one of them: start at the one below)
                }
                choices(copy, names, now, [](int v) { s.draft.fps = presets[v]; });
                if (now < -1)
                    focus("choice." + std::to_string(-1 - now));
            };
        }
        add_choice(r, "vsync", "VSync", c.vsync, {tr("Off"), tr("Low latency"), tr("Smooth")},
                   [](int v) { c.vsync = v; }, ini("VSync"));
        add_bool(r, "prewarm", "Shader prewarm", &c.shader_prewarm, ini("ShaderPrewarm"));
        add_bool(r, "loading", tr("Loading indicator"), &c.loading_indicator, ini("LoadingIndicator"));
        antialiasing_rows(r);
        int af = c.aniso == 16 ? 4 : c.aniso == 8 ? 3 : c.aniso == 4 ? 2 : c.aniso == 2 ? 1 : 0;
        add_choice(r, "aniso", "Anisotropic filtering", af, {tr("Off"), "2x", "4x", "8x", "16x"},
                   [](int v) { s.draft.aniso = 1 << v; }, ini("AnisotropicFiltering"));
        r.back().help = tr("Keeps textures sharp at slanted viewing angles in 3D.");
        const size_t fg_mode_row = r.size();
        bool dlss_fg = config_dlss_fg_supported();
        std::vector<std::string> fg_modes = {tr("Off"), "FSR"};
        if (dlss_fg) fg_modes.emplace_back("DLSS");
        bool unavailable_dlss_fg = c.frame_generation == FG_DLSS && !dlss_fg;
        add_choice(r, "fg.mode", "Frame generation (restart game)", unavailable_dlss_fg ? -1 : c.frame_generation, fg_modes,
                   [](int v) { s.draft.frame_generation = v; }, ini("FrameGeneration"));
        if (!dlss_fg) r.back().help = tr("DLSS frame generation is unavailable on this system.");
        if (unavailable_dlss_fg) {
            r.back().value = tr("Unavailable");
            r.back().warn = true;
        }
        if (c.hdr) {
            r.back().enabled = false;
            r.back().warn = false;
            r.back().value = tr("Off (HDR)");
            r.back().help = tr("HDR pauses temporal upscaling, neural rendering and frame generation. Their settings are kept.");
        } else if (c.frame_generation) {
            int status, max_multiplier, render_fps, display_fps;
            config_fg_status(&status, &max_multiplier, &render_fps, &display_fps);
            if (c.frame_generation == FG_DLSS && dlss_fg) {
                std::vector<std::string> ratios;
                for (int n = 2; n <= std::max(2, max_multiplier); n++) ratios.push_back(std::to_string(n) + "x");
                add_choice(r, "fg.multiplier", "DLSS frame generation multiplier (restart game)",
                           std::clamp(c.dlss_frames - 1, 0, (int)ratios.size() - 1), ratios,
                           [](int v) { s.draft.dlss_frames = v + 1; }, ini("DLSSGeneratedFrames"));
            }
            if (render_fps > 0) {
                Row rates;
                rates.id = "fg.rates";
                rates.title = tr("Rendered / displayed FPS");
                rates.value = std::to_string(render_fps) + " / " + (display_fps < 0 ? "--" : std::to_string(display_fps));
                rates.enabled = false;
                r.push_back(std::move(rates));
            }
            if (status == FG_STATUS_HDR) r[fg_mode_row].value = tr("Off (HDR)");
            if (status == FG_STATUS_UNAVAILABLE && !unavailable_dlss_fg) {
                r[fg_mode_row].warn = true;
                r[fg_mode_row].help = tr("Frame generation unavailable. See log.txt.");
            }
        }
        add_bool(r, "performance.overlay", "Performance overlay", &c.performance_overlay.enabled, ini("PerformanceOverlay"));
        if (c.performance_overlay.enabled) {
            add_choice(r, "performance.position", "Overlay position", c.performance_overlay.corner,
                       {tr("Top left"), tr("Top right"), tr("Bottom left"), tr("Bottom right")},
                       [](int v) { s.draft.performance_overlay.corner = v; }, ini("PerformanceOverlayPosition"));
            number(r, "performance.transparency", "Background transparency (%)", &c.performance_overlay.transparency,
                   0, 100, 5, ini("PerformanceOverlayTransparency"));
        }
        number(r, "drawdist", tr("Draw distance"), &c.draw_distance, lo("DrawDistance"), hi("DrawDistance"), .25f,
               ini("DrawDistance"));
        if (c.draw_distance == 0)
            r.back().value = tr("No limit");
        add_bool(r, "smooth", "Smooth gradients", &c.smooth_gradients, ini("SmoothGradients"));
        add_bool(r, "nr", "DLSS 5 Neural Rendering", &c.dlss_nr, ini("NeuralRendering"));
        const bool nr_supported = config_neural_gpu_supported();
        if (c.hdr) {
            r.back().enabled = false;
            r.back().value = tr("Off (HDR)");
            r.back().help = tr("HDR pauses temporal upscaling, neural rendering and frame generation. Their settings are kept.");
        } else if (!nr_supported) {
            r.back().enabled = false;
            r.back().value = tr("GPU unsupported");
            r.back().warn = true;
        } else {
            add_choice(r, "nr.preset", "NR model (restart game)", c.nr_preset - NR_PRESET_A,
                       {tr("Model A"), tr("Model B")}, [](int v) { s.draft.nr_preset = NR_PRESET_A + v; }, ini("NRPreset"));
        }
        if (!c.hdr && nr_supported && c.dlss_nr) {
            number(r, "nr.intensity", tr("NR intensity"), &c.nr_intensity, lo("NRIntensity"), hi("NRIntensity"), .05f, ini("NRIntensity"));
            add_choice(r, "nr.style", "NR style", c.nr_style, {tr("Standard"), tr("Natural"), tr("Cinematic")},
                [](int v) { s.draft.nr_style = v; }, ini("NRStyle"));
            number(r, "nr.structure", tr("NR local structure"), &c.nr_structure, lo("NRLocalStructure"), hi("NRLocalStructure"), .05f, ini("NRLocalStructure"));
            number(r, "nr.tone", tr("NR local tone"), &c.nr_tone, lo("NRLocalTone"), hi("NRLocalTone"), .05f, ini("NRLocalTone"));
            number(r, "nr.skin", tr("NR skin structure"), &c.nr_skin, lo("NRSkinStructure"), hi("NRSkinStructure"), .05f, ini("NRSkinStructure"));
            add_bool(r, "nr.mask", "NR auto skin mask", &c.nr_auto_mask, ini("NRAutoMask"));
            number(r, "nr.layers", "NR effect layers", &c.nr_layers, (int)lo("NRLayers"), (int)hi("NRLayers"), 1, ini("NRLayers"));
        }
        {
            Row active;
            active.id="gfx.active"; active.title=tr("Active upscaler");
            active.value=tr(config_graphics_status(false)); active.enabled=false;
            const char *reason = config_graphics_reason();
            if (!strcmp(config_graphics_status(false), "FSR 3.1") && reason) {
                active.help = tr(reason);
            }
            r.push_back(active);
            active.id="nr.active"; active.title=tr("Active neural rendering");
            active.value=tr(config_graphics_status(true));
            reason = config_neural_rendering_hint();
            active.help = reason ? tr(reason) : "";
            active.warn = reason != nullptr;
            r.push_back(active);
            char dimensions[100];
            uint32_t render[2], output[2]; config_graphics_dimensions(render, output, false);
            snprintf(dimensions, sizeof dimensions, "%u x %u -> %u x %u", render[0], render[1], output[0], output[1]);
            active.id="gfx.dimensions"; active.title=tr("Active render / output size"); active.value=dimensions;
            active.help.clear(); active.warn=false;
            r.push_back(active);
        }
        add_bool(r, "hdr", "HDR", &c.hdr, ini("HDR"));
        r.back().help = tr("HDR pauses temporal upscaling, neural rendering and frame generation. Their settings are kept.");
        if (c.hdr) {
            add_choice(r, "hdr.format", "HDR output format", c.hdr_format, {tr("Auto"), "HDR10", "scRGB"},
                       [](int v) { s.draft.hdr_format = v; }, ini("HDRFormat"));
            add_choice(r, "hdr.tonemap", "Tone mapper", c.hdr_tonemap, {tr("Vanilla"), tr("Off"), "RenoDRT"},
                       [](int v) { s.draft.hdr_tonemap = v; }, ini("ToneMapper"));
            number(r, "hdr.peak", tr("Peak brightness (nits)"), &c.hdr_peak, lo("PeakBrightness"), hi("PeakBrightness"), 50.f,
                   ini("PeakBrightness"));
            number(r, "hdr.game", tr("Game brightness (nits)"), &c.hdr_game, lo("GameBrightness"), hi("GameBrightness"), 5.f,
                   ini("GameBrightness"));
            number(r, "hdr.ui", tr("UI brightness (nits)"), &c.hdr_ui, lo("UIBrightness"), hi("UIBrightness"), 5.f,
                   ini("UIBrightness"));
            add_choice(r, "hdr.gamma", "Gamma correction", c.hdr_gamma, {tr("Off"), "2.2", "BT.1886"},
                       [](int v) { s.draft.hdr_gamma = v; }, ini("GammaCorrection"));
            number(r, "hdr.exposure", tr("Exposure"), &c.hdr_exposure, lo("Exposure"), hi("Exposure"), .05f, ini("Exposure"));
            number(r, "hdr.highlights", tr("Highlights"), &c.hdr_highlights, lo("Highlights"), hi("Highlights"), 1.f,
                   ini("Highlights"));
            number(r, "hdr.shadows", tr("Shadows"), &c.hdr_shadows, lo("Shadows"), hi("Shadows"), 1.f, ini("Shadows"));
            number(r, "hdr.contrast", tr("Contrast"), &c.hdr_contrast, lo("Contrast"), hi("Contrast"), 1.f, ini("Contrast"));
            number(r, "hdr.saturation", tr("Saturation"), &c.hdr_saturation, lo("Saturation"), hi("Saturation"), 1.f,
                   ini("Saturation"));
            number(r, "hdr.hlsat", tr("Highlight saturation"), &c.hdr_highlight_saturation, lo("HighlightSaturation"),
                   hi("HighlightSaturation"), 1.f, ini("HighlightSaturation"));
            number(r, "hdr.flare", tr("Flare"), &c.hdr_flare, lo("Flare"), hi("Flare"), 1.f, ini("Flare"));
            number(r, "hdr.bloom", tr("Bloom"), &c.hdr_bloom, lo("Bloom"), hi("Bloom"), 1.f, ini("Bloom"));
            add_bool(r, "hdr.scene", "Unclamped scene", &c.hdr_scene, ini("UnclampedScene"));
            add_bool(r, "hdr.analysis", "HDR analysis", &c.hdr_analysis, ini("Analysis"));
        }
        add_bool(r, "text.kerning", "Fix kerning", &c.fix_kerning, ini("FixKerning"));
        add_bool(r, "text.bold", "Bold text", &c.bold_text, ini("BoldText"));
        add_bool(r, "compat", "Compatibility mode", &c.compat_mode, ini("CompatibilityMode"));
        add_bool(r, "walk.cycle", "Fix walking animation", &c.fix_walk_cycle, ini("FixWalkCycle"));
        break;
    }
    case 1:
        number(r, "volume", "Volume (%)", &c.volume, (int)lo("Volume"), (int)hi("Volume"), 1, ini("Volume"));
        add_bool(r, "mutebg", "Mute in background", &c.mute_in_background, ini("MuteInBackground"));
        audio_device_row(r);
        add_choice(r, "audio.output", "Audio output", c.audio_output, {tr("Stereo"), tr("5.1 surround")},
                   [](int v) { s.draft.audio_output = v; }, ini("Output"));
        break;
    case 2:
        add_choice(r, "face", "Face buttons", c.face_buttons, {tr("Position"), tr("Label")},
                   [](int v) { c.face_buttons = v; }, ini("FaceButtons"));
        add_choice(r, "menu.confirm", "Confirm button (recomp)", c.menu_confirm,
                   {tr("Original"), tr("Bottom button"), tr("Right button")},
                   [](int v) { s.draft.menu_confirm = v; }, ini("MenuConfirm"));
        add_choice(r, "icons", "Button icons", c.button_icons, {"Xbox", "Switch", "PlayStation"},
                   [](int v) { c.button_icons = v; }, ini("ButtonIcons"));
        add_bool(r, "background", "Background input", &c.background_input, ini("BackgroundInput"));
        add_bool(r, "menu.chord", tr("Plus and Minus open settings"), &c.menu_chord, ini("MenuChord"));
        add_choice(r, "combo", "Combo input window", c.combo_window, {tr("Lenient"), tr("Strict")},
                   [](int v) { c.combo_window = v; }, ini("ComboInputWindow"));
        number(r, "mouse", tr("Mouse sensitivity"), &c.mouse_sensitivity, lo("MouseSensitivity"), hi("MouseSensitivity"), .05f, ini("MouseSensitivity"));
        controller_row(r);
        number(r, "deadzone.left", "Left stick dead zone (%)", &c.stick_deadzone[0], 0, 90, 1, ini("LeftStickDeadzone"));
        number(r, "deadzone.right", "Right stick dead zone (%)", &c.stick_deadzone[1], 0, 90, 1, ini("RightStickDeadzone"));
        add_bool(r, "camera.smooth", "Stick camera smoothing", &c.stick_camera_smoothing, ini("StickCameraSmoothing"));
        add_bool(r, "title.back", "Back at the title asks to quit", &c.title_back_exit, ini("TitleBackExit"));
        add_bool(r, "reward.hold", "Hold A to send items to box", &c.quest_hold_send, ini("HoldASend"));
        shortcut_row(r, "chat.key", "Chat key", ini("ChatKey"), "Press the key for chat (Esc: cancel)", c.chat_key, sizeof c.chat_key);
        shortcut_row(r, "pause.key", "Pause/Suspend", ini("PauseKey"), "Press the key for Pause/Suspend (Esc: cancel)", c.pause_key, sizeof c.pause_key);
        shortcut_row(r, "forge.key", "Forge menu", ini("ForgeMenuKey"), "Press the key for the Forge menu (Esc: cancel)", c.forge_key, sizeof c.forge_key);
        forge_binding_rows(r);
        break;
    case 3:
        number(r, "port", "Host port (TCP / UDP)", &c.ldn_port, (int)lo("Port"), (int)hi("Port"), 1, ini("Port"));
        text(r, "hosts", "Search hosts", c.ldn_join, sizeof c.ldn_join, *c.ldn_join ? c.ldn_join : tr("LAN"), ini("Join"));
        text(r, "server", "Hub server", c.ldn_server, sizeof c.ldn_server,
             !*c.ldn_server ? std::string(tr("Default")) + (*LDN_DEFAULT_SERVER ? " (" LDN_DEFAULT_SERVER ")" : "")
                            : c.ldn_server,
             ini("Server"));
        text(r, "key", "Matchmaking key", c.ldn_key, sizeof c.ldn_key, *c.ldn_key ? c.ldn_key : tr("Public"), ini("Key"));
        hub_check(r);
        add_bool(r, "direct", "Direct connections", &c.ldn_direct, ini("Direct"));
        add_bool(r, "sync", "Sync small monsters", &c.sync_small_monsters, ini("SyncSmallMonsters"));
        add_bool(r, "lagcomp", tr("Lag compensation"), &c.lag_compensation, ini("LagCompensation"));
        add_bool(r, "autokick", "Autokick Cheaters (Experimental)", &c.ldn_autokick, ini("AutokickCheaters"));
        add_bool(r, "urgent", tr("Share Urgent quest progress"), &c.share_urgent, ini("ShareUrgentCredit"));
        add_bool(r, "deviant", tr("Share Deviant quest progress"), &c.share_deviant, ini("ShareDeviantCredit"));
        add_bool(r, "village", "Village quests in Hub", &c.village_in_hub, ini("VillageQuestsInHub"));
        network_friends(r);
        // (all of them take effect at the next start: config.c marks them restart)
        header(r, "crossplay.header", tr("Emulator Crossplay"));
        add_bool(r, "ryu.serve", "Host for Ryujinx players", &c.ldn_ryu_serve, ini("RyuServe"));
        if (c.ldn_ryu_serve) {
            number(r, "ryu.serve.port", "Ryujinx server port (TCP)", &c.ldn_ryu_serve_port, (int)lo("RyuServePort"), (int)hi("RyuServePort"), 1,
                   ini("RyuServePort"));
        }
        add_bool(r, "room.serve", "Host for suyu / Eden / Citron players", &c.ldn_room_serve, ini("RoomServe"));
        if (c.ldn_room_serve) {
            number(r, "room.serve.port", "Room port (UDP)", &c.ldn_room_serve_port, (int)lo("RoomServePort"), (int)hi("RoomServePort"), 1,
                   ini("RoomServePort"));
        }
        text(r, "room.pass", "Room password", c.ldn_room_pass, sizeof c.ldn_room_pass,
             *c.ldn_room_pass ? std::string(strlen(c.ldn_room_pass), '*') : std::string(tr("None")), ini("RoomPassword"));
        text(r, "ryu.pass", "Ryujinx passphrase", c.ldn_ryu_pass, sizeof c.ldn_ryu_pass,
             *c.ldn_ryu_pass ? c.ldn_ryu_pass : tr("Public"), ini("RyuPassphrase"));
        text(r, "ryu.servers", "Ryujinx servers to search", c.ldn_ryu_servers, sizeof c.ldn_ryu_servers,
             *c.ldn_ryu_servers ? c.ldn_ryu_servers : tr("None"), ini("RyuServers"));
        text(r, "ryu.host", "Ryujinx server for your hubs", c.ldn_ryu_host, sizeof c.ldn_ryu_host,
             *c.ldn_ryu_host ? std::string(c.ldn_ryu_host) : std::string(tr(c.ldn_ryu_serve ? "This PC" : "None")),
             ini("RyuHost"));
        text(r, "room.server", "Room server", c.ldn_room_server, sizeof c.ldn_room_server,
             *c.ldn_room_server ? c.ldn_room_server : tr("None"), ini("RoomServer"));
        add_bool(r, "room.host", "Host hubs in the room", &c.ldn_room_host, ini("RoomHost"));
        text(r, "room.name", "Name in the room", c.ldn_room_nick, sizeof c.ldn_room_nick,
             *c.ldn_room_nick ? c.ldn_room_nick : tr("MHGU Player"), ini("RoomName"));
        header(r, "discord.header", "Discord");
        add_bool(r, "discord", "Discord Rich Presence", &c.discord, ini("DiscordRichPresence"));
        add_bool(r, "discord.hunter", "Show hunter name and rank", &c.discord_hunter, ini("DiscordShowHunter"));
        break;
    case 4: {
        const char *per_quest =
            tr("HP multipliers for single quests, by their quest ID: in those quests they are used instead of the ones above.");
        header(r, "hp.header", tr("Monster HP Scaling"));
        action(r, "hp.original", tr("Original"), []() { std::fill_n(s.draft.hp.scale, 4, 1.0f); });
        action(r, "hp.rebalanced", tr("Rebalanced"), []() {
            const float factors[4] = {0.74f, 1.0f, 1.26f, 1.48f};
            std::copy_n(factors, 4, s.draft.hp.scale);
        });
        r.back().help = tr("Use the original two-hunter HP and scale it for one, three and four hunters.");
        for (int i = 0; i < 4; i++)
            number(r, "hp." + std::to_string(i), std::to_string(i + 1) + " " + tr(i == 0 ? "Hunter" : "Hunters"), &c.hp.scale[i],
                   lo("1Player"), hi("1Player"), .05f, ini("1Player"));
        number(r, "hp.village", tr("Village quests in Hub"), &c.hp.village, lo("HubHP"), hi("HubHP"), .05f,
               ini("HubHP"));
        add_bool(r, "jit", tr("JIT (Experimental)"), &c.jit, ini("JIT"));
        action(r, "hp.advanced", tr("Per-quest overrides"), []() { s.advanced = !s.advanced; });
        r.back().help = per_quest;
        if (s.advanced) {
            for (int i = 0; i < c.hp.quests; i++) {
                auto id = quest_id(i);
                add_number(
                    r, id, tr("Quest ID"), [i]() { return (double)s.draft.hp.quest[i].quest; },
                    [i](double v) { s.draft.hp.quest[i].quest = (uint32_t)v; }, 1, 4294967295., 1, true, ini("1Player"),
                    [i](double v, std::string &e) {
                        for (int j = 0; j < s.draft.hp.quests; j++)
                            if (j != i && s.draft.hp.quest[j].quest == (uint32_t)v) {
                                e = tr("Duplicate quest ID.");
                                return false;
                            }
                        return true;
                    });
                for (int n = 0; n < 4; n++)
                    number(r, id + "." + std::to_string(n), std::to_string(n + 1) + " " + tr(n == 0 ? "Hunter" : "Hunters"),
                           &c.hp.quest[i].scale[n], HP_SCALE_MIN, HP_SCALE_MAX, .05f, ini("1Player"));
                action(r, id + ".remove", tr("Remove quest"), [i]() {
                    for (int j = i; j < s.draft.hp.quests - 1; j++) {
                        s.draft.hp.quest[j] = s.draft.hp.quest[j + 1];
                        s.quest_keys[j] = s.quest_keys[j + 1];
                    }
                    --s.draft.hp.quests;
                    focus(i < s.draft.hp.quests ? quest_id(i) : "hp.add");
                });
            }
            action(
                r, "hp.add", tr("Add quest"),
                []() {
                    auto &hp = s.draft.hp;
                    uint32_t q = 1;
                    bool exists;
                    do {
                        exists = false;
                        for (int i = 0; i < hp.quests; i++)
                            if (hp.quest[i].quest == q) {
                                exists = true;
                                ++q;
                                break;
                            }
                    } while (exists);
                    int i = hp.quests++;
                    hp.quest[i].quest = q;
                    for (float &v : hp.quest[i].scale)
                        v = 1;
                    s.quest_keys[i] = s.next_quest_key++;
                    focus(quest_id(i));
                },
                c.hp.quests < HP_QUESTS_MAX);
        }
        for (auto &row : r)
            if (!row.id.compare(0, 6, "quest.") || row.id == "hp.add")
                row.help = per_quest;
        break;
    }
    case MODS_PAGE:
        mods_rows(r);
        break;
    case CHEATS_PAGE:
        cheat_rows(r);
        break;
    case APP_PAGE:
        add_choice(r, "language", "Language", c.language,
                   {"English", "Español", "Français", "Deutsch", "Italiano", "简体中文", "繁體中文", tr("Follow game")},
                   [](int v) { c.language = v; }, ini("Language"));
        add_choice(r, "theme", "Menu theme", c.menu_theme, {tr("Gold"), tr("Blue"), tr("Hunter")},
                   [](int v) { c.menu_theme = v; }, ini("Theme"));
        number(r, "scale", "Interface scale (%)", &c.menu_scale, (int)lo("MenuScale"), (int)hi("MenuScale"), 10, ini("MenuScale"));
        add_bool(r, "confirm.exit", "Confirm exit", &c.confirm_exit, ini("ConfirmExit"));
        add_choice(r, "updates", "Updates", c.updates, {tr("Ask"), tr("Auto"), tr("Off")},
                   [](int v) { c.updates = v; }, ini("Updates"));
        add_bool(r, "bonus", "Bonus content", &c.bonus_content, ini("BonusContent"));
        text(r, "save.location", tr("Save folder"), c.save_location, sizeof c.save_location,
             *c.save_location ? c.save_location : tr("Default"), ini("SaveLocation"));
        action(r, "save.browse", tr("Browse for save folder"), []() {
            if (!ui_pick_save_folder()) s.error = tr("Cannot open the folder picker.");
        });
        action(r, "detach", tr(s.floating ? "Attach menu" : "Detach menu"),
               []() {
                   s.floating = !s.floating;
                   if (!s.floating)
                       s.custom_size = ImVec2(0, 0);
               });
        r.back().help =
            tr(s.floating
                   ? "Puts the menu back at the top of the screen, at its usual size."
                   : "Lets the menu go anywhere on the screen: use Move menu, or drag its tabs with the mouse. Its bottom right corner sizes it.");
        if (s.floating)
            action(r, "move", tr("Move menu"), []() {
                auto *w = ImGui::GetCurrentWindow();
                s.move_start = s.move_position = w->Pos;
                push(View::Move, "move.accept");
            });
        action(r, "restart", tr("Restart"), []() { push(View::Restart, "dialog.cancel"); });
        action(r, "exit", tr("Exit game"), []() { push(View::Exit, "dialog.cancel"); });
        if (!changelog().empty())
            action(r, "updates.notes", fmt("What's new in %s", MHGU_VERSION), []() { push(View::Changelog, "notes.back"); });
        header(r, "backups.header", tr("Save backups"));
        add_bool(r, "backups.enable", "Save backups", &c.backups_on, ini("Backups"));
        number(r, "backups.keep", "Backups to keep", &c.save_backups, 1, 100, 1, ini("BackupsKept"));
        text(r, "backups.location", tr("Backup folder"), c.backup_location, sizeof c.backup_location,
             *c.backup_location ? c.backup_location : tr("Default"), ini("BackupLocation"));
        break;
    }
    action(r, "save", tr("Save"), []() { s.command = Command::Save; }, dirty());
    action(r, "reset", tr("Reset this tab"), []() { push(View::Reset, "dialog.cancel"); });
    return r;
}
bool save() {
    if (pending_text()) {
        std::string error;
        if (!s.keyboard.commit(s.keyboard.buffer, error)) {
            while (s.view != View::Keyboard && !s.origins.empty())
                pop();
            s.error = error;
            return false;
        }
        s.keyboard.original = s.keyboard.buffer;
    }
    char error[512];
    if (!config_save_draft(&s.draft, &s.saved, error, sizeof error)) {
        s.error = tr(error);
        return false;
    }
    if (mods_dirty()) {
        if (!mods_save_order(mods.draft.data(), (int)mods.draft.size(), error, sizeof error)) {
            s.error = tr(error);
            return false;
        }
        mods.saved = mods.draft;
    }
    if (cheats_dirty()) {
        std::unique_ptr<bool[]> on(new bool[cheat_tab.draft.size() + 1]);
        for (size_t i = 0; i < cheat_tab.draft.size(); ++i)
            on[i] = cheat_tab.draft[i] != 0;
        if (!cheats_set(on.get(), (int)cheat_tab.draft.size(), error, sizeof error)) {
            s.error = tr(error);
            return false;
        }
        cheat_tab.saved = cheat_tab.draft;
    }
    s.saved = s.draft;
    s.saved_notice = true;
    s.error.clear();
    return true;
}
std::vector<Row> rows_for_view(bool *open) {
    if (s.view == View::Main)
        return main_rows();
    std::vector<Row> r;
    if (s.view == View::Keyboard) {
        if (s.keyboard.plain_input) return r; // Native input and buttons are drawn with the field below.
        std::string chars = "1234567890abcdefghijklmnopqrstuvwxyz.:,-_/@";
        if (s.keyboard.upper)
            for (char &c : chars)
                c = (char)SDL_toupper(c);
        for (int i = 0; i < (int)chars.size(); i++) {
            std::string ch(1, chars[i]);
            action(r, "key." + std::to_string(i), ch, [ch]() { insert(ch); });
        }
        action(r, "key.delete", tr("Delete"), []() { erase_previous(); });
        action(r, "key.clear", tr("Clear"), []() {
            s.keyboard.buffer.clear();
            s.keyboard.cursor = 0;
        });
        action(r, "key.space", tr("Space"), []() { insert(" "); });
        action(r, "key.case", tr("Case"), []() { s.keyboard.upper = !s.keyboard.upper; });
        action(r, "key.accept", tr(s.keyboard.item_quantity ? "Apply quantity" : "Accept"), []() { accept_keyboard(); });
        action(r, "key.cancel", tr("Cancel"), []() { pop(); });
    } else if (s.view == View::Conflicts) {
        conflict_rows(r);
        action(r, "conflicts.back", tr("Back"), []() { pop(); });
    } else if (s.view == View::PadPick) {
        char picked[sizeof controller_choice];
        SDL_LockSpinlock(&controller_lock);
        SDL_strlcpy(picked, controller_choice, sizeof picked);
        controller_choice[0] = 0;
        SDL_UnlockSpinlock(&controller_lock);
        if (*picked) {
            SDL_strlcpy(s.draft.controller, picked, sizeof s.draft.controller);
            pop();
        }
        action(r, "padpick.cancel", tr("Cancel"), []() { pop(); });
    } else if (s.view == View::Changelog) {
        action(r, "notes.back", tr("Back"), []() { pop(); });
    } else if (s.view == View::KeyCapture) {
        int key = captured_key.exchange(-1);
        const char *name = key > 0 ? SDL_GetScancodeName((SDL_Scancode)key) : "";
        if (key == SDL_SCANCODE_ESCAPE)
            pop();
        else if (key > 0 && *name && strlen(name) < capture_size && !strpbrk(name, ";#")) {
            SDL_strlcpy(capture_field, name, capture_size);
            pop();
        } else if (key > 0)
            s.error = tr("That key cannot be used.");
        if (s.view == View::KeyCapture) {
            action(r, "capture.none", tr("None"), []() {
                capture_field[0] = 0;
                pop();
            });
            action(r, "capture.cancel", tr("Cancel"), []() { pop(); });
        }
    } else if (s.view == View::Move) {
        action(r, "move.accept", tr("Accept"), []() { pop(); });
        action(r, "move.cancel", tr("Cancel"), []() {
            s.move_position = s.move_start;
            s.position_override = true;
            pop();
        });
    } else {
        action(r, "dialog.cancel", tr("Cancel"), []() { pop(); });
        if (s.view == View::Reset)
            action(r, "dialog.reset", tr("Reset"), []() { reset_section(); });
        if (s.view == View::CloseChanges) {
            action(r, "dialog.save", tr("Save and close"), [open]() {
                if (save())
                    *open = false;
            });
            action(r, "dialog.discard", tr("Discard and close"), [open]() {
                discard();
                *open = false;
            });
        }
        if (s.view == View::Exit) {
            action(r, "dialog.exit", tr((dirty() || pending_text()) ? "Save and exit" : "Exit game"), []() {
                if ((!dirty() && !pending_text()) || save())
                    ui_request_action(false);
            });
            if (dirty() || pending_text())
                action(r, "dialog.discard", tr("Exit without saving"), []() { ui_request_action(false); });
        }
        if (s.view == View::Restart)
            action(r, "dialog.restart", tr("Save and restart"), []() {
                if (save())
                    ui_request_action(true);
            });
    }
    return r;
}
// The open dropdown's choices
std::vector<Row> dropdown_rows() {
    std::vector<Row> r;
    for (int i = 0; i < (int)s.dropdown.names.size(); i++) {
        action(r, "choice." + std::to_string(i), s.dropdown.names[i], [i]() {
            auto set = s.dropdown.set;
            close_dropdown();
            set(i);
        });
        r.back().current = i == s.dropdown.selected;
    }
    return r;
}
// A row's help: its own, or what the default ini says of its setting (each line looked up in settings_locale.h)
std::string help_text(const Row &r) {
    if (!r.help.empty() || r.key.empty())
        return r.help;
    static std::vector<std::pair<std::string, std::string>> cache;  // (key, help in English)
    auto at = std::find_if(cache.begin(), cache.end(), [&](const auto &e) { return e.first == r.key; });
    if (at == cache.end()) {
        char buf[2048];
        cache.emplace_back(r.key, config_help(r.key.c_str(), buf, sizeof buf) ? buf : "");
        at = cache.end() - 1;
    }
    std::string out, line;
    for (size_t i = 0, j; i < at->second.size(); i = j + 1) {
        j = at->second.find('\n', i);
        if (j == std::string::npos)
            j = at->second.size();
        line = at->second.substr(i, j - i);
        out += (out.empty() ? "" : "\n") + std::string(tr(line.c_str()));
    }
    return out;
}
bool pressed(ImGuiKey key, bool repeat = false) { return ImGui::IsKeyPressed(key, repeat); }
bool direction(ImGuiKey a, ImGuiKey b, ImGuiKey c) {
    return pressed(a, true) || pressed(b, true) || pressed(c, true);
}
// list: a dropdown's choices (left / right do nothing there)
void navigate(std::vector<Row> &rows, bool list = false) {
    if (rows.empty())
        return;
    auto it =
        std::find_if(rows.begin(), rows.end(), [](const Row &r) { return r.id == s.focus && r.enabled; });
    if (it == rows.end()) {
        it = std::find_if(rows.begin(), rows.end(), [](const Row &r) { return r.enabled; });
        if (it == rows.end())
            return;
        focus(it->id);
    }
    int index = (int)(it - rows.begin());
    int dy = direction(ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown) ? 1
             : direction(ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp)     ? -1
                                                                                                 : 0;
    int dx = direction(ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight) ? 1
             : direction(ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft)  ? -1
                                                                                                    : 0;
    if (pressed(ImGuiKey_Tab, true))
        dy = ImGui::GetIO().KeyShift ? -1 : 1;
    if (list)
        dx = 0;
    if (dx && it->adjust) {
        it->adjust(dx);
        return;
    }
    int delta = dy;
    bool item_grid = s.view == View::Main && s.page == ITEMS_PAGE && it->id.compare(0, 5, "item.") == 0;
    if ((s.view == View::Keyboard || item_grid) && (dx || dy) && !pressed(ImGuiKey_Tab, true)) {
        auto from =
            std::find_if(s.targets.begin(), s.targets.end(), [](const Target &t) { return t.id == s.focus; });
        if (from != s.targets.end()) {
            float best = 1e30f;
            std::string next;
            for (const auto &t : s.targets) {
                float x = t.center.x - from->center.x, y = t.center.y - from->center.y;
                if (!t.enabled || (dy && y * dy <= 1) || (dx && (x * dx <= 1 || std::abs(y) > 1)))
                    continue;
                float score = dy ? std::abs(y) * 1000 + std::abs(x) : std::abs(x);
                if (score < best) {
                    best = score;
                    next = t.id;
                }
            }
            if (!next.empty())
                focus(next);
            return;
        }
    }
    if (dx)
        delta = dx;
    if (delta) {
        int next = std::clamp(index + delta, 0, (int)rows.size() - 1);
        int step = delta > 0 ? 1 : -1;
        while (next >= 0 && next < (int)rows.size() && !rows[next].enabled)
            next += step;
        if (next >= 0 && next < (int)rows.size())
            focus(rows[next].id);
    }
    auto first = std::find_if(rows.begin(), rows.end(), [](const Row &r) { return r.enabled; });
    auto last = std::find_if(rows.rbegin(), rows.rend(), [](const Row &r) { return r.enabled; });
    if (pressed(ImGuiKey_Home))
        focus(first->id);
    if (pressed(ImGuiKey_End))
        focus(last->id);
}
// Keep ImGui internals at this boundary: rows retain native activation and rendering.
void own_focus(ImGuiWindow *w, ImGuiID id, const ImRect &rect) {
    ImGuiContext &g = *ImGui::GetCurrentContext();
    // Focus first: a click outside the menu leaves no focused window, and SetNavID asserts one
    ImGui::FocusWindow(w);
    ImGui::SetNavID(id, ImGuiNavLayer_Main, 0,
                    ImRect(ImVec2(rect.Min.x - w->Pos.x, rect.Min.y - w->Pos.y),
                           ImVec2(rect.Max.x - w->Pos.x, rect.Max.y - w->Pos.y)));
    g.NavCursorVisible = true;
    g.NavInitRequest = false;
    g.NavMoveSubmitted = false;
    // Let auto-sizing settle after a view change; do not fight later mouse-wheel scrolling.
    if (s.focus_request) {
        s.focus_scroll_frames = 3;
        s.focus_request = false;
    }
    if (s.focus_scroll_frames > 0) {
        --s.focus_scroll_frames;
        if (s.guide_height) {
            float top = w->ClipRect.Min.y, bottom = w->ClipRect.Max.y;
            float delta = rect.Min.y < top ? rect.Min.y - top : rect.Max.y > bottom ? rect.Max.y - bottom : 0;
            if (delta)
                ImGui::SetScrollY(w, w->Scroll.y + delta);
        } else
            ImGui::ScrollToRect(w, rect, ImGuiScrollFlags_KeepVisibleEdgeY);
    }
}
// list: a dropdown's choices; else the view's rows (while a dropdown is open they keep its row marked, the focus being
// in the dropdown)
void draw_rows(std::vector<Row> &rows, bool list = false) {
    auto *w = ImGui::GetCurrentWindow();
    float font = ImGui::GetFontSize(), width = ImGui::GetContentRegionAvail().x;
    bool keyboard_view = s.view == View::Keyboard && !list;
    bool item_list = s.view == View::Main && s.page == ITEMS_PAGE && !list;
    bool passive = s.dropdown.open && !list;
    float gap = ImGui::GetStyle().ItemSpacing.x;
    float cell = (width - 9 * gap) / 10;
    bool item_columns = item_list && width >= font * 64;
    int item_index = 0;
    if (!list) {
        s.targets.clear();
        s.hovered.clear();
        s.dropdown.anchored = false;
    }
    std::function<void()> activate;
    for (int i = 0; i < (int)rows.size(); i++) {
        Row &r = rows[i];
        if (r.header) {  // (a section's title: accent-coloured, a little apart from the rows above it)
            ImVec2 p = ImGui::GetCursorScreenPos();
            float h = font * (i ? 2.2f : 1.6f);
            ImGui::Dummy(ImVec2(width, h));
            w->DrawList->AddText(ImGui::GetFont(), font, ImVec2(p.x + font * .25f, p.y + h - font * 1.35f),
                                 theme().accent, r.title.c_str());
            continue;
        }
        bool grid = keyboard_view && r.id.size() > 4 && r.id[4] >= '0' && r.id[4] <= '9';
        bool item = item_list && r.id.compare(0, 5, "item.") == 0;
        bool right_item = item && item_columns && (item_index++ % 2);
        float rw = grid ? cell : item && item_columns ? (width - gap) * .5f : width;
        if ((grid && i % 10) || right_item)
            ImGui::SameLine();
        ImVec2 p = ImGui::GetCursorScreenPos();
        // Totals need at most six digits. Keep the remaining width for localized names.
        float wrap = std::max(font, item ? rw - font * 8 : rw * (r.action ? 1.f : .58f) - font);
        ImVec2 label = ImGui::CalcTextSize(r.title.c_str(), nullptr, false, wrap);
        float h = grid ? font * 2 : item ? std::max(font * 1.45f, label.y + font * .35f)
                                        : std::max(font * 2.1f, label.y + font * .8f);
        if (item && item_columns) {
            int neighbor = i + (right_item ? -1 : 1);
            if (neighbor < (int)rows.size() && rows[neighbor].id.compare(0, 5, "item.") == 0)
                h = std::max(h, ImGui::CalcTextSize(rows[neighbor].title.c_str(), nullptr, false, wrap).y + font * .35f);
        }
        ImGui::PushID(r.id.c_str());
        ImGuiID id = w->GetID("row");
        ImRect rect(p, ImVec2(p.x + rw, p.y + h));
        bool selected = passive ? r.id == s.dropdown.row : s.focus == r.id;
        if (passive && selected)
            s.dropdown.anchor = rect, s.dropdown.anchored = true;
        const Theme &t = theme();
        ImGui::PushStyleColor(ImGuiCol_Button, vec(selected && r.enabled ? t.row_focus : t.row));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, vec(selected && r.enabled ? t.row_focus : t.row_hover));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, vec(t.row_focus));
        ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, t.rounding);
        if (item) ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, font * .15f));
        ImGui::BeginDisabled(!r.enabled);
        bool clicked = ImGui::Button("###row", ImVec2(rw, h));
        ImGui::EndDisabled();
        if (item) ImGui::PopStyleVar();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);
        if (!list && ImGui::IsItemHovered())
            s.hovered = r.id;
        if (selected && r.enabled) {
            if (!passive)
                own_focus(w, id, rect);
            if (t.bar)
                w->DrawList->AddRectFilled(rect.Min, ImVec2(rect.Min.x + font * .22f, rect.Max.y), t.accent,
                                           t.rounding, ImDrawFlags_RoundCornersLeft);
            else if (!t.game)
                w->DrawList->AddRect(rect.Min, rect.Max, t.accent, t.rounding, 0, 2.f);
        }
        if (t.game && !grid)  // (Hunter: a line under each row)
            w->DrawList->AddLine(ImVec2(rect.Min.x, rect.Max.y + (item ? font * .075f : ImGui::GetStyle().ItemSpacing.y * .5f)),
                                 ImVec2(rect.Max.x, rect.Max.y + (item ? font * .075f : ImGui::GetStyle().ItemSpacing.y * .5f)), t.divider,
                                 item ? 1.f : 2.f);
        w->DrawList->PushClipRect(rect.Min, rect.Max, true);
        ImU32 ink = !r.enabled ? t.text_off : selected && t.bar ? t.accent_bright : t.text;
        ImU32 value_ink = r.warn ? IM_COL32(255, 110, 96, 255) : ink;
        if (r.current)  // (the dropdown's choice now: a bar on its left)
            w->DrawList->AddRectFilled(rect.Min, ImVec2(rect.Min.x + font * .22f, rect.Max.y), t.accent,
                                       t.rounding, ImDrawFlags_RoundCornersLeft);
        w->DrawList->AddText(ImGui::GetFont(), font, ImVec2(p.x + font * .5f, p.y + (h - label.y) * .5f), ink,
                             r.title.c_str(), nullptr, wrap);
        float arrow = 0;
        if (r.menu && r.enabled) {  // (Confirm opens a dropdown: an arrow after the value)
            arrow = font * 1.1f;
            ImGui::RenderArrow(w->DrawList, ImVec2(p.x + rw - font * .5f - font * .7f, p.y + (h - font) * .5f), ink,
                               s.dropdown.open && s.dropdown.row == r.id ? ImGuiDir_Up : ImGuiDir_Down, .7f);
        }
        if (!r.value.empty()) {
            std::string value = r.value + (r.cold ? " *" : "");
            float available = rw * .38f - font - arrow;
            if (ImGui::CalcTextSize(value.c_str()).x > available) {
                do {
                    size_t n = value.size() - 1;
                    while (n && ((unsigned char)value[n] & 0xc0) == 0x80)
                        --n;
                    value.resize(n);
                } while (!value.empty() && ImGui::CalcTextSize((value + "...").c_str()).x > available);
                value += "...";
            }
            auto sz = ImGui::CalcTextSize(value.c_str());
            w->DrawList->AddText(ImVec2(p.x + rw - font * .5f - arrow - sz.x, p.y + (h - font) * .5f), value_ink,
                                 value.c_str());
        }
        w->DrawList->PopClipRect();
        s.targets.push_back({r.id, rect.GetCenter(), r.enabled});
        ImGui::PopID();
        if (clicked && r.enabled) {
            focus(r.id);
            activate = r.activate;
        }
    }
    if (activate)
        activate();
}
// The open dropdown, a window of its own over the menu: under its row, at the right, or above the row when there is
// more room there; it scrolls when it doesn't fit. scale, base: the menu's (settings_panel)
void draw_dropdown(std::vector<Row> &options, float scale, float base) {
    ImGuiViewport *vp = ImGui::GetMainViewport();
    const ImGuiStyle &style = ImGui::GetStyle();
    float font = base * scale, longest = 0;
    for (const auto &o : options)
        longest = std::max(longest, ImGui::CalcTextSize(o.title.c_str()).x * scale);
    const ImRect &a = s.dropdown.anchor;
    float w = std::clamp(longest + font * 2 + style.WindowPadding.x * 2, a.GetWidth() * .4f, a.GetWidth());
    float h = options.size() * (font * 2.1f + style.ItemSpacing.y) - style.ItemSpacing.y + style.WindowPadding.y * 2;
    float below = vp->WorkPos.y + vp->WorkSize.y - a.Max.y, above = a.Min.y - vp->WorkPos.y;
    bool up = h > below && above > below;
    h = std::min(h, up ? above : below);
    ImGui::SetNextWindowPos(ImVec2(a.Max.x - w, up ? a.Min.y - h : a.Max.y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, vec(theme().popup));
    ImGui::PushStyleColor(ImGuiCol_Border, vec(theme().edge));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, theme().rounding);
    ImGui::Begin("Settings##dropdown", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    ImGui::SetWindowFontScale(scale);
    draw_rows(options, true);
    s.dropdown.hovered = ImGui::IsWindowHovered();
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}
// Hunter's window frame, over the rest: a red rule with a green one inside it along the top and the bottom, and a gold
// square on each corner
void draw_frame(ImGuiWindow *w, const Theme &look) {
    if (!look.game)
        return;
    const ImU32 red = IM_COL32(176, 34, 30, 255), green = IM_COL32(80, 142, 54, 255), gold = IM_COL32(222, 190, 40, 255);
    float b = w->WindowBorderSize, x0 = w->Pos.x + b, x1 = w->Pos.x + w->Size.x - b, y0 = w->Pos.y + b,
          y1 = w->Pos.y + w->Size.y - b, line = std::max(2.f, ImGui::GetFontSize() * .14f);
    w->DrawList->PushClipRectFullScreen();
    w->DrawList->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y0 + line), red);
    w->DrawList->AddRectFilled(ImVec2(x0, y0 + line), ImVec2(x1, y0 + line * 1.7f), green);
    w->DrawList->AddRectFilled(ImVec2(x0, y1 - line * 1.7f), ImVec2(x1, y1 - line), green);
    w->DrawList->AddRectFilled(ImVec2(x0, y1 - line), ImVec2(x1, y1), red);
    float c = ImGui::GetFontSize() * .5f;
    for (ImVec2 corner : {w->Pos, ImVec2(w->Pos.x + w->Size.x, w->Pos.y), ImVec2(w->Pos.x, w->Pos.y + w->Size.y),
                          ImVec2(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y)}) {
        ImVec2 a(corner.x - c * .5f, corner.y - c * .5f), z(corner.x + c * .5f, corner.y + c * .5f);
        w->DrawList->AddRectFilled(a, z, IM_COL32(0, 0, 0, 255));
        w->DrawList->AddRect(ImVec2(a.x + 1, a.y + 1), ImVec2(z.x - 1, z.y - 1), gold, 0, 0, std::max(1.f, c * .16f));
        w->DrawList->AddRectFilled(ImVec2(corner.x - c * .14f, corner.y - c * .14f),
                                   ImVec2(corner.x + c * .14f, corner.y + c * .14f), gold);
    }
    w->DrawList->PopClipRect();
}
// The corner grip that sizes the menu (mouse_drag): three short lines across the bottom right corner
float grip_size() { return ImGui::GetFontSize() * 1.3f; }
void draw_grip(ImGuiWindow *w, const Theme &look) {
    ImVec2 corner(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y);
    float g = grip_size(), inset = look.bar ? g * .35f : g * .2f;
    bool lit =
        s.dragging == 2 || ImRect(ImVec2(corner.x - g, corner.y - g), corner).Contains(ImGui::GetIO().MousePos);
    w->DrawList->PushClipRectFullScreen();
    for (int i = 1; i <= 3; i++) {
        float d = g * .22f * i;
        w->DrawList->AddLine(ImVec2(corner.x - inset - d, corner.y - inset),
                             ImVec2(corner.x - inset, corner.y - inset - d), lit ? look.accent : look.text_off, 1.5f);
    }
    w->DrawList->PopClipRect();
}
// The mouse on the menu, before it is drawn: a press on its top part (the tabs, or a dialog's title) and a drag moves
// it, one on the grip at its bottom right corner sizes it. Either one detaches it (Menu Options: Attach menu puts it back).
void mouse_drag(ImGuiViewport *vp, float width) {
    ImGuiIO &io = ImGui::GetIO();
    auto *w = ImGui::FindWindowByName("Settings##main");
    if (!w || s.view == View::Move)
        return;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !s.dropdown.open) {
        float g = grip_size();
        ImVec2 corner(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y);
        s.dragged = false;
        bool grip = ImRect(ImVec2(corner.x - g, corner.y - g), corner).Contains(io.MousePos);
        bool top = ImRect(w->Pos, ImVec2(corner.x, w->Pos.y + s.header_bottom)).Contains(io.MousePos);
        s.dragging = grip ? 2 : top ? 1 : 0;
        s.drag_mouse = io.MousePos;
        s.drag_from = s.dragging == 2 ? w->Size : w->Pos;
    }
    if (!s.dragging)
        return;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        s.dragging = 0;
        return;
    }
    ImVec2 d(io.MousePos.x - s.drag_mouse.x, io.MousePos.y - s.drag_mouse.y);
    if (!s.dragged && d.x * d.x + d.y * d.y < io.MouseDragThreshold * io.MouseDragThreshold)
        return;
    s.dragged = true;
    if (!s.floating) {
        s.floating = true;
        s.move_position = w->Pos;
    }
    if (s.dragging == 2) {
        s.custom_size = ImVec2(s.drag_from.x + d.x, s.drag_from.y + d.y);
        s.move_position = w->Pos;
    } else {
        float h = w->Size.y;
        s.move_position.x = std::clamp(s.drag_from.x + d.x, vp->WorkPos.x - width * .5f,
                                       vp->WorkPos.x + vp->WorkSize.x - width * .5f);
        s.move_position.y = std::clamp(s.drag_from.y + d.y, vp->WorkPos.y,
                                       vp->WorkPos.y + std::max(0.f, vp->WorkSize.y - h * .25f));
    }
    s.position_override = true;
}
} // namespace
bool settings_panel_take_forge(void) {
    bool requested = forge_requested;
    forge_requested = false;
    return requested;
}

void settings_panel_request_close() { request_exit.store(true); }
void settings_panel_request_back() { request_back.store(true); }
bool settings_panel_dirty() { return is_dirty.load(); }
int settings_panel_theme() { return s.editing ? s.draft.menu_theme : config_editable().menu_theme; }
int settings_panel_forge_scale() { return s.editing ? s.draft.forge_scale : config_editable().forge_scale; }
bool settings_panel_confirming() { return is_confirming.load() || request_exit.load(); }
bool settings_panel_key(int scancode) {
    if (!is_capturing.load())
        return false;
    captured_key = scancode;
    return true;
}
// Ownership has to precede NewFrame: native cancel/windowing runs there.
void settings_panel_before_frame(bool open) {
    if (!open && !request_exit.load())
        return;
    if (s.view == View::Keyboard && s.keyboard.plain_input) {
        // Native text editing owns cursor movement, selection and clipboard shortcuts.
        ImGui::SetKeyOwner(ImGuiKey_Escape, 0x6d686775, ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_GamepadFaceRight, 0x6d686775, ImGuiInputFlags_LockThisFrame);
        return;
    }
    const ImGuiKey keys[] = {ImGuiKey_GamepadFaceRight,
                             ImGuiKey_GamepadFaceLeft,
                             ImGuiKey_GamepadFaceUp,
                             ImGuiKey_GamepadL1,
                             ImGuiKey_GamepadR1,
                             ImGuiKey_GamepadDpadUp,
                             ImGuiKey_GamepadDpadDown,
                             ImGuiKey_GamepadDpadLeft,
                             ImGuiKey_GamepadDpadRight,
                             ImGuiKey_GamepadLStickUp,
                             ImGuiKey_GamepadLStickDown,
                             ImGuiKey_GamepadLStickLeft,
                             ImGuiKey_GamepadLStickRight,
                             ImGuiKey_Escape,
                             ImGuiKey_UpArrow,
                             ImGuiKey_DownArrow,
                             ImGuiKey_LeftArrow,
                             ImGuiKey_RightArrow,
                             ImGuiKey_Tab,
                             ImGuiKey_Home,
                             ImGuiKey_End};
    for (ImGuiKey key : keys)
        ImGui::SetKeyOwner(key, 0x6d686775, ImGuiInputFlags_LockThisFrame);
    if (s.view == View::Keyboard && !s.keyboard.plain_input) {
        ImGui::SetKeyOwner(ImGuiKey_Enter, 0x6d686775, ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_Space, 0x6d686775, ImGuiInputFlags_LockThisFrame);
    }
}
void settings_panel(bool *open) {
    if (!*open) {
        s.editing = false;
        is_dirty = false;
        is_confirming = false;
        is_capturing = false;
        capture_controller = false;
        return;
    }
    if (!s.editing) {
        s.draft = s.saved = config_editable();
        s.aspect_custom = false;
        s.editing = true;
        s.view = View::Main;
        s.origins.clear();
        s.focus.clear();
        s.focus_request = true;
        s.error.clear();
        s.saved_notice = false;
        s.floating = false;
        s.advanced = false;
        s.dropdown.open = false;
        s.help_row.clear();
        quest_keys();
        load_mods();
        cheats_rescan();
        load_cheats();
    }
    if (s.draft.ldn_autokick == s.saved.ldn_autokick)
        s.draft.ldn_autokick = s.saved.ldn_autokick = config_editable().ldn_autokick;
    if (ui_take_save_folder(s.draft.save_location, sizeof s.draft.save_location))
        s.saved_notice = false;
    const ItemBoxSnapshot *box = item_box_snapshot();
    if (items.session != box->session) {
        items.session = box->session;
        items.notice.clear();
        bool editing_item = s.view == View::Keyboard;
        for (const auto &origin : s.origins) editing_item |= origin.view == View::Keyboard;
        if (s.keyboard.item_quantity && editing_item) {
            first_page(ITEMS_PAGE);
            s.keyboard = {};
            s.error = tr("The active character changed. Open the quantity editor again.");
        }
    }
    if (request_exit.exchange(false) && s.view != View::Exit)
        push(View::Exit, "dialog.cancel");
    Config before = s.draft;
    ImGuiViewport *vp = ImGui::GetMainViewport();
    float scale = s.draft.menu_scale / 100.f;
    float base = ImGui::GetFontSize();
    float margin = std::min(16.f, vp->WorkSize.x * .025f);
    bool item_list = s.view == View::Main && s.page == ITEMS_PAGE;
    float width = std::min(vp->WorkSize.x - 2 * margin, base * scale * (item_list ? 88 : 56));
    bool sized = s.custom_size.x > 0;
    if (sized) {
        ImVec2 least(std::min(base * scale * 26, vp->WorkSize.x), std::min(base * scale * 14, vp->WorkSize.y));
        s.custom_size.x = std::clamp(s.custom_size.x, least.x, vp->WorkSize.x);
        s.custom_size.y = std::clamp(s.custom_size.y, least.y, vp->WorkSize.y);
        width = s.custom_size.x;
        ImGui::SetNextWindowSize(s.custom_size, ImGuiCond_Always);
    } else {
        ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0), ImVec2(width, vp->WorkSize.y - 2 * margin));
    }
    mouse_drag(vp, width);
    if (s.view == View::Move) {
        float x =
            (direction(ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight) ? 1 : 0) -
            (direction(ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft) ? 1 : 0);
        float y =
            (direction(ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown) ? 1 : 0) -
            (direction(ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp) ? 1 : 0);
        auto *w = ImGui::FindWindowByName("Settings##main");
        float h = w ? w->Size.y : 200;
        s.move_position.x = std::clamp(s.move_position.x + x * 16, vp->WorkPos.x,
                                       vp->WorkPos.x + std::max(0.f, vp->WorkSize.x - width));
        s.move_position.y = std::clamp(s.move_position.y + y * 16, vp->WorkPos.y,
                                       vp->WorkPos.y + std::max(0.f, vp->WorkSize.y - h));
        s.position_override = true;
    }
    if (s.position_override && s.floating) {
        ImGui::SetNextWindowPos(s.move_position, ImGuiCond_Always);
        s.position_override = false;
    }
    if (!s.floating)
        ImGui::SetNextWindowPos(
            ImVec2(vp->WorkPos.x + (vp->WorkSize.x - width) * .5f, vp->WorkPos.y + margin), ImGuiCond_Always);
    const Theme &look = theme();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, vec(look.panel));
    ImGui::PushStyleColor(ImGuiCol_Text, vec(look.text));
    ImGui::PushStyleColor(ImGuiCol_Border, vec(look.edge));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,
                        look.bar ? 12.f : look.game ? 0.f : ImGui::GetStyle().WindowRounding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,
                        look.bar ? 1.5f : look.game ? 2.f : ImGui::GetStyle().WindowBorderSize);
    ImGui::Begin("Settings##main", nullptr,
                 (sized ? 0 : ImGuiWindowFlags_AlwaysAutoResize) | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoResize);
    ImGui::SetWindowFontScale(scale);
    if (s.restore_scroll) {
        ImGui::SetScrollY(s.scroll);
        s.restore_scroll = false;
    }
    if (request_back.exchange(false) || pressed(ImGuiKey_GamepadFaceRight) || pressed(ImGuiKey_Escape))
        ask_back(open);
    if (s.dropdown.open && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !s.dropdown.hovered)
        close_dropdown();  // (a click elsewhere: on a row, it acts as it does with no dropdown open)
    bool pinned_guides = s.view == View::Main;
    bool clipped_body = false;
    auto *window = ImGui::GetCurrentWindow();
    float spacing = ImGui::GetStyle().ItemSpacing.y;
    GuideLayout guides = guide_layout(ImGui::GetContentRegionAvail().x);
    // pinned above the guides: the help of the row focused or pointed at, with room for the longest of the tab
    float help_area = pinned_guides && s.help_height > 0 ? s.help_height + spacing * 2 : 0;
    // Large text and the fourth guide must still leave room to navigate at least two rows.
    float help_limit = std::max(0.f, window->InnerClipRect.Max.y - window->Pos.y - s.header_bottom -
                                    guides.height - ImGui::GetFontSize() * 4.2f - spacing * 3);
    help_area = std::min(help_area, help_limit);
    s.guide_height = pinned_guides ? guides.height + help_area : 0;
    float guide_top =
        std::max(window->Pos.y + window->Size.y - ImGui::GetStyle().WindowPadding.y - guides.height,
                 window->InnerClipRect.Min.y);
    float help_top = std::max(guide_top - help_area, window->InnerClipRect.Min.y);
    if (pinned_guides)
        ImGui::PushClipRect(
            window->InnerClipRect.Min,
            ImVec2(window->InnerClipRect.Max.x, std::max(window->InnerClipRect.Min.y, help_top - spacing)), true);
    if (s.view == View::Main) {
        // Save from anywhere on the tab: the top face button, or Ctrl+S
        if (s.page != ITEMS_PAGE && (pressed(ImGuiKey_GamepadFaceUp) || (ImGui::GetIO().KeyCtrl && pressed(ImGuiKey_S))) && dirty() &&
            !s.dropdown.open)
            s.command = Command::Save;
        if (pressed(ImGuiKey_GamepadR1))
            first_page((s.page + 1) % PAGES);
        if (pressed(ImGuiKey_GamepadL1))
            first_page((s.page + PAGES - 1) % PAGES);
        const char *pages[] = {"Graphics", "Audio", "Controls", "Network", "Misc", "Mods", "Cheats", "Menu Options", "Item Box"};
        float avail = ImGui::GetContentRegionAvail().x;
        float fw = ImGui::GetFontSize();
        ImVec2 scrolling_start = ImGui::GetCursorScreenPos();
        ImVec2 tabs_start(scrolling_start.x, window->Pos.y + ImGui::GetStyle().WindowPadding.y);
        ImGui::SetCursorScreenPos(tabs_start);
        float gutter = fw * 2.1f; // Keep tab wrapping stable when the input device changes.
        float tabs_width = avail - gutter * 2;
        int columns = tabs_width / fw < 50 ? 4 : PAGES;
        float tabw = (tabs_width - ImGui::GetStyle().ItemSpacing.x * (columns - 1)) / columns;
        float tabh = fw * (columns == PAGES ? 2.7f : 2.1f);
        int lines = (PAGES + columns - 1) / columns;
        float tabs_height = tabh * lines + ImGui::GetStyle().ItemSpacing.y * (lines - 1);
        std::string box_summary = s.page == ITEMS_PAGE && box->ready ? item_box_summary(box) : "";
        float summary_wrap = avail - fw * .5f;
        float summary_height = box_summary.empty() ? 0 :
            ImGui::CalcTextSize(box_summary.c_str(), nullptr, false, summary_wrap).y + fw * .6f;
        float header_height = tabs_height + summary_height;
        auto *header = ImGui::GetWindowDrawList();
        {  // (over the rows scrolled under the tabs; inside the border, with the window's rounded top corners - the
           // right one left to the window where the scrollbar is)
            float border = window->WindowBorderSize;
            bool scrollbar = window->ScrollbarY;
            header->AddRectFilled(
                ImVec2(window->Pos.x + border, window->Pos.y + border),
                ImVec2(scrollbar ? window->InnerRect.Max.x : window->Pos.x + window->Size.x - border,
                       tabs_start.y + header_height + ImGui::GetStyle().ItemSpacing.y),
                look.game ? look.header : ImGui::GetColorU32(ImGuiCol_WindowBg) | IM_COL32_A_MASK, std::max(0.f, window->WindowRounding - border),
                scrollbar ? ImDrawFlags_RoundCornersTopLeft : ImDrawFlags_RoundCornersTop);
        }
        if (!guides.keyboard) {
            SettingsIcons::draw(header, ImVec2(tabs_start.x, tabs_start.y + (header_height - fw) * .5f), fw,
                                s.draft.button_icons, SettingsIcons::Left, 0);
            SettingsIcons::draw(
                header, ImVec2(tabs_start.x + avail - fw * 1.5f, tabs_start.y + (header_height - fw) * .5f), fw,
                s.draft.button_icons, SettingsIcons::Right, 0);
        }
        for (int i = 0; i < PAGES; i++) {
            if (i % columns)
                ImGui::SameLine();
            else
                ImGui::SetCursorPosX(tabs_start.x - ImGui::GetWindowPos().x + gutter);
            ImGui::PushID(i);
            ImVec2 p = ImGui::GetCursorScreenPos();
            bool active = s.page == i;
            ImGui::PushStyleColor(ImGuiCol_Button, vec(active ? look.tab_active : look.tab));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, vec(look.row_hover));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, look.rounding);
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            if (ImGui::Button("###tab", ImVec2(tabw, tabh)) && !s.dragged)
                first_page(i);
            ImGui::PopItemFlag();
            ImGui::PopStyleVar();
            // A label wraps at its spaces; one word wider than the tab is drawn smaller instead of
            // being cut in two
            const char *name = tr(pages[i]);
            float room = tabw - fw * .5f, size = fw;
            float word = ImGui::CalcTextSize(name).x;
            if (!strchr(name, ' ') && word > room) size = fw * room / word;
            auto label = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, room, name);
            // (Gold: the names centred, the other tabs dimmed, the active one underlined in its middle)
            bool named = look.bar || look.game;
            float indent = named ? (tabw - label.x) * .5f : fw * .25f;
            ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), size,
                                                ImVec2(p.x + indent, p.y + (tabh - label.y) * .5f),
                                                named ? (active ? look.accent_bright : look.text_dim) : look.text,
                                                name, nullptr, room);
            float inset = named ? tabw * .18f : 0;
            if (active)
                ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x + inset, p.y + tabh - 3),
                                                          ImVec2(p.x + tabw - inset, p.y + tabh), look.accent,
                                                          named && !look.game ? 2.f : 0.f);
            ImGui::PopStyleColor(2);
            ImGui::PopID();
        }
        if (look.bar) {  // (Gold: a rule under the tabs, gold at the sides and fading out in the middle)
            float y = tabs_start.y + header_height + ImGui::GetStyle().ItemSpacing.y * .5f;
            float mid = (window->InnerRect.Min.x + window->InnerRect.Max.x) * .5f;
            ImU32 clear = look.accent & ~IM_COL32_A_MASK;
            header->AddRectFilledMultiColor(ImVec2(tabs_start.x, y), ImVec2(mid, y + 2), look.accent, clear, clear,
                                            look.accent);
            header->AddRectFilledMultiColor(ImVec2(mid, y), ImVec2(tabs_start.x + avail, y + 2), clear, look.accent,
                                            look.accent, clear);
        }
        if (!box_summary.empty())
            header->AddText(ImGui::GetFont(), fw,
                ImVec2(tabs_start.x + fw * .25f, tabs_start.y + tabs_height + ImGui::GetStyle().ItemSpacing.y + fw * .25f),
                look.accent, box_summary.c_str(), nullptr, summary_wrap);
        ImGui::SetCursorScreenPos(
            ImVec2(scrolling_start.x, scrolling_start.y + header_height + ImGui::GetStyle().ItemSpacing.y));
        float body_top = tabs_start.y + header_height + ImGui::GetStyle().ItemSpacing.y;
        s.header_bottom = body_top - window->Pos.y;
        ImGui::PushClipRect(ImVec2(window->ClipRect.Min.x, std::min(body_top, window->ClipRect.Max.y)),
                            window->ClipRect.Max, true);
        clipped_body = true;
    } else {
        const char *title = s.view == View::Keyboard ? s.keyboard.title.c_str()
                                                       : tr(s.view == View::Exit      ? "Exit game?"
                                                            : s.view == View::Restart ? "Restart game?"
                                                            : s.view == View::Reset   ? "Reset this tab?"
                                                            : s.view == View::Move    ? "Move menu"
                                                            : s.view == View::Conflicts ? "Mod conflicts"
                                                            : s.view == View::KeyCapture ? capture_title
                                                            : s.view == View::PadPick ? "Press a button on the controller"
                                                            : s.view == View::Changelog ? "Release notes"
                                                                                      : "Unsaved changes");
        ImGui::TextWrapped("%s", title);
    }
    if (s.view == View::Keyboard && s.keyboard.plain_input) {
        if (s.keyboard.item_quantity && box->ready) {
            ImGui::PushStyleColor(ImGuiCol_Text, vec(look.accent));
            ImGui::TextWrapped("%s", item_box_summary(box).c_str());
            ImGui::PopStyleColor();
        }
        std::vector<char> buffer(s.keyboard.capacity + 1);
        SDL_strlcpy(buffer.data(), s.keyboard.buffer.c_str(), buffer.size());
        if (s.keyboard.input_focus) {
            ImGui::SetKeyboardFocusHere();
            s.keyboard.input_focus = false;
        }
        float font = ImGui::GetFontSize();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(font * .6f, font * .5f));
        ImGui::SetNextItemWidth(-1);
        bool submit = ImGui::InputText("##item-input", buffer.data(), buffer.size(),
                                      ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_EnterReturnsTrue);
        if (s.keyboard.buffer != buffer.data()) {
            s.keyboard.buffer = buffer.data();
            s.error.clear();
        }
        ImGui::TextWrapped("%s", tr("Copy the text, then press Ctrl+V to paste it here."));
        if (s.keyboard.item_quantity)
            ImGui::TextWrapped("%s", tr("0 or a positive number sets the total. A negative number subtracts that amount, for example -20."));
        bool apply = ImGui::Button(tr(s.keyboard.item_quantity ? "Apply quantity" : "Accept"));
        ImGui::SameLine();
        bool cancel = ImGui::Button(tr("Cancel"));
        ImGui::PopStyleVar();
        if (cancel) pop();
        else if ((submit || apply) && !accept_keyboard()) s.keyboard.input_focus = true;
    } else if (s.view == View::Keyboard) {
        ImGuiIO &io = ImGui::GetIO();
        for (ImWchar ch : io.InputQueueCharacters) {
            char utf8[5];
            int n = ImTextCharToUtf8(utf8, ch);
            utf8[n] = 0;
            insert(utf8);
        }
        if (pressed(ImGuiKey_Backspace, true))
            erase_previous();
        if (io.KeyCtrl && pressed(ImGuiKey_V)) {
            char *clip = SDL_GetClipboardText();
            if (clip) {
                insert(clip);
                SDL_free(clip);
            }
        }
        if (io.KeyCtrl && pressed(ImGuiKey_A))
            s.keyboard.select_all = true;
        if (pressed(ImGuiKey_Delete, true) && s.keyboard.select_all)
            erase_previous();
        else if (pressed(ImGuiKey_Delete, true) && s.keyboard.cursor < s.keyboard.buffer.size()) {
            size_t n = s.keyboard.cursor + 1;
            while (n < s.keyboard.buffer.size() && ((unsigned char)s.keyboard.buffer[n] & 0xc0) == 0x80)
                ++n;
            s.keyboard.buffer.erase(s.keyboard.cursor, n - s.keyboard.cursor);
        }
        if (pressed(ImGuiKey_GamepadL1, true) && s.keyboard.cursor) {
            --s.keyboard.cursor;
            while (s.keyboard.cursor && ((unsigned char)s.keyboard.buffer[s.keyboard.cursor] & 0xc0) == 0x80)
                --s.keyboard.cursor;
        }
        if (pressed(ImGuiKey_GamepadR1, true) && s.keyboard.cursor < s.keyboard.buffer.size()) {
            ++s.keyboard.cursor;
            while (s.keyboard.cursor < s.keyboard.buffer.size() &&
                   ((unsigned char)s.keyboard.buffer[s.keyboard.cursor] & 0xc0) == 0x80)
                ++s.keyboard.cursor;
        }
        if (pressed(ImGuiKey_Enter))
            accept_keyboard();
        if (s.view == View::Keyboard) {
            auto text = s.keyboard.buffer;
            text.insert(s.keyboard.cursor, "|");
            ImGui::TextWrapped("%s", text.c_str());
        }
    }
    if (s.view == View::Changelog) changelog_box(ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing());
    auto rows = rows_for_view(open);
    std::vector<Row> options;  // (a dropdown open: the controller moves in it)
    if (s.dropdown.open)
        options = dropdown_rows();
    if (s.view == View::Move)
        focus("move.accept");
    else
        navigate(s.dropdown.open ? options : rows, s.dropdown.open);
    draw_rows(rows);
    float help_wrap = window->InnerRect.GetWidth() - 2 * ImGui::GetStyle().WindowPadding.x;
    std::string help;
    if (s.view == View::Main) {  // (the row moved to, or the one the mouse moved onto)
        static std::string last_focus;
        if (s.focus != last_focus || s.help_row.empty())
            last_focus = s.help_row = s.focus;
        ImVec2 moved = ImGui::GetIO().MouseDelta;
        if ((moved.x || moved.y) && !s.hovered.empty())
            s.help_row = s.hovered;
        const std::string &id = s.dropdown.open ? s.dropdown.row : s.help_row;
        float tallest = 0;
        for (const auto &r : rows) {
            std::string text = help_text(r);
            if (!text.empty())
                tallest = std::max(tallest, ImGui::CalcTextSize(text.c_str(), nullptr, false, help_wrap).y);
            if (r.id == id)
                help = text;
        }
        s.help_height = tallest;
    } else
        s.help_height = 0;
    if (s.command != Command::None) {
        auto cmd = s.command;
        s.command = Command::None;
        if (cmd == Command::Save && save())
            focus("reset");
    }
    if (!equal(before, s.draft) && dirty())
        s.saved_notice = false;
    if (ui_action_failed())
        s.error = tr("Restart failed. The game is still running.");
    if (!s.error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, vec(look.warn));
        ImGui::TextWrapped("%s", s.error.c_str());
        ImGui::PopStyleColor();
    } else if (s.saved_notice)
        ImGui::TextUnformatted(tr((config_restart_required(&s.draft) || mods_restart()) ? "Saved - restart pending" : "Saved"));
    if (s.view == View::Main) {
        if (s.page == ITEMS_PAGE) {
            if (!items.notice.empty()) ImGui::TextWrapped("%s", tr(items.notice.c_str()));
            ImGui::TextWrapped("%s", tr("Quantities are totals across all stacks. Changes apply immediately; use the game's save command to keep them."));
        }
        if (s.page == 0 && (s.draft.fsr || g_config.fsr))
            ImGui::TextWrapped("%s", tr("Temporal upscaling overrides MSAA and FXAA while active."));
        if (s.page == MODS_PAGE)
            ImGui::TextWrapped("%s", tr("Mods load from top to bottom: a later mod wins. Select a conflict to choose which mod is used. Press Save, then restart."));
        if (s.page == CHEATS_PAGE) {
            ImGui::PushStyleColor(ImGuiCol_Text, vec(theme().warn));
            ImGui::TextWrapped("%s", tr("Online: only use cheats when everyone in the lobby agrees to it."));
            ImGui::PopStyleColor();
            ImGui::TextWrapped("%s", tr("Save applies cheat toggles. Turning off a cheat restores the game code it changed. Reopen Settings to pick up added, edited or removed cheat files."));
        }
        if (std::any_of(rows.begin(), rows.end(), [](const Row &r) { return r.cold; }))  // (the rows with " *")
            ImGui::TextUnformatted(tr("* Restart required"));
        // Keep scroll space for the pinned hints so the last action can scroll fully above them.
        ImGui::Dummy(ImVec2(1, guides.height + help_area + ImGui::GetStyle().ItemSpacing.y));
    }
    if (clipped_body)
        ImGui::PopClipRect();
    if (pinned_guides)
        ImGui::PopClipRect();
    if (pinned_guides && help_area > 0) {
        auto *draw = window->DrawList;
        float x0 = window->InnerRect.Min.x, x1 = window->InnerRect.Max.x, pad = ImGui::GetStyle().WindowPadding.x;
        draw->AddRectFilled(ImVec2(x0, help_top - spacing), ImVec2(x1, guide_top),
                            ImGui::GetColorU32(ImGuiCol_WindowBg) | IM_COL32_A_MASK);
        draw->AddLine(ImVec2(x0 + pad, help_top), ImVec2(x1 - pad, help_top), look.divider);
        if (!help.empty()) {
            float font = ImGui::GetFontSize(), size = font;
            float room = std::max(0.f, guide_top - help_top - spacing * 2);
            while (size > font * .5f && ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, help_wrap, help.c_str()).y > room)
                size = std::max(font * .5f, size - .5f);
            draw->PushClipRect(ImVec2(x0 + pad, help_top), ImVec2(x1 - pad, guide_top), true);
            draw->AddText(ImGui::GetFont(), size, ImVec2(x0 + pad, help_top + spacing),
                          look.text_dim, help.c_str(), nullptr, help_wrap);
            draw->PopClipRect();
        }
    }
    if (pinned_guides && s.view == View::Main)
        draw_guides(window, guides, guide_top);
    if (s.view != View::Main)
        s.header_bottom = ImGui::GetStyle().WindowPadding.y + ImGui::GetFontSize() * 1.5f;
    draw_frame(window, look);
    draw_grip(window, look);
    ImGui::End();
    if (s.dropdown.open && s.dropdown.anchored && !options.empty())
        draw_dropdown(options, scale, base);
    else
        s.dropdown.hovered = false;
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(3);
    is_dirty = *open && (dirty() || pending_text());
    is_confirming = *open && confirmation();
    is_capturing = *open && s.view == View::KeyCapture;
    capture_controller = *open && s.view == View::PadPick;
    if (!*open)
        s.editing = false;
}

bool settings_panel_controller_capture(void) { return capture_controller.load(); }

void settings_panel_controller(const char *value) {
    if (!capture_controller.load()) return;
    SDL_LockSpinlock(&controller_lock);
    SDL_strlcpy(controller_choice, value, sizeof controller_choice);
    SDL_UnlockSpinlock(&controller_lock);
}
