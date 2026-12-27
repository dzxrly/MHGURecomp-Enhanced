# MHGURecomp Enhanced build
# Windows: MSYS2 UCRT64 (clang, lld, make; see README.md). Linux: clang (planned).
#
#   make gen GAME=<folder with exefs/ and romfs/>   recompile the game code from your own dump into generated/
#   make -j4                                        build build/mhgurecomp(.exe) and the game code library, with its
#                                                   DLLs and the game files (build/data): start build/mhgurecomp.exe
# build/ holds only the game folder (what a player copies); the compiler's files go to obj/.
UNAME := $(shell uname -s)
ifneq ($(filter MINGW% MSYS% CYGWIN% Windows_NT,$(UNAME) $(OS)),)
PLATFORM := windows
else
PLATFORM := linux
endif

GAME     ?= ../mhgu/game
GEN      ?= generated
B        ?= build
O        ?= obj
CC       := clang
CXX      := clang++
# Default to SSE4.2 and POPCNT. Set GENARCH to -march=x86-64-v3 for an AVX2 build.
GENARCH  ?= -march=x86-64-v2
GENFLAGS := -O2 -fno-strict-aliasing -ffp-contract=off -fno-math-errno -Wno-return-type -Wno-unused-label \
            -Wno-parentheses-equality -Wno-unused-value -fvisibility=hidden -Iruntime $(GENARCH)

GEN_SRC  := $(wildcard $(GEN)/main/*.c) $(wildcard $(GEN)/sdk/*.c)
GEN_OBJ  := $(patsubst $(GEN)/%.c,$(O)/gen/%.o,$(GEN_SRC)) $(O)/gen/tools/gamelib_entry.o
RT_SRC   := $(wildcard runtime/*.c) $(wildcard runtime/hle/*.c) $(wildcard runtime/services/*.c) $(wildcard runtime/net/*.c) \
            runtime/nvn/objects.c runtime/nvn/bcn.c runtime/nvn/cmdbuf.c runtime/nvn/frame_report.c runtime/nvn/nvn_args.c runtime/nvn/tegra.c runtime/nvn/formats.c \
            runtime/nvn/backend_null.c runtime/nvn/astc.c runtime/nvn/maxwell/translate.c $(wildcard runtime/nvn/vulkan/*.c) \
            $(wildcard runtime/nvn/vulkan/temporal/*.c runtime/nvn/vulkan/temporal/*/*.c) \
            runtime/platform/$(PLATFORM).c
# (simd_int.c / neon.c, helpers of the recompiled code, live in the executable: the game code library imports them,
# and runtime/interp.c uses them too)
RT_HDRS  := $(wildcard runtime/*.h) $(wildcard runtime/net/*.h) $(wildcard runtime/platform/*.h) $(wildcard runtime/nvn/*.h) $(wildcard runtime/nvn/*/*.h)
RT_HDRS  += $(wildcard runtime/nvn/vulkan/temporal/*.h runtime/nvn/vulkan/temporal/*/*.h)

# FFmpeg (the game's movies, runtime/hle/movie.c): by default a small static build of a pinned FFmpeg release, made
# here from its source (downloaded once to third_party/ffmpeg/, checked against FFMPEG_SHA256) with only what the movies
# use: MP4 holding H.264 video and AAC audio. Nothing to install or ship (Linux distributions carry different FFmpeg
# versions, and an executable linked to one doesn't start with another), and no GPL parts: FFmpeg's LGPL 2.1 only.
# FFMPEG=system links the system's own avformat / avcodec / avutil instead.
FFMPEG        ?= bundled
FFMPEG_VER    := 9.0.2
FFMPEG_SHA256 := 8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e
FFMPEG_TAR    := third_party/ffmpeg/ffmpeg-$(FFMPEG_VER).tar.xz
FFMPEG_DIR    := $(O)/ffmpeg-$(FFMPEG_VER)
FFMPEG_LIBS   := $(addprefix $(FFMPEG_DIR)/lib/,libavformat.a libavcodec.a libavutil.a)
FFMPEG_CONF   := --disable-everything --disable-programs --disable-doc --disable-network --disable-autodetect \
                 --disable-debug --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample \
                 --enable-static --disable-shared --enable-protocol=file --enable-demuxer=mov \
                 --enable-parser=h264,aac --enable-decoder=h264,aac
# (nasm: FFmpeg's assembly for x86; without it the plain C versions, fast enough for 960x540 movies)
FFMPEG_CONF   += $(if $(shell command -v nasm 2>/dev/null),,--disable-x86asm)
ifeq ($(FFMPEG),system)
AV_LIBS  := -lavformat -lavcodec -lavutil
AV_DEPS  :=
else
AV_DEPS  := $(FFMPEG_LIBS)
AV_LIBS  :=
endif

# Zstandard compresses emulator room traffic. The bundled build is static and uses
# the pinned upstream library. ZSTD=system uses the installed library instead.
ZSTD          ?= bundled
ZSTD_VER      := 1.5.7
ZSTD_SHA256   := eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3
ZSTD_TAR      := third_party/zstd/zstd-$(ZSTD_VER).tar.gz
ZSTD_DIR      := $(O)/zstd-$(ZSTD_VER)
ZSTD_FLAGS    := -O2 $(if $(filter windows,$(PLATFORM)),,-fPIC) -DZSTD_DISABLE_ASM -DZSTD_LEGACY_SUPPORT=0 -DZSTD_NO_TRACE -DXXH_NAMESPACE=ZSTD_
ZSTD_AR       ?= llvm-ar
ifeq ($(ZSTD),system)
ZSTD_DEPS :=
ZSTD_LIBS := -lzstd
else
ZSTD_DEPS := $(ZSTD_DIR)/lib/libzstd.a
ZSTD_LIBS := $(ZSTD_DEPS)
endif

