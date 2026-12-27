// MHGU Recomp entry: claim the guest window, load the modules, set up the kernel, run nn::init::Start on the
// main thread.
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "camera_jitter.h"
#include "native_mouse.h"
#include "rom_version.h"
#include "hle/keyboard_mouse_prompts.h"
#include "gamelib.h"
#include "engine_module.h"
#include "config.h"
#include "interp.h"
#include "net/net.h"
#include "hle.h"
#include "kernel.h"
#include "hle/chat.h"
#include "hle/itembar.h"
#include "net/discord.h"
#include "mods.h"
#include "romfs.h"
#include "app_actions.h"
#include "nvn/nvn.h"

#ifndef MHGU_VERSION
#define MHGU_VERSION "unknown"  // (the Makefile gives the build's release: VERSION)
#endif
#ifndef MHGU_UPSTREAM_VERSION
#define MHGU_UPSTREAM_VERSION "unknown"
#endif

const char *g_game_dir = "game";  // folder holding exefs/ and romfs/ (the player's own dump)

// rtld normally runs every module's DT_INIT (which registers it with musl and runs its init_array) before
// nnMain: nn::init::Start calls its third argument right after nnosInitialize (SDK constructors run early) and its
// fourth after nninitStartup has set up the game's heap.
static void module_init(Cpu *c, Module *m) {
    LOG("init %s (DT_INIT %x, %u init_array entries)\n", m->name, m->init, m->init_array_sz / 4);
    if (m->init) guest_call(c, m->init);
    else
        for (uint32_t i = 0; i < m->init_array_sz / 4; i++) {
            uint32_t fn = LD32(m->init_array + 4 * i);
            if (fn) guest_call(c, fn);
        }
}
static void rtld_init_sdk(Cpu *c) { module_init(c, &g_modules[1]); }
static void rtld_init_main(Cpu *c) {  // (then the mods' subsdks, in the order rtld loads them: after main)
    module_init(c, &g_modules[0]);
    for (int i = 2; i < g_nexefs; i++) module_init(c, &g_modules[i]);
}

// Claim the guest window before anything else can map there.
__attribute__((constructor(101))) static void reserve_guest_space(void) {
    if (plat_reserve_guest(GUEST_BASE, GUEST_SPACE)) return;
    LOG("FATAL: the guest address window at %llx is not free\n", GUEST_BASE);
    rt_exit(EXIT_CRASH_RECOMP);
}

