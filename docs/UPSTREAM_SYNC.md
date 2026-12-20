# Upstream synchronization

The Windows review covers all 39 commits in `a08fbae..0a04ddc`. Upstream stable [0.23.2](https://github.com/morerokk/MHGURecomp/releases/tag/0.23.2) points to `3fd2041`. One commit follows the tag, `0a04ddc` updating `modmaker-guidance.md`. The prepared game library for Enhanced `0.6.0` is the official Windows `0.23.2` `mhgugame.dll` (ID `f6c390a138c688b1`).

| Area | Commits and Enhanced integration |
| --- | --- |
| Hub protocol and security | `a86e6ae` (merged in `cf9bf27`) adds link protocol 5 (minimum 3), default `-link-pool 3-5`, `F_AUX` `0xEC` mod/cheat broadcasts and `MODS`/`HUBS5` listings (`test-modlist`, server tests). Lists are self-reported. `a7b3503` updates error text and translations. `b50dbdf` ties session-code takeover to the host address and rejects `UPDATE` changing session ID or BSSID. `04194e0` enforces per-slot relay and send timeouts. `6bbb8f0` applies the five reported network fixes and keeps its `ldn.c` `poll()` path in `hwait`. |
| Windows rendering and diagnostics | `461affb` adds `VSync = Smooth` (FIFO) alongside `On` (`Low latency`, mailbox) and `Off`. Enhanced adapts it under `[Graphics] VSync` and keeps DLSS frame generation immediate presentation. `b9af54e` auto-selects 32-bit shaders when `shaderInt64` is missing. `f8805ae` adds `gpusteps.c`, device-lost step/shader-hash logs and `plat_memory_status` (`platform.h`, `platform/windows.c`, shared interface in `platform/linux.c`). `20e7a52` (merged in `785d737` and `4d1badb`) fixes minimized swapchain recovery. |
| High-frame-rate timing and traces | `a019c00` steps body-push separation at 30 fps (`pushstep.c`). `12a9d8a` aligns delayed attack windows (`atkstep.c`). `99ad409` ends monster holds above 60 fps (`poslock.c`). `ac914fc` holds back R/ZR in `Lenient` mode above 30 fps until waited time reaches one 30 fps frame (`WAIT_STEP = 2.0`), rounded up to whole game updates (5 updates or about 34.72 ms at 144 fps). `970c7ac` and `3fd2041` add off-by-default monster AI and quest debug traces. |
| Interpreter, JIT, build and cache | `e1c0cbe`, `7d9007e`, `8a0be76`, `e07d5d3` (merged in `44bea07`, PR #570) and `d040802` add open-addressed hook/interpreted-function indexes with half-full assertions, bitmaps storing one bit per 256-byte address chunk and a hashed JIT block table. `f1e5aae` and `2fd5128` (in `44bea07`) are adapted in `Makefile` by running `gen` and `test-lift` from the repo root. `8a526b5` adds file change stamps to archive caches via `PlatListFn` and `plat_file_stamp` (shared interface in `platform/linux.c`). |
| Forge warnings and mod guidance | `1467cec` adds a 10 MB Forge plugin image warning. `78a1966` lowers it to 5 MB and adds a 10 MB live `malloc`/`new` warning. `68507c9`, `e4405f2`, `e912212` and post-tag `0a04ddc` add and update `modmaker-guidance.md` (with upstream README links in `e912212`), summarized in [DEVELOPMENT.md](DEVELOPMENT.md) with a link pinned to `0a04ddc`. |
| Merge commits and upstream STATUS | Integrated or equivalently adapted merges are `cf9bf27` (`a86e6ae`), `785d737` (`20e7a52`), `4d1badb` (`git diff 4d1badb^1 4d1badb` touches only `device.c` swapchain recovery, `-3/+12`) and `44bea07` (`f1e5aae`–`2fd5128`). Standalone `docs/STATUS.md` commits are `f0d39c5` (Ice Lake loss persisted with Compatibility Mode and 32-bit shaders), `6973d3c` (`#562` anti-stall reposition matches Switch) and `2ba0a5a` (`#571` hold fix ported to the emulator plugin). Other embedded `STATUS.md` notes are not copied verbatim. |

The previous review covered the 33 commits in `fc6f465..a08fbae` through upstream stable `0.22.2` (`7f9fcd6`).

## permanently-skipped

| Upstream change | Enhanced decision |
| --- | --- |
| Android, Linux and Steam Deck support | Enhanced targets Windows. Substantive exclusions in `a08fbae..0a04ddc` are `e36ca06` (Android `ImportActivity.java`), `669581b` (Android `vkQueueWaitIdle` loader entry) and `b102145` (Linux-only Steam Deck RADV `nonggc` option). Shared `runtime/platform.h` adaptations in `runtime/platform/linux.c` for `PlatListFn`, `plat_file_stamp` (`8a526b5`) and `plat_memory_status` (`f8805ae`) are retained. Earlier excluded Android commits in `fc6f465..a08fbae` are `f6ad442`, `2a1dd7c`, `cf9d9a2`, `e8fb443`, `f71921a` and `87da286` (Windows matches `5db50e7` via SDL and the system Vulkan loader). |
| SGSR2, mobile Vulkan 1.1 and the mobile CPU BCn fallback path | Keep the Windows renderer and its existing provider choices. |
| Upstream action binding and prompt stack (`actions.c`, `binding_view.cpp`, `menuptr.c`, `mousecam.c`, `prompts.c` and the upstream item-bar bindings) | Keep Enhanced native keyboard and mouse bindings and the Auto prompt pack. The Enhanced item-left/right actions call the shared `itembar.c` helper. The camera keys in `1eb0692` belong to the excluded action stack. The Create Hub switch uses the native game menu. |
| Remove FSR 4 (`fd23f9b`) | Keep the Enhanced FSR 4 integration with its FSR 3.1 fallback. |

## blocked-on-design

| Upstream change | Decision needed |
| --- | --- |
| Desktop dual-screen bottom window (`1b35a88`, `3876307`) | Decide how the second window fits Enhanced's existing desktop input and display settings. |

## backlog-to-merge

| Upstream change | Status |
| --- | --- |
| None | No remaining merge candidates through `0a04ddc`. |