ifeq ($(PLATFORM),windows)
EXE      := $(B)/mhgurecomp.exe
OSFLAGS  := -D_FILE_OFFSET_BITS=64 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_CRT_RAND_S -D_POSIX_THREAD_SAFE_FUNCTIONS
GENFLAGS += -D_FILE_OFFSET_BITS=64
# (the GCC runtime - libstdc++, libgcc, winpthreads - linked in: three DLLs fewer to ship, and their licenses ask no
# more than their notices then; build/licenses has those)
LDFLAGS  := -fuse-ld=lld -Wl,--stack,268435456 -lSDL3 $(AV_LIBS) -lvulkan-1 -lshaderc_shared -lwinmm -lversion -lole32 -lshell32 -luuid -lws2_32 \
            -lbcrypt -lwintrust -lcrypt32 -static-libgcc -static-libstdc++ -Wl,-Bstatic -lwinpthread $(ZSTD_LIBS) -lz -Wl,-Bdynamic \
            -Wl,--export-all-symbols -Wl,--out-implib,$(O)/mhgurecomp.dll.a
GAMELIB  := $(B)/mhgugame.dll
GAMELIB_LDFLAGS := -shared -fuse-ld=lld -static-libgcc $(O)/mhgurecomp.dll.a
UPDATER  := $(B)/mhgurecomp-updater.exe
WINDRES  ?= $(if $(shell command -v llvm-windres 2>/dev/null),llvm-windres,windres)
ICON_RES := $(O)/icon.res.o
UPD_ICON_RES := $(O)/updater-icon.res.o
# (a window program; zlib linked in, WinHTTP is Windows')
UPD_LDFLAGS := -fuse-ld=lld -mwindows -lSDL3 -lwinhttp -Wl,-Bstatic -lz -Wl,-Bdynamic -static-libgcc
else
EXE      := $(B)/mhgurecomp
OSFLAGS  :=
GENFLAGS += -fPIC
FFMPEG_CONF += --enable-pic
LDFLAGS  := -fuse-ld=lld -rdynamic -lSDL3 $(AV_LIBS) -lvulkan -lshaderc_shared $(ZSTD_LIBS) -lz -lpthread -ldl -lm
# The executable starts with glibc GLIBC_MAX or later (SteamOS, Debian 13): calls to the functions newer glibc versions
# gave a new symbol version go to the old one (runtime/platform/linux.c), and the link checks that nothing newer is left.
GLIBC_MAX  := 2.41
GLIBC_WRAP := sqrtf acosf atan2f sinh cosh
LDFLAGS  += $(foreach f,$(GLIBC_WRAP),-Wl,--wrap=$(f))
GAMELIB  := $(B)/mhgugame.so
GAMELIB_LDFLAGS := -shared -fuse-ld=lld
UPDATER  := $(B)/mhgurecomp-updater
# (libcurl: opened at run time, updater/http.c)
UPD_LDFLAGS := -fuse-ld=lld -lSDL3 -lz -ldl
endif

# GAMELIB_ID: what the game code library is compiled against. A library with another id is refused at startup.
GAMELIB_SRCS := tools/gen.py tools/lifter.py tools/neon.py tools/nso.py tools/gamelib_entry.c \
                runtime/hle/hle_symbols.txt runtime/cpu.h runtime/vfp.h runtime/neon_rt.h runtime/gamelib.h
# Upstream release libraries were built from a CRLF checkout, including the Linux library.
# Canonicalize source newlines so fresh Linux/Windows checkouts compute those same interface IDs.
GAMELIB_ID := $(shell (sed 's/\r$$//' $(GAMELIB_SRCS) | sed 's/$$/\r/'; echo '$(GENFLAGS)') | sha256sum | cut -c1-16)
# SHADER_ID: the shader translator, whose output cache/programs.bin keeps (runtime/nvn/vulkan/exec.c): the cache stays
# valid across builds until the translator changes. (Line endings ignored: the same sources hash the same everywhere.)
SHADER_SRCS := runtime/nvn/maxwell/translate.c runtime/nvn/maxwell/shader.h runtime/nvn/vulkan/hdr.c
SHADER_ID := $(shell cat $(SHADER_SRCS) | tr -d '\r' | sha256sum | cut -c1-16)
# Independent enhanced-edition version and reviewed upstream baseline. The updater
# compares VERSION tags; the GitHub release title is VERSION-UPSTREAM_VERSION.
VERSION ?= $(strip $(shell cat VERSION))
UPSTREAM_VERSION := $(strip $(shell cat UPSTREAM_VERSION))

RT_OBJ   = $(patsubst runtime/%.c,$(O)/rt/%.o,$(RT_SRC)) $(RYUSRV_OBJ) $(RT_CXX) $(ENET_OBJ) $(O)/rt/overlay.o $(O)/rt/settings_panel.o $(IMGUI_OBJ) \
           $(O)/updater/sha256.o
