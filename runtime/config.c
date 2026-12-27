// Player settings (config.h): mhgurecomp.ini in the game folder (next to the executable, or MHGU_HOME; with a game
// folder argument, the current folder). A missing file is written with the defaults, so
// deleting it resets everything; keys that are missing or not understood keep their defaults (the log says which).
//   MHGU_CONFIG=<path>   another settings file
//   MHGU_WINDOW=WxH      windowed at that size, MHGU_RENDER=WxH  3D resolution, MHGU_MSAA=1|2|4|8, MHGU_FXAA=0|1,
//                        MHGU_RT16=0|1 (SmoothGradients), MHGU_FIX_KERNING=0|1, MHGU_BOLD_TEXT=0|1, MHGU_HDR=0|1,
//                        MHGU_PAD_POSITIONAL=0|1 (test runs; override the file)
#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <SDL3/SDL.h>

#include "config.h"
#include "rt.h"

#ifdef __ANDROID__
#define HDR_SCENE_DEFAULT 0
#define HDR_SCENE_DEFAULT_INI "Off"
#else
#define HDR_SCENE_DEFAULT 1
#define HDR_SCENE_DEFAULT_INI "On"
#endif
// [Anti-aliasing] FXAA: off by default on Android
#ifdef __ANDROID__
#define FXAA_DEFAULT 0
#define FXAA_DEFAULT_INI "Off"
#else
#define FXAA_DEFAULT 1
#define FXAA_DEFAULT_INI "On"
#endif
#define CONFIG_DEFAULT_VALUES \
    /* [Graphics] */ \
    .display_mode = DISPLAY_BORDERLESS, \
    .width = 1920, \
    .height = 1080, \
    .render_w = 0, \
    .render_h = 0, \
    .fps = 60, \
    .vsync = VSYNC_LOW_LATENCY, \
    .msaa = 1, \
    .fxaa = 1, \
    .aspect_ratio = 0.0f, \
    .fov = 1.0f, \
    .ui_anchor = UI_CENTER, \
    .fsr = 0, \
    .fsr_quality = FSR_NATIVE, \
    .fsr_sharpness = 0.8f, \
    .fsr_objmotion = 1, \
    .fsr_reactive = 0.9f, \
    .fsr_animsurf = 1, \
    .fsr_upscaler = FSR_UP_3, \
    .shader_prewarm = 1, \
    .draw_distance = 1.0f, \
    .fxaa_mode = FXAA_ORIGINAL, \
    .smooth_gradients = 0, \
    .aniso = 1,                                                                                     \
    .hdr = 0,                                                                                   \
    .hdr_peak = 1000.0f,                                                                        \
    .hdr_game = 203.0f,                                                                         \
    .hdr_ui = 203.0f,                                                                           \
    .hdr_tonemap = HDR_TONEMAP_RENODRT,                                                         \
    .hdr_gamma = HDR_GAMMA_22,                                                                  \
    .hdr_exposure = 0.65f,                                                                      \
    .hdr_highlights = 60.0f,                                                                    \
    .hdr_shadows = 50.0f,                                                                       \
    .hdr_contrast = 50.0f,                                                                      \
    .hdr_saturation = 50.0f,                                                                    \
    .hdr_highlight_saturation = 82.0f,                                                          \
    .hdr_flare = 0.0f,                                                                          \
    .hdr_bloom = 100.0f,                                                                        \
    .hdr_scene = HDR_SCENE_DEFAULT,                                                             \
    .hdr_format = HDR_FORMAT_AUTO,                                                              \
    .hdr_analysis = 0,                                                                          \
    .dlss_nr = 0, \
    .nr_intensity = 0.5f, \
    .nr_runtime = NR_RUNTIME_AUTO, \
    .nr_preset = NR_PRESET_A, \
    .nr_style = 0, \
    .nr_structure = 1.0f, \
    .nr_tone = 0.0f, \
    .nr_skin = 0.0f, \
    .nr_auto_mask = 1, \
    .nr_layers = 1, \
    .frame_generation = FG_OFF, \
    .dlss_frames = 1, \
    .loading_indicator = 1, \
    /* [Controls] */ \
    .face_buttons = FACE_POSITION, \
    .background_input = 1, \
    .button_icons = 0, \
    .menu_confirm = MENU_CONFIRM_ORIGINAL, \
    .combo_window = COMBO_LENIENT, \
    .input_mode = INPUT_ORIGINAL, \
    .chat_key = "/", \
    .ask_input = 1, \
    .menu_chord = 1, \
    /* [Mouse] */ \
    .mouse_sensitivity = 1.0f, \
    .mouse_conversion = MOUSE_CONVERSION_DEFAULTS, \
    /* [Multiplayer] */ \
    .ldn_port = 39500, \
    .ldn_join = "", \
    .sync_small_monsters = 0, \
    .ldn_server = "", \
    .ldn_key = "", \
    .ldn_direct = 1, \
    .ldn_ryu_serve_port = 30456, \
    .ldn_room_serve_port = 24872, \
    .discord = 1, \
    .discord_hunter = 1, \
    .ldn_friend_requests = 1, \
    .lag_compensation = 1, \
    .share_urgent = 1, \
    .share_deviant = 1, \
    /* [Village Quests and Monster HP] */ \
    .village_in_hub = 1, \
    .hp = {{1, 1, 1, 1}, 2}, \
    /* [Bonus Content] */ \
    .bonus_content = 1, \
    /* [Audio] */ \
    .fix_walk_cycle = 1, \
    .stick_camera_smoothing = 1, \
    .stick_deadzone = {39, 39}, \
    .controller = "Auto", \
    .pause_key = "Pause", \
    .forge_key = "Insert", \
    .title_back_exit = 1, \
    .quest_hold_send = 1, \
    .audio_output = AUDIO_OUT_STEREO, \
    .backups_on = 1, \
    .save_backups = 10, \
    .backup_location = "", \
    .volume = 100, \
    .mute_in_background = 0, \
    /* [Application] */ \
    .language = MENU_LANG_GAME, \
    .menu_scale = 100, \
    .forge_scale = 100, \
    .confirm_exit = 1, \
    .updates = UPDATES_ASK, \
    .menu_theme = THEME_HUNTER, \
    .performance_overlay = {0, PERF_TOP_RIGHT, 30},
Config g_config = {CONFIG_DEFAULT_VALUES};
Config config_defaults(void) { Config c = {CONFIG_DEFAULT_VALUES}; return c; }
uint32_t g_render_size[2] = {1920, 1080};
uint32_t g_render_host[2] = {1920, 1080};
float g_rscale[2] = {1.0f, 1.0f};
uint32_t g_gpu_pool_size = 0x35200000u;  // the game's GPU pool for render targets and textures (gen.py PATCHES)
float g_render_aspect = 16.0f / 9.0f;
float g_fov_scale = 1.0f;
uint32_t g_ui_size[2] = {1280, 720};
float g_ui_anchor_aspect = 16.0f / 9.0f;
uint32_t g_fsr_output[2];
float g_fsr_lod_bias;

