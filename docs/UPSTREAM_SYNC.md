# Upstream synchronization

Reviewed through `upstream/master` at `fc6f465`. The stable baseline is `0.21.7` (`2a411a9`). The eight later commits are `77c0cb3` and `82722fd` for screenshot notices, `e2258fa` and `207a7d5` for high-frame-rate monster actions, and `6025db1`, `4d07a89`, `9e1c4a8` and `fc6f465` for upstream FAQ changes.

## permanently-skipped

| Upstream change | Enhanced decision |
| --- | --- |
| Android, Linux and Steam Deck support | Enhanced targets Windows. |
| SGSR2, mobile Vulkan 1.1 and the mobile CPU BCn fallback path | Keep the Windows renderer and its existing provider choices. |
| Upstream action binding and prompt stack (`actions.c`, `binding_view.cpp`, `menuptr.c`, `mousecam.c`, `prompts.c` and the upstream item-bar bindings) | Keep Enhanced native keyboard and mouse bindings and the Auto prompt pack. The Enhanced item-left/right actions call the shared `itembar.c` helper. |
| Remove FSR 4 (`fd23f9b`) | Keep the Enhanced FSR 4 integration with its FSR 3.1 fallback. |

## blocked-on-design

| Upstream change | Decision needed |
| --- | --- |
| Desktop dual-screen bottom window (`1b35a88`, `3876307`) | Decide how the second window fits Enhanced's existing desktop input and display settings. |

## backlog-to-merge

| Upstream change | Status |
| --- | --- |
| None | No remaining merge candidates through `fc6f465`. |