# The Ryujinx LDN server this game can run itself (runtime/net/ryusrv/: C++)
RYUSRV_OBJ := $(patsubst runtime/net/ryusrv/%.cpp,$(O)/rt/net/ryusrv/%.o,$(wildcard runtime/net/ryusrv/*.cpp))
$(O)/rt/net/ryusrv/%.o: runtime/net/ryusrv/%.cpp $(wildcard runtime/net/ryusrv/*.h) runtime/net/ryusrv.h $(wildcard runtime/net/ryusrv/shim/*/*.h)
	@mkdir -p $(dir $@)
	$(CXX) -std=c++20 -O2 -g -Wall -Iruntime/net/ryusrv/shim -Iruntime/net/ryusrv $(if $(filter windows,$(PLATFORM)),-D_WIN32_WINNT=0x0A00) -c $< -o $@
# ENet 1.3.18 (third_party/enet, MIT): the reliable UDP of suyu-family emulators' multiplayer rooms (runtime/net/room.c)
ENET      := third_party/enet
ENET_SRC  := $(addprefix $(ENET)/,callbacks.c compress.c host.c list.c packet.c peer.c protocol.c) \
             $(ENET)/$(if $(filter windows,$(PLATFORM)),win32.c,unix.c)
ENET_OBJ  := $(patsubst $(ENET)/%.c,$(O)/enet/%.o,$(ENET_SRC))
ENETFLAGS := -O2 -g -w -I$(ENET)/include $(if $(filter windows,$(PLATFORM)),,-DHAS_FCNTL -DHAS_POLL -DHAS_GETADDRINFO -DHAS_GETNAMEINFO -DHAS_INET_PTON -DHAS_INET_NTOP -DHAS_MSGHDR_FLAGS -DHAS_SOCKLEN_T)
$(O)/enet/%.o: $(ENET)/%.c $(wildcard $(ENET)/include/enet/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(ENETFLAGS) -c $< -o $@
# (updater/sha256.c: runtime/net/ldn.c hashes the matchmaking key with it)
# Dear ImGui with cimgui's C API (third_party/cimgui: Forge plugins' ImGui, runtime/forge_imgui.c, overlay.cpp)
IMGUI    := third_party/cimgui
IMGUI_SRC := $(IMGUI)/cimgui.cpp $(addprefix $(IMGUI)/imgui/,imgui.cpp imgui_draw.cpp imgui_tables.cpp imgui_widgets.cpp imgui_demo.cpp)
IMGUI_SRC += $(if $(filter 1,$(NULL_GPU)),,$(IMGUI)/imgui/backends/imgui_impl_vulkan.cpp)
IMGUI_OBJ := $(patsubst $(IMGUI)/%.cpp,$(O)/imgui/%.o,$(IMGUI_SRC))
# (-fvisibility=hidden: without it the executable exports Dear ImGui's C++ symbols, and an overlay that links the
# system ImGui (MangoHud -> libimgui.so.1) binds its HUD's calls into ours: its 1.91 ImFontAtlas handed to our 1.92
# code crashes at swap-chain creation. Our own code and the Forge plugins' ImGui thunks bind inside the executable.)
IMGUIFLAGS := -O2 -g -fvisibility=hidden -DCIMGUI_NO_EXPORT -I$(IMGUI) -I$(IMGUI)/imgui
# (vendored VulkanMemoryAllocator fallback: -I on a missing dir is ignored, so MSYS2 builds
# with the system vulkan-memory-allocator package are unaffected)
RTFLAGS  := -O2 -g -fno-strict-aliasing -Wall -Wno-unused-function -Iruntime -Ithird_party/vk_mem_alloc -I$(IMGUI) -I$(ENET)/include $(OSFLAGS)
# FSR 3.1 temporal upscaler (runtime/nvn/vulkan/temporal/fsr.c): third_party/fsr-vulkan = AMD FidelityFX SDK 1.1.4's FSR 3.1.4
# upscaler (host scheduler, Vulkan backend, its GLSL) + a portable C wrapper, all MIT. No AMD binaries: the shaders are
# compiled with shaderc from the embedded GLSL when first used (src/ffx_fsr3_shaderblobs.cpp), linked into the executable.
FSR      := third_party/fsr-vulkan
FFX      := $(FSR)/upstream/ffx-1.1.4/sdk
FSR_SRC  := $(FSR)/src/ffx_vk_portable.c $(FSR)/src/ffx_vk_fsr3_portable.cpp $(FSR)/src/ffx_fsr3_shaderblobs.cpp \
            $(FSR)/src/ffx_fsr3_glsl.c \
            $(addprefix $(FFX)/src/,shared/ffx_assert.cpp shared/ffx_message.cpp shared/ffx_object_management.cpp \
              shared/ffx_breadcrumbs_list.cpp components/fsr3upscaler/ffx_fsr3upscaler.cpp backends/vk/ffx_vk.cpp \
              backends/shared/ffx_shader_blobs.cpp)
FSR_OBJ  := $(patsubst $(FSR)/%,$(O)/fsr/%.o,$(FSR_SRC))
FSRFLAGS := -O2 -w -DFFX_VK_PORTABLE_HAS_FSR3_UPSCALER=1 -DFFX_FSR3UPSCALER=1 -DDISABLE_FFX_DEBUG_BREAK=1 $(OSFLAGS) \
            -I$(FSR)/include -I$(FFX)/include -I$(FFX)/src/shared -I$(FFX)/src/components -I$(FFX)/src/backends/shared \
            -I$(FFX)/src/backends/shared/blob_accessors
# the GLSL embedded by ffx_fsr3_glsl.c (assembler .incbin, paths relative to the directory make runs in)
FFX_GPU  := $(FFX)/include/FidelityFX/gpu
FFX_PASS := $(FFX)/src/backends/vk/shaders/fsr3upscaler
$(O)/fsr/src/ffx_fsr3_glsl.c.o: FSRFLAGS += -DFFX_GPU_DIR='"$(FFX_GPU)"' -DFFX_PASS_DIR='"$(FFX_PASS)"'
$(O)/fsr/src/ffx_fsr3_glsl.c.o: $(wildcard $(FFX_GPU)/*.h $(FFX_GPU)/*/*.h $(FFX_PASS)/*.glsl)
$(O)/fsr/upstream/ffx-1.1.4/sdk/src/backends/shared/ffx_shader_blobs.cpp.o: $(wildcard $(FFX)/src/backends/shared/blob_accessors/*.h)
RTFLAGS  += -I$(FSR)/include -Ithird_party/ffx-api
RTFLAGS  += -Ithird_party/ngx/include
RTFLAGS  += -Iruntime/nvn/vulkan -Ithird_party/xess/include
RTFLAGS  += -Ithird_party/streamline/include -Ithird_party/amd-fsr
# FSR4_DRIVER_PATCH=1 (opt-in): FSR 4 can use the AMD driver's own amdvkffx64.dll directly, which needs one in-memory patch of
# that DLL's GetModuleHandleW import (runtime/nvn/vulkan/temporal/amd/fsr4.c, docs/DEVELOPMENT.md#fsr). The default, FSR4_DRIVER_PATCH=0, leaves
# all of that code out: nothing of AMD's is touched, and FSR 4 is only used through a loader DLL the player supplies (else FSR 3.1).
FSR4_DRIVER_PATCH ?= 0
.DEFAULT_GOAL := all
FSR4_STAMP := $(O)/fsr4_patch_$(FSR4_DRIVER_PATCH).stamp
$(FSR4_STAMP):
	@mkdir -p $(O) && rm -f $(O)/fsr4_patch_*.stamp && touch $@
$(O)/rt/nvn/vulkan/temporal/amd/fsr4.o: $(FSR4_STAMP)
$(O)/rt/nvn/vulkan/temporal/amd/fsr4.o: RTFLAGS += -DFSR4_DRIVER_PATCH=$(FSR4_DRIVER_PATCH)
# NULL_GPU=1: no renderer (runtime/nvn/backend_null.c: the game runs, nothing is drawn)
ifeq ($(NULL_GPU),1)
RTFLAGS  += -DMHGU_NULL_BACKEND
RT_SRC   := $(filter-out runtime/nvn/vulkan/%,$(RT_SRC))
RT_CXX   :=
else
RT_CXX   := $(O)/rt/nvn/vulkan/vma.o $(FSR_OBJ) \
            $(O)/rt/nvn/vulkan/temporal/nvidia/streamline.o $(O)/rt/nvn/vulkan/temporal/amd/fsr_fg.o
endif

all: $(EXE) $(if $(GEN_SRC),$(GAMELIB)) $(UPDATER) $(if $(filter windows,$(PLATFORM)),bundle) data licenses pipelist

# Host-only INI/settings regression test: no game dump or generated code required.
.PHONY: test-rom-version
test-rom-version:
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) tests/test_rom_version.c runtime/log.c runtime/rom_version.c updater/sha256.c -o $(O)/settings-test/test-rom-version$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-rom-version$(if $(filter windows,$(PLATFORM)),.exe) $(O)/settings-test/rom-fixture

.PHONY: test-release-packaging
test-release-packaging:
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) tests/test_update_paths.c -o $(O)/settings-test/test-update-paths$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-update-paths$(if $(filter windows,$(PLATFORM)),.exe)
	$(PY) tests/test_release_packaging.py

# Engine modules (docs/DEVELOPMENT.md). example-engine-module builds the example into the folder layout engine_modules/
# expects; test-engine-modules builds the loader (runtime/engine_module.c) into a host program and checks it against test
# modules - one that loads, and the ways one can fail - without the game files.
ENGMOD_EXT  := $(if $(filter windows,$(PLATFORM)),dll,so)
ENGMOD_CC   := $(CC) -O2 -Wall -fPIC -shared -fuse-ld=lld
ENGMOD_TEST := $(O)/engine-module-test
ENGMOD_SRC  := extras/example-engine-module/example_engine_module.c
.PHONY: example-engine-module test-engine-modules
example-engine-module:
	@mkdir -p $(ENGMOD_TEST)/engine_modules/example
	$(ENGMOD_CC) $(ENGMOD_SRC) -o $(ENGMOD_TEST)/engine_modules/example/example.$(ENGMOD_EXT)
	@echo "built $(ENGMOD_TEST)/engine_modules/example: copy the folder to engine_modules/ and add the line 'example' to engine_modules/enabled.txt"

test-engine-modules:
	@mkdir -p $(ENGMOD_TEST)/t/good $(ENGMOD_TEST)/t/hidden $(ENGMOD_TEST)/t/badapi $(ENGMOD_TEST)/t/noapi $(ENGMOD_TEST)/t/declines $(ENGMOD_TEST)/t/notamodule
	$(ENGMOD_CC) $(ENGMOD_SRC) -o $(ENGMOD_TEST)/t/good/good.$(ENGMOD_EXT)
	cp $(ENGMOD_TEST)/t/good/good.$(ENGMOD_EXT) $(ENGMOD_TEST)/t/hidden/hidden.$(ENGMOD_EXT)
	$(ENGMOD_CC) -DEXAMPLE_API=99 $(ENGMOD_SRC) -o $(ENGMOD_TEST)/t/badapi/badapi.$(ENGMOD_EXT)
	$(ENGMOD_CC) -DEXAMPLE_NO_API $(ENGMOD_SRC) -o $(ENGMOD_TEST)/t/noapi/noapi.$(ENGMOD_EXT)
	$(ENGMOD_CC) -DEXAMPLE_DECLINE $(ENGMOD_SRC) -o $(ENGMOD_TEST)/t/declines/declines.$(ENGMOD_EXT)
	printf 'int unrelated;\n' > $(ENGMOD_TEST)/t/notamodule.c
	$(ENGMOD_CC) $(ENGMOD_TEST)/t/notamodule.c -o $(ENGMOD_TEST)/t/notamodule/notamodule.$(ENGMOD_EXT)
	printf '\357\273\277good\n# the loader test\n  badapi  \nnoapi\ndeclines\nnotamodule\nnosuch\n../evil\ngood\n' > $(ENGMOD_TEST)/t/enabled.txt
	$(CC) $(RTFLAGS) tests/test_engine_module.c runtime/engine_module.c runtime/log.c runtime/config.c runtime/config_store.c -lSDL3 -lm -o $(ENGMOD_TEST)/test-engine-module$(if $(filter windows,$(PLATFORM)),.exe)
	MHGU_ENGINE_MODULES_DIR=$(ENGMOD_TEST)/t $(ENGMOD_TEST)/test-engine-module$(if $(filter windows,$(PLATFORM)),.exe) > $(ENGMOD_TEST)/t/out.txt 2>&1 || { cat $(ENGMOD_TEST)/t/out.txt; exit 1; }
	@cat $(ENGMOD_TEST)/t/out.txt
	@for want in 'good: starting' 'good: loaded (Example' '\[example\] port test-version' 'badapi: built for engine module API 99' \
	             'noapi: no mhgu_engine_module_api' 'declines: the module declined' 'notamodule: no mhgu_engine_module_api' \
	             'nosuch: no such folder' '"../evil" is not a folder name' 'engine modules loaded .*: Example' '\[example\] shutdown'; do \
	    grep -q "$$want" $(ENGMOD_TEST)/t/out.txt || { echo "missing in the log: $$want"; exit 1; }; done
	@! grep -q 'hidden' $(ENGMOD_TEST)/t/out.txt || { echo "a module enabled.txt does not list was loaded"; exit 1; }
	@! grep -Eq 'folder .*/(badapi|noapi)' $(ENGMOD_TEST)/t/out.txt || { echo "the entry of a refused module was called"; exit 1; }
	@test "$$(grep -c 'good: loaded' $(ENGMOD_TEST)/t/out.txt)" = 1 || { echo "good loaded twice"; exit 1; }
	@echo "test-engine-modules: OK"

.PHONY: test-settings test-cheats test-interpreter test-camera-aspect test-hud-layout test-forge-draw-vertices test-forge-canvas test-forge-overlay
test-forge-overlay: $(O)/imgui/imgui/imgui.o $(O)/imgui/imgui/imgui_draw.o $(O)/imgui/imgui/imgui_tables.o $(O)/imgui/imgui/imgui_widgets.o
	@mkdir -p $(O)/settings-test
	$(CXX) $(IMGUIFLAGS) -Iruntime -ffunction-sections -fdata-sections -fuse-ld=lld -Wl,--gc-sections $(if $(filter windows,$(PLATFORM)),-static) tests/test_forge_overlay.cpp $^ $(if $(filter windows,$(PLATFORM)),-lwinpthread,-lpthread) -o $(O)/settings-test/test-forge-overlay$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-forge-overlay$(if $(filter windows,$(PLATFORM)),.exe)

test-forge-canvas: $(O)/imgui/imgui/imgui.o $(O)/imgui/imgui/imgui_draw.o $(O)/imgui/imgui/imgui_tables.o $(O)/imgui/imgui/imgui_widgets.o
	@mkdir -p $(O)/settings-test
	$(CXX) $(IMGUIFLAGS) -Iruntime -fuse-ld=lld $(if $(filter windows,$(PLATFORM)),-static) tests/test_forge_canvas.cpp $^ $(if $(filter windows,$(PLATFORM)),-lwinpthread,-lpthread) -o $(O)/settings-test/test-forge-canvas$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-forge-canvas$(if $(filter windows,$(PLATFORM)),.exe)

test-forge-draw-vertices: $(filter-out $(O)/imgui/imgui/backends/%,$(IMGUI_OBJ)) $(O)/rt/log.o
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) -DCIMGUI_NO_EXPORT -ffunction-sections -fdata-sections -c tests/test_forge_draw_vertices.c -o $(O)/settings-test/forge-draw-vertices.o
	$(CXX) -fuse-ld=lld -Wl,--gc-sections $(if $(filter windows,$(PLATFORM)),-static) $(O)/settings-test/forge-draw-vertices.o $^ $(if $(filter windows,$(PLATFORM)),-lwinpthread,-lpthread) -o $(O)/settings-test/test-forge-draw-vertices$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-forge-draw-vertices$(if $(filter windows,$(PLATFORM)),.exe)
	$(PY) tests/test_imgui_thunks.py

test-hud-layout:
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) tests/test_hud_layout.c -o $(O)/settings-test/test-hud-layout$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-hud-layout$(if $(filter windows,$(PLATFORM)),.exe)

test-camera-aspect:
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) tests/test_camera_aspect.c runtime/log.c $(if $(filter windows,$(PLATFORM)),-lwinpthread,-lpthread) -lm -o $(O)/settings-test/test-camera-aspect$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-camera-aspect$(if $(filter windows,$(PLATFORM)),.exe)