static const char DEFAULT_INI[] =
    "; MHGU Recomp settings. Delete this file to reset to default settings, the file is regenerated.\n"
    "\n"
    "[Graphics]\n"
    "; Disable optional graphics features to work around driver instability. Requires a restart.\n"
    "CompatibilityMode = Off\n"
    "\n"
    "; UI lettering and village walking animation fixes.\n"
    "FixKerning = On\n"
    "FixWalkCycle = On\n"
    "BoldText = Off\n"
    "\n"
    "; Fullscreen, Windowed, Borderless\n"
    "Mode = Borderless\n"
    "\n"
    "; Resolution (WxH)\n"
    "Resolution = 1920x1080\n"
    "\n"
    "; Rendering resolution (WxH)\n"
    "; Higher = sharper (for supersampling)\n"
    "; Default: Auto\n"
    "RenderResolution = Auto\n"
    "\n"
    "; Set to 16:9 to preserve the game's native aspect ratio\n"
    "; Default: Auto\n"
    "AspectRatio = Auto\n"
    "\n"
    "; Field of view\n"
    "; Between 0.5 and 2\n"
    "; Default: 1.0\n"
    "FOV = 1.0\n"
    "\n"
    "; At resolutions wider than 16:9, determines where the HUD goes\n"
    "; Center, Edges\n"
    "; Default: Center\n"
    "UIAnchor = Center\n"
    "\n"
    "\n"
    "; Multi-Sample Anti Aliasing, cycle modes with F7 key\n"
    "; Off, 2x, 4x, 8x\n"
    "; Default: Off\n"
    "MSAA = Off\n"
    "\n"
    "; GU's default FXAA\n"
    "; Default: On\n"
    "FXAA = On\n"
    "\n"
    "; Which FXAA: Original is GU's own, 3_11 is FXAA 3.11, which keeps textures sharper\n"
    "; Original, 3_11\n"
    "; Default: Original\n"
    "FXAAMode = Original\n"
    "\n"
    "\n"
    "; Temporal upscaling / AA master switch (legacy key: FSR)\n"
    "; Default: Off\n"
    "TemporalUpscaling = Off\n"
    "\n"
    "; Which upscaler to use (FSR3 is FSR 3.1)\n"
    "; FSR3, FSR4, DLSS (NativeAA selects DLAA), XeSS\n"
    "; Default: FSR3\n"
    "Upscaler = FSR3\n"
    "\n"
    "; Temporal upscaling quality (DLSS NativeAA selects DLAA)\n"
    "; NativeAA (DLSS: DLAA), Quality, Balanced, Performance, UltraPerformance\n"
    "; Default: NativeAA\n"
    "UpscaleQuality = NativeAA\n"
    "\n"
    "; Vulkan frame generation: Off, FSR, DLSS. Restart to change.\n"
    "FrameGeneration = Off\n"
    "; DLSS generated frames per real frame. 1 means 2x displayed FPS.\n"
    "DLSSGeneratedFrames = 1\n"
    "\n"
    "; Independent DLSS 5 Neural Rendering, before the HUD; needs nvngx_dlssnr.dll\n"
    "; Does not require the temporal upscaling switch above\n"
    "; Default: Off\n"
    "NeuralRendering = Off\n"
    "\n"
    "; Auto chooses the DLSS 5 runtime for the GPU. Official and SM89 override Auto.\n"
    "; INI-only: close the game before changing this option; no F1 selector\n"
    "; Default: Auto\n"
    "NRRuntime = Auto\n"
    "\n"
    "; DLSS 5 model preset: A (original), B (lower GPU cost)\n"
    "; If the selected DLL lacks B, use A for this session\n"
    "; Takes effect after restarting the game\n"
    "; Default: A\n"
    "NRPreset = A\n"
    "\n"
    "; Overall strength requested from the NR model; separate from effect layers\n"
    "; Between 0 and 2; Save applies immediately\n"
    "; Default: 0.5\n"
    "NRIntensity = 0.5\n"
    "\n"
    "; Model style: Standard (0), Natural (1), Cinematic (2)\n"
    "; Changes the runtime's style input; Save applies immediately\n"
    "; Default: Standard\n"
    "NRStyle = Standard\n"
    "\n"
    "; Local structure and fine-detail strength requested from the model\n"
    "; Between 0 and 2; Save applies immediately\n"
    "; Default: 1\n"
    "NRLocalStructure = 1\n"
    "\n"
    "; Local tone and lighting-change strength requested from the model\n"
    "; Between 0 and 2; Save applies immediately\n"
    "; Default: 0\n"
    "NRLocalTone = 0\n"
    "\n"
    "; Structure strength in skin regions identified by Auto Mask\n"
    "; 0 requests no skin-structure enhancement; other NR changes can remain\n"
    "; Between 0 and 2; Save applies immediately\n"
    "; Default: 0\n"
    "NRSkinStructure = 0\n"
    "\n"
    "; Use the NR runtime's automatic skin mask for Skin structure\n"
    "; On or Off; Save applies immediately\n"
    "; Default: On\n"
    "NRAutoMask = On\n"
    "\n"
    "; Effect strength: 1 = original NR, 2 = 1.25x residual, 3 = 1.5x residual\n"
    "; One model evaluation per scene frame at every setting; not repeated inference\n"
    "; Between 1 and 5; Save applies immediately\n"
    "; Default: 1\n"
    "NRLayers = 1\n"
    "\n"
    "; FSR's sharpening filter strength\n"
    "; Between 0 to 1\n"
    "; Default: 0.8\n"
    "Sharpness = 0.8\n"
    "\n"
    "; FSR Object Motion, reduces smearing\n"
    "; Default: On\n"
    "ObjectMotion = On\n"
    "\n"
    "; Reactive anti-ghosting\n"
    "; Between 0 and 1\n"
    "; Default: 0.9\n"
    "Reactive = 0.9\n"
    "\n"
    "; Animated surface textures skip FSR's frame history to avoid smearing\n"
    "; Default: On\n"
    "AnimSurf = On\n"
    "\n"
    "\n"
    "; How far away people in the villages and the Hubs are still drawn: 1 is the game's distance, 2 twice as far,\n"
    "; 0.5 half as far, 0 no limit\n"
    "; Between 0 and 10\n"
    "; Default: 1.0\n"
    "DrawDistance = 1.0\n"
    "\n"
    "; Keeps textures sharp at slanted viewing angles in 3D.\n"
    "; Off uses the game's sampler settings.\n"
    "; Off, 2x, 4x, 8x, 16x\n"
    "; Default: Off\n"
    "AnisotropicFiltering = Off\n"
    "\n"
    "; Renders the picture with 16 bits per colour instead of 8, so dark skies and soft glows show no colour bands.\n"
    "; Costs GPU time: about 1 ms a frame at 1600x1000, more at higher resolutions\n"
    "; Default: Off\n"
    "SmoothGradients = Off\n"
    "\n"
    "\n"
    "; Framerate cap\n"
    "; Between 30 and 240\n"
    "; Default: 60\n"
    "FPS = 60\n"
    "\n"
    "; Off: least delay, but the picture can tear. For FPS above your refresh rate.\n"
    "; On (Low latency): no tearing; may stutter when FPS equals your refresh rate.\n"
    "; Smooth: steadiest when FPS equals your refresh rate; one frame more delay.\n"
    "; DLSS frame generation requires immediate presentation and overrides VSync.\n"
    "; Default: On (Low latency)\n"
    "VSync = On\n"
    "\n"
    "; Translate all of the game's shaders in the background at startup, so fewer things are drawn black the first time\n"
    "; they appear. The first start does this in about 20 seconds while the logos play; it needs about 340 MB in the cache folder.\n"
    "; Default: On\n"
    "ShaderPrewarm = On\n"
    "; Show loading and shader preparation in the game window.\n"
    "LoadingIndicator = On\n"
    "\n"
    "\n"
    "[Controls]\n"
    "; Stick dead zones (percent), controller choice and host shortcuts.\n"
    "LeftStickDeadzone = 39\n"
    "RightStickDeadzone = 39\n"
    "; Keep the game's right-stick camera smoothing. Off makes the stick respond immediately.\n"
    "StickCameraSmoothing = On\n"
    "Controller = Auto\n"
    "PauseKey = Pause\n"
    "ForgeMenuKey = Insert\n"
    "TitleBackExit = On\n"
    "\n"
    "; Controller face button layout. Set to \"Label\" to reverse A/B and X/Y on XBox controllers to match the button prompts (not recommended)\n"
    "; Position, Label\n"
    "; Default: Position\n"
    "FaceButtons = Position\n"
    "\n"
    "; Input and prompt mode (restart). Original keeps upstream keyboard bindings and controller icons.\n"
    "; Original, Keyboard_Mouse_Input\n"
    "InputMode = Original\n"
    "; Ask which input mode to use before loading the game. Off reuses InputMode.\n"
    "; On, Off; Default: On\n"
    "AskInputOnStartup = On\n"
    "; Allow Plus and Minus to open the settings menu. F1 is always available.\n"
    "MenuChord = On\n"
    "\n"
    "\n"
    "; Keyboard/mouse bindings and prompts follow the equipped weapon automatically.\n"
    "; Bowguns/Bow use Ranged; other weapons and Prowler use Melee.\n"
    "\n"
    "; Confirm button in the settings menu (F1, or Minus + Plus on a controller). The game's own menus are unchanged.\n"
    "; Original, South (bottom button), East (right button)\n"
    "; Default: Original\n"
    "MenuConfirm = Original\n"
    "\n"
    "; Controller input is also registered if the window is out of focus\n"
    "; Default: On\n"
    "BackgroundInput = On\n"
    "\n"
    "; How long the game waits for a second button after the first, for inputs like X+A. Lenient: as long as at 30 fps\n"
    "; (on the Switch) at any frame rate. Strict: a fixed number of frames, so the higher the frame rate, the closer\n"
    "; together both buttons have to be pressed\n"
    "; Lenient, Strict\n"
    "; Default: Lenient\n"
    "ComboInputWindow = Lenient\n"
    "\n"
    "; The key that opens a line of chat, anywhere (in a quest too): a key's name as the settings menu shows it, or\n"
    "; nothing for none\n"
    "; Default: /\n"
    "ChatKey = /\n"
    "\n"
    "; Pause/Suspend: the key that pauses the game and resumes it (Esc and Enter resume it too). Offline only: not in a\n"
    "; hub or with Hunter Search, and not while the game saves. A key's name as the settings menu shows it, or nothing\n"
    "; for none\n"
    "; Default: Pause\n"
    "PauseKey = Pause\n"
    "\n"
    "; The key that opens and closes the Forge menu (the Forge plugins' settings). Numpad 0 with Num Lock off counts as\n"
    "; Insert. A key's name as the settings menu shows it, or nothing for none (the settings' Mods tab still opens it)\n"
    "; Default: Insert\n"
    "ForgeMenuKey = Insert\n"
    "\n"
    "[Mouse]\n"
    "; Mouse sensitivity\n"
    "; Default: 1.0\n"
    "MouseSensitivity = 1.0\n"
    "\n"
    "[MouseConversion]\n"
    "; Keyboard_Mouse_Input compatibility cameras only (village, Ballista, Prowler special aim).\n"
    "; Direct quest/gun/Bow/Binocular angles do not use these parameters. Restart after edits.\n"
    "; [Mouse] MouseSensitivity multiplies input speed in both layouts.\n"
    "; Minimum averaging window in milliseconds (1-50, default 8). Larger is smoother but stops later.\n"
    "; The actual window spans whole frame intervals; slower frames can make it longer, up to 100 ms.\n"
    "MinWindowMs = 8.0\n"
    "\n"
    "; Relative motion counts/second reaching full stick at sensitivity 1 (100-100000, default 1500).\n"
    "; Higher is slower. The full-stick threshold is FullStickSpeed / MouseSensitivity.\n"
    "FullStickSpeed = 1500.0\n"
    "\n"
    "; Output stick magnitude added to cross the game's dead zone (0-0.95, default 0.40).\n"
    "; Raising it makes the initial response stronger; too low may leave small movements inside the game dead zone.\n"
    "DeadzoneCompensation = 0.40\n"
    "\n"
    "; Ranged while holding RMB or E: minimum tilt on each moving axis (0-0.95, default 0.50).\n"
    "; The default crosses the right-stick direction-button threshold without changing game aiming logic.\n"
    "; Zero uses the ordinary radial conversion. Shift sprint does not select this profile.\n"
    "AimDeadzoneCompensation = 0.50\n"
    "\n"
    "; Cutoff in normalized speed = counts/s * MouseSensitivity / FullStickSpeed (0-0.1, default 0).\n"
    "; Zero preserves every nonzero movement; it does not disable the game's dead zone.\n"
    "LowSpeedCutoff = 0.0\n"
    "\n"
    "; Weight of a newly measured frame interval (0.01-1, default 0.25).\n"
    "; Higher follows FPS changes faster. This smooths the frame-time estimate, not mouse velocity.\n"
    "FrameTimeSmoothing = 0.25\n"
    "\n"
    "[HDR]\n"
    "; HDR pauses temporal upscaling, neural rendering and frame generation. Their settings are kept.\n"
    "; Default: Off\n"
    "HDR = Off\n"
    "\n"
    "; The brightest level your display can show.\n"
    "PeakBrightness = 1000\n"
    "\n"
    "; The brightness of white in the game picture.\n"
    "GameBrightness = 203\n"
    "\n"
    "; The brightness of the HUD, menus and overlays.\n"
    "UIBrightness = 203\n"
    "\n"
    "; RenoDRT rolls highlights smoothly toward the display peak.\n"
    "ToneMapper = RenoDRT\n"
    "\n"
    "; Choose sRGB (Off), gamma 2.2 or BT.1886.\n"
    "GammaCorrection = 2.2\n"
    "\n"
    "; Changes the picture brightness before tone mapping.\n"
    "Exposure = 0.65\n"
    "\n"
    "; HDR colour grading. A value of 50 keeps the game's original setting.\n"
    "Highlights = 60\n"
    "Shadows = 50\n"
    "Contrast = 50\n"
    "Saturation = 50\n"
    "HighlightSaturation = 82\n"
    "\n"
    "; Raises the darkest parts of the picture.\n"
    "Flare = 0\n"
    "\n"
    "; Sets the strength of the glow around bright lights.\n"
    "Bloom = 100\n"
    "\n"
    "; Keeps the scene's highlights in floating-point render targets.\n"
    "UnclampedScene = " HDR_SCENE_DEFAULT_INI "\n"
    "\n"
    "; Auto prefers HDR10 and falls back to scRGB when available.\n"
    "HDRFormat = Auto\n"
    "\n"
    "; Shows measured brightness, colour gamut and a waveform.\n"
    "Analysis = Off\n"
    "\n"
    "[Multiplayer]\n"
    "; Which port to host/join hubs on (TCP and UDP)\n"
    "; Default: 39500\n"
    "Port = 39500\n"
    "\n"
    "; IP Address of the host to join. Use IP:Port if it doesn't match the port above.\n"
    "; Can be multiple IP addresses, comma-separated\n"
    "; Default:\n"
    "Join =\n"
    "\n"
    "; Hub server for playing over the internet without port forwarding: hubs you create are listed there, and\n"
    "; Search Hubs shows its hubs next to the LAN's. host or host:port (default port 39510).\n"
    "; Empty: the default server. Off: no internet hubs.\n"
    "; Default:\n"
    "Server =\n"
    "\n"
    "; Matchmaking key: hubs are only seen by players with the same key, so friends who all enter the same key\n"
    "; only see each other's hubs. Empty: public, your hubs are seen by (and you see) everyone without a key.\n"
    "; Default:\n"
    "Key =\n"
    "\n"
    "; Send hub game traffic directly when both players allow it. They can see each other's IP address. Otherwise use the hub server.\n"
    "Direct = On\n"
    "\n"
    "; Sync small monsters between players in multiplayer.\n"
    "; Default: Off\n"
    "SyncSmallMonsters = Off\n"
    "; Use the attacking hunter's hit result when both clients enable this.\n"
    "; Emulator players need the Lag Compensation Forge plugin.\n"
    "LagCompensation = On\n"
    "; Experimental: while hosting, kick players using weapon types, styles or moves this game lacks.\n"
    "AutokickCheaters = Off\n"
    "; Count an unlocked Urgent quest cleared as a guest in your own save.\n"
    "ShareUrgentCredit = On\n"
    "; Count an unlocked Deviant quest cleared as a guest in your own save.\n"
    "ShareDeviantCredit = On\n"
    "; Let other hunters see your friend code in shared hubs and send friend requests.\n"
    "FriendRequests = On\n"
    "FriendOnlineNotices = Off\n"
    "FriendHubNotices = Off\n"
    "; Online, DoNotDisturb or Offline. Offline hides your presence from friends while you can still see theirs.\n"
    "FriendStatus = Online\n"
    "\n"
    "; Run a local Ryujinx LDN server. Ryujinx players connect to this PC and search for hubs in Local Play.\n"
    "RyuServe = Off\n"
    "\n"
    "; The TCP port Ryujinx players connect to. Default 30456.\n"
    "RyuServePort = 30456\n"
    "\n"
    "; Run a local room for suyu, Eden and Citron. Their players join this PC's room and search for hubs.\n"
    "RoomServe = Off\n"
    "\n"
    "; The UDP port room players connect to. Default 24872.\n"
    "RoomServePort = 24872\n"
    "\n"
    "; Password of the hosted or joined room. Leave empty for no password.\n"
    "RoomPassword = \n"
    "\n"
    "; A private Ryujinx group uses Ryujinx- followed by 8 hexadecimal digits. Leave empty for public lobbies.\n"
    "RyuPassphrase = \n"
    "\n"
    "; Ryujinx LDN servers to search, separated by commas. Enter each as host or host:port.\n"
    "RyuServers = \n"
    "\n"
    "; Ryujinx LDN server for hubs you create. Leave empty to use the local server when enabled.\n"
    "RyuHost = \n"
    "\n"
    "; Emulator room to join while Local Play is open. Enter host or host:port.\n"
    "RoomServer = \n"
    "\n"
    "; Make each hub you host available to players in the joined room.\n"
    "RoomHost = Off\n"
    "\n"
    "; Your player name as displayed in the emulator room.\n"
    "RoomName = \n"
    "\n"
    "; Show your current activity on your Discord profile while the Discord desktop app is running.\n"
    "DiscordRichPresence = On\n"
    "\n"
    "; Include the hunter's name and rank in Discord activity.\n"
    "DiscordShowHunter = On\n"
    "\n"
    "[Monster HP]\n"
    "; Playercount-specific HP multipliers for monsters in Hub quests.\n"
    "; Scales large monster health and the HP of its breakable parts.\n"
    "; When joining a hub, the host's scaling settings are always used.\n"
    "; Default: 1.0\n"
    "1Player = 1.0\n"
    "2Players = 1.0\n"
    "3Players = 1.0\n"
    "4Players = 1.0\n"
    "\n"
    "; (Optional: quest-specific HP multipliers go here. Comma-separated per playercount, 1 line per quest. Example:)\n"
    "; Quest10107 = 1.0, 1.0, 1.0, 1.0\n"
    "\n"
    "[Village Quests]\n"
    "; Press L/R in the Hub while selecting a quest to swap to the Village Quest list instead, letting you play Village quests in multiplayer.\n"
    "; Default: On\n"
    "VillageQuestsInHub = On\n"
    "\n"
    "; When playing a Village Quest from the Hub, first multiply the monster HP by this amount.\n"
    "; This amount is then scaled again by the [Monster HP] settings.\n"
    "; Default: 2.0\n"
    "HubHP = 2.0\n"
    "\n"
    "[Bonus Content]\n"
    "; If enabled, the free online downloadable content (Event Quests, item packs, Palicoes) are automatically copied from the provided savegame inside the `bonus/` folder into your own savegame.\n"
    "; This only happens if your savegame hasn't received any downloadable content yet.\n"
    "; Default: On\n"
    "BonusContent = On\n"
    "\n"
    "[Audio]\n"
    "; Output: Stereo or 5.1. Leave Device empty to follow the system's default.\n"
    "Output = Stereo\n"
    "Device = \n"
    "\n"
    "; Volume of the whole game\n"
    "; Between 0 (mute) and 100\n"
    "; Default: 100\n"
    "Volume = 100\n"
    "\n"
    "; Mute the game while its window is in the background (not focused)\n"
    "; Default: Off\n"
    "MuteInBackground = Off\n"
    "\n"
    "[Quest Rewards]\n"
    "; Hold A or the left mouse button to send items to the Item Box.\n"
    "HoldASend = On\n"
    "\n"
    "[Save Backups]\n"
    "; Keep ten completed save_0 copies in the save folder's backups directory by default.\n"
    "Backups = On\n"
    "BackupsKept = 10\n"
    "BackupLocation = \n"
    "\n"
    "[Application]\n"
    "; Experimental x64 JIT for interpreted guest code. Restart to apply.\n"
    "JIT = Off\n"
    "\n"
    "; Folder containing save_0. Empty uses the usual save folder. Restart to apply. Existing saves are not moved.\n"
    "SaveLocation =\n"
    "\n"
    "; Ask before the game window closes (closing does not save the game)\n"
    "; Default: On\n"
    "ConfirmExit = On\n"
    "\n"
    "; Language of the settings menu (F1, or Minus + Plus on a controller)\n"
    "; English, Spanish, French, German, Italian, SimplifiedChinese, TraditionalChinese, Game\n"
    "; Default: Game\n"
    "Language = Game\n"
    "\n"
    "; Button icons in the settings menu\n"
    "; Xbox, Switch, PlayStation\n"
    "; Default: Xbox\n"
    "ButtonIcons = Xbox\n"
    "\n"
    "; Colours of the settings menu\n"
    "; Gold, Blue, Hunter\n"
    "; Default: Hunter\n"
    "Theme = Hunter\n"
    "\n"
    "; Size of the settings menu, in percent\n"
    "; Between 50 and 200\n"
    "; Default: 100\n"
    "MenuScale = 100\n"
    "\n"
    "; Size of the Forge menu (the Forge plugins' settings), its text and the rest of it, in percent. What plugins draw\n"
    "; over the game keeps its size\n"
    "; Between 50 and 300\n"
    "; Default: 100\n"
    "ForgeMenuScale = 100\n"
    "\n"
    "; Performance overlay\n"
    "PerformanceOverlay = Off\n"
    "; Overlay position\n"
    "PerformanceOverlayPosition = TopRight\n"
    "; Background transparency (%)\n"
    "PerformanceOverlayTransparency = 30\n"
    "\n"
    "; What mhgurecomp-updater does when it is started: check GitHub for a newer release and ask before installing it,\n"
    "; install it without asking, or only start the game. Starting mhgurecomp itself never checks or updates.\n"
    "; Ask, Auto, Off\n"
    "; Default: Ask\n"
    "Updates = Ask\n";

