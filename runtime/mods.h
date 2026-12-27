// Mods: folders under mods/ (beside mhgurecomp.exe in the standalone build, else in the current folder;
// MHGU_MODS_DIR overrides). Dropping a mod's folder in installs it, removing the folder uninstalls it: everything is
// layered over the game's own files at start, nothing is changed on disk. A mod folder may hold:
//   romfs/   loose files layered over the game's RomFS (same paths as in the game's romfs/ folder; a bare nativeNX/
//            folder counts as romfs/nativeNX/)
//   exefs/   IPSwitch patches (*.pchtxt) and IPS / IPS32 patches (<build id>.ips) for the game's code modules, and
//            code modules of the mod's own (subsdk0..subsdk9 NSOs, as Atmosphere and the emulators load them). The
//            port runs the game's code compiled ahead of time (tools/gen.py), which never reads its instructions:
//            every function a patch changes runs in the interpreter instead (from the patched code in memory, as a
//            cheat's), and so does a subsdk's code (runtime/loader.c places it; mods_patch_code).
// These folders are found up to three levels down, so a mod unpacked as Mod/Mod/romfs or with an emulator or
// Atmosphere layout (atmosphere/contents/0100770008DD8000/romfs) works as it is.
// Mods load in name order; a file in a later mod wins. mods/load_order.txt (one folder name per line, '#'
// comments) picks and orders them instead; a folder whose name starts with '_' is skipped. A list the Mods tab of the
// settings menu wrote also loads a folder it doesn't mention (a mod added since), after the listed ones.
// A dedicated PC prompt mod places keyboard_mouse_input.flag (Auto) inside its romfs/ root. Its text and atlas
// variants follow the current weapon's keyboard layout at runtime. Original input skips the entire layer.
#pragma once
#include <stdint.h>

struct Module;

#include "modorder.h"

void mods_make_dir(void);  // creates an empty mods/ (standalone: shows players where mods go)
int mods_romfs_layers(const char **out, int max);  // host folders to layer over the RomFS, in order
const char *mods_layer_mod(int i);  // the mod (its folder's name) of the i-th of those
int mods_loaded(const char **out, int max);  // the mods running (folder names, load order): how many, up to max given
const char *mods_keyboard_mouse_prompt_pack(void);  // selected Auto layer's private atlas pack, or NULL
void mods_patch_module(struct Module *m, const uint8_t build_id[32]);  // exefs patches for a loaded module
void mods_patch_code(void);  // then the patches of main's and sdk's code: once the dispatch tables are set up
bool mods_jump_note(uint32_t pc, char *buf, size_t n);  // name the mod whose jump targets an address outside code
bool mods_code_word(uint32_t pc, uint32_t *word);  // retarget a mod's unchanged jump into a moved subsdk
// The mods' exefs/<name> (a subsdk): its path in path, and the mod's name (the last mod that has one); NULL: none.
// skip: a file to pass over (and its mod's name), else NULL.
const char *mods_exefs_file(const char *name, char *path, size_t n, bool (*skip)(const char *path, const char *mod));
void forge_init(void);  // Forge plugins from the mods' RomFS (runtime/forge.c): before the game starts
// A plugin's import of the game's malloc, free, operator new... : the counting wrapper bound in its place, else 0
uint32_t forge_alloc_import(const char *name);
void hpscale_init(void);  // large monster HP by the number of hunters (runtime/hle/hpscale.c)
bool hpscale_village_from_hub(uint32_t quest);
void netrate_init(void);  // log UDP and RPC send rates with MHGU_NETRATE
struct Cpu;
void villagehub_tick(struct Cpu *c);
void villagehub_init(void);  // Village quests at the Hub / Pub counter (runtime/hle/villagehub.c)
void hatestep_init(void);
void shellstep_init(void);
void poslock_init(void);
void atkstep_init(void);
void pushstep_init(void);
void hitsync_init(void);
void urgentcredit_init(void);
void dummy_init(void);
void dummy_set_id(int id);  // MHGU_CONTROL dummyid <n>
void partsync_init(void);
void emsync_init(void);
void mashrate_init(void);  // mashing out of a stun at the Switch's rate at high frame rates (runtime/hle/mashrate.c)
void inflate_init(void);  // host inflate_fast / adler32 for archive loading (runtime/hle/inflate.c)
void movelog_init(void);  // (debug) MHGU_LOG_MOVES: the player's command table changes (runtime/hle/movelog.c)
void quickhunt_init(void);  // (debug) MHGU_QUICKHUNT: start-up straight into a quest (runtime/hle/quickhunt.c)
void emtrace_init(void);  // (debug) MHGU_EMTRACE: large monster actions and their durations (runtime/hle/emtrace.c)
void kotrace_init(void);  // (debug) MHGU_KOTRACE: large monster KO (stun) events (runtime/hle/kotrace.c)

// Cheat codes (Atmosphere's format) from the .txt files in cheats/, beside mods/ (runtime/cheats.c)
const char *cheats_dir(void);
void cheats_make_dir(void);  // creates an empty cheats/ (standalone: shows players where cheats go)
void cheats_init(void);      // loads them and runs them once: before the game starts
void cheats_frame(void);     // runs them for a frame the game presented (the window loop, each pass)

void hubak_init(void);  // Autokick Cheaters in the native Create Hub window (runtime/hle/hubak.c)
void rewardbox_init(void);  // the quest rewards screen: sending the rewards to the item box faster (runtime/hle/rewardbox.c)

void emjump_init(void);  // Plesioth's hop out of the water on the 30 fps arc (runtime/hle/emjump.c)

void walkcycle_init(void);  // [Graphics] FixWalkCycle: the village walk's lurch evened out as it loads (runtime/hle/walkcycle.c)

void partmodel_init(void);  // retry failed loads and reload missing armour
void fastload_init(void);  // shorter transitions when not in a network session (runtime/hle/fastload.c)