test-cheats:
	@mkdir -p $(O)/settings-test/cheats
	$(CC) $(RTFLAGS) tests/test_cheats.c runtime/log.c runtime/cheats.c $(if $(filter windows,$(PLATFORM)),-lwinpthread,-lpthread) -o $(O)/settings-test/test-cheats$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-cheats$(if $(filter windows,$(PLATFORM)),.exe) $(O)/settings-test/cheats
	$(O)/settings-test/test-cheats$(if $(filter windows,$(PLATFORM)),.exe) $(O)/settings-test/cheats reload

# Host-only test of the mod list's bytes (runtime/net/modlist.c: what the games tell each other in a hub)
.PHONY: test-modlist
test-modlist:
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) tests/test_modlist.c runtime/net/modlist.c -o $(O)/settings-test/test-modlist$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-modlist$(if $(filter windows,$(PLATFORM)),.exe)

test-interpreter:
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) tests/test_interpreter.c runtime/log.c runtime/interp.c runtime/jit_mem.c runtime/simd_int.c runtime/neon.c $(if $(filter windows,$(PLATFORM)),-lwinpthread,-lpthread) -lm -o $(O)/settings-test/test-interpreter$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-interpreter$(if $(filter windows,$(PLATFORM)),.exe)

test-settings:
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) tests/test_settings.c runtime/log.c runtime/config.c runtime/config_store.c -lSDL3 -lm -o $(O)/settings-test/test-settings$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-settings$(if $(filter windows,$(PLATFORM)),.exe) $(O)/settings-test/settings.ini