void config_path(char *buf, size_t size) {
    const char *e = getenv("MHGU_CONFIG");
    if (e && *e) { snprintf(buf, size, "%s", e); return; }
    snprintf(buf, size, "mhgurecomp.ini");  // (started on its own the game runs in its folder, or MHGU_HOME: main.c)
}

// lower case, spaces and '_' / '-' removed: "Borderless Window" == "borderlesswindow"
static void squash(char *s) {
    char *d = s;
    for (; *s; s++) if (!isspace((unsigned char)*s) && *s != '_' && *s != '-') *d++ = (char)tolower((unsigned char)*s);
    *d = 0;
}

static bool parse_size(const char *v, int *w, int *h) {
    int a, b;
    char x;
    if (sscanf(v, "%d %c %d", &a, &x, &b) != 3 || (x != 'x' && x != 'X' && x != '*')) return false;
    if (a < 320 || b < 180 || a > 16384 || b > 16384) return false;
    *w = a, *h = b;
    return true;
}

// [Monster HP] factors: "0.6", "0.6x", or a comma separated list of up to four (squashed: no spaces). The count read,
// 0 when one is not a finite number. Clamp saved values from older versions.
static int parse_factors(const char *v, float f[4]) {
    int n = 0;
    while (*v && n < 4) {
        char *end;
        float x = strtof(v, &end);
        if (end == v || !isfinite(x)) return 0;
        f[n++] = hp_clamp(x, HP_SCALE_MIN);
        v = end + (*end == 'x');
        if (*v == ',') v++;
        else if (*v) return 0;
    }
    return *v ? 0 : n;
}

// A 3D camera's aspect (tools/gen.py PATCHES: the three callers of the perspective matrix that load a camera's). One
// made for the screen (16:9) gets the picture's shape. On a picture narrower than 16:9 (16:10), a model preview's camera
// (the Smithy's, made for its box in the HUD) has the shape of that box stretched to the taller picture: the renderer
// (nvn/vulkan/exec.c ui_preview_map) records the shapes of the preview boxes it drew, and a camera of one of those shapes
// gets the box's 16:9 shape instead, so the model is as big and as wide as at 16:9 (the renderer draws it in a box of
// that shape, g_preview_cam_present says it can). Any other camera keeps its aspect.
volatile float g_preview_box_aspect[4];
volatile uint64_t g_preview_box_present[4], g_preview_cam_present;
float camera_aspect(float a) {
    if (a > 1.77f && a < 1.786f) return g_render_aspect;
    if (g_render_aspect >= 16.0f / 9.0f - 0.01f) return a;
    for (int i = 0; i < 4; i++)
        if (g_preview_box_present[i] + 30 >= g_present_count && fabsf(a / g_preview_box_aspect[i] - 1.0f) < 0.001f) {
            g_preview_cam_present = g_present_count;
            return a * (16.0f / 9.0f) / g_render_aspect;
        }
    return a;
}

// The vertical field of view (radians) a camera of this aspect gets (tools/gen.py PATCHES: the three callers of the
// perspective matrix that load a camera's). One made for the screen (its 16:9 aspect replaced with g_render_aspect)
// gets the FOV factor and, on a picture narrower than 16:9 (16:10), the height that keeps 16:9's width (Vert+): more
// above and below instead of less to the sides. Other cameras keep their own. (A picture is a whole number of pixels:
// a camera made from its size has an aspect within rounding of g_render_aspect, 1918x1050 for 1.828, not equal to it;
// a small picture, 426x118 for 3.578 with FSR Ultra Performance at 1280x720, is further off, so its size counts too.)
float camera_fovy(float fovy, float aspect) {
    if (fabsf(aspect / g_render_aspect - 1.0f) > 0.005f && aspect != (float)g_render_size[0] / (float)g_render_size[1])
        return fovy;
    fovy *= config_live_fov();
    if (aspect < 16.0f / 9.0f) fovy = 2.0f * atanf(tanf(fovy * 0.5f) * (16.0f / 9.0f) / aspect);
    return fovy;
}

