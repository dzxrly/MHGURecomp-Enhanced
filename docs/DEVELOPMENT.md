# MHGURecomp Enhanced — Development

MHGURecomp Enhanced is an independently versioned Windows edition of [MHGURecomp](https://github.com/morerokk/MHGURecomp), adding native keyboard/mouse input and icon support, DLSS Super Resolution and DLSS 5 Neural Rendering.

## Contents

- [Source layout](#source-layout)
- [Build](#build)
- [Versions and release](#versions-and-release)
- [Runtime architecture](#runtime-architecture)
- [Graphics](#graphics)
- [Native input](#native-input)
- [Settings and mods](#settings-and-mods)
- [Testing](#testing)
- [Multiplayer synchronization](#multiplayer-synchronization)
- [Hub server](#hub-server)
- [Licenses](#licenses)

## Source layout

| Path | Responsibility |
| --- | --- |
| `runtime/` | Loader, services, interpreter, input, configuration and renderer |
| `runtime/nvn/vulkan/` | Shader translation, Vulkan execution, shared temporal inputs, FSR and NGX |
| `runtime/settings_panel.cpp` | F1 interface and its editing workflow |
| `runtime/config.c`, `runtime/config_store.c` | Schema, defaults, validation, persistence and live values |
| `tools/` | Recompilation, resource preparation, packaging and publication |
| `updater/` | Archive validation, download, installation and recovery |
| `extras/keyboard-mouse/prebuilt/` | Fixed seven-language Auto prompt pack included in releases |
| `extras/cheats/` | Optional MHGU 1.4.0 cheat files |
| `server/` | Hub discovery and relay server |
| `VERSION`, `UPSTREAM_VERSION` | Enhanced-edition version and the upstream stable release corresponding to the selective integration |

## Build

### Windows toolchain

Use MSYS2 UCRT64 with Clang, LLD, Make, Python, SDL3, shaderc, Vulkan headers/loader, VulkanMemoryAllocator, zlib and NASM. The default Windows `mhgugame.dll` is built with `-O2 -march=x86-64-v2` and requires SSE4.2 and POPCNT. Set `GENARCH=-march=x86-64-v3` to build for AVX2 and FMA. `--check-gamelib` loads the DLL and checks its reported CPU requirements and `GAMELIB_ID` against the host.

On Windows, Switch 2 controllers over USB require an SDL3 build with HIDAPI and HIDAPI_LIBUSB enabled. If that SDL3 build loads libusb dynamically, place its matching `libusb-1.0.dll` beside `SDL3.dll`. The standard build can continue to use the installed SDL3.

```sh
pacman -S --needed make git diffutils xz \
  mingw-w64-ucrt-x86_64-clang mingw-w64-ucrt-x86_64-lld \
  mingw-w64-ucrt-x86_64-pkgconf mingw-w64-ucrt-x86_64-python \
  mingw-w64-ucrt-x86_64-sdl3 mingw-w64-ucrt-x86_64-shaderc \
  mingw-w64-ucrt-x86_64-vulkan-headers mingw-w64-ucrt-x86_64-vulkan-loader \
  mingw-w64-ucrt-x86_64-vulkan-memory-allocator mingw-w64-ucrt-x86_64-nasm \
  mingw-w64-ucrt-x86_64-zlib
```

Clone this repository and initialize its dependencies:

```sh
git clone --recursive https://github.com/dzxrly/MHGURecomp-Enhanced.git
cd MHGURecomp-Enhanced
```

The optional NGX adapter uses Visual Studio C++ x64 tools. Build it from PowerShell:

```powershell
./tools/build_ngx.ps1 -VulkanInclude 'C:/path/to/Vulkan-Headers/include'
```

It downloads the pinned public SDK library when absent and builds `build/graphics/nvidia/ngx/mhgu-nvngx.dll`. The public SDK headers and license are under `third_party/ngx/`. Runtime binary setup and source references are in [NGX integration](../third_party/ngx/README.md).

### Host and game code

The host and updater can be built independently of a game dump:

```sh
make -j8 build/mhgurecomp.exe build/mhgurecomp-updater.exe pipelist licenses
```

A matching prepared `mhgugame.dll` is required to play. Check its interface without loading a game:

```sh
build/mhgurecomp.exe --check-gamelib
```

To regenerate game code for development, use the owner's complete 1.4.0 dump as a read-only input:

```sh
make gen GAME=/c/path/to/own-dump
make -j8
```

Generated game sources, dumps, saves and extracted resources remain outside Git. Base `exefs` and `romfs`, including hard-linked build copies, must remain unchanged. Mods are overlays.

The default build compiles a minimal pinned FFmpeg 9.0.2 with MP4/MOV demuxing, H.264 and AAC decoding, no networking and no GPL components. `FFMPEG=system` is available for development; a release must carry notices matching the libraries actually linked. The Vulkan loader comes from the graphics driver and is not bundled.

## Versions and release

### Version contract

`VERSION` contains the enhanced-edition semantic version, starting at `0.1.0`. `UPSTREAM_VERSION` identifies the stable MHGURecomp release corresponding to the selective integration. When a maintenance release includes validated upstream changes and the review covers a newer stable release, use that upstream release number. Record the actual adopted commits and deferred changes in the release notes. The prepared game library has its own compatibility check.

Enhanced `0.7.0` targets upstream stable `0.24.2` (`682d7db`), matching upstream `master` with no post-tag commits. The review covers all 46 commits in `0a04ddc..682d7db` (35 first-parent commits, including 5 merges, plus 11 branch commits). The prepared game library is the official Windows `0.24.2` `mhgugame.dll` (library ID `a7e36df1a3d8e41a`). See the [upstream synchronization ledger](UPSTREAM_SYNC.md) for integrated, adapted, deferred, excluded and repository-automation entries.

| Item | Format | Example |
| --- | --- | --- |
| Git tag / updater version | Enhanced-edition version | `0.3.0` |
| Release title | Enhanced version + `-` + original-project version | `0.3.0-0.13.0` |
| Windows archive | Fixed filename | `MHGURecomp-Enhancement-win_x86-64.zip` |

Titles contain no prefix, suffix or descriptive words. The startup log reports both versions. Development builds may set `VERSION=0.1.0-dev`; the updater does not automatically replace a nonnumeric development build.

### Prepare and publish

Releases are built locally for Windows. Publication consumes a complete, checked archive; it does not run game-code generation or create prompt resources from a dump.

1. Update `VERSION` and set `UPSTREAM_VERSION` to the corresponding reviewed upstream stable release for the selected changes.
2. Build the host, updater and NGX adapter. Supply a matching prepared game library; check it with `--check-gamelib`.
3. Use a clean release folder containing the programs, actual dependency DLLs, `pipelines.list`, licenses and the complete [graphics runtime layout](#graphics-runtime-layout). The packer stops if any required file is missing.
4. Run the focused checks below and pack the folder. The checked-in Auto prompt pack is the release input; `BONUS` is empty unless a donor has explicitly been approved for distribution.

```sh
python tools/dist.py build-release dist windows "$(cat VERSION)" \
  --keyboard-mouse-mod extras/keyboard-mouse/prebuilt/Keyboard_Mouse_Input_Auto
```

The Windows packer uses ZIP Deflate at level 9. It includes the user guides and screenshots, developer and runtime notes, licenses, version files and `release-info.json`. Keep the ZIP filename and format compatible with existing updaters. Verify the archive contents and CRCs before distributing it. The packer writes a separate `.sha256` file.

Commit the prepared source, create the numeric version tag at that commit and push the branch/tag to `origin`. Write the release notes in English and supply the file to the publisher:

```powershell
./tools/release.ps1
./tools/release.ps1 -Publish -NotesFile '.agents/release/notes.md'
```

Without `-Publish`, it shows the resolved title and archive. Publication requires a clean worktree and a version tag at HEAD. It uploads a draft, checks the uploaded ZIP and checksum file against their local sizes and SHA-256 digests, then publishes it as Latest with the exact numeric title. It uses the repository selected by `origin` and the user's authenticated GitHub CLI.

The updater queries this repository and compares enhanced-edition tags. It preserves game data, saves, configuration and other mods; the bundled Auto prompt `romfs/` and DLSS runtime paths are release-owned. Files it replaces are backed up under `update/backup/`. Installing a release must not write to `%APPDATA%` saves.

## Runtime architecture

The loader checks the complete executable Build IDs and selected base-resource fingerprints/file count before installing fixed-address hooks. These checks identify the supported game layout; they do not prove whole-dump integrity. `--check-rom <directory>` performs the compatibility check without entering gameplay.

The prepared game library supplies compiled ARM functions. Unsupported or mod-added executable code uses the interpreter. Kernel, IPC, service, audio and filesystem implementations provide the platform services the game expects. The NVN backend translates shaders and rendering state to Vulkan on one instance/device.

Mods can supply additional executable modules (subsdks) as `exefs/subsdk0` through `exefs/subsdk9`.

Executable patches, subsdk modules, RomFS replacement, merged ARC resources and Forge plugins are supported. The runtime loads Forge plugins itself and skips Forge's duplicate subsdk loader. Input and graphics hooks must be evaluated against the supported game layout, not merely a matching file name.

## Graphics

### Configuration and frame flow

All graphical settings are in `[Graphics]`. F1's Graphics page exposes the graphical controls except `NRRuntime`, which is an offline INI-only setting. Audio is separate. The unified anti-aliasing/upscaling selector maps to the existing `MSAA`, `FXAA`, `TemporalUpscaling` and `Upscaler` keys and displays only applicable parameters. `NeuralRendering` is independent. Existing accepted key aliases remain parser details; examples use the canonical schema.

The renderer separates the scene from the HUD. Shared preparation under `runtime/nvn/vulkan/temporal/` supplies standard-Z R32F depth and unjittered camera/object motion in render pixels. Temporal reconstruction uses jitter while a valid scene is active. NR alone and frame generation alone use no projection jitter. Scene changes, camera cuts and gaps reset temporal history. MSAA is disabled while temporal input preparation is active. FXAA is disabled when temporal reconstruction owns anti-aliasing.

With temporal processing off and a native render height above 1080, the game allocates its screen-sized targets against a 1080-line baseline at the requested aspect ratio. Vulkan scales those targets and draws to the requested size. At 16:9 and 3840×2160, the guest uses 1920×1080 dimensions and the host renders 3840×2160. The startup log reports both sizes.

`[Graphics] VSync` accepts `Off`, `On` (`Low latency` in F1, mailbox falling back to FIFO, default) and `Smooth` (FIFO). `Off` prefers immediate presentation and falls back to mailbox, then FIFO. When `FPS` matches the monitor's refresh rate, `Smooth` displays every frame in turn for steadier pacing at one extra frame of latency. On minimized or zero-sized windows, the renderer marks the retained swapchain unavailable and rebuilds it on restoration before acquiring another image.

### Native HDR

`[HDR] HDR = On` prefers HDR10 with `HDRFormat = Auto` and can use scRGB on a compatible display. The renderer falls back to SDR if neither HDR format is available. While HDR is configured, F1 offers only non-temporal anti-aliasing methods and reports `Off (HDR)` for the current upscaler, Neural Rendering and frame generation. Turning HDR off restores the saved temporal settings. See [native HDR output](HDR.md) for display setup and the rendering path.

### Graphics runtime layout

| Directory relative to the executable | Contents |
| --- | --- |
| `graphics/amd/fsr/` | Vulkan loader, upscaler and frame generation DLLs from [AMD FSR SDK 2.4.0](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/tag/v2.4.0). |
| `graphics/intel/xess/` | `libxess.dll` from [Intel XeSS SDK 3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2). The public headers come from Intel's [MIT-licensed header update](https://github.com/intel/xess/commit/de0fb9c1c510661c571164e1418ceca8101dab69). |
| `graphics/nvidia/streamline/` | Production x64 [NVIDIA Streamline 2.14.16](https://github.com/NVIDIAGameWorks/Streamline/releases/tag/v2.14.16) core, interposer, DLSS SR, DLSS FG, Reflex and PC Latency plugins, plus their runtime DLLs. |
| `graphics/nvidia/ngx/` | The project's NGX adapter and the separate `nr/official/` and `nr/sm89/` runtime directories. |

See `GRAPHICS_RUNTIME_GROUPS` in [the packer](../tools/dist.py) for the exact file list. Stage these DLLs locally. The source repository carries the SDK headers and license files. The new layout takes precedence over the legacy NGX and FSR paths when present. Existing installations can retain their old files after an updater run. Fresh archives contain the new paths only.

### Vulkan frame generation

`FrameGeneration` and `DLSSGeneratedFrames` take effect after restarting. The latter counts generated frames per real frame, so a value of 1 selects 2×. The `FPS` setting limits real game frames before interpolation. The renderer uses one swapchain backend at a time and pauses generation without a valid scene or when the scene and swapchain sizes differ. NVIDIA's Vulkan integration uses immediate presentation and exposes fixed multipliers up to the reported device limit. This Streamline version exposes Dynamic Multi Frame Generation through Direct3D 12. The new SDK integrations in this project use Windows Vulkan runtimes.

Enhanced keeps `[Graphics] FrameGeneration` (`Off`, `FSR`, `DLSS`) on its AMD FSR SDK 2.4.0 and NVIDIA Streamline 2.14.16 swapchain proxies in `runtime/nvn/vulkan/device.c`. From upstream frame-generation work, Enhanced integrates the thread-local exit-lock check (`f3294f2`), the screenshot/transfer layout dependency (`da4f555`), and the 100 ms `acquire_window_image` retry loop (`40a12b1`/`267ed77`) that checks exit and minimization and reselects the active swapchain owner after recreation. Upstream's Light/FFX 1.1.4 frame-generation pacer, dedicated offscreen image pool and separate presentation thread remain deferred under `blocked-on-design`.

### FSR

Set `MHGU_FSR_FP16=0` to use 32-bit floating-point shaders for FSR 3.1. The quest-reward screen displays the snapshot copied by the game. For drivers that lose the Vulkan device, enable `[Graphics] CompatibilityMode` and restart. It selects fence-based submissions, software ASTC decoding, standard border colors and 32-bit arithmetic in translated shaders. The renderer also selects 32-bit arithmetic automatically on devices without `shaderInt64` support even with `CompatibilityMode` off. `MHGU_VK_NO_INT64=0` overrides that fallback, and `MHGU_VK_FAKE_NO_INT64=1` simulates the missing feature. Upstream's Intel Ice Lake report still lost the device with `CompatibilityMode` and 32-bit shaders enabled (`f0d39c5`).

With `CompatibilityMode` on (or `MHGU_GPU_STEPS=1`), `runtime/nvn/vulkan/gpusteps.c` records per-step GPU progress markers for render passes, dispatches, copies and window presentation so `VK_ERROR_DEVICE_LOST` logs identify the last started step, its neighbors and the pass's shader hashes. Memory status is logged at startup and on device loss even with `CompatibilityMode` off. `MHGU_GPU_LOST_TEST=<frame>,<step>` simulates a loss for diagnostics.

Texture uploads and vertex-cache refreshes use a separate system-RAM staging ring. On discrete GPUs with slow host-visible video-memory writes, draw rings move to system RAM automatically (upstream #608). The pipeline table grows dynamically from 16,384 slots instead of stopping at 8,192 (upstream #617), and command-memory overflows report the drawn models or textures, their archives and modifying mods before the backtrace (upstream #537). On ultrawide and 16:10 layouts, quest bars stay intact (#596), bowgun reticles and lock-on markers keep their projected positions, Trader windows anchor per side, and top-third quest panels stay anchored with the Start menu open (#577).

FSR 3.1 uses the vendored FidelityFX Vulkan implementation, runtime-compiled shader permutations and the common scene/depth/motion inputs. Object velocities, reactive masks and animated-surface handling reduce history errors. FSR 4 uses a compatible AMD driver provider when enabled by the build; failure selects FSR 3.1 and the menu reports the actual backend. AMD driver binaries are not distributed.

`FSR4_DRIVER_PATCH=1` enables the optional driver-provider route. It is not an additional Vulkan device or graphics-API bridge. Its hardware/driver availability is distinct from FSR 3.1.

### DLSS SR and DLAA

`temporal/nvidia/streamline.cpp` integrates DLSS SR and DLAA on the existing Vulkan device. It loads the SR feature even with DLSS frame generation off so F1 can switch upscalers during play. When DLSS frame generation is selected, the same initialization loads frame generation and Reflex. `temporal/nvidia/ngx.c` retains the direct NGX path for NR and for SR when the AMD frame-generation proxy owns presentation or Streamline is unavailable.

The five selectable qualities map to the NVIDIA performance-quality enums: Ultra Performance, Performance, Balanced, Quality and DLAA. The SDK chooses host render dimensions. Guest dimensions stay fixed for the process; host screen targets, viewport/scissor and fragment coordinates adapt to live size changes. NVIDIA App overrides may change the selected model/dimensions. F1 shows actual backend and dimensions, not only the requested provider. DLSS failure is explicit and never silently invokes FSR.

Successful Save publishes a graphics snapshot to the render thread. Changes to upscalers, quality or dimensions retire GPU work and recreate affected resources. Strength and style edits update evaluation parameters and reset history where needed. Display changes apply on the window thread. Changes to the frame generation backend, multiplier, NR runtime or NR model preset require restarting.

### DLSS 5 NR

```ini
[Graphics]
TemporalUpscaling = On
Upscaler = DLSS
UpscaleQuality = Quality
NeuralRendering = Off
NRRuntime = Auto
NRPreset = A
NRIntensity = 0.5
NRStyle = Standard
NRLocalStructure = 1
NRLocalTone = 0
NRSkinStructure = 0
NRAutoMask = On
NRLayers = 1
```

With `NRRuntime = Auto`, the Windows host matches the Vulkan adapter to the CUDA device by LUID. For the bundled runtimes it selects Official on RTX Blackwell (compute capability 12.0) or SM89 on Ada (8.9). If neither applies, F1 disables Neural Rendering and reports GPU unsupported. Explicit `Official` and `SM89` entries take precedence, including entries in older INI files. If Official is rejected by NGX, Neural Rendering stays disabled for the session and the game shows how to try SM89 on the next launch. Official uses public SDK dispatch. SM89 directly invokes the native Vulkan snippet through the adapter, retaining the caller-module name and return address the snippet checks.

Both bundled `310.9.16.0` DLLs contain models A and B. `NRPreset` defaults to `A` even in an older INI without the key. F1 can save a new model choice for the next launch and shows the effective model once evaluation succeeds. The host checks the selected DLL for the `WEIGHTS_CC_SMALL_FP8` resource when B is requested. If it is missing, the host passes preset A to NGX and keeps the saved preference. Reset restores the model choice to A and preserves the offline runtime selection.

NR receives an opaque SDR scene, depth and motion, and runs before the HUD. Detailed strengths/style/mask controls are passed at creation and evaluation. Auto Mask defaults on and Skin structure defaults to zero. Zero requests no skin-structure enhancement, rather than protection from all neural changes. Each setting's range and restart requirement are defined by `g_settings` and exposed as INI comments/F1 help.

Effect layers use the residual-transfer approach documented by [DLSSNR-Cost-Scaler](https://github.com/xenmods/DLSSNR-Cost-Scaler/blob/main/shaders.hlsl).

In the following formula, $B$ is the opaque SDR input, $N$ is one NR result, $O$ is the final scene and $L$ is an integer effect-strength level from 1 to 5. The residual gain $G=1+0.25(L-1)$ ranges from 1 to 2 in steps of 0.25. The minimum and maximum apply per channel, limiting the output to 0–1.

$$
O = \min(1, \max(0, B + G(N-B))).
$$

Level 1 uses the direct result blit. Levels 2–5 add one compute composition over the existing images, with 1.25x to 2.00x residual gain. All settings issue one model evaluation per scene frame and reuse the same model and history buffers. The next frame uses the unamplified NR history.

The same API-domain residual extrapolation is used by [Overglaze's composition shader](https://github.com/HANsoA-KevinO/overglaze/blob/dd2e1d9925f76c62f9e153230458b62e2225e673/source/native/runtime/include/lab_prepost_ratio_shader.hpp), before its separate HDR ratio transfer. It amplifies every model edit, including softened detail, edge reshaping and local contrast changes. It has no edge or temporal-confidence guard, so increasing layers can produce halos or ghost-like contours even when the single NR result looks acceptable.

Higher residual gains can make contours more pronounced. Level 1 uses the neural output directly.

## Native input

`[Controls] StickCameraSmoothing` controls how the hunt camera eases after a stick turn. The native relative mouse path keeps its own camera response.

Above 30 fps with `[Controls] ComboInputWindow = Lenient`, `runtime/hle/combowin.c` holds back a new R/ZR press (along with X or A pressed meanwhile) until waited time reaches one 30 fps frame (`WAIT_STEP = 2.0`), rounded up to whole game updates (5 updates or about 34.72 ms at 144 fps). That lets R+X (such as Charge Blade's Morph Slash) or R+X+A land together instead of triggering guard first, while `Strict` or 30 fps keeps original behavior. Other high-frame-rate timing adaptations step the body-push pass on 30 fps updates (`pushstep.c`, `MHGU_NO_PUSHSTEP=1`), align delayed hunter attack windows to 30 fps poses (`atkstep.c`) and end monster position holds within their update above 60 fps (`poslock.c`, `MHGU_NO_POSLOCK=1`).

On Windows, startup offers Controller or Keyboard/Mouse before creating the game window. Start saves `InputMode` and the inverse of the "Don't ask again" checkbox as `[Controls] AskInputOnStartup`; Cancel does not start the game. Automated control/hidden runs skip this chooser. `InputMode = Keyboard_Mouse_Input` activates the native hooks. The local character's actual equipment selects Ranged for Light Bowgun, Heavy Bowgun and Bow, and Melee for other Hunter weapons/Prowler. Changing equipment releases held inputs and queued wheel steps. Controllers remain available. In local controller selection (`runtime/host_input.c`), Enhanced ignores Valve stick/grip touch sensors and HORI Wireless HORIPAD for Steam stick touch sensors while picking a controller or waiting for release, adapting upstream `e19f2d2` without adopting upstream's `actions.c`/`binding_view.cpp` extra-button stack.

Relative mouse counts expire after 100 ms and are consumed during valid game input stages. Menus, focus, capture and original action gates discard blocked motion. Ordinary camera changes occur before recenter, pitch and terrain logic. Bowgun/Bow aiming updates authoritative aim before camera synchronization; original aiming delays, recovery, pitch bounds and action constraints remain active. Ordinary movement with a ranged weapon leaves mouse look available unless the game's aim checks are actually active.

While moving in a following Quick Aim camera, horizontal mouse input starts from the camera's current target yaw. The original movement code also writes the player's aim yaw; reusing that movement direction for each mouse update would feed it back into the camera and cause repeated large turns. Scope input and Bow's independent Quick Aim Camera Type 2 retain their original reference directions.

Bow mouse buttons follow the selected Bow control type and R/ZR swap. Village cameras, fixed Ballista and Prowler special aiming use the stick-compatible path. Their turn limits remain in effect.

`MouseSensitivity` is 0.1–10. Direct input uses relative counts, with no extra acceleration curve. Camera Speed and Reticle Speed apply independently: Slow 0.5×, Default 1×, Fast 1.5×. At sensitivity 1, 1,000 horizontal counts correspond to approximately 20°/40°/60°. Camera, Quick Aim and Scope inversion remain independent.

Only the stick-compatible path uses these restart-only settings:

```ini
[MouseConversion]
MinWindowMs = 8
FullStickSpeed = 1500
DeadzoneCompensation = 0.40
AimDeadzoneCompensation = 0.50
LowSpeedCutoff = 0
FrameTimeSmoothing = 0.25
```

The Auto prompt pack carries Melee/Ranged text and atlas variants for seven game languages. Runtime message selection and Vulkan texture uploads follow the active equipment preset. The fixed pack is under `extras/keyboard-mouse/prebuilt/Keyboard_Mouse_Input_Auto`; release packaging reads it directly. Resource-generation tools and artwork prompts are maintainer inputs, not player installation requirements.

## Settings and mods

The Forge loader supports 1.x plugins and the 2.0 file, draw callback and texture APIs. File calls use the game's mounted filesystems, including mod overlays. The window callbacks run for game frames before the host presents them. Registered ImGui textures use the existing guest-canvas mapping. Their Vulkan descriptors retire when the drawing submissions complete and are recreated when the ImGui backend rebuilds.

For cross-platform mod compatibility, see the pinned upstream [modmaker-guidance.md](https://github.com/morerokk/MHGURecomp/blob/a5fdd9f/modmaker-guidance.md) (including font guidance from [ea60362](https://github.com/morerokk/MHGURecomp/commit/ea60362) and settings persistence from [a5fdd9f](https://github.com/morerokk/MHGURecomp/commit/a5fdd9f), #595).

- Relative offsets resolve game addresses from `forge_mem_getMainTextAddr()` (for example `g_text + (addr - 0x200000u)`). Check the first two instruction words before hooking, and avoid hardcoding absolute recomp addresses (`0x200000` here, `0x704000` in Ryujinx).
- Memory warnings protect the shared 64 MB malloc heap used by Switch Forge. Keep static data/bss small and load assets from RomFS (`app:/nativeNX/...`). `runtime/forge.c` warns loudly in `log.txt` when one plugin's image exceeds 5 MB or its live `malloc`/`new` allocations exceed 10 MB, and logs `[forge] [WARN]` for null-page or unmapped accesses that crash on Switch or emulators. Put gameplay changes in Forge plugins rather than engine modules.
- Prefer TTF fonts over OTF fonts ([ea60362](https://github.com/morerokk/MHGURecomp/commit/ea60362)), since CFF (`.otf`) outlines cannot always be validated completely. Bounded CFF loading remains available for existing mods.
- Save plugin settings in `savedata:/` under a mod-specific filename ([a5fdd9f](https://github.com/morerokk/MHGURecomp/commit/a5fdd9f), #595), leaving `system` and `system_backup` untouched. `app:/nativeNX/...` is read-only, and ImGui's `igImFileOpen` refuses writes while allowing read-only access to `mhgurecomp.ini`. Mount with `forge_fs_mountSaveData`, write through `nn::fs`, close the file before calling `forge_fs_unmountSaveData` (which commits the save), save only on change, overwrite instead of deleting and recreating to avoid churning save backups, and keep defaults in `app:/`.
- Optional symbols cover recomp-only Forge extras such as `forge_graphics_isMenuOpen`, `forge_graphics_isInitialized`, `forge_input_getMouse`, `forge_input_getMouseMove`, `forge_input_setMouseFree`, `forge_input_getKeybind`, `forge_input_setKeybind`, `forge_input_getModKeybind` and `forge_input_getKeyPressed`. Declare them `__attribute__((weak))` and check each pointer before calling instead of probing memory layouts. Real Forge provides `forge_graphics_isMenuVisible`.
- Partial `.arc` files ship only changed entries (archive version 17, matching existing game archives by internal name and type) under `romfs/nativeNX/partial/<YourMod>/<path under nativeNX>`, for example `romfs/nativeNX/partial/<YourMod>/loc/arc/resident.arc`. Keep new archives and non-archive files at their normal paths. [ArcBarber](https://gamebanana.com/tools/24820) can build partial archives, and emulator players need [Partial Arc Support](https://gamebanana.com/mods/752016) (ignored by the recomp). For each loaded mod, normal files apply first and then its `partial/` folders. Within a single mod, `partial/` subfolders apply in case-insensitive alphabetical order, while multiple mods apply in mod load order. Archive caches key off file change stamps (`ChangeTime` on NTFS) via `PlatListFn` and `plat_file_stamp`.

Forge ImGui allows plugins to retire their own textures via `WantDestroyNextFrame` while logging writes to read-only fields once (#583), and sweeps orphaned ImGui mirrors so long sessions do not exhaust the 8,192-slot mirror table (#603). Failed archive, armour/Palico part and loose-file loads are retried via `runtime/hle/partmodel.c` and `runtime/main.c` with safer archive merging (`runtime/arcmerge.c`), and empty or `.` guest-path components are normalized while overlong paths are rejected. On the Mods tab, `[Application] ForgeMenuScale` (50–300%, default 100) scales the Forge settings window live without changing the size of in-game plugin overlays (#607).

Enable engine modules in `engine_modules/enabled.txt` using one module folder name per line. On Windows, the binary is `engine_modules/<name>/<name>.dll`. See the [example](../extras/example-engine-module) and [host interface](../runtime/engine_module_api.h). The host checks the interface version before loading and calls the shutdown handler after GPU work drains.

The experimental x64 just-in-time (JIT) compiler for interpreted guest instructions is off by default. Enable `[Application] JIT` in Misc and restart. `MHGU_JIT=0` keeps interpreted execution for troubleshooting. Mod branches targeting a relocated subsdk keep their original bytes visible to Forge plugins while executing at the relocated destination. Save commits wait for files still open for writing by other guest threads.

`runtime/dispatch.c` indexes hooks and interpreted functions with open-addressed tables (asserted at most half full). `runtime/interp.c` tracks interpreted ranges with bitmaps storing one bit per 256-byte address chunk, and `runtime/interp_jit.h` hashes JIT block entries to reduce evictions. `make gen` and `make test-lift` run from the repository root so `$(PY)`, `GAME=` and `GEN=` work without `tools/venv` and accept absolute paths. `runtime/neon.c` covers the NEON three-register different-length, same-length, scalar and immediate-shift groups used by the interpreter, JIT and lifter (`make gen` updates the corresponding generated SDK code). Optional monster AI, dummy and quest debug traces default to off.

`SaveLocation` points to the folder containing `save_0` and applies on restart. `MHGU_SAVE_DIR` takes precedence when set.

F1 has nine pages: Graphics, Audio, Controls, Network, Misc, Mods, Cheats, Menu Options and Item Box. Host setting drafts are separate from saved/live state. Save validates and atomically replaces the INI; restart-only changes remain staged. Live values are published atomically. Unknown INI keys and user comments survive saving, while graphical keys are consolidated into `[Graphics]`. Missing NR controls gain documented defaults. Menu Options selects Gold, Blue or Hunter (default), with a 50–200% scale; dragging the tabs moves the menu, its corner resizes it, and Attach menu restores the attached layout. Ctrl+S or the top controller face button saves host settings; Item Box uses its own explicit Apply quantity action.

Menu language supports the game's seven languages, with Game as the new default. Existing English/Spanish selections keep their meanings. The game thread publishes the actual game language for automatic UI selection; item names always follow that game language. Noto Sans CJK SC supplies missing glyphs alongside a custom Forge font and is included with its OFL license in releases.

The game can load higher-resolution font atlases through RomFS overrides. `[Graphics] FixKerning` adjusts in-game glyph spacing, and `BoldText` applies the heavier text style. These settings affect game text. The F1 menu uses its own font.

The live item box is separate from configuration persistence. It exposes item totals, including zero for valid unowned items, and distributes each applied total over stacks of at most 99 within unlocked capacity. The backend binds edits to the loaded character session and inventory revision, rejects loading/saving or stale edits before writing, and preserves obtained-history flags when a quantity falls to zero. The game's save process persists applied inventory changes. Search accepts current-language names or item IDs; the list is paged to bound layout work.

Keyboard, mouse and controller hints follow active input. Directional/Tab navigation, numeric editing, dropdowns, explicit Save/Reset and dirty-discard behavior share the same row model. The help area stays pinned while long lists scroll. `MenuConfirm` configures the host menu independently of game/Forge mappings.

Mod order is deterministic, with later conflicting entries taking priority. Disabling the Auto prompt pack explicitly is respected. Cheat files in `extras/cheats/` are optional and should not be silently enabled by a release. The positive-only Skill Points x2 variant preserves negative skill points; select the intended variant. The Valor Sheathe cheat changes damage reduction through the game's native tables. Fixed-address changes rely on the supported game compatibility checks.

The Cheats page saves disabled entries in `cheats/_off.txt` and applies them at the next cheat update. Master codes stay enabled. The last cheat to release a shared code word restores its original value. Changes to gameplay data persist.

## Testing

Run the checks corresponding to the changed areas:

```sh
make test-settings test-settings-panel test-settings-locale test-item-box test-cheats test-modlist test-interpreter test-engine-modules
make test-camera-aspect test-hud-layout test-forge-draw-vertices
make test-forge-canvas test-forge-overlay
make test-keyboard-mouse test-keyboard-mouse-assets
make test-rom-version test-release-packaging
```

Settings and packaging fixtures do not need a ROM. The latter checks prompt allowlisting and exclusion of private game data/mods, release metadata and checksums. `--check-gamelib` checks the prepared library independently; `--check-rom` checks the owner's supported dump. The standalone updater ownership check is `tests/test_update_paths.c` (compile it with Clang and run the resulting host executable).

Runtime tests use isolated configuration, save and mod directories, and copies of player saves. They must not write experimental equipment/save changes back to the original save or mutate base game resources. `MHGU_CONTROL` accepts scripted input and frame/screenshot requests; `stopinput` clears held test inputs. Diagnostics such as native-mouse traces are explicit opt-ins.

For graphics changes, verify both the saved configuration and the active backend in F1 or the log. On RTX 4080, the 0.3.5 checks exercised default model A, model B, fallback to A with a missing B resource, and a live switch from one to five effect layers. Use the checks above for menu navigation, renderer geometry and package contents.

## Multiplayer synchronization

### Small monster sync

With `SyncSmallMonsters` on, one player runs each shared area's small monsters. If a monster sends more than 20 action updates in a one-second window, it returns to local simulation for that stay in the area. Patched receivers also cap incoming action updates from older clients. A Zamite that latches onto a hunter is temporarily controlled by the bitten hunter's client until it detaches.

### Part break synchronization

The client running a large monster sends changed break and sever counters when they occur. Updated peers apply them during collision updates, including while the monster stays down and does not send a new action. The receiver accepts updates from its own quest and checks the monster's owner when known.

With `LagCompensation` on, the attacking hunter can report melee, bow and bowgun hits to the player controlling a large monster. The owner accepts a report from a hunter in the same quest when both clients have enabled the feature. The monster's normal damage path applies the report before part-break synchronization runs. Damage comparison pairs reports with copy hits only when both strike the same part. Cross-part pairs from lag are skipped (logged only when hit logging is on), and distrust requires at least 20 same-part pairs with total and three-quarters of pairs exceeding 1.3×. Damage checks never kick a player.

`ShareDeviantCredit` records guest clears for Deviant quests the player has already unlocked. The Misc page offers Original and Rebalanced monster HP presets. The hub host's multipliers apply to all participants.

### Village quests in Hub

Switching between Village and Hub quest lists with L / R releases the old list first so large quest mods do not exhaust the game's loaded-file table (upstream #573). The menu stays visible while the list rebuilds asynchronously, L / R is ignored while the Target panel is open or a rebuild is active, categories rebuild cleanly after area loads, and waits time out after 5 s so a failed quest file cannot lock the counter.

## Hub server

The optional server provides discovery and relay for compatible clients. LAN play can use direct discovery; direct hosts need a reachable configured TCP/UDP port (default 39500). Internet clients configure the same `[Multiplayer] Server` and optional `Key`.

Link protocol 5 (minimum 3) interoperates with protocol 3, 4 and 5 clients, and the hub server's default `-link-pool` is `3-5`. Session codes and mutual friends use a protocol 4 or newer hub server. Find session codes, friend requests and the friends list on the Network page. The friend identity and list live alongside `save_0`. Enhanced's older protocol 2 clients can keep using a separate server pool with one another.

Protocol 5 clients broadcast their active mod folder names (in load order) and enabled cheat code names (with master-code flags) inside the hub via `F_AUX` `0xEC` (up to 16 KB, checked by sender address on the host). Hosts attach a compact list of up to 1024 bytes to hub listings and searches (`MODS` frame 9 and `HUBS5`) when the server advertises support (`HOSTED` flag 1). Sent mod folder names and cheat code names are self-reported by the client and cannot be treated as enforced verification or anti-cheat. Enhanced implements the transport without a dedicated UI displaying peers' lists.

Set your status to Do not disturb to suppress friend notices and hide your joinable hub, or Appear offline to hide your presence. Friends can invite one another to a hub. Joining by code starts the in-game join from town, or waits until the hunter returns from a quest. A host can enable the experimental `AutokickCheaters` check in Network settings or when creating a hub. The host checks incompatible weapon classes, hunting styles and moves. Damage variation alone never triggers a kick.

The hub server restricts session-code takeover to the host's address, rejects `UPDATE` frames that change session ID or BSSID, and buckets rate, connection, hub and join limits by IPv6 `/64`. Each hub allows at most 2 unconfirmed joins per address and coalesces `UPDATE` and `MODS` frames to once per second, retaining the latest whole state. Players appearing offline are omitted from friends, requests and removal notices until visible again.

Client networking validates welcome addresses within the host's `/24`, tracks network generations across station threads, keeps socket closure on the closer on Windows, strips control bytes from friend names and rate-limits peer mod-list broadcasts. Room and crossplay paths zero ENet allocations, refuse unreliable room-server commands, block self-echoes, cap connections at twice the room size, reference-count lobby sockets, enforce lobby passphrases with OS-random unique IDs/MACs, and validate hit reports, latches and chat UTF-8 bounds.

Compatible hub clients try UDP hole punching to establish a direct peer connection and keep hub relay available when a direct route fails. Emulator Crossplay can join Ryujinx LDN sessions and ENet rooms used by the yuzu/suyu family. Configure the endpoints under `[Multiplayer]` with `RyuServers`, `RyuHost` or `RoomServer`, and restart after changing them. See the [server documentation](../server/README.md) for hosting and protocol details.

To host for Ryujinx, enable `RyuServe` and make the configured `RyuServePort` (default 30456) reachable over TCP and UDP. On Windows, set `ldn_server` in `%APPDATA%\Ryujinx\Config.json` to the host address and port, then search for the hub in-game. See the upstream FAQ in [English](https://github.com/morerokk/MHGURecomp/blob/0.24.2/FAQ.md), [Simplified Chinese](https://github.com/morerokk/MHGURecomp/blob/0.24.2/FAQ.zh-CN.md), [Spanish](https://github.com/morerokk/MHGURecomp/blob/0.24.2/FAQ.es.md) or [Korean](https://github.com/morerokk/MHGURecomp/blob/0.24.2/FAQ.ko.md).

`DiscordRichPresence` publishes current activity through the Discord desktop app. `DiscordShowHunter` controls whether the activity includes the hunter's name and rank. Both settings are in `[Multiplayer]`.

```sh
cd server
go build -o mhgurecomp-hubserver .
go test ./...
./mhgurecomp-hubserver -addr :39510
```

Go 1.22 or newer is required. The server can run on Linux independently of the Windows client. `GOOS=linux GOARCH=amd64 go build` cross-builds it. A Dockerfile is provided in `server/`; expose TCP and UDP on the chosen port. Public-server availability is separate from client compatibility.

The server pairs compatible protocol versions and matchmaking-key hashes, then relays the games' own link traffic. Its controls include packet/JSON bounds, rate/connection limits, timeouts and destination restrictions. Protocol details are in `server/server.go`.

## Licenses

Retain the [project license](../LICENSE), [third-party notices](../THIRD_PARTY_NOTICES), dependency license files and source-offer records in the distribution. Vendored dependency provenance/license records describe their sources and must remain intact. NGX components and NR model binaries retain NVIDIA's separate terms and source notices; the community SM89 binary is identified separately from the unmodified official runtime. AMD driver binaries are not distributed. The project license does not cover Nintendo/Capcom game data or generated game code.