.PHONY: test-item-box
test-item-box:
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) tests/test_item_box.c -o $(O)/settings-test/test-item-box$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-item-box$(if $(filter windows,$(PLATFORM)),.exe)

# Fixed keyboard/mouse bindings, wheel timing and multilingual text substitutions. No game dump required.
.PHONY: test-keyboard-mouse
test-keyboard-mouse:
	@mkdir -p $(O)/settings-test
	$(CC) $(RTFLAGS) tests/test_keyboard_mouse_input.c -o $(O)/settings-test/test-keyboard-mouse$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-keyboard-mouse$(if $(filter windows,$(PLATFORM)),.exe)
	$(PY) tests/test_keyboard_mouse_text.py
	$(CC) $(RTFLAGS) tests/test_mouse_look.c -lm -o $(O)/settings-test/test-mouse-look$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-mouse-look$(if $(filter windows,$(PLATFORM)),.exe)

# Optional PC prompt renderer regression; needs Pillow, uses no game files.
.PHONY: test-keyboard-mouse-assets
test-keyboard-mouse-assets:
	$(PY) tests/test_keyboard_mouse_assets.py

$(O)/gen/%.o: $(GEN)/%.c runtime/cpu.h runtime/vfp.h runtime/neon_rt.h $(O)/genflags.id
	@mkdir -p $(dir $@)
	@$(CC) $(GENFLAGS) -c $< -o $@


# the id as a file, rewritten only when it changes: both sides of the library interface rebuild together
$(O)/genflags.id: FORCE
	@mkdir -p $(O)
	@[ "$$(cat $@ 2>/dev/null)" = '$(GENFLAGS)' ] || echo '$(GENFLAGS)' > $@

$(O)/gamelib.id: FORCE
	@mkdir -p $(O); [ "$$(cat $@ 2>/dev/null)" = '$(GAMELIB_ID)' ] || echo '$(GAMELIB_ID)' > $@

$(O)/gen/tools/gamelib_entry.o: tools/gamelib_entry.c $(O)/gamelib.id
	@mkdir -p $(dir $@)
	$(CC) $(GENFLAGS) -DGAMELIB_ID='"$(GAMELIB_ID)"' -c $< -o $@
$(O)/rt/gamelib.o: $(O)/gamelib.id
$(O)/rt/gamelib.o: RTFLAGS += -DGAMELIB_ID='"$(GAMELIB_ID)"'
$(O)/shader.id: FORCE
	@mkdir -p $(O); [ "$$(cat $@ 2>/dev/null)" = '$(SHADER_ID)' ] || echo '$(SHADER_ID)' > $@