// Town NPCs (uLobbyNpc: villages, Hubs) fade in within a distance from the game's table (2500 units, 1800 for some)
// and out beyond it; tools/gen.py PATCHES hands its square here. [Graphics] DrawDistance scales it, 0 is no limit.
float npc_fade_dist2(float d2) {
    float m = config_live_draw_distance();
    return m > 0 ? d2 * m * m : FLT_MAX;
}

// A picture shape: "Auto" (0), "21:9" / "21/9", or a number (0.5 .. 10).
static bool parse_aspect(const char *v, float *out) {
    float n, d, a;
    char sep, *end;
    if (!strcasecmp(v, "auto")) { *out = 0; return true; }
    if (sscanf(v, "%f %c %f", &n, &sep, &d) == 3 && (sep == ':' || sep == '/') && n > 0 && d > 0) {
        a = n / d;
    } else {
        a = strtof(v, &end);
        if (end == v || *end) return false;
    }
    if (a < 0.5f || a > 10.0f) return false;
    *out = a;
    return true;
}

// ---- the settings of the file (config.h ConfigSetting): one row each, in the file's order
// config_validate's messages (settings_locale.h has them in Spanish; tests/test_settings_locale.py checks)
#define ERR_SIZE "Resolution must be Desktop/Auto or 320x180 to 16384x16384."
#define ERR_ASPECT "Aspect ratio must be Auto or between 0.5 and 10."
#define ERR_VIEW "FOV must be 0.5-2.0 and mouse sensitivity 0.1-10."
#define ERR_MISC "Invalid frame cap, anti-aliasing, controller, HUD or volume setting."
#define ERR_TOGGLE "Invalid On/Off value."
#define ERR_VSYNC "VSync must be Off, On or Smooth."
#define ERR_FSR "Invalid FSR quality, provider, sharpness or reactive mask."
#define ERR_NR "Invalid NR runtime, model preset, style, strength, mask or effect layers."
#define ERR_NET "Invalid port or Join address list (no newlines, ';' or '#')."
#define ERR_CROSSPLAY "Invalid emulator crossplay address, name or password (no newlines, ';' or '#')."
#define ERR_SERVER "Invalid hub server or matchmaking key (no newlines, ';' or '#')."
#define ERR_HP "HP factors must be 0.5-10."
#define ERR_VILLAGE "Invalid village HP or quest override count."
#define ERR_CONFIRM "Invalid menu confirmation policy."
#define ERR_SCALE "Invalid interface scale."
#define ERR_ICONS "Invalid button icon layout."
#define ERR_LANGUAGE "Invalid menu language."
#define ERR_UPDATES "Invalid update setting."
#define ERR_HDR "Invalid HDR setting."
#define ERR_DRAW "Draw distance must be 0-10 (0: no limit)."
#define ERR_MOUSE_CONVERSION "Mouse conversion: window 1-50 ms, full-stick speed 100-100000, deadzone 0-0.95, cutoff 0-0.1, frame-time smoothing 0.01-1."
#define F(x) offsetof(Config, x)
#define ON_OFF(section, key, field, restart) {section, key, SET_BOOL, F(field), 0, 0, 0, NULL, NULL, restart, ERR_TOGGLE}
static const int anchor_values[] = {UI_CENTER, UI_21_9, UI_32_9, UI_EDGES}, msaa_values[] = {1, 2, 4, 8};
static const int aniso_values[] = {1, 2, 4, 8, 16};
static const int nr_preset_values[] = {NR_PRESET_A, NR_PRESET_B};
const ConfigSetting g_settings[] = {
    {"Graphics", "Mode", SET_CHOICE, F(display_mode), 0, 0, 0,
     "Windowed|window,Fullscreen|exclusive|exclusivefullscreen,Borderless|borderless*", NULL, false, ERR_SIZE},
    {"Graphics", "Resolution", SET_SIZE, F(width), F(height), 0, 0, "Desktop|auto", NULL, false, ERR_SIZE},
    {"Graphics", "RenderResolution", SET_SIZE, F(render_w), F(render_h), 0, 0, "Auto", NULL, false, ERR_SIZE},
    {"Graphics", "AspectRatio", SET_ASPECT, F(aspect_ratio), 0, 0.5f, 10.0f, NULL, NULL, false, ERR_ASPECT},
    {"Graphics", "FOV", SET_FLOAT, F(fov), 0, 0.5f, 2.0f, NULL, NULL, false, ERR_VIEW},
    {"Graphics", "UIAnchor", SET_CHOICE, F(ui_anchor), 0, 0, 0, "Center|1|16:9,21:9|2,32:9|3,Edges", anchor_values, false,
     ERR_MISC},
    {"Graphics", "MSAA", SET_CHOICE, F(msaa), 0, 0, 0, "Off|none|0|1|1x,2x|2,4x|4,8x|8", msaa_values, false, ERR_MISC},
    ON_OFF("Graphics", "FXAA", fxaa, false),
    {"Graphics", "FXAAMode", SET_CHOICE, F(fxaa_mode), 0, 0, 0, "Original,3_11", NULL, false, ERR_MISC},
    ON_OFF("Graphics", "TemporalUpscaling|FSR", fsr, false),
    {"Graphics", "Upscaler", SET_CHOICE, F(fsr_upscaler), 0, 0, 0, "FSR3|fsr3.1|3,FSR4|4,DLSS|DLSSSR,XeSS", NULL, false, ERR_FSR},
    {"Graphics", "UpscaleQuality|FSRQuality", SET_CHOICE, F(fsr_quality), 0, 0, 0,
     "NativeAA|DLAA|native|aa,Quality,Balanced,Performance,UltraPerformance|ultraperf", NULL, false, ERR_FSR},
    {"Graphics", "FrameGeneration", SET_CHOICE, F(frame_generation), 0, 0, 0, "Off,FSR,DLSS", NULL, true, ERR_FSR},
    {"Graphics", "DLSSGeneratedFrames", SET_INT, F(dlss_frames), 0, 1, 5, NULL, NULL, true, ERR_FSR},
    {"Graphics", "Sharpness", SET_FLOAT, F(fsr_sharpness), 0, 0.0f, 1.0f, NULL, NULL, false, ERR_FSR},
    ON_OFF("Graphics", "ObjectMotion", fsr_objmotion, false),
    {"Graphics", "Reactive", SET_FLOAT, F(fsr_reactive), 0, 0.0f, 1.0f, NULL, NULL, false, ERR_FSR},
    ON_OFF("Graphics", "AnimSurf", fsr_animsurf, false),
    ON_OFF("Graphics", "NeuralRendering", dlss_nr, false),
    {"Graphics", "NRIntensity", SET_FLOAT, F(nr_intensity), 0, 0.0f, 2.0f, NULL, NULL, false, ERR_NR},
    {"Graphics", "NRRuntime", SET_CHOICE, F(nr_runtime), 0, 0, 0, "Auto,Official,SM89", NULL, true, ERR_NR},
    {"Graphics", "NRPreset", SET_CHOICE, F(nr_preset), 0, 0, 0, "A,B", nr_preset_values, true, ERR_NR},
    {"Graphics", "NRStyle", SET_CHOICE, F(nr_style), 0, 0, 0, "Standard|0,Natural|1,Cinematic|2", NULL, false, ERR_NR},
    {"Graphics", "NRLocalStructure", SET_FLOAT, F(nr_structure), 0, 0.0f, 2.0f, NULL, NULL, false, ERR_NR},
    {"Graphics", "NRLocalTone", SET_FLOAT, F(nr_tone), 0, 0.0f, 2.0f, NULL, NULL, false, ERR_NR},
    {"Graphics", "NRSkinStructure", SET_FLOAT, F(nr_skin), 0, 0.0f, 2.0f, NULL, NULL, false, ERR_NR},
    ON_OFF("Graphics", "NRAutoMask", nr_auto_mask, false),
    {"Graphics", "NRLayers", SET_INT, F(nr_layers), 0, 1, 5, NULL, NULL, false, ERR_NR},
    {"Graphics", "DrawDistance", SET_FLOAT, F(draw_distance), 0, 0.0f, 10.0f, NULL, NULL, false, ERR_DRAW},
    {"Graphics", "AnisotropicFiltering|Anisotropy|AF", SET_CHOICE, F(aniso), 0, 0, 0, "Off|none|0|1|1x,2x|2,4x|4,8x|8,16x|16",
     aniso_values, false, ERR_MISC},
    ON_OFF("Graphics", "SmoothGradients", smooth_gradients, false),
    {"Graphics", "FPS|FrameRate", SET_INT, F(fps), 0, 30, 240, NULL, NULL, false, ERR_MISC},
    {"Graphics", "VSync", SET_CHOICE, F(vsync), 0, 0, 0, "Off|0|false|no,On|lowlatency|1|true|yes,Smooth|fifo|2", NULL, false,
     ERR_VSYNC},
    ON_OFF("Graphics", "ShaderPrewarm", shader_prewarm, false),
    ON_OFF("Graphics", "LoadingIndicator", loading_indicator, false),
    ON_OFF("HDR", "HDR", hdr, false),
    {"HDR", "PeakBrightness", SET_FLOAT, F(hdr_peak), 0, 80.0f, 10000.0f, NULL, NULL, false, ERR_HDR},
    {"HDR", "GameBrightness", SET_FLOAT, F(hdr_game), 0, 48.0f, 500.0f, NULL, NULL, false, ERR_HDR},
    {"HDR", "UIBrightness", SET_FLOAT, F(hdr_ui), 0, 48.0f, 500.0f, NULL, NULL, false, ERR_HDR},
    {"HDR", "ToneMapper", SET_CHOICE, F(hdr_tonemap), 0, 0, 0, "Vanilla|sdr,None|off|untonemapped,RenoDRT|reno|neutwo", NULL, false, ERR_HDR},
    {"HDR", "GammaCorrection", SET_CHOICE, F(hdr_gamma), 0, 0, 0, "Off|srgb,2.2|22|gamma22,BT.1886|bt1886|2.4|24", NULL, false, ERR_HDR},
    {"HDR", "Exposure", SET_FLOAT, F(hdr_exposure), 0, 0.0f, 2.0f, NULL, NULL, false, ERR_HDR},
    {"HDR", "Highlights", SET_FLOAT, F(hdr_highlights), 0, 0.0f, 100.0f, NULL, NULL, false, ERR_HDR},
    {"HDR", "Shadows", SET_FLOAT, F(hdr_shadows), 0, 0.0f, 100.0f, NULL, NULL, false, ERR_HDR},
    {"HDR", "Contrast", SET_FLOAT, F(hdr_contrast), 0, 0.0f, 100.0f, NULL, NULL, false, ERR_HDR},
    {"HDR", "Saturation", SET_FLOAT, F(hdr_saturation), 0, 0.0f, 100.0f, NULL, NULL, false, ERR_HDR},
    {"HDR", "HighlightSaturation", SET_FLOAT, F(hdr_highlight_saturation), 0, 0.0f, 100.0f, NULL, NULL, false, ERR_HDR},
    {"HDR", "Flare", SET_FLOAT, F(hdr_flare), 0, 0.0f, 100.0f, NULL, NULL, false, ERR_HDR},
    {"HDR", "Bloom", SET_FLOAT, F(hdr_bloom), 0, 0.0f, 100.0f, NULL, NULL, false, ERR_HDR},
    ON_OFF("HDR", "UnclampedScene", hdr_scene, false),
    ON_OFF("HDR", "Analysis", hdr_analysis, false),
    {"HDR", "HDRFormat", SET_CHOICE, F(hdr_format), 0, 0, 0, "Auto,HDR10|pq,scRGB|fp16", NULL, false, ERR_HDR},
    {"Controls", "FaceButtons", SET_CHOICE, F(face_buttons), 0, 0, 0, "Position|positional|nintendo,Label|labels|xbox",
     NULL, false, ERR_MISC},
    {"Controls", "LeftStickDeadzone", SET_INT, F(stick_deadzone[0]), 0, 0, 90, NULL, NULL, false, ERR_MISC},
    ON_OFF("Controls", "StickCameraSmoothing", stick_camera_smoothing, false),
    {"Controls", "RightStickDeadzone", SET_INT, F(stick_deadzone[1]), 0, 0, 90, NULL, NULL, false, ERR_MISC},
    {"Controls", "Controller", SET_TEXT, F(controller), sizeof g_config.controller, 0, 0, NULL, NULL, false, ERR_MISC},
    {"Controls", "MenuConfirm", SET_CHOICE, F(menu_confirm), 0, 0, 0, "Original,South,East", NULL, false, ERR_CONFIRM},
    ON_OFF("Controls", "BackgroundInput", background_input, false),
    {"Controls", "ComboInputWindow", SET_CHOICE, F(combo_window), 0, 0, 0, "Lenient,Strict", NULL, false, ERR_MISC},
    {"Controls", "InputMode", SET_CHOICE, F(input_mode), 0, 0, 0, "Original,Keyboard_Mouse_Input", NULL, true, ERR_MISC},
    ON_OFF("Controls", "AskInputOnStartup", ask_input, false),
    ON_OFF("Controls", "MenuChord", menu_chord, false),
    {"Controls", "ChatKey", SET_TEXT, F(chat_key), sizeof g_config.chat_key, 0, 0, NULL, NULL, false, ERR_MISC},
    {"Mouse", "MouseSensitivity", SET_FLOAT, F(mouse_sensitivity), 0, 0.1f, 10.0f, NULL, NULL, false, ERR_VIEW},
    {"MouseConversion", "MinWindowMs", SET_FLOAT, F(mouse_conversion.min_window_ms), 0, 1.0f, 50.0f, NULL, NULL, true, ERR_MOUSE_CONVERSION},
    {"MouseConversion", "FullStickSpeed", SET_FLOAT, F(mouse_conversion.full_stick_speed), 0, 100.0f, 100000.0f, NULL, NULL, true, ERR_MOUSE_CONVERSION},
    {"MouseConversion", "DeadzoneCompensation", SET_FLOAT, F(mouse_conversion.deadzone_compensation), 0, 0.0f, 0.95f, NULL, NULL, true, ERR_MOUSE_CONVERSION},
    {"MouseConversion", "AimDeadzoneCompensation", SET_FLOAT, F(mouse_conversion.aim_deadzone_compensation), 0, 0.0f, 0.95f, NULL, NULL, true, ERR_MOUSE_CONVERSION},
    {"MouseConversion", "LowSpeedCutoff", SET_FLOAT, F(mouse_conversion.low_speed_cutoff), 0, 0.0f, 0.1f, NULL, NULL, true, ERR_MOUSE_CONVERSION},
    {"MouseConversion", "FrameTimeSmoothing", SET_FLOAT, F(mouse_conversion.frame_time_smoothing), 0, 0.01f, 1.0f, NULL, NULL, true, ERR_MOUSE_CONVERSION},
    {"Multiplayer", "Port", SET_INT, F(ldn_port), 0, 1, 65535, NULL, NULL, false, ERR_NET},
    {"Multiplayer", "Join", SET_TEXT, F(ldn_join), sizeof g_config.ldn_join, 0, 0, NULL, NULL, false, ERR_NET},
    {"Multiplayer", "Server", SET_TEXT, F(ldn_server), sizeof g_config.ldn_server, 0, 0, NULL, NULL, false, ERR_SERVER},
    {"Multiplayer", "Key", SET_TEXT, F(ldn_key), sizeof g_config.ldn_key, 0, 0, NULL, NULL, false, ERR_SERVER},
    ON_OFF("Multiplayer", "SyncSmallMonsters", sync_small_monsters, false),
    ON_OFF("Multiplayer", "LagCompensation", lag_compensation, false),
    ON_OFF("Multiplayer", "ShareUrgentCredit", share_urgent, false),
    ON_OFF("Multiplayer", "ShareDeviantCredit", share_deviant, false),
    ON_OFF("Multiplayer", "Direct", ldn_direct, false),
    ON_OFF("Multiplayer", "AutokickCheaters", ldn_autokick, false),
    {"Multiplayer", "FriendStatus", SET_CHOICE, F(ldn_friend_status), 0, 0, 0,
     "Online,DoNotDisturb|DND|Busy,Offline|AppearOffline|Invisible", NULL, false, ERR_NET},
    ON_OFF("Multiplayer", "FriendRequests", ldn_friend_requests, false),
    ON_OFF("Multiplayer", "FriendOnlineNotices", ldn_friend_online_notices, false),
    ON_OFF("Multiplayer", "FriendHubNotices", ldn_friend_hub_notices, false),
    // (crossplay: runtime/net reads these from g_config, so a change takes effect at the next start)
    {"Multiplayer", "RyuServers", SET_TEXT, F(ldn_ryu_servers), sizeof g_config.ldn_ryu_servers, 0, 0, NULL, NULL, true, ERR_CROSSPLAY},
    {"Multiplayer", "RyuHost", SET_TEXT, F(ldn_ryu_host), sizeof g_config.ldn_ryu_host, 0, 0, NULL, NULL, true, ERR_CROSSPLAY},
    {"Multiplayer", "RyuPassphrase", SET_TEXT, F(ldn_ryu_pass), sizeof g_config.ldn_ryu_pass, 0, 0, NULL, NULL, true, ERR_CROSSPLAY},
    {"Multiplayer", "RoomServer", SET_TEXT, F(ldn_room_server), sizeof g_config.ldn_room_server, 0, 0, NULL, NULL, true, ERR_CROSSPLAY},
    {"Multiplayer", "RoomPassword", SET_TEXT, F(ldn_room_pass), sizeof g_config.ldn_room_pass, 0, 0, NULL, NULL, true, ERR_CROSSPLAY},
    {"Multiplayer", "RoomName", SET_TEXT, F(ldn_room_nick), sizeof g_config.ldn_room_nick, 0, 0, NULL, NULL, true, ERR_CROSSPLAY},
    ON_OFF("Multiplayer", "RoomHost", ldn_room_host, true),
    ON_OFF("Multiplayer", "RyuServe", ldn_ryu_serve, true),
    {"Multiplayer", "RyuServePort", SET_INT, F(ldn_ryu_serve_port), 0, 0, 65535, NULL, NULL, true, ERR_NET},
    ON_OFF("Multiplayer", "RoomServe", ldn_room_serve, true),
    {"Multiplayer", "RoomServePort", SET_INT, F(ldn_room_serve_port), 0, 0, 65535, NULL, NULL, true, ERR_NET},
    ON_OFF("Multiplayer", "DiscordRichPresence|RichPresence", discord, false),
    ON_OFF("Multiplayer", "DiscordShowHunter|ShowHunter", discord_hunter, false),
    ON_OFF("Application", "JIT", jit, true),
    {"Monster HP", "1Player|1Players", SET_FACTOR, F(hp.scale[0]), 0, HP_SCALE_MIN, HP_SCALE_MAX, NULL, NULL, false, ERR_HP},
    {"Monster HP", "2Players|2Player", SET_FACTOR, F(hp.scale[1]), 0, HP_SCALE_MIN, HP_SCALE_MAX, NULL, NULL, false, ERR_HP},
    {"Monster HP", "3Players|3Player", SET_FACTOR, F(hp.scale[2]), 0, HP_SCALE_MIN, HP_SCALE_MAX, NULL, NULL, false, ERR_HP},
    {"Monster HP", "4Players|4Player", SET_FACTOR, F(hp.scale[3]), 0, HP_SCALE_MIN, HP_SCALE_MAX, NULL, NULL, false, ERR_HP},
    ON_OFF("Village Quests", "VillageQuestsInHub", village_in_hub, false),
    {"Village Quests", "HubHP", SET_FACTOR, F(hp.village), 0, HP_VILLAGE_MIN, HP_SCALE_MAX, NULL, NULL, false, ERR_VILLAGE},
    ON_OFF("Bonus Content", "BonusContent", bonus_content, false),
    ON_OFF("Graphics", "FixKerning", fix_kerning, false),
    ON_OFF("Graphics", "FixWalkCycle", fix_walk_cycle, true),
    ON_OFF("Graphics", "BoldText", bold_text, false),
    ON_OFF("Graphics", "CompatibilityMode", compat_mode, true),
    ON_OFF("Controls", "TitleBackExit", title_back_exit, false),
    {"Controls", "PauseKey", SET_TEXT, F(pause_key), sizeof g_config.pause_key, 0, 0, NULL, NULL, false, ERR_MISC},
    {"Controls", "ForgeMenuKey", SET_TEXT, F(forge_key), sizeof g_config.forge_key, 0, 0, NULL, NULL, false, ERR_MISC},
    ON_OFF("Quest Rewards", "HoldASend", quest_hold_send, false),
    {"Audio", "Output", SET_CHOICE, F(audio_output), 0, 0, 0, "Stereo|2.0,5.1|surround|5.1surround", NULL, false, ERR_MISC},
    {"Audio", "Device", SET_TEXT, F(audio_device), sizeof g_config.audio_device, 0, 0, NULL, NULL, false, ERR_MISC},
    ON_OFF("Save Backups", "Backups", backups_on, false),
    {"Save Backups", "BackupsKept", SET_INT, F(save_backups), 0, 1, 100, NULL, NULL, false, ERR_MISC},
    {"Save Backups", "BackupLocation", SET_TEXT, F(backup_location), sizeof g_config.backup_location, 0, 0, NULL, NULL, true, "Invalid backup folder."},
    {"Audio", "Volume", SET_INT, F(volume), 0, 0, 100, NULL, NULL, false, ERR_MISC},
    ON_OFF("Audio", "MuteInBackground", mute_in_background, false),
    ON_OFF("Application", "ConfirmExit", confirm_exit, false),
    {"Application", "SaveLocation", SET_TEXT, F(save_location), sizeof g_config.save_location, 0, 0, NULL, NULL, true, "Invalid save folder."},
    {"Application", "Language", SET_CHOICE, F(language), 0, 0, 0, "English|en,Spanish|es,French|fr,German|de,Italian|it,SimplifiedChinese|zh-CN|chS,TraditionalChinese|zh-TW|chT,Game|auto", NULL, false, ERR_LANGUAGE},
    {"Application", "ButtonIcons", SET_CHOICE, F(button_icons), 0, 0, 0, "Xbox,Switch,PlayStation", NULL, false, ERR_ICONS},
    {"Application", "Theme", SET_CHOICE, F(menu_theme), 0, 0, 0, "Gold,Blue,Hunter", NULL, false, ERR_MISC},
    {"Application", "MenuScale", SET_INT, F(menu_scale), 0, 50, 200, NULL, NULL, false, ERR_SCALE},
    {"Application", "ForgeMenuScale", SET_INT, F(forge_scale), 0, 50, 300, NULL, NULL, false, ERR_SCALE},
    ON_OFF("Application", "PerformanceOverlay", performance_overlay.enabled, false),
    {"Application", "PerformanceOverlayPosition", SET_CHOICE, F(performance_overlay.corner), 0, 0, 0,
     "TopLeft,TopRight,BottomLeft,BottomRight", NULL, false, ERR_MISC},
    {"Application", "PerformanceOverlayTransparency", SET_INT, F(performance_overlay.transparency), 0, 0, 100, NULL, NULL, false, ERR_MISC},
    {"Application", "Updates", SET_CHOICE, F(updates), 0, 0, 0, "Ask,Auto|automatic,Off|never", NULL, false, ERR_UPDATES},
};
#undef ON_OFF
#undef F
const int g_nsettings = (int)(sizeof g_settings / sizeof g_settings[0]);