static void boot(const char *root) {
    char exefs[1024], npdm_path[1024];
    snprintf(exefs, sizeof exefs, "%s/exefs", root);
    snprintf(npdm_path, sizeof npdm_path, "%s/main.npdm", exefs);

    char why[512];
    if (!gamelib_load(why, sizeof why)) {
        rt_blame(EXIT_CANT_START);  // (the game's library is missing or doesn't fit this build)
        FATAL("%s\n", why);
    }
    loader_load(exefs);
    kernel_init();
    dispatch_init();
    mods_patch_code();  // (the mods' patches of the game's code: runtime/mods.c)
    forge_init();  // (Forge plugins in the mods: runtime/forge.c)
    hpscale_init();  // (large monster HP by the number of hunters: runtime/hle/hpscale.c)
    chat_init();
    villagehub_init();  // (Village quests at the Hub / Pub counter: runtime/hle/villagehub.c)
    autojoin_init();
    hubak_init();
    rewardbox_init();
    itembar_init();
    hatestep_init();
    emjump_init();
    walkcycle_init();
    fastload_init();
    partmodel_init();  // retry failed loads and reload missing armour
    shellstep_init();
    poslock_init();
    atkstep_init();
    pushstep_init();
    urgentcredit_init();
    dummy_init();
    netrate_init();
    hitsync_init();
    partsync_init();
    emsync_init();
    mashrate_init();  // (mashing out of a stun at high frame rates: runtime/hle/mashrate.c)
    inflate_init();  // host archive decompression; MHGU_INFLATE=check compares with the game
    movelog_init();  // (debug, MHGU_LOG_MOVES: runtime/hle/movelog.c)
    quickhunt_init();  // (debug, MHGU_QUICKHUNT: runtime/hle/quickhunt.c)
    camjit_init();  // (FSR: the main camera and its jitter: runtime/hle/camera_jitter.c)
    { void fs_commit_guard_init(void); fs_commit_guard_init(); }
    { void equipcheck_init(void); equipcheck_init(); }
    native_mouse_init();  // Switch GU keyboard/mouse angles and automatic weapon bindings
    keyboard_mouse_prompts_init();
    { void textlayout_init(void); textlayout_init(); }
    { void title_exit_init(void); title_exit_init(); }
    { void texslots_init(void); texslots_init(); }
    { void camtrace_init(void); camtrace_init(); }
    emtrace_init();  // (debug, MHGU_EMTRACE: runtime/hle/emtrace.c)
    kotrace_init();  // (debug, MHGU_KOTRACE: runtime/hle/kotrace.c)
    discord_init();
    cheats_init();  // (cheat codes from cheats/: runtime/cheats.c)

    uint32_t stack_size = 0x100000;
    int prio = 44;
    FILE *f = fopen(npdm_path, "rb");
    if (f) {
        uint8_t meta[0x80];
        if (fread(meta, 1, sizeof meta, f) == sizeof meta && !memcmp(meta, "META", 4)) {
            prio = meta[0xE];
            stack_size = *(uint32_t *)(meta + 0x1C);
        }
        fclose(f);
    }
    LOG("main thread: prio %d, stack 0x%x\n", prio, stack_size);

    uint32_t start = loader_find_symbol("_ZN2nn4init5StartEjjPFvvES2_");
    if (!start) FATAL("nn::init::Start not found\n");
    uint32_t init_fn = hle_register("<rtld_init_sdk>", rtld_init_sdk);
    uint32_t main_init_fn = hle_register("<rtld_init_main>", rtld_init_main);
    KThread *t = kernel_create_main_thread(start, stack_size, prio);
    backend_loading_screen();
    kernel_run_main(t, t->handle, 0, init_fn, main_init_fn);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        if (!strncmp(argv[i], "--recomp-wait=", 14)) {
            char *end; unsigned long pid = strtoul(argv[i] + 14, &end, 10);
            if (!pid || *end || !plat_wait_process(pid)) return 1;
        }
    }
    ui_capture_launch_args(argc, argv);
    plat_init();
    setvbuf(stderr, NULL, _IONBF, 0);
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--check-gamelib")) {
        char why[1200];
        if (!gamelib_load(why, sizeof why)) { fprintf(stderr, "%s\n", why); return 1; }
        return 0;  // Check a prepared build dependency without opening a ROM, window or save.
    }
    bool given = false;
    for (int i = 1; i < argc; i++)
        if (argv[i][0] != '-') g_game_dir = argv[i], given = true;
    if (getenv("MHGU_GAME_DIR")) g_game_dir = getenv("MHGU_GAME_DIR"), given = true;
    if (!given) {  // standalone (the build folder): data\ holds the game files; caches, mods and log.txt beside, saves
        plat_standalone();  // in the player's folder (%APPDATA%\MHGURecomp\save)
        static char data[1100] = "data";
        char exe[1024];
        if (getenv("MHGU_HOME") && plat_exe_path(exe, sizeof exe)) {  // (running elsewhere: the files beside the exe)
            char *s = strrchr(exe, '\\'), *s2 = strrchr(exe, '/');
            if (s2 > s) s = s2;
            if (s) *s = 0, snprintf(data, sizeof data, "%s/data", exe);
        }
        g_game_dir = data;
        mods_make_dir();
        cheats_make_dir();
        engine_modules_make_dir();
        static char save[1024];
        if (plat_user_dir(save, sizeof save - 8)) {
            strcat(save, "/save");
            g_save_dir = save;
        } else {
            fprintf(stderr, "[main] no user data folder: saves go to save\\ beside the executable\n");
        }
    }
    bool check_only = false;
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--check-rom")) check_only = true;
    char why[3000];
    if (!rom_version_check(g_game_dir, why, sizeof why)) {
        fprintf(stderr, "%s\n", why);
        if (!check_only) plat_error_box(why);
        return EXIT_CANT_START;
    }
    char romfs[1600];
    snprintf(romfs, sizeof romfs, "%s/romfs", g_game_dir);
    int nfiles = romfs_prescan(romfs);
    if (nfiles < 35000) {
        snprintf(why, sizeof why, "ROM compatibility warning: startup stopped. The merged Switch MHGU 1.4.0 "
                 "romfs is incomplete (%d files; expected approximately 35531). Export the base game with "
                 "the 1.4.0 update merged over it.\nFolder: %s", nfiles, romfs);
        fprintf(stderr, "%s\n", why);
        if (!check_only) plat_error_box(why);
        return EXIT_CANT_START;
    }
    LOG("[rom] Switch MHGU 1.4.0: main/sdk Build IDs and base resource fingerprints match; %d files\n", nfiles);
    if (check_only) return 0;
    LOG("MHGURecomp Enhanced %s (MHGURecomp %s)\n", MHGU_VERSION, MHGU_UPSTREAM_VERSION);
    { void fnprof_init(void); fnprof_init(); }
    crash_handler_install();
    ui_init();
    g_interp_jit = g_config.jit;
    if (*g_config.save_location && !getenv("MHGU_SAVE_DIR")) {
        static char save[1024];
        if (!plat_use_folder(g_config.save_location, save, sizeof save)) {
            fprintf(stderr, "[main] Cannot use SaveLocation: %s\n", g_config.save_location);
            plat_error_box("Cannot use the configured save folder. Check SaveLocation in mhgurecomp.ini.");
            return 1;
        }
        g_save_dir = save;
        LOG("[main] save folder (SaveLocation): %s\n", save);
    }
    if (*g_config.backup_location && !getenv("MHGU_BACKUP_DIR")) {
        static char backup[1024];
        if (!plat_use_folder(g_config.backup_location, backup, sizeof backup)) {
            plat_error_box("Cannot use the configured backup folder. Check BackupLocation in mhgurecomp.ini.");
            return EXIT_CANT_START;
        }
        g_backup_dir = backup;
    }
    ldn_friends_start();
    engine_modules_init(MHGU_VERSION);
    // DLSS must choose its input size before the guest caches render dimensions.
    // Initialise the same backend here; nvnDeviceInitialize's later call is idempotent.
    {
        extern void backend_init(void);
        backend_init();
    }
    boot(g_game_dir);
    return ui_run();
}
