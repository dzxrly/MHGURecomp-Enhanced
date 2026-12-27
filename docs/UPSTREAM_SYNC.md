# Upstream synchronization

The Windows review covers all 46 commits in `0a04ddc..682d7db` (35 first-parent commits, including 5 merges, plus 11 branch commits). Upstream stable [0.24.2](https://github.com/morerokk/MHGURecomp/releases/tag/0.24.2) points to `682d7db`, matching upstream `master` with no post-tag commits. Intermediate tags in this range are prereleases `0.23.3` (`71319f0`) and `0.23.4` (`8c83116`), and stable releases `0.23.5` (`7f230fa`), `0.24.0` (`90e8669`) and `0.24.1` (`87100e4`).

Enhanced `0.7.0` integrates the Windows changes below for upstream `0.24.2`, paired with the official Windows `0.24.2` `mhgugame.dll` (library ID `a7e36df1a3d8e41a`).

| Area | Commits, merges and Enhanced disposition |
| --- | --- |
| Robustness, security and hub server hardening | `71319f0` integrates the Windows/shared and `server/` fixes (Android-only files and `runtime/actions.c` are skipped below). The server keeps `-link-pool 3-5` and adds IPv6 `/64` `ipKey` limits, `maxUnconfirmed = 2`, 1 s `latest` coalescing for `UPDATE` and `MODS`, and hiding `stateHidden` players across `PRESENCE` responses. Client/runtime hardening covers ENet, room, ryuldn, ryusrv, `ldn.c`, `hitsync.c`, `emsync.c`, `vsock.c`, `chat.c`, `PLAT_GUEST_GUARD`, IPC/SVC/kernel/loader/libc/inflate/movie/audio/am/fs/nvn/textures/modorder/cheats/arcmerge/forge/forge_imgui/overlay/updater checks and UNC/device save-folder refusal. |
| Fonts, guest paths and mod guidance | `8c83116` re-enables bounded CFF `.otf` loading (`imstb_truetype.h`, `overlay.cpp`). `3be4429` permits read-only ImGui opens of `mhgurecomp.ini`. `494dfe3` (merged in `487ce97`, PR #585) refuses empty, `.` and overlong guest paths. `7f230fa` normalizes `//` and `.` instead while keeping length refusal. `ea60362` (prefer TTF over OTF) and `a5fdd9f` (#595, save plugin settings in `savedata:/`) are linked from [DEVELOPMENT.md](DEVELOPMENT.md). |
| File loading and Forge overlays | `3ecd10a`, `c7fa719` and `3803d08` retry failed archives, armour/Palico parts and loose files via `runtime/hle/partmodel.c` and `runtime/main.c`, preserve original archives on failed partial merges, and use per-PID temp files with retry moves (`runtime/arcmerge.c`). `90e8669` (#583) allows `ImTextureData.WantDestroyNextFrame` on plugin-owned textures and logs read-only writes once. `3433bc1` (#603) sweeps orphaned ImGui mirrors from the 8,192-slot table. `75300b3` (#607) adds `[Application] ForgeMenuScale` (50–300%) on the Mods tab. |
| Input (excluded stack vs adapted filter) | `ee5ffcd`, `1323aa2`, `2a5ed5a`, `00d358d` and `20b04b9` (merged in `3076156`, PR #593, `pad:#N` extra buttons in upstream `actions.c` and `binding_view.cpp`) are permanently skipped. `e19f2d2` is adapted in Enhanced's local controller selection (`pad_touch_sensor` in `runtime/host_input.c`) to filter Valve and HORI Wireless HORIPAD for Steam touch sensors only during selection and release wait. |
| NEON, lag compensation and debug traces | `2668dbe` and `ff9c689` complete the NEON three-register different-length, same-length, scalar and immediate-shift groups (`runtime/neon.c`, `tools/test_jit.c`, `tools/test_jit.py`). `c97f610` (#591) pairs lag-compensation damage reports only on the same part (requiring at least 20 pairs, total and 3/4 of pairs above 1.3×. Cross-part skips log only with hit logging enabled, and damage checks never kick) and adds dummy debug controls. `fe57455` adds wall/target/area trace fields and `MHGU_SUMMON_APART`. |
| Vulkan rendering, HUD and frame-generation fixes | `80a8023` (#537) adds command-memory overflow draw summaries (`runtime/nvn/frame_report.c`). `358a1bf` (#596) keeps quest bars intact on ultrawide. `caafb98` keeps layer-110 reticles and lock-on markers at their original projected positions, adds left-edge loading-row checks (`hud_layout.h`), and anchors Trader menu windows per side. `87100e4` (#577) keeps top-third quest panels anchored at 16:10 with Start open. `cf85749` (#608) adds a system-RAM staging ring and slow-VRAM fallback. `cca88bf` (#617) grows the pipeline table dynamically from 16,384 slots. `f3294f2` integrates thread-local `vk_held` exit-lock tracking (`device.c`) and `arcmerge` platform helpers for `tests/test_settings_panel.cpp` (its `settings_locale.h` wording change applies only to Steam Deck). `da4f555` integrates the `window_pass` transfer-read dependency (`device.c`). `40a12b1` and merge `267ed77` contribute the adapted 100 ms `acquire_window_image` loop (`device.c`). The pacer and image-pool portion stays deferred below. |
| Village quests in Hub | `ef6f8a1`, `f9dc3c7` and `47827ca` (merged in `378892a`, PR #611, #573) release the old quest list on L / R, run list rebuilds asynchronously, guard the Target panel and rebuild categories cleanly. `677045c` restores the 5 s wait cap and ignores L / R while a rebuild runs. |
| Deferred frame-gen and dual-screen changes | `8e77e0b` (merged in `aad1c2f`, PR #602), the pacer and offscreen-pool portion of `40a12b1` (merged in `267ed77`, PR #615), `c78afc1` (#616) and `682d7db` (tag `0.24.2`) remain under `blocked-on-design`. |
| Android-only commit | `422b6da` (#601, Android imported Vulkan driver path resolution) is permanently skipped below. |
| Repository automation (not installed) | `162604d` adds `.github/workflows/hide-malware-comments.yml` (`issues: write`, `pull-requests: write`), a GitHub bot that auto-hides suspected malware comments and posts warnings. It is not installed in Enhanced. |

For the previous review (`a08fbae..0a04ddc`, upstream `0.23.2`), see the [Enhanced 0.6.0 ledger](https://github.com/dzxrly/MHGURecomp-Enhanced/blob/0.6.0/docs/UPSTREAM_SYNC.md).

## permanently-skipped

| Upstream change | Enhanced decision |
| --- | --- |
| Android, Linux and Steam Deck support | Enhanced targets Windows. The `0a04ddc..682d7db` exclusions are the Android-only subset of `71319f0` (`ImportActivity.java`, `MHGUActivity.java`, `docs/CUSTOM-DRIVERS.md`, `runtime/platform/android.c`, `runtime/nvn/vulkan/vk_driver.c`, `runtime/nvn/vulkan/bottom_hud.c`), `422b6da` (#601) and the Steam Deck wording line in `f3294f2` (`runtime/settings_locale.h`). Shared `runtime/platform.h` interfaces in `runtime/platform/linux.c` stay aligned. |
| SGSR2, mobile Vulkan 1.1 and the mobile CPU BCn fallback path | Keep the Windows renderer and its existing provider choices. |
| Upstream action binding and prompt stack (`actions.c`, `binding_view.cpp`, `menuptr.c`, `mousecam.c`, `prompts.c` and upstream item-bar bindings) | Keep Enhanced native keyboard and mouse bindings and the Auto prompt pack. Excludes the `runtime/actions.c` hunk of `71319f0` and PR #593 merge `3076156` (`ee5ffcd`, `1323aa2`, `2a5ed5a`, `00d358d`, `20b04b9`). As an exception, `e19f2d2` is adapted locally via `pad_touch_sensor` in `runtime/host_input.c`. |
| Remove FSR 4 (`fd23f9b`) | Keep the Enhanced FSR 4 integration with its FSR 3.1 fallback. |

## blocked-on-design

| Upstream change | Decision needed |
| --- | --- |
| Desktop dual-screen bottom window (`1b35a88`, `3876307`, `c78afc1`, `682d7db`) | Decide how a second window fits Enhanced's desktop input and display settings. |
| Upstream Light and FSR 1.1.4 frame-generation pacer and offscreen pool (`8e77e0b`, `aad1c2f`, pacer/pool portion of `40a12b1` and `267ed77`) | Conflicts with Enhanced's AMD FSR SDK 2.4.0 and NVIDIA Streamline 2.14.16 proxies, reuses `FrameGeneration` with different values (upstream `[Upscaler]` uses Off, Light or FSR, while Enhanced `[Graphics]` uses Off, FSR or DLSS plus `DLSSGeneratedFrames`, matched across sections), and replaces `sc_proxy`/`fg_api` swapchain ownership with `framegen.c` and `FG_PICTURES 4`. Standalone `f3294f2`, `da4f555` and the 100 ms `acquire_window_image` loop are integrated in `device.c`. |

## backlog-to-merge

| Upstream change | Status |
| --- | --- |
| None | No remaining backlog items through `682d7db`. |