// Is name (squashed) one of the '|'-separated spellings in list (from list, up to its end or a ',')? With *index, the
// number of the ','-separated item it matched.
static bool spelled(const char *list, const char *name, int *index) {
    int item = 0;
    for (const char *p = list; *p;) {
        size_t n = strcspn(p, "|,");
        char one[64];
        snprintf(one, sizeof one, "%.*s", (int)n, p);
        squash(one);
        size_t len = strlen(one);
        bool prefix = len && one[len - 1] == '*';
        if (prefix ? !strncmp(name, one, len - 1) : !strcmp(name, one)) {
            if (index) *index = item;
            return true;
        }
        p += n;
        if (*p == ',') item++;
        if (*p) p++;
    }
    return false;
}

const ConfigSetting *config_setting(const char *key) {
    char k[64];
    snprintf(k, sizeof k, "%s", key);
    squash(k);
    for (int i = 0; i < g_nsettings; i++)
        if (spelled(g_settings[i].key, k, NULL)) return &g_settings[i];
    return NULL;
}

// The first spelling of a choice (as the file writes it)
static void choice_name(const char *list, int index, char *buf, size_t size) {
    const char *p = list;
    for (int i = 0; i < index && p; i++) if ((p = strchr(p, ','))) p++;
    if (!p) p = list;
    snprintf(buf, size, "%.*s", (int)strcspn(p, "|,"), p);
}