$(O)/rt/nvn/vulkan/exec.o: $(O)/shader.id
$(O)/rt/nvn/vulkan/exec.o: RTFLAGS += -DSHADER_ID='"$(SHADER_ID)"'
$(O)/version.id: FORCE
	@mkdir -p $(O); [ "$$(cat $@ 2>/dev/null)" = '$(VERSION)-$(UPSTREAM_VERSION)' ] || echo '$(VERSION)-$(UPSTREAM_VERSION)' > $@
$(O)/rt/main.o: $(O)/version.id
$(O)/rt/main.o: RTFLAGS += -DMHGU_VERSION='"$(VERSION)"' -DMHGU_UPSTREAM_VERSION='"$(UPSTREAM_VERSION)"'

$(O)/rt/%.o: runtime/%.c $(RT_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(RTFLAGS) -c $< -o $@

$(O)/rt/forge_imgui.o: runtime/forge_imgui_thunks.inc $(IMGUI)/cimgui.h
$(O)/rt/forge_imgui.o: RTFLAGS += -DCIMGUI_NO_EXPORT -Wno-unused-variable

$(O)/rt/overlay.o: runtime/overlay.cpp runtime/overlay.h runtime/forge.h runtime/settings_input.h $(IMGUI)/imgui/imconfig.h $(IMGUI)/imgui/imstb_truetype.h
	@mkdir -p $(dir $@)
	$(CXX) $(IMGUIFLAGS) $(if $(filter 1,$(NULL_GPU)),-DMHGU_NULL_BACKEND) -Wall -Iruntime -c $< -o $@

$(O)/rt/settings_panel.o: runtime/settings_panel.cpp $(O)/version.id runtime/settings_panel.h runtime/modorder.h runtime/config.h runtime/settings_locale.h runtime/settings_icons.h runtime/app_actions.h runtime/overlay.h runtime/net/net.h \
                         runtime/keymap.h runtime/keyboard_mouse_input.h $(IMGUI)/imgui/imconfig.h
	@mkdir -p $(dir $@)
	$(CXX) $(IMGUIFLAGS) -DMHGU_VERSION='"$(VERSION)"' -Wall -Iruntime -c $< -o $@

$(O)/imgui/%.o: $(IMGUI)/%.cpp $(IMGUI)/imgui/imconfig.h $(IMGUI)/imgui/imstb_truetype.h
	@mkdir -p $(dir $@)
	$(CXX) $(IMGUIFLAGS) -w -c $< -o $@

$(O)/rt/nvn/vulkan/vma.o: runtime/nvn/vulkan/vma.cpp
	@mkdir -p $(dir $@)
	$(CXX) -O2 -w -Ithird_party/vk_mem_alloc -c $< -o $@

$(O)/rt/nvn/vulkan/temporal/%.o: runtime/nvn/vulkan/temporal/%.cpp $(RT_HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(RTFLAGS) -c $< -o $@

$(O)/rt/nvn/vulkan/temporal/nvidia/streamline.o: $(wildcard third_party/streamline/include/*.h)
$(O)/rt/nvn/vulkan/temporal/nvidia/streamline.o: RTFLAGS += -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A000000
$(O)/rt/nvn/vulkan/temporal/amd/fsr_fg.o: $(wildcard third_party/amd-fsr/*/include/*.h third_party/amd-fsr/*/include/vk/*.h)
$(O)/fsr/%.c.o: $(FSR)/%.c
	@mkdir -p $(dir $@)
	$(CC) -std=c11 $(FSRFLAGS) -c $< -o $@

$(O)/fsr/%.cpp.o: $(FSR)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) -std=c++17 $(FSRFLAGS) -include $(FSR)/src/$(if $(filter windows,$(PLATFORM)),ffx_mingw_portability.hpp,ffx_1_1_4_portability.hpp) -c $< -o $@

$(O)/icon.res.o: extras/icon/mhgurecomp.rc extras/icon/mhgurecomp.ico
	@mkdir -p $(@D)
	cd extras/icon && $(WINDRES) -i mhgurecomp.rc -o "$(abspath $@)"

$(O)/updater-icon.res.o: extras/icon/mhgurecomp-updater.rc extras/icon/mhgurecomp-updater.ico
	@mkdir -p $(@D)
	cd extras/icon && $(WINDRES) -i mhgurecomp-updater.rc -o "$(abspath $@)"

$(EXE): $(RT_OBJ) $(AV_DEPS) $(ICON_RES) $(ZSTD_DEPS)
	@mkdir -p $(dir $@)
	$(CXX) -o $@ $(filter-out $(ZSTD_DEPS),$^) $(LDFLAGS)
	$(GLIBC_CHECK)

# The updater (updater/updater.c): started in place of the game, it installs the latest release and starts the game.
UPD_OBJ  := $(patsubst updater/%.c,$(O)/updater/%.o,$(wildcard updater/*.c))
$(O)/updater/%.o: updater/%.c updater/updater.h $(O)/version.id
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) -O2 -g -Wall $(OSFLAGS) -DMHGU_VERSION='"$(VERSION)"' -c $< -o $@
$(UPDATER): $(UPD_OBJ) $(UPD_ICON_RES)
	@mkdir -p $(dir $@)
	$(CC) -o $@ $^ $(UPD_LDFLAGS)
	$(GLIBC_CHECK)

# (Linux: a program starts with glibc GLIBC_MAX or later, see LDFLAGS; this checks the one just linked)
ifneq ($(PLATFORM),windows)
define GLIBC_CHECK
@new=$$(objdump -T $@ | awk -v max=$(GLIBC_MAX) 'match($$0, /GLIBC_[0-9.]+/) { \
	  split(substr($$0, RSTART + 6, RLENGTH - 6), v, "."); split(max, m, "."); \
	  if (v[1] * 1000 + v[2] > m[1] * 1000 + m[2]) print "  " $$NF " (glibc " v[1] "." v[2] ")" }'); \
	if [ -n "$$new" ]; then printf '%s needs a glibc newer than $(GLIBC_MAX) for:\n%s\n(add them to GLIBC_WRAP and runtime/platform/linux.c)\n' \
	  $@ "$$new"; rm -f $@; exit 1; fi
endef
endif

# the bundled FFmpeg (see FFMPEG above): download, check, configure, build into $(FFMPEG_DIR)
$(FFMPEG_TAR):
	@mkdir -p $(dir $@)
	curl -fL --retry 3 -o $@.part https://ffmpeg.org/releases/ffmpeg-$(FFMPEG_VER).tar.xz
	echo "$(FFMPEG_SHA256)  $@.part" | sha256sum -c -
	mv -f $@.part $@

$(FFMPEG_DIR)/.built: $(FFMPEG_TAR)
	rm -rf $(FFMPEG_DIR) && mkdir -p $(FFMPEG_DIR)/src
	tar -xJf $< -C $(FFMPEG_DIR)/src --strip-components=1
	cd $(FFMPEG_DIR)/src && ./configure --prefix="$(abspath $(FFMPEG_DIR))" --cc=$(CC) $(FFMPEG_CONF) > ../configure.log \
	    || { tail -20 ../configure.log; exit 1; }
	$(MAKE) -C $(FFMPEG_DIR)/src install > $(FFMPEG_DIR)/build.log || { tail -30 $(FFMPEG_DIR)/build.log; exit 1; }
	touch $@
	@echo "ffmpeg: FFmpeg $(FFMPEG_VER) (H.264 + AAC in MP4) built in $(FFMPEG_DIR)"

$(FFMPEG_LIBS): $(FFMPEG_DIR)/.built ;

ifneq ($(FFMPEG),system)
$(O)/rt/hle/movie.o: $(FFMPEG_DIR)/.built
$(O)/rt/hle/movie.o: RTFLAGS += -I$(FFMPEG_DIR)/include
endif

$(ZSTD_TAR):
	@mkdir -p $(dir $@)
	curl -fL --retry 3 -o $@.part https://github.com/facebook/zstd/releases/download/v$(ZSTD_VER)/zstd-$(ZSTD_VER).tar.gz
	echo "$(ZSTD_SHA256)  $@.part" | sha256sum -c -
	mv -f $@.part $@

# the bundled zstd: its library's sources (common, compress, decompress; no assembly, no legacy formats) compiled with
# this build's compiler into $(ZSTD_DIR)/lib/libzstd.a, its headers into $(ZSTD_DIR)/include
$(ZSTD_DIR)/.built: $(ZSTD_TAR)
	mkdir -p $(ZSTD_DIR)/src $(ZSTD_DIR)/obj $(ZSTD_DIR)/lib $(ZSTD_DIR)/include
	tar -xzf $< -C $(ZSTD_DIR)/src --strip-components=1 zstd-$(ZSTD_VER)/lib zstd-$(ZSTD_VER)/LICENSE  # (only these: its tests hold symlinks, which MSYS2's tar can't make)
	@cd $(ZSTD_DIR) && for f in src/lib/common/*.c src/lib/compress/*.c src/lib/decompress/*.c; do \
	    $(CC) $(ZSTD_FLAGS) -c $$f -o obj/$$(basename $$f .c).o || exit 1; done
	$(ZSTD_AR) rcs $(ZSTD_DIR)/lib/libzstd.a $(ZSTD_DIR)/obj/*.o
	cp $(ZSTD_DIR)/src/lib/zstd.h $(ZSTD_DIR)/src/lib/zstd_errors.h $(ZSTD_DIR)/include/
	touch $@
	@echo "zstd: zstd $(ZSTD_VER) built in $(ZSTD_DIR)"

$(ZSTD_DIR)/lib/libzstd.a: $(ZSTD_DIR)/.built ;

ifneq ($(ZSTD),system)
$(O)/rt/net/room.o $(O)/rt/net/roomsrv.o: $(ZSTD_DIR)/.built
$(O)/rt/net/room.o $(O)/rt/net/roomsrv.o: RTFLAGS += -I$(ZSTD_DIR)/include
endif

# The licenses a copy of the game folder must carry, in $(B)/licenses: this program's own (LICENSE) and its
# THIRD_PARTY_NOTICES (code compiled in: LAS Recomp, Dear ImGui, cimgui, VulkanMemoryAllocator), FFmpeg's LGPL (in the
# executable), and on Windows those of the MSYS2 packages behind the DLLs bundled and the libraries linked in
# (bundle: tools/bundle_dlls.py, which lists them all with their versions and sources in licenses/README.txt).
# The pipelines recorded in the common areas (extras/pipelines.list: the game's shader code hashes and render state,
# nothing of the game itself), built in the background on a first run: runtime/nvn/vulkan/exec.c "pipeline list"
pipelist: $(B)/pipelines.list
$(B)/pipelines.list: extras/pipelines.list
	@mkdir -p $(dir $@)
	cp $< $@

licenses: $(B)/licenses/LICENSE.txt $(B)/licenses/THIRD_PARTY_NOTICES.txt $(if $(AV_DEPS),$(B)/licenses/FFmpeg.txt) $(if $(ZSTD_DEPS),$(B)/licenses/zstd.txt)
$(B)/licenses/%.txt: %
	@mkdir -p $(dir $@)
	cp $< $@
$(B)/licenses/FFmpeg.txt: $(FFMPEG_DIR)/.built
	@mkdir -p $(dir $@)
	@{ echo "This program contains FFmpeg $(FFMPEG_VER) (libavformat, libavcodec, libavutil), linked statically, under the"; \
	   echo "GNU Lesser General Public License 2.1 or later (below). Its source code is the release at"; \
	   echo "https://ffmpeg.org/releases/ffmpeg-$(FFMPEG_VER).tar.xz, built with the options in this program's Makefile (FFMPEG_CONF);"; \
	   echo "the program's own source is at https://github.com/dzxrly/MHGURecomp-Enhanced, to rebuild it with a changed FFmpeg."; \
	   echo; cat $(FFMPEG_DIR)/src/COPYING.LGPLv2.1; } > $@

$(B)/licenses/zstd.txt: $(ZSTD_DIR)/.built
	@mkdir -p $(dir $@)
	@{ echo "This program contains zstd $(ZSTD_VER) (its library), linked statically, under the BSD license (below). Its source code"; \
	   echo "is https://github.com/facebook/zstd/releases/download/v$(ZSTD_VER)/zstd-$(ZSTD_VER).tar.gz."; \
	   echo; cat $(ZSTD_DIR)/src/LICENSE; } > $@

$(GAMELIB): $(GEN_OBJ) | $(EXE)
	@mkdir -p $(O)
	$(CC) $(GAMELIB_LDFLAGS) -o $(O)/gamelib.tmp $^
	mv -f $(O)/gamelib.tmp $@

PY := $(firstword $(wildcard tools/venv/Scripts/python.exe) $(wildcard tools/venv/bin/python) python3)

# The build folder is the game folder: mhgurecomp.exe starts from it on its own (runtime/main.c), with
# - bundle (Windows): the MSYS2 DLLs it needs beside it (tools/bundle_dlls.py; not the GPU driver's vulkan-1.dll)
# - data: the game files from $(GAME) in $(B)/data/exefs and $(B)/data/romfs, once (hard links where the file system
#   allows them - no second copy on disk, and deleting them leaves $(GAME) alone - else copies).
# Nothing else: a player copies it as a whole into their game folder (or over it: their settings, caches, mods/ and
# log.txt are written only when the game runs). run-game.bat runs it with those in run/ (MHGU_HOME), not here.
# (--with: MSYS2 packages linked into the executable or into a bundled DLL, whose licenses go along too: the static
# GCC runtime, VulkanMemoryAllocator, and glslang / SPIRV-Tools inside shaderc's DLL)
LICENSE_PKGS := libstdc++ libgcc libwinpthread vulkan-memory-allocator glslang spirv-tools zlib $(if $(filter system,$(ZSTD)),zstd)
bundle: $(EXE) $(if $(GEN_SRC),$(GAMELIB)) $(UPDATER)
	@$(PY) tools/bundle_dlls.py "$$(cygpath -m "$$(dirname "$$(command -v $(CC))")")" $(B) $^ $(if $(GEN_SRC),,$(wildcard $(GAMELIB))) \
	    --licenses $(B)/licenses --with $(LICENSE_PKGS)

data: $(B)/data/.complete
$(B)/data/.complete:
	@if [ ! -f "$(GAME)/exefs/main" ] || [ ! -d "$(GAME)/romfs" ]; then \
	    echo "data: no game files in $(GAME) (make GAME=<folder with exefs/ and romfs/>): $(B)/data left empty"; \
	else \
	    mkdir -p $(B)/data && for d in exefs romfs; do \
	        rm -rf "$(B)/data/$$d.tmp"; \
	        cp -rl "$(GAME)/$$d" "$(B)/data/$$d.tmp" 2>/dev/null || { rm -rf "$(B)/data/$$d.tmp"; \
	            echo "data: no hard links here, copying $$d"; cp -r "$(GAME)/$$d" "$(B)/data/$$d.tmp"; } || exit 1; \
	        rm -rf "$(B)/data/$$d" && mv "$(B)/data/$$d.tmp" "$(B)/data/$$d" || exit 1; \
	    done && touch $@ && echo "data: game files in $(B)/data"; \
	fi

# Run both tools from the repository root so PY, GAME and GEN also accept absolute paths.
gen:
	$(PY) tools/gen.py sdk "$(GAME)/exefs/sdk" 0x02400000 "$(GEN)/sdk" --hle runtime/hle/hle_symbols.txt
	$(PY) tools/gen.py main "$(GAME)/exefs/main" 0x00200000 "$(GEN)/main"

# differential test of the recompiler against Unicorn (tools/test_lift.py)
test-lift:
	$(PY) tools/test_lift.py "$(GAME)/exefs/main" 0x00200000 --tests 6000
	$(PY) tools/test_lift.py "$(GAME)/exefs/sdk" 0x02400000 --tests 6000

runtime-objs: $(RT_OBJ)

clean:  # (keeps $(B)/data, and the settings, caches and saves wherever the game ran)
	rm -rf $(O) $(B)/*.dll $(B)/*.so $(EXE) $(UPDATER) $(B)/vkprobe.exe

# make dist VERSION=0.1.0: the release archive of the build folder, for GitHub (tools/dist.py): in $(DIST)/,
# MHGURecomp-Enhancement-win_x86-64.zip or ArchLinux-MHGURecomp.<version>.tar.gz (permissions kept), holding the programs,
# the game code, the DLLs, licenses/, BONUS (the donor save for bonus/system, when given) and the empty folders the
# player fills; never the game files, mods, settings or caches of $(B). It prints each archive's size and SHA-256.
DIST  ?= dist
BONUS ?= $(wildcard $(B)/bonus/system)
dist: all
	@echo '$(VERSION)' | grep -Eq '^[0-9]+(\.[0-9]+)*$$' || \
	  { echo "dist: '$(VERSION)' is not a release version: make dist VERSION=<the release's tag, e.g. 0.1.0>"; exit 1; }
	$(PY) tools/dist.py $(B) $(DIST) $(PLATFORM) $(VERSION) $(if $(BONUS),--bonus "$(BONUS)") $(if $(KEYBOARD_MOUSE_MOD),--keyboard-mouse-mod "$(KEYBOARD_MOUSE_MOD)")

.PHONY: all gen test-lift runtime-objs clean bundle data licenses pipelist dist FORCE

# Exercise real ImGui navigation without a game dump or graphics device.
.PHONY: test-settings-panel
test-settings-panel: $(O)/rt/settings_panel.o $(O)/rt/log.o $(O)/rt/forge_keybinds.o $(O)/rt/modorder.o $(O)/rt/arcmerge.o $(O)/rt/config.o $(O)/rt/config_store.o $(O)/imgui/imgui/imgui.o $(O)/imgui/imgui/imgui_draw.o $(O)/imgui/imgui/imgui_tables.o $(O)/imgui/imgui/imgui_widgets.o
	@mkdir -p $(O)/settings-test
	$(CXX) $(IMGUIFLAGS) -Iruntime tests/test_settings_panel.cpp $^ -lSDL3 $(if $(filter windows,$(PLATFORM)),-lwinpthread,-lpthread) -o $(O)/settings-test/test-settings-panel$(if $(filter windows,$(PLATFORM)),.exe)
	$(O)/settings-test/test-settings-panel$(if $(filter windows,$(PLATFORM)),.exe)

# Translation coverage for both host-menu languages; no game files required.
.PHONY: test-settings-locale
test-settings-locale:
	$(PY) tests/test_settings_locale.py
