# Upstream synchronization

The Windows review covers all 33 commits in `fc6f465..a08fbae`. Upstream stable [0.22.2](https://github.com/morerokk/MHGURecomp/releases/tag/0.22.2) points to `7f9fcd6`. Eight commits follow the tag, including three merge commits.

| Area | Commits and Enhanced integration |
| --- | --- |
| Hub client and server | `ae43a37` and `5119677` add opt-in host checks and the Create Hub switch. `6c81cb8`, `88655b4`, `cdede54` and `7ad1480` add friend availability, invitations and automatic joining by code. Clients use link protocol 4 with a minimum of 3. Enhanced exposes the controls on its Network page. |
| Quests and presence | `6392e0f` checks the source quest list when filling the Village/Hub counter. `4fbcb55` uses the game's monster and stage names for Discord. `2737d52` allows the debug dummy in zone zero when explicitly enabled. |
| Windows rendering | `1b3f414` adds command-buffer spill space and peak usage logs. `4447799`, `eba0be8`, `d397eab` and `c4bf226` add the FSR 3.1 FP32 override, Vulkan compatibility settings, 32-bit shader arithmetic and the original quest-reward image. Enhanced retains its own upscaling and frame-generation providers. |
| Input and documentation | `7f9fcd6` makes hunt-camera stick smoothing configurable. Enhanced applies the setting alongside its native mouse controls. The development guide incorporates the Windows emulator setup from the localized FAQ changes in `846c7a4` and `d68a912`. |
| After the stable tag | `2108b84` fixes NEON instructions in both the recompiler and interpreter. `fd97c06` and `a08fbae` raise interpreted-function and hook limits. `92cedc4` corrects the keyboard state buffer size, and `3e87ee5` preserves video decoder arguments. The upstream merge commits are `907b725`, `5846e63` and `7979845`. |

## permanently-skipped

| Upstream change | Enhanced decision |
| --- | --- |
| Android, Linux and Steam Deck support | Enhanced targets Windows. In this range, `f6ad442`, `2a1dd7c`, `cf9d9a2`, `e8fb443` and `f71921a` change the Android driver loader, activity, recovery, import routing or secondary display. `87da286` merges the driver work. Windows already uses SDL to create its Vulkan surface and builds VMA against the system loader, matching the Windows correction in `5db50e7`. |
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
| None | No remaining merge candidates through `a08fbae`. |