static int *field_int(const Config *c, size_t at) { return (int *)((char *)c + at); }
static float *field_float(const ConfigSetting *s, const Config *c) { return (float *)((char *)c + s->field); }
static int choice_value(const ConfigSetting *s, int index) { return s->values ? s->values[index] : index; }
static int nchoices(const ConfigSetting *s) {
    int n = 1;
    for (const char *p = s->choices; *p; p++) n += *p == ',';
    return n;
}

static bool parse_bool(const char *v, int *out) {
    if (!strcmp(v, "on") || !strcmp(v, "1") || !strcmp(v, "true") || !strcmp(v, "yes")) *out = 1;
    else if (!strcmp(v, "off") || !strcmp(v, "0") || !strcmp(v, "false") || !strcmp(v, "no")) *out = 0;
    else return false;
    return true;
}

static char *trim(char *s);
bool config_parse(const ConfigSetting *s, const char *value, Config *c) {
    char v[256], *end;
    snprintf(v, sizeof v, "%s", value);
    if (s->kind == SET_INT || s->kind == SET_FLOAT || s->kind == SET_FACTOR) {
        // Alias normalization removes '-', which would turn -1 into 1 and 2e-3 into 2e3.
        // Numeric values must keep their sign/exponent and only trim surrounding whitespace.
        char *start = trim(v);
        if (start != v) memmove(v, start, strlen(start) + 1);
    } else squash(v);
    int index;
    float f[4];
    switch (s->kind) {
    case SET_BOOL: return parse_bool(v, field_int(c, s->field));
    case SET_INT: {
        double d = strtod(v, &end);
        if (end == v || *end || !(d >= s->min && d <= s->max)) return false;
        *field_int(c, s->field) = (int)d;
        return true;
    }
    case SET_FLOAT: {
        float x = strtof(v, &end);
        if (end == v || *end || !(x >= s->min && x <= s->max)) return false;
        *field_float(s, c) = x;
        return true;
    }
    case SET_FACTOR:
        if (parse_factors(v, f) != 1) return false;
        *field_float(s, c) = hp_clamp(f[0], s->min);
        return true;
    case SET_CHOICE:
        if (!spelled(s->choices, v, &index)) return false;
        *field_int(c, s->field) = choice_value(s, index);
        return true;
    case SET_SIZE:
        if (spelled(s->choices, v, NULL)) {
            *field_int(c, s->field) = *field_int(c, s->field2) = 0;
            return true;
        }
        return parse_size(v, field_int(c, s->field), field_int(c, s->field2));
    case SET_ASPECT: return parse_aspect(v, field_float(s, c));
    case SET_TEXT:  // (as written: host names keep their dashes)
        snprintf((char *)c + s->field, s->field2, "%s", value);
        return true;
    }
    return false;
}

void config_format(const ConfigSetting *s, const Config *c, char *buf, size_t size) {
    int iv = s->kind == SET_FLOAT || s->kind == SET_FACTOR || s->kind == SET_ASPECT || s->kind == SET_TEXT
                 ? 0 : *field_int(c, s->field);
    float fv = s->kind == SET_FLOAT || s->kind == SET_FACTOR || s->kind == SET_ASPECT ? *field_float(s, c) : 0;
    switch (s->kind) {
    case SET_BOOL: snprintf(buf, size, "%s", iv ? "On" : "Off"); break;
    case SET_INT: snprintf(buf, size, "%d", iv); break;
    case SET_FLOAT:
    case SET_FACTOR: snprintf(buf, size, "%g", (double)fv); break;
    case SET_CHOICE:
        if (s->field == offsetof(Config, fsr_quality) && c->fsr_upscaler == FSR_UP_DLSS && iv == FSR_NATIVE) {
            snprintf(buf, size, "DLAA");
            return;
        }
        for (int i = 0, n = nchoices(s); i < n; i++)
            if (choice_value(s, i) == iv) { choice_name(s->choices, i, buf, size); return; }
        choice_name(s->choices, 0, buf, size);
        break;
    case SET_SIZE:
        if (iv) snprintf(buf, size, "%dx%d", iv, *field_int(c, s->field2));
        else choice_name(s->choices, 0, buf, size);
        break;
    case SET_ASPECT:
        if (fv == 0) snprintf(buf, size, "Auto");
        else snprintf(buf, size, "%g", (double)fv);
        break;
    case SET_TEXT: snprintf(buf, size, "%s", (const char *)c + s->field); break;
    }
}

bool config_valid(const ConfigSetting *s, const Config *c) {
    switch (s->kind) {
    case SET_BOOL: {
        int v = *field_int(c, s->field);
        return v == 0 || v == 1;
    }
    case SET_INT: {
        int v = *field_int(c, s->field);
        return v >= s->min && v <= s->max;
    }
    case SET_FLOAT:
    case SET_FACTOR: {
        float v = *field_float(s, c);
        return isfinite(v) && v >= s->min && v <= s->max;
    }
    case SET_CHOICE:
        for (int i = 0, n = nchoices(s); i < n; i++)
            if (choice_value(s, i) == *field_int(c, s->field)) return true;
        return false;
    case SET_SIZE: {
        int w = *field_int(c, s->field), h = *field_int(c, s->field2);
        return (!w && !h) || (w >= 320 && w <= 16384 && h >= 180 && h <= 16384);
    }
    case SET_ASPECT: {
        float v = *field_float(s, c);
        return isfinite(v) && (v == 0 || (v >= s->min && v <= s->max));
    }
    case SET_TEXT: {  // (one line, and no comment character: the file would read it back cut short)
        const char *t = (const char *)c + s->field;
        return memchr(t, 0, s->field2) && !strpbrk(t, "\r\n;#");
    }
    }
    return false;
}

bool config_equal(const ConfigSetting *s, const Config *a, const Config *b) {
    switch (s->kind) {
    case SET_FLOAT:
    case SET_FACTOR:
    case SET_ASPECT: return *field_float(s, a) == *field_float(s, b);
    case SET_SIZE:
        return *field_int(a, s->field) == *field_int(b, s->field) &&
               *field_int(a, s->field2) == *field_int(b, s->field2);
    case SET_TEXT: return !strcmp((const char *)a + s->field, (const char *)b + s->field);
    default: return *field_int(a, s->field) == *field_int(b, s->field);
    }
}

bool config_restart_key(const char *key) {
    const ConfigSetting *s = config_setting(key);
    return s && s->restart;
}

bool config_range(const char *key, float *min, float *max) {
    const ConfigSetting *s = config_setting(key);
    if (!s || (s->kind != SET_INT && s->kind != SET_FLOAT && s->kind != SET_FACTOR && s->kind != SET_ASPECT)) return false;
    *min = s->min, *max = s->max;
    return true;
}

// What DEFAULT_INI says of a setting: the comment lines above its key (keys right below one another, 1Player..4Players,
// share them). A line wrapped in the file is joined to the one before (that one long, not ending a sentence);
// "Default: x" goes last, left out when x is empty.
bool config_help(const char *key, char *buf, size_t size) {
    const char *p = DEFAULT_INI, *block = NULL;  // block: the comment lines that go with the next key
    bool after_key = false;
    size_t klen = strlen(key);
    while (*p) {
        const char *end = strchr(p, '\n');
        if (!end) end = p + strlen(p);
        if (*p == ';') {
            if (!block || after_key) block = p;
            after_key = false;
        } else if (p == end || *p == '[') {
            block = NULL, after_key = false;
        } else {
            after_key = true;
            if (block && (size_t)(end - p) > klen && !strncmp(p, key, klen) && (p[klen] == ' ' || p[klen] == '=')) break;
        }
        p = *end ? end + 1 : end;
    }
    if (!*p || !block || !size) return false;
    size_t n = 0;
    char dflt[128] = "", prev[256] = "";
    *buf = 0;
    for (const char *l = block; *l == ';';) {
        const char *end = strchr(l, '\n');
        char line[256];
        snprintf(line, sizeof line, "%.*s", (int)(end - l - 1), l + 1);
        const char *t = line + (*line == ' ');
        if (!strncmp(t, "Default:", 8)) {
            snprintf(dflt, sizeof dflt, "%s", t + 8 + (t[8] == ' '));
        } else {
            size_t pl = strlen(prev);
            bool list = strchr(t, ',') != NULL;  // (the values it takes, "Off, 2x, 4x": a line of its own)
            for (const char *c = t; *c && list; c++) list = *c != ' ' || c[-1] == ',';
            bool join = pl >= 80 && !strchr(".!?:)", prev[pl - 1]) && strncmp(t, "Between ", 8) && !list;
            if (n) n += (size_t)snprintf(buf + n, n < size ? size - n : 0, "%s", join ? " " : "\n");
            n += (size_t)snprintf(buf + n, n < size ? size - n : 0, "%s", t);
            snprintf(prev, sizeof prev, "%s", line);
        }
        l = end + 1;
    }
    if (*dflt) n += (size_t)snprintf(buf + n, n < size ? size - n : 0, "%sDefault: %s", n ? "\n" : "", dflt);
    return n > 0;
}

static int desktop_w, desktop_h;
static bool render_auto = true;

static void set_key(const char *key, char *val, int line) {
    char k[64], v[256];
    snprintf(k, sizeof k, "%s", key);
    snprintf(v, sizeof v, "%s", val);
    squash(k);
    squash(v);
    if (!strncmp(k, "quest", 5) && isdigit((unsigned char)k[5])) {  // [Monster HP] Quest<number> = factors
        HpScale *h = &g_config.hp;
        char *end;
        unsigned long q = strtoul(k + 5, &end, 10);
        float f[4];
        int n = parse_factors(v, f);
        if (*end || !q || (n != 1 && n != 4)) {
            LOG("[config] line %d: \"%s\" is not a value %s takes; using the default\n", line, val, key);
            return;
        }
        int i = 0;
        while (i < h->quests && h->quest[i].quest != q) i++;
        if (i == HP_QUESTS_MAX) { LOG("[config] line %d: more than %d quests set apart\n", line, HP_QUESTS_MAX); return; }
        h->quest[i].quest = (uint32_t)q;
        for (int j = 0; j < 4; j++) h->quest[i].scale[j] = f[n == 4 ? j : 0];
        if (i == h->quests) h->quests++;
        return;
    }
    const ConfigSetting *s = config_setting(key);
    if (!s) { LOG("[config] line %d: unknown setting \"%s\" (ignored)\n", line, key); return; }
    if (!config_parse(s, val, &g_config))
        LOG("[config] line %d: \"%s\" is not a value %s takes; using the default\n", line, val, key);
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

// The largest size inside w x h matching the given aspect ratio, even numbers.
static void fit_aspect(int w, int h, float aspect, int *rw, int *rh) {
    if (aspect <= 0.0f) aspect = 16.0f / 9.0f;
    if ((float)w / (float)h > aspect)
        w = (int)((float)h * aspect + 0.5f);
    else
        h = (int)((float)w / aspect + 0.5f);
    *rw = w & ~1, *rh = h & ~1;
}

// Sections of DEFAULT_INI the file lacks (written by an older build) are added with their defaults at its end; the
// player's own settings stay as they are.
static void append_missing_sections(const char *path, const char *seen) {
    FILE *o = NULL;
    for (const char *p = strstr(DEFAULT_INI, "\n["); p;) {
        const char *start = p + 1, *end = strstr(start, "\n["), *close = strchr(start, ']');
        p = end;
        char name[64], key[70];
        snprintf(name, sizeof name, "%.*s", (int)(close - start - 1), start + 1);
        for (char *q = name; *q; q++) *q = (char)tolower((unsigned char)*q);
        snprintf(key, sizeof key, "|%s|", name);
        if (strstr(seen, key)) continue;
        // Legacy graphics sections are migrated with their values, never appended
        // as a fresh default Graphics block that could override the player's file.
        if (!strcmp(name, "graphics") && (strstr(seen, "|display|") || strstr(seen, "|anti-aliasing|") ||
            strstr(seen, "|upscaler|") || strstr(seen, "|performance|"))) continue;
        if (!o && !(o = fopen(path, "a"))) return;
        fprintf(o, "\n%.*s", (int)(end ? end - start : (long)strlen(start)), start);
        LOG("[config] added the [%s] section to %s\n", name, path);
    }
    if (o) fclose(o);
}

void config_graphics_resolve(Config *c, uint32_t render[2], uint32_t output[2], float *aspect, float *anchor) {
    int dw = desktop_w ? desktop_w : 1920, dh = desktop_h ? desktop_h : 1080;
    if (!c->width) c->width = dw, c->height = dh;
    int tw = c->width, th = c->height;
    if (c->display_mode == DISPLAY_BORDERLESS) tw = tw < dw ? tw : dw, th = th < dh ? th : dh;
    *aspect = c->aspect_ratio > 0 ? c->aspect_ratio : (float)tw / th;
    if (*aspect < 1.595f) *aspect = 1.6f;
    if (fabsf(*aspect - 16.0f / 9.0f) < .01f) *aspect = 16.0f / 9.0f;
    int w, h;
    if (!c->render_w && (c->fsr || c->dlss_nr) && c->display_mode == DISPLAY_BORDERLESS)
        fit_aspect(dw, dh, *aspect, &w, &h);
    else fit_aspect(c->render_w ? c->render_w : tw, c->render_h ? c->render_h : th, *aspect, &w, &h);
    output[0] = w; output[1] = h;
    static const float ratio[] = {1, 1.5f, 1.7f, 2, 3};
    float r = c->fsr ? ratio[c->fsr_quality] : 1;
    if (r != 1) fit_aspect((int)(w / r + .5f), (int)(h / r + .5f), *aspect, &w, &h);
    render[0] = c->render_w = w; render[1] = c->render_h = h;
    float ui = c->ui_anchor == UI_EDGES ? *aspect : c->ui_anchor == UI_32_9 ? 32.0f / 9.0f :
               c->ui_anchor == UI_21_9 ? 21.0f / 9.0f : 16.0f / 9.0f;
    *anchor = ui < *aspect ? ui : *aspect;
}

void config_load(void) {
    bool migrate_graphics = false;
    static const char *const nr_controls[] = {"NRPreset", "NRStyle", "NRLocalStructure", "NRLocalTone", "NRSkinStructure",
                                              "NRAutoMask", "NRLayers"};
    unsigned nr_seen = 0;
    char path[1100];
    config_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    bool existing = f != NULL;
    if (!f) {
        FILE *o = fopen(path, "w");
        if (o) { fputs(DEFAULT_INI, o); fclose(o); LOG("[config] wrote the default settings to %s\n", path); }
        else LOG("[config] %s is missing and could not be written; using the defaults\n", path);
    } else {
        char buf[512], seen[512] = "|", section[64] = "";
        int line = 0;
        while (fgets(buf, sizeof buf, f)) {
            line++;
            char *s = trim(buf);
            if (*s == '[' && strchr(s, ']') && strlen(seen) + strlen(s) + 2 < sizeof seen) {
                snprintf(section, sizeof section, "%.*s", (int)(strchr(s, ']') - s - 1), s + 1);
                for (char *q = s + 1; *q != ']'; q++) {
                    size_t n = strlen(seen);
                    seen[n] = (char)tolower((unsigned char)*q), seen[n + 1] = 0;
                }
                strcat(seen, "|");
            }
            if (!*s || *s == ';' || *s == '#' || *s == '[') continue;
            char *eq = strchr(s, '=');
            if (!eq) { LOG("[config] line %d: no '=' (ignored)\n", line); continue; }
            *eq = 0;
            char *val = trim(eq + 1), *cmt = strpbrk(val, ";#");
            if (cmt) *cmt = 0;
            const ConfigSetting *setting = config_setting(trim(s));
            if (setting && !strcmp(setting->section, "Graphics") && strcasecmp(section, "Graphics")) migrate_graphics = true;
            for (unsigned k = 0; k < sizeof nr_controls / sizeof *nr_controls; k++)
                if (setting == config_setting(nr_controls[k])) nr_seen |= 1u << k;
            set_key(trim(s), trim(val), line);
        }
        fclose(f);
        append_missing_sections(path, seen);
    }

    // Keep Auto/Desktop and file values, rather than persisting temporary environment overrides.
    render_auto = !g_config.render_w;
    config_store_loaded(&g_config);
    if (migrate_graphics || (existing && nr_seen != (1u << (sizeof nr_controls / sizeof *nr_controls)) - 1)) {
        char error[256];
        if (!config_save(&g_config, error, sizeof error)) LOG("[config] Graphics update not saved: %s\n", error);
        else LOG("[config] updated [Graphics], including NR controls\n");
    }
    const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    desktop_w = dm ? dm->w : 1920, desktop_h = dm ? dm->h : 1080;
    if (!g_config.width) g_config.width = desktop_w, g_config.height = desktop_h;

    const char *e = getenv("MHGU_WINDOW");
    int w, h;
    if (e && parse_size(e, &w, &h)) g_config.display_mode = DISPLAY_WINDOWED, g_config.width = w, g_config.height = h;
    if (getenv("MHGU_HIDDEN")) g_config.display_mode = DISPLAY_WINDOWED;
    if ((e = getenv("MHGU_MSAA"))) g_config.msaa = atoi(e) >= 8 ? 8 : atoi(e) >= 4 ? 4 : atoi(e) >= 2 ? 2 : 1;
    if ((e = getenv("MHGU_FXAA"))) g_config.fxaa = atoi(e) != 0;
    if ((e = getenv("MHGU_HDR"))) g_config.hdr = atoi(e) != 0;
    if ((e = getenv("MHGU_AF"))) g_config.aniso = atoi(e) >= 16 ? 16 : atoi(e) >= 8 ? 8 : atoi(e) >= 4 ? 4 : atoi(e) >= 2 ? 2 : 1;
    if ((e = getenv("MHGU_RT16"))) g_config.smooth_gradients = atoi(e) != 0;
    if ((e = getenv("MHGU_FIX_WALK")) && *e) g_config.fix_walk_cycle = atoi(e) != 0;
    if ((e = getenv("MHGU_FIX_KERNING"))) g_config.fix_kerning = atoi(e) != 0;
    if ((e = getenv("MHGU_BOLD_TEXT"))) g_config.bold_text = atoi(e) != 0;
    if ((e = getenv("MHGU_COMPAT")) && *e) g_config.compat_mode = atoi(e) != 0;
    if ((e = getenv("MHGU_BACKGROUND_INPUT"))) g_config.background_input = atoi(e) != 0;
    if ((e = getenv("MHGU_PAD_POSITIONAL"))) g_config.face_buttons = atoi(e) ? FACE_POSITION : FACE_LABEL;
    if ((e = getenv("MHGU_LDN_PORT")) && atoi(e) > 0) g_config.ldn_port = atoi(e);
    if ((e = getenv("MHGU_SYNC_ZAKO"))) g_config.sync_small_monsters = atoi(e) != 0;
    if ((e = getenv("MHGU_LDN_JOIN"))) snprintf(g_config.ldn_join, sizeof g_config.ldn_join, "%s", e);
    if ((e = getenv("MHGU_LDN_SERVER"))) snprintf(g_config.ldn_server, sizeof g_config.ldn_server, "%s", e);
    if ((e = getenv("MHGU_LDN_KEY"))) snprintf(g_config.ldn_key, sizeof g_config.ldn_key, "%s", e);
    if ((e = getenv("MHGU_LDN_DIRECT"))) g_config.ldn_direct = atoi(e) != 0;
    if ((e = getenv("MHGU_AUTOKICK"))) g_config.ldn_autokick = atoi(e) != 0;
    if ((e = getenv("MHGU_LDN_RYU"))) snprintf(g_config.ldn_ryu_servers, sizeof g_config.ldn_ryu_servers, "%s", e);
    if ((e = getenv("MHGU_LDN_RYU_HOST"))) snprintf(g_config.ldn_ryu_host, sizeof g_config.ldn_ryu_host, "%s", e);
    if ((e = getenv("MHGU_LDN_ROOM"))) snprintf(g_config.ldn_room_server, sizeof g_config.ldn_room_server, "%s", e);
    if ((e = getenv("MHGU_ASPECT"))) parse_aspect(e, &g_config.aspect_ratio);
    if ((e = getenv("MHGU_FOV")) && strtof(e, NULL) >= 0.5f && strtof(e, NULL) <= 2.0f) g_config.fov = strtof(e, NULL);
    if ((e = getenv("MHGU_UI_ANCHOR"))) config_parse(config_setting("UIAnchor"), e, &g_config);
    e = getenv("MHGU_RENDER");
    if (e && parse_size(e, &w, &h)) render_auto = false, g_config.render_w = w, g_config.render_h = h;
    if ((e = getenv("MHGU_FSR"))) g_config.fsr = atoi(e) != 0;  // (test runs: MHGU_FSR=0|1, MHGU_FSR_QUALITY=quality...)
    if ((e = getenv("MHGU_FSR_UPSCALER"))) g_config.fsr_upscaler = !strcmp(e, "4") || !strcasecmp(e, "fsr4") ? FSR_UP_4 : FSR_UP_3;
    if ((e = getenv("MHGU_FSR_QUALITY"))) config_parse(config_setting("FSRQuality"), e, &g_config);
    if ((e = getenv("MHGU_FSR_OBJMOTION"))) g_config.fsr_objmotion = atoi(e) != 0;
    if ((e = getenv("MHGU_FSR_ANIMSURF"))) g_config.fsr_animsurf = atoi(e) != 0;
    if ((e = getenv("MHGU_FSR_SHARPNESS")) && strtof(e, NULL) >= 0.0f && strtof(e, NULL) <= 1.0f) g_config.fsr_sharpness = strtof(e, NULL);
    if ((e = getenv("MHGU_FSR_REACTIVE")) && strtof(e, NULL) >= 0.0f && strtof(e, NULL) <= 1.0f) g_config.fsr_reactive = strtof(e, NULL);
    int tw = g_config.width, th = g_config.height;  // (Borderless shows the image at the desktop size)
    if (g_config.display_mode == DISPLAY_BORDERLESS) tw = tw < desktop_w ? tw : desktop_w, th = th < desktop_h ? th : desktop_h;
    // The picture's shape: the window's or AspectRatio's, at least 16:10. The game lays its HUD out for 16:9, which
    // still fits down to 16:10 (a little flatter, nvn/vulkan/exec.c), so a narrower window (4:3) shows 16:10 with bars.
    // Wider than 16:9 shows more to the sides, 16:9 to 16:10 more above and below (camera_fovy, gen.py PATCHES).
    float aspect = g_config.aspect_ratio > 0 ? g_config.aspect_ratio : (float)tw / (float)th;
    if (aspect < 1.6f - 0.005f) {
        if (g_config.aspect_ratio > 0)
            LOG("[config] AspectRatio %.3f is narrower than 16:10, which the HUD needs: using 16:10\n", aspect);
        aspect = 1.6f;
    }
    if (fabsf(aspect - 16.0f / 9.0f) < 0.01f) aspect = 16.0f / 9.0f;  // (1366x768 and the like)
    if (render_auto && config_temporal() && g_config.display_mode == DISPLAY_BORDERLESS && (tw < desktop_w || th < desktop_h)) {
        // FSR, Borderless: it upscales straight to the size the picture is shown at (the screen, in the picture's shape)
        // instead of to Resolution, which the window would then stretch again (blurring what FSR rebuilt)
        fit_aspect(desktop_w, desktop_h, aspect, &w, &h);
        LOG("[config] FSR, Borderless: upscaling to %dx%d (the screen, in the picture's shape) instead of Resolution %dx%d\n",
            w, h, tw, th);
    } else if (render_auto) {
        fit_aspect(tw, th, aspect, &w, &h);
    } else {
        fit_aspect(g_config.render_w, g_config.render_h, aspect, &w, &h);
        if (w != g_config.render_w || h != g_config.render_h)
            LOG("[config] RenderResolution %dx%d is not the picture's shape (%.3f): using %dx%d\n", g_config.render_w,
                g_config.render_h, aspect, w, h);
    }
    if (config_temporal()) {  // Shared scene/depth/motion preparation; NR alone keeps the native render size.
        static const float ratio[] = {1.0f, 1.5f, 1.7f, 2.0f, 3.0f};
        static const char *const names[] = {"NativeAA", "Quality", "Balanced", "Performance", "UltraPerformance"};
        g_fsr_output[0] = (uint32_t)w, g_fsr_output[1] = (uint32_t)h;
        float r = g_config.fsr ? ratio[g_config.fsr_quality] : 1.0f;
        fit_aspect((int)(w / r + 0.5f), (int)(h / r + 0.5f), aspect, &w, &h);
        if (g_config.msaa > 1) LOG("[config] temporal processing requires single-sample scene depth: MSAA off\n");
        if (g_config.fsr && g_config.fxaa) LOG("[config] temporal reconstruction is on: FXAA off\n");
        g_config.msaa = 1;
        if (g_config.fsr) g_config.fxaa = 0;
        // textures are sampled for the output size (AMD's recommendation: log2(render / output)); MHGU_FSR_LODBIAS
        // overrides (A/B)
        g_fsr_lod_bias = log2f((float)w / (float)g_fsr_output[0]);
        if ((e = getenv("MHGU_FSR_LODBIAS"))) g_fsr_lod_bias = strtof(e, NULL);
        const char *upscaler = "Temporal preparation";
        if (g_config.fsr) {
            static const char *const names_by_provider[] = {"FSR 3.1", "FSR 4 (3.1 if it cannot start)", "DLSS", "XeSS SR"};
            upscaler = names_by_provider[g_config.fsr_upscaler];
        }
        LOG("[config] %s %s (x%.1f): initial 3D size %dx%d, output %ux%u, sharpness %.2f, texture LOD bias "
            "%.2f\n", upscaler, g_config.fsr && g_config.fsr_upscaler == FSR_UP_DLSS && g_config.fsr_quality == FSR_NATIVE ? "DLAA" : names[g_config.fsr ? g_config.fsr_quality : FSR_NATIVE], r, w, h, g_fsr_output[0], g_fsr_output[1], g_config.fsr_sharpness,
            g_fsr_lod_bias);
    }
    // Keep the guest's GPU pool sized for its 1080-line targets in native high-resolution rendering.
    bool rscale = !config_temporal() && h > 1080 && !getenv("MHGU_NO_RSCALE");
    if (!rscale) {  // The game's 2.5 GB heap fits its GPU pool (below) grown by ~665 MB at most (4800x2700 played; 5120x2880, +774:
        // "out of command memory" before the town). Larger render sizes never worked: their targets alone are more than
        // the pool. Keep the shape, lower the size to what fits with 640 MB.
        const uint64_t max_px = 1920ull * 1080ull + (640ull << 20) / 64;
        uint64_t px = (uint64_t)w * (uint64_t)h;
        if (px > max_px) {
            double s = sqrt((double)max_px / (double)px);
            int ow = w, oh = h;
            fit_aspect((int)(w * s), (int)(h * s), aspect, &w, &h);
            while ((uint64_t)w * (uint64_t)h > max_px) fit_aspect(w - 8, h - 8, aspect, &w, &h);
            LOG("[config] 3D resolution %dx%d is more than the game's memory holds: using %dx%d\n", ow, oh, w, h);
            if (g_config.fsr && !getenv("MHGU_FSR_LODBIAS")) g_fsr_lod_bias = log2f((float)w / (float)g_fsr_output[0]);
        }
    } else if (w > 16384 || h > 16384) {  // (the largest image GPUs make)
        int ow = w, oh = h;
        fit_aspect(w < 16384 ? w : 16384, h < 16384 ? h : 16384, aspect, &w, &h);
        LOG("[config] 3D resolution %dx%d is larger than the GPU's images: using %dx%d\n", ow, oh, w, h);
    }
    int gw = w, gh = h;
    if (rscale) fit_aspect(w, 1080, aspect, &gw, &gh);
    g_config.render_w = w, g_config.render_h = h;
    g_render_host[0] = (uint32_t)w, g_render_host[1] = (uint32_t)h;
    g_render_size[0] = (uint32_t)gw;
    g_render_size[1] = (uint32_t)gh;
    g_rscale[0] = (float)w / (float)gw, g_rscale[1] = (float)h / (float)gh;
    if (rscale) LOG("[config] resolution scaling: the game renders %dx%d, its picture is made %dx%d (x%.3f)\n", gw, gh, w, h,
                    g_rscale[1]);
    {   // The game's screen-sized targets come out of its 848 MB GPU pool: ~59 bytes a pixel (measured at 720p to
        // 4320x2430). Above the Switch's 1920x1080 the pool grows by that much (64 a pixel), so what's left for
        // textures stays as on the Switch; at 4320x2430 the pool was otherwise too full for a boss demo's 5.6 MB
        // texture, and the game copied it to address 0 over its own code. (With resolution scaling only a picture wider
        // than 16:9 is more pixels than that.)
        uint64_t px = (uint64_t)gw * (uint64_t)gh, base = 1920ull * 1080ull;
        uint64_t size = 0x35200000ull + (px > base ? ((px - base) * 64 + 0xfffff) & ~0xfffffull : 0);
        g_gpu_pool_size = (uint32_t)size;
        if (px > base) LOG("[config] GPU memory pool %u MB (848 + %u for the render size)\n", (unsigned)(size >> 20),
                           (unsigned)((size - 0x35200000ull) >> 20));
    }
    g_render_aspect = aspect;
    g_fov_scale = g_config.fov;

    // The HUD's width: 16:9 (Center), 21:9, 32:9 or the picture's (Edges), at most the picture's; the game's 2D canvas
    // gets that width (gen.py PATCHES), exec.c places the HUD's parts in it.
    float ui = g_config.ui_anchor == UI_EDGES  ? aspect
             : g_config.ui_anchor == UI_32_9 ? 32.0f / 9.0f
             : g_config.ui_anchor == UI_21_9 ? 21.0f / 9.0f
                                             : 16.0f / 9.0f;
    g_ui_anchor_aspect = ui < aspect ? ui : aspect;
    g_ui_size[1] = 720;
    g_ui_size[0] = (uint32_t)(720.0f * g_ui_anchor_aspect + 0.5f) & ~1u;
    if (g_ui_size[0] < 1280) g_ui_size[0] = 1280;

    config_runtime_init(&g_config);

    static const char *const modes[] = {"windowed", "fullscreen", "borderless"};
    LOG("[config] %s: %s %dx%d, 3D %dx%d (shape %.3f, FOV x%.2f, HUD %.3f wide), %d fps, vsync %s, MSAA %dx, FXAA %s, AF %dx, "
        "face buttons by %s, controller %s in the background\n", path, modes[g_config.display_mode], g_config.width,
        g_config.height, g_config.render_w, g_config.render_h, g_render_aspect, g_fov_scale, g_ui_anchor_aspect,
        g_config.fps, g_config.vsync == VSYNC_SMOOTH ? "smooth" : g_config.vsync == VSYNC_LOW_LATENCY ? "low latency" : "off",
        g_config.msaa, g_config.fxaa ? "on" : "off", g_config.aniso, g_config.face_buttons == FACE_LABEL ? "label" : "position",
        g_config.background_input ? "on" : "off");
    const HpScale *hp = &g_config.hp;
    LOG("[config] monster HP in Hub quests: x%.2f / %.2f / %.2f / %.2f for 1-4 hunters, %d quest(s) set apart\n",
        hp->scale[0], hp->scale[1], hp->scale[2], hp->scale[3], hp->quests);
    LOG("[config] Village quests at the Hub counter: %s (their HP x%.2f first)\n", g_config.village_in_hub ? "on" : "off",
        hp->village);
}
