// Vulkan instance, device, swapchain and presentation (on the game window from runtime/ui.c).
//   MHGU_VK_VALIDATION=1   Khronos validation layer (MSYS2 package vulkan-validation-layers)
//   MHGU_GPU=<index>       which Vulkan device (default: the first discrete GPU)
//   MHGU_VSYNC=0|1         0: no vsync (tearing possible, lowest latency), 1: classic vsync (FIFO). Default: the
//                          settings' VSync - On (Low latency): mailbox, then FIFO if unavailable. Smooth: FIFO.
//                          Off: immediate, then mailbox, then FIFO if unavailable.
//                          MHGU_VK_PRESENT=fifo|mailbox|immediate overrides the preferred mode.
//   MHGU_SHOT_AT=<frame>[,<frame>...]   save the window image at those presented frames as shots/frame_N.png
//   MHGU_FPS=1             frames per second in the log every 2 s
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../overlay.h"
#include "../../settings_locale.h"
#include "../../engine_module.h"
#include "temporal/fsr.h"
#include "temporal/frame_generation.h"
#include "temporal/amd/fsr4.h"
#include "temporal/intel/xess_sr.h"
#include "temporal/nvidia/ngx.h"
#include "graphics.h"
#include "hdr.h"
#include "vk.h"

static bool sl_loaded, sl_ready, sl_present, fsr_fg_loaded;
static int fg_backend, fg_max_frames;
static bool sc_proxy;  // owner of the current swapchain; independent of the requested HDR setting
static FgSwapchainApi fg_api;
static uint64_t g_frames, sampled_rendered, sampled_presented, sample_start_ns;
static unsigned sampled_fg_frames, sampled_unknown_counts;
static bool fg_in_last_sample;
static int render_fps, present_fps;
static FgFrame fg_scene;
static bool fg_scene_valid, fg_token;

bool vk_fg_available(void) { return !g_graphics.hdr && fg_backend != FG_OFF; }
void vk_fg_begin_scene(void) {
    if (!g_graphics.hdr && sl_ready && !fg_token) {
        vk_dlss_fg_begin((uint32_t)(g_frames + 1));
        fg_token = true;
    }
}
void vk_fg_save_scene(const FgFrame *frame) { fg_scene = *frame; fg_scene_valid = true; }
void vk_fg_clear_scene(void) { fg_scene_valid = false; }
void vk_fg_wait(void) {
    if (fg_backend == FG_FSR) vk_fsr_fg_wait();
    if (fg_backend == FG_DLSS) vk_dlss_fg_pause();
    vk_fg_clear_scene();
}

VkG g_vk;
static VkDebugUtilsMessengerEXT messenger;
// Windows: the swapchain says it never wants exclusive full screen (VK_EXT_full_screen_exclusive). Otherwise NVIDIA's
// driver takes a borderless window covering the screen into exclusive mode, and alt-tab or F11 then blacks out the
// monitor until its "Vulkan/OpenGL present method" is set to "Prefer layered on DXGI Swapchain" (issue #100).
// VkSurfaceFullScreenExclusiveInfoEXT and its enum live in vulkan_win32.h, which needs windows.h: the same layout here.
typedef struct {
    VkStructureType sType;
    void *pNext;
    int32_t fullScreenExclusive;  // VkFullScreenExclusiveEXT
} FullScreenExclusiveInfo;
enum { FULL_SCREEN_EXCLUSIVE_DISALLOWED = 2 };  // VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT
static bool surface_caps2, no_exclusive;  // VK_KHR_get_surface_capabilities2 (instance), VK_EXT_full_screen_exclusive
// HDR ([HDR] HDR, hdr.c): VK_EXT_swapchain_colorspace (instance; without it no surface lists HDR formats) and
// VK_EXT_hdr_metadata (device; the display is told the peak brightness)
static bool colorspace_ext;
static PFN_vkSetHdrMetadataEXT set_hdr_metadata;

static pthread_mutex_t g_vk_mutex = PTHREAD_MUTEX_INITIALIZER;
static __thread bool vk_held;  // this thread holds it: exit() may run inside a submission, from the guest's own code
static bool exiting;     // exit() has begun: the driver's own teardown may be one step away
static pthread_t vk_exit_thread;  // the thread running exit(): it may still enter here (the atexit handler drains)

bool vk_exiting(void) { return __atomic_load_n(&exiting, __ATOMIC_ACQUIRE); }

void vk_lock(void) {
    pthread_mutex_lock(&g_vk_mutex);
    if (vk_exiting() && pthread_self() != vk_exit_thread) {  // a late guest thread: park it away from the driver
        pthread_mutex_unlock(&g_vk_mutex);
        for (;;) sleep(3600);  // (not pause(): mingw-w64 has no pause, sleep is in both unistd.h)
    }
    vk_held = true;
}

void vk_unlock(void) {
    vk_held = false;
    pthread_mutex_unlock(&g_vk_mutex);
}

// ================================================================== instance / device
static VKAPI_ATTR VkBool32 VKAPI_CALL debug_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                               const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type, (void)user;
    static int n;
    if (sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT && n++ < 500) LOG("[vk] %s\n", d->pMessage);
    return VK_FALSE;
}

// Overwolf's implicit Vulkan layers hook vkCreateDevice and crash the process on startup, so switch them off for
// this process (the loader reads these when the instance is created). MHGU_KEEP_VK_OVERLAYS=1 leaves them alone.
static void disable_overwolf_layers(void) {
    if (getenv("MHGU_KEEP_VK_OVERLAYS")) return;
    static const char *const vars[] = {"DISABLE_VULKAN_OW_OVERLAY_LAYER", "DISABLE_VULKAN_OW_OBS_CAPTURE"};
    for (size_t i = 0; i < sizeof vars / sizeof *vars; i++)
        if (!getenv(vars[i])) SDL_setenv_unsafe(vars[i], "1", 0);
}

static void create_instance(void) {
    disable_overwolf_layers();
    Uint32 n_sdl = 0;
    const char *const *sdl_ext = SDL_Vulkan_GetInstanceExtensions(&n_sdl);
    if (!sdl_ext) FATAL("SDL_Vulkan_GetInstanceExtensions: %s (is the window a Vulkan window?)\n", SDL_GetError());
    const char *ext[32];
    uint32_t n_ext = 0;
    for (Uint32 i = 0; i < n_sdl && n_ext < 13; i++) ext[n_ext++] = sdl_ext[i];
    uint32_t ni = 0;  // VK_EXT_full_screen_exclusive (create_device) needs this one
    vkEnumerateInstanceExtensionProperties(NULL, &ni, NULL);
    VkExtensionProperties *ip = calloc(ni ? ni : 1, sizeof *ip);
    vkEnumerateInstanceExtensionProperties(NULL, &ni, ip);
    for (uint32_t i = 0; i < ni; i++) {
        if (!strcmp(ip[i].extensionName, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)) surface_caps2 = true;
        if (!strcmp(ip[i].extensionName, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME)) colorspace_ext = true;
    }
    if (surface_caps2) ext[n_ext++] = VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME;
    if (colorspace_ext) {
        bool enabled = false;
        for (uint32_t i = 0; i < n_ext; i++) enabled |= !strcmp(ext[i], VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
        if (!enabled) ext[n_ext++] = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;
    }
    bool validate = getenv("MHGU_VK_VALIDATION") != NULL;
    const char *layers[] = {"VK_LAYER_KHRONOS_validation"};
    uint32_t instance_version = VK_API_VERSION_1_2;
    vkEnumerateInstanceVersion(&instance_version);
    uint32_t api = instance_version >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_2;
    vk_xess_instance_exts(ip, ni, ext, &n_ext, sizeof ext / sizeof *ext - 1, api);
    free(ip);
    if (validate) ext[n_ext++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "MHGURecomp",
                             .pEngineName = "MHGURecomp",
                              .apiVersion = api};
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                               .enabledExtensionCount = n_ext, .ppEnabledExtensionNames = ext,
                               .enabledLayerCount = validate ? 1 : 0, .ppEnabledLayerNames = layers};
    PFN_vkCreateInstance create = sl_loaded ? vk_dlss_fg_instance_proxy() : NULL;
    if (!create) sl_loaded = false, create = vkCreateInstance;
    VkResult r = create(&ci, NULL, &g_vk.inst);
    if (r != VK_SUCCESS && validate) {
        LOG("[vk] validation layer unavailable (%d); continuing without\n", r);
        ci.enabledLayerCount = 0;
        ci.enabledExtensionCount--;
        validate = false;
        r = create(&ci, NULL, &g_vk.inst);
    }
    if (r != VK_SUCCESS && sl_loaded) {
        sl_loaded = false;
        LOG("[streamline] instance creation failed (%d); retrying with the native loader\n", r);
        r = vkCreateInstance(&ci, NULL, &g_vk.inst);
    }
    if (r != VK_SUCCESS) {
        rt_blame(EXIT_CANT_START);
        FATAL("vkCreateInstance: %d (is a Vulkan 1.2 driver installed?)\n", r);
    }
    if (validate) {
        PFN_vkCreateDebugUtilsMessengerEXT f =
            (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g_vk.inst, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT mi = {
            .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
            .pfnUserCallback = debug_cb};
        if (f) f(g_vk.inst, &mi, NULL, &messenger);
    }
}

static bool has_ext(VkExtensionProperties *e, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return true;
    return false;
}

// Discrete GPU first (MHGU_GPU=<index> picks one); needs Vulkan 1.2 and a queue that can draw, compute and present.
static void pick_device(void) {
    PFN_vkEnumeratePhysicalDevices enumerate = sl_loaded ? vk_dlss_fg_enumerate_proxy(g_vk.inst) : NULL;
    if (!enumerate) sl_loaded = false, enumerate = vkEnumeratePhysicalDevices;
    uint32_t n = 0;
    if (enumerate(g_vk.inst, &n, NULL) != VK_SUCCESS || !n) {
        rt_blame(EXIT_CANT_START);
        FATAL("no Vulkan device\n");
    }
    VkPhysicalDevice *pd = calloc(n, sizeof *pd);
    VK_CHECK(enumerate(g_vk.inst, &n, pd));
    int want = getenv("MHGU_GPU") ? atoi(getenv("MHGU_GPU")) : -1, best = -1, best_score = -1;
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd[i], &p);
        LOG("[vk] gpu %u: %s (api %u.%u.%u)\n", i, p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion),
            VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion));
        if (p.apiVersion < VK_API_VERSION_1_2) continue;
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        // The Windows compatibility pack can list a D3D12-backed duplicate before the native driver.
        if (!strncmp(p.deviceName, "Microsoft Direct3D12", 20)) score -= 4;
        if ((int)i == want) score = 100;
        if (best < 0 || score > best_score) { best_score = score; best = (int)i; }
    }
    if (best < 0) {
        rt_blame(EXIT_CANT_START);
        FATAL("no Vulkan 1.2 device\n");
    }
    g_vk.phys = pd[best];
    free(pd);
    vkGetPhysicalDeviceProperties(g_vk.phys, &g_vk.props);
    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &nq, NULL);
    VkQueueFamilyProperties *qp = calloc(nq, sizeof *qp);
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &nq, qp);
    g_vk.qfam = UINT32_MAX;
    for (uint32_t i = 0; i < nq; i++) {
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.phys, i, g_vk.surface, &present);
        if ((qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && present) { g_vk.qfam = i; break; }
    }
    free(qp);
    if (g_vk.qfam == UINT32_MAX) FATAL("no graphics+present queue\n");
    LOG("[vk] using %s, driver %#x\n", g_vk.props.deviceName, g_vk.props.driverVersion);
}

// The AMD swapchain needs distinct game, present and image-acquire queues.
static uint32_t fg_queue(VkDeviceQueueCreateInfo *queues, uint32_t *queue_count,
                         const VkQueueFamilyProperties *props, uint32_t families, bool needs_present, uint32_t *index) {
    static const float priorities[3] = {1.0f, 1.0f, 1.0f};
    for (uint32_t f = 0; f < families; f++) {
        if (needs_present) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.phys, f, g_vk.surface, &present);
            if (!present || !(props[f].queueFlags & (VK_QUEUE_TRANSFER_BIT | VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))) continue;
        }
        uint32_t q = 0;
        while (q < *queue_count && queues[q].queueFamilyIndex != f) q++;
        if (q < *queue_count) {
            if (queues[q].queueCount >= props[f].queueCount) continue;
            *index = queues[q].queueCount++;
        } else {
            queues[(*queue_count)++] = (VkDeviceQueueCreateInfo){.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                .queueFamilyIndex = f, .queueCount = 1, .pQueuePriorities = priorities};
            *index = 0;
        }
        return f;
    }
    return UINT32_MAX;
}

// CompatibilityMode selects the fallbacks for optional Vulkan features on drivers that lose the device.
// Each MHGU_VK_* switch below overrides the setting independently. These choices take effect at startup.
static bool vk_compat(const char *env) {
    const char *e = getenv(env);
    return e && *e ? atoi(e) != 0 : g_config.compat_mode != 0;
}

static void create_device(void) {
    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(g_vk.phys, NULL, &ne, NULL);
    VkExtensionProperties *ep = calloc(ne, sizeof *ep);
    vkEnumerateDeviceExtensionProperties(g_vk.phys, NULL, &ne, ep);
    const char *ext[48];
    uint32_t n_ext = 0;
    ext[n_ext++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    bool no_astc = vk_compat("MHGU_VK_NO_ASTC"), no_border = vk_compat("MHGU_VK_NO_CUSTOM_BORDER");
    bool robust2 = false, robust_buffers = false, robust_images = false;
#ifdef VK_EXT_robustness2
    robust2 = vk_compat("MHGU_VK_ROBUST2") && has_ext(ep, ne, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
    VkPhysicalDeviceRobustness2FeaturesEXT r2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
#endif
    g_vk.custom_border = !no_border && has_ext(ep, ne, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    if (g_vk.custom_border) ext[n_ext++] = VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME;
    g_vk.divisor = has_ext(ep, ne, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
    if (g_vk.divisor) ext[n_ext++] = VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME;
    g_vk.stencil_export = has_ext(ep, ne, VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME);  // (MSAA stencil resolve)
    if (g_vk.stencil_export) ext[n_ext++] = VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME;
    no_exclusive = surface_caps2 && has_ext(ep, ne, "VK_EXT_full_screen_exclusive") && !getenv("MHGU_VK_EXCLUSIVE");
    if (no_exclusive) ext[n_ext++] = "VK_EXT_full_screen_exclusive";
    // (only where DEPTH24_STENCIL8 is made as D32S8: textures.c; MHGU_VK_NO_BIAS_CONTROL=1 leaves it off)
#ifdef VK_EXT_depth_bias_control
    bool bias_ctl = vk_depth24_stencil8() == VK_FORMAT_D32_SFLOAT_S8_UINT &&
                    has_ext(ep, ne, VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME) && !getenv("MHGU_VK_NO_BIAS_CONTROL");
    if (bias_ctl) {
        VkPhysicalDeviceDepthBiasControlFeaturesEXT bc = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_BIAS_CONTROL_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 q = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &bc};
        vkGetPhysicalDeviceFeatures2(g_vk.phys, &q);
        bias_ctl = bc.depthBiasControl && bc.leastRepresentableValueForceUnormRepresentation;
    }
    if (bias_ctl) ext[n_ext++] = VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME;
#endif
    bool hdr_meta = has_ext(ep, ne, VK_EXT_HDR_METADATA_EXTENSION_NAME);
    if (hdr_meta) ext[n_ext++] = VK_EXT_HDR_METADATA_EXTENSION_NAME;
    if (g_vk.props.vendorID == 0x1002) {
        VkPhysicalDeviceDriverProperties driver = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 props = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &props);
        g_vk.bias_sync = driver.driverID == VK_DRIVER_ID_MESA_RADV;
    }
    const char *sync = getenv("MHGU_VK_BIAS_SYNC");
    if (sync) g_vk.bias_sync = atoi(sync) != 0;
    if (g_vk.bias_sync) LOG("[vk] depth-only passes: barrier on program or polygon offset changes (RADV)\n");
    bool fsr4 = g_vk.props.vendorID == 0x1002 && g_vk.props.apiVersion >= VK_API_VERSION_1_3 &&
                vk_fsr4_device_exts(ep, ne, ext, &n_ext);
#ifdef VK_EXT_robustness2
    if (robust2) ext[n_ext++] = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;
#endif
    bool ngx = vk_ngx_device_exts(ep, ne, ext, &n_ext, sizeof ext / sizeof *ext);
    bool xess = vk_xess_device_exts(ep, ne, ext, &n_ext, sizeof ext / sizeof *ext);
    free(ep);

    // optional features: whatever the GPU has of what the backend can use
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT div_have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT cbc_have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT,
                                                             .pNext = g_vk.divisor ? &div_have : NULL};
    VkPhysicalDeviceVulkan12Features f12_have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                                 .pNext = g_vk.custom_border ? (void *)&cbc_have : g_vk.divisor ? (void *)&div_have : NULL};
    VkPhysicalDeviceVulkan11Features f11_have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &f12_have};
    VkPhysicalDeviceFeatures2 have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f11_have};
#ifdef VK_EXT_robustness2
    if (robust2) {
        r2.pNext = have.pNext;
        have.pNext = &r2;
    }
#endif
    vkGetPhysicalDeviceFeatures2(g_vk.phys, &have);
    g_vk.fences = vk_compat("MHGU_VK_FENCES") || !f12_have.timelineSemaphore;
    if (!f12_have.timelineSemaphore) {
        if (fsr_fg_loaded || sl_loaded) LOG("[vk] GPU has no timeline semaphores: using native presentation\n");
        fsr_fg_loaded = false;
        sl_loaded = false;
    }
    g_vk.divisor = g_vk.divisor && div_have.vertexAttributeInstanceRateDivisor;
    g_vk.custom_border = g_vk.custom_border && cbc_have.customBorderColors && cbc_have.customBorderColorWithoutFormat;

    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT div = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT, .vertexAttributeInstanceRateDivisor = VK_TRUE};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT cbc = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT, .customBorderColors = VK_TRUE,
        .customBorderColorWithoutFormat = VK_TRUE, .pNext = g_vk.divisor ? &div : NULL};
    VkPhysicalDeviceVulkan12Features f12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                            .timelineSemaphore = !g_vk.fences,
                                            .shaderInt8 = f12_have.shaderInt8,
                                            .samplerMirrorClampToEdge = f12_have.samplerMirrorClampToEdge,
                                            .uniformAndStorageBuffer8BitAccess = f12_have.uniformAndStorageBuffer8BitAccess,
                                            .storageBuffer8BitAccess = f12_have.storageBuffer8BitAccess,
                                            .scalarBlockLayout = f12_have.scalarBlockLayout,
                                            .pNext = g_vk.custom_border ? (void *)&cbc : g_vk.divisor ? (void *)&div : NULL};
    VkPhysicalDeviceVulkan11Features f11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
                                            .storageBuffer16BitAccess = f11_have.storageBuffer16BitAccess, .pNext = &f12};
    VkPhysicalDeviceFeatures2 f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f11};
    VkPhysicalDeviceFeatures *b = &f.features, *h = &have.features;
    b->independentBlend = h->independentBlend;
    b->dualSrcBlend = h->dualSrcBlend;
    b->logicOp = h->logicOp;
    b->fillModeNonSolid = h->fillModeNonSolid;
    b->samplerAnisotropy = h->samplerAnisotropy;
    g_vk.max_aniso = h->samplerAnisotropy ? fmaxf(1, g_vk.props.limits.maxSamplerAnisotropy) : 1;
    b->textureCompressionBC = h->textureCompressionBC;
    b->textureCompressionASTC_LDR = g_vk.astc = h->textureCompressionASTC_LDR && !no_astc;
    // A missing feature selects 32-bit game shaders even outside CompatibilityMode (#535).
    const char *fake = getenv("MHGU_VK_FAKE_NO_INT64"), *no64 = getenv("MHGU_VK_NO_INT64");
    if (fake && atoi(fake)) h->shaderInt64 = VK_FALSE;
    bool int64_missing = !h->shaderInt64 && !(no64 && *no64);
    maxwell_no_int64 = vk_compat("MHGU_VK_NO_INT64") || int64_missing;
    b->shaderInt64 = h->shaderInt64 && !maxwell_no_int64;
    if (!h->shaderInt64)
        LOG(maxwell_no_int64 ? "[vk] no shaderInt64: shaders in 32-bit integers\n"
                             : "[vk] warning: no shaderInt64 (64-bit address math in shaders)\n");
    b->depthBiasClamp = h->depthBiasClamp;
    b->depthClamp = h->depthClamp;
    g_vk.depth_clamp = h->depthClamp;
    b->largePoints = h->largePoints;
    b->wideLines = h->wideLines;
    b->imageCubeArray = h->imageCubeArray;
    b->sampleRateShading = g_vk.sample_shading = h->sampleRateShading;
    b->fragmentStoresAndAtomics = h->fragmentStoresAndAtomics;
    b->vertexPipelineStoresAndAtomics = h->vertexPipelineStoresAndAtomics;
    b->robustBufferAccess = h->robustBufferAccess;  // guest shaders index cbufs freely: keep OOB reads harmless
    b->shaderClipDistance = h->shaderClipDistance;
    b->multiViewport = h->multiViewport;
    {  // Enable supported preparation features for later in-game backend changes.
        b->shaderStorageImageWriteWithoutFormat = g_vk.fsr_storage_wo_format = h->shaderStorageImageWriteWithoutFormat;
        b->shaderStorageImageReadWithoutFormat = h->shaderStorageImageReadWithoutFormat;
        const char *fp16 = getenv("MHGU_FSR_FP16");
        g_vk.fsr_fp16 = f12_have.shaderFloat16 && h->shaderInt16 && !(fp16 && *fp16 && !atoi(fp16));
        f12.shaderFloat16 = b->shaderInt16 = g_vk.fsr_fp16;  // FSR 3.1 uses its FP32 shaders when disabled.
    }
    if (fsr4) vk_fsr4_device_features(&f11, &f12, b);  // FSR 4: cooperative matrix, float8... (only when asked for)
    if (ngx) f12.bufferDeviceAddress = f12_have.bufferDeviceAddress;
    static const float priorities[3] = {1.0f, 1.0f, 1.0f};
    VkDeviceQueueCreateInfo qi[3] = {{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = g_vk.qfam,
                                     .queueCount = 1, .pQueuePriorities = priorities}};
    uint32_t qcount = 1, present_family = UINT32_MAX, acquire_family = UINT32_MAX, present_index = 0, acquire_index = 0;
    if (fsr_fg_loaded) {
        uint32_t n = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &n, NULL);
        VkQueueFamilyProperties *props = calloc(n, sizeof *props);
        vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &n, props);
        present_family = fg_queue(qi, &qcount, props, n, true, &present_index);
        if (present_family != UINT32_MAX)
            acquire_family = fg_queue(qi, &qcount, props, n, false, &acquire_index);
        free(props);
        if (acquire_family == UINT32_MAX) {
            fsr_fg_loaded = false;
            qcount = qi[0].queueCount = 1;
            LOG("[fsr-fg] no separate present and image-acquire queues\n");
        }
    }
    // Frame generation providers may use their own timelines even if we use fences for game submissions.
    f12.timelineSemaphore |= fsr_fg_loaded || sl_loaded;
#ifdef VK_EXT_depth_bias_control
    VkPhysicalDeviceDepthBiasControlFeaturesEXT bias = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_BIAS_CONTROL_FEATURES_EXT, .depthBiasControl = VK_TRUE,
        .leastRepresentableValueForceUnormRepresentation = VK_TRUE, .pNext = f.pNext};
    if (bias_ctl) f.pNext = &bias;
#endif
#ifdef VK_EXT_robustness2
    if (robust2) {
        robust_buffers = r2.robustBufferAccess2 = r2.robustBufferAccess2 && b->robustBufferAccess;
        robust_images = r2.robustImageAccess2;
        r2.nullDescriptor = VK_FALSE;
        if (robust_buffers || robust_images) {
            r2.pNext = f.pNext;
            f.pNext = &r2;
        }
    }
#endif
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f, .queueCreateInfoCount = qcount,
                             .pQueueCreateInfos = qi, .enabledExtensionCount = n_ext, .ppEnabledExtensionNames = ext};
    if (xess) {
        void *features = &f;
        if (!vk_xess_device_features(&features)) {
            LOG("[xess] required Vulkan features could not be enabled\n");
            vk_xess_disable();
            create_device();
            return;
        }
        di.pNext = features;
    }
    PFN_vkCreateDevice create = sl_loaded ? vk_dlss_fg_device_proxy(g_vk.inst, g_vk.phys) : NULL;
    VkResult result = (create ? create : vkCreateDevice)(g_vk.phys, &di, NULL, &g_vk.dev);
    if (result != VK_SUCCESS && create) {
        LOG("[streamline] device creation failed (%d); retrying with the native loader\n", result);
        sl_loaded = false;
        create_device();
        return;
    }
    if (result != VK_SUCCESS && xess) {
        LOG("[xess] device creation with XeSS features failed (%d); retrying without XeSS\n", result);
        vk_xess_disable();
        create_device();
        return;
    }
    VK_CHECK(result);
#ifdef VK_EXT_depth_bias_control
    if (bias_ctl) g_vk.set_depth_bias2 = (PFN_vkCmdSetDepthBias2EXT)vkGetDeviceProcAddr(g_vk.dev, "vkCmdSetDepthBias2EXT");
#endif
    if (hdr_meta) set_hdr_metadata = (PFN_vkSetHdrMetadataEXT)vkGetDeviceProcAddr(g_vk.dev, "vkSetHdrMetadataEXT");
    vkGetDeviceQueue(g_vk.dev, g_vk.qfam, 0, &g_vk.queue);
    if (create) {
        sl_ready = vk_sl_attach(g_vk.dev, &fg_api, &fg_max_frames);
        sl_present = sl_ready;
        if (fg_max_frames) {
            fg_backend = FG_DLSS;
            LOG("[dlss-fg] Vulkan device attached: maximum %dx\n", fg_max_frames + 1);
        }
    }
    if (fsr_fg_loaded) {
        VkQueue present, acquire;
        vkGetDeviceQueue(g_vk.dev, present_family, present_index, &present);
        vkGetDeviceQueue(g_vk.dev, acquire_family, acquire_index, &acquire);
        vk_fsr_fg_device(g_vk.dev, g_vk.phys, g_vk.queue, g_vk.qfam, present, present_family, acquire, acquire_family);
        fg_backend = FG_FSR;
        fg_max_frames = 1;
    }
    LOG("[vk] features: divisor %d, custom border %d, BC %d, ASTC %d, exclusive full screen off %d\n", g_vk.divisor,
        g_vk.custom_border, h->textureCompressionBC, g_vk.astc, no_exclusive);
    if (g_config.compat_mode || no_astc || no_border || g_vk.fences || robust2 || (maxwell_no_int64 && !int64_missing))
        LOG("[vk] compatibility: %s, %s, robust buffers/images %d/%d\n",
            g_vk.fences ? "fences for submissions" : "timeline semaphores for submissions",
            maxwell_no_int64 ? "32-bit game shaders" : "64-bit game shader integers enabled", robust_buffers, robust_images);

    // MSAA (settings): as many samples as asked for that colour and depth attachments both support and shaders can
    // read from depth (its resolve is a shader: exec.c vk_ms_resolve)
    const VkPhysicalDeviceLimits *lim = &g_vk.props.limits;
    VkSampleCountFlags counts = lim->framebufferColorSampleCounts & lim->framebufferDepthSampleCounts &
                                lim->framebufferStencilSampleCounts & lim->sampledImageDepthSampleCounts;
    if (g_vk.stencil_export) counts &= lim->sampledImageStencilSampleCounts;
    g_vk.msaa = 1;
    g_vk.msaa_counts = counts & (VK_SAMPLE_COUNT_2_BIT | VK_SAMPLE_COUNT_4_BIT | VK_SAMPLE_COUNT_8_BIT);
    for (uint32_t s = (uint32_t)g_config.msaa; s > 1 && g_vk.msaa == 1; s >>= 1)
        if (g_vk.msaa_counts & s) g_vk.msaa = s;
    if (g_vk.msaa != (uint32_t)g_config.msaa) LOG("[vk] MSAA %dx not supported: %ux\n", g_config.msaa, g_vk.msaa);

    VmaAllocatorCreateInfo ai = {.physicalDevice = g_vk.phys, .device = g_vk.dev, .instance = g_vk.inst,
                                 .vulkanApiVersion = VK_API_VERSION_1_2};
    VK_CHECK(vmaCreateAllocator(&ai, &g_vk.vma));
    vk_steps_init(vk_compat("MHGU_GPU_STEPS"));

    if (!g_vk.fences) {
        VkSemaphoreTypeCreateInfo st = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE, .initialValue = 0};
        VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &st};
        VK_CHECK(vkCreateSemaphore(g_vk.dev, &si, NULL, &g_vk.timeline));
    }
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                  .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = g_vk.qfam};
    VK_CHECK(vkCreateCommandPool(g_vk.dev, &pi, NULL, &g_vk.pool));

    // pipeline cache: cache/vk_pipelines.bin (written at exit)
    size_t sz = 0;
    void *data = NULL;
    FILE *fp = fopen("cache/vk_pipelines.bin", "rb");
    if (fp) {
        fseek(fp, 0, SEEK_END);
        sz = (size_t)ftell(fp);
        fseek(fp, 0, SEEK_SET);
        data = malloc(sz);
        if (fread(data, 1, sz, fp) != sz) sz = 0;
        fclose(fp);
    }
    VkPipelineCacheCreateInfo pc = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = sz, .pInitialData = data};
    if (vkCreatePipelineCache(g_vk.dev, &pc, NULL, &g_vk.pcache) != VK_SUCCESS) {
        pc.initialDataSize = 0;
        VK_CHECK(vkCreatePipelineCache(g_vk.dev, &pc, NULL, &g_vk.pcache));
    }
    free(data);
}

static void pipeline_cache_save(void) {
    size_t sz = 0;
    if (vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, NULL) != VK_SUCCESS || !sz) return;
    void *data = malloc(sz);
    if (vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, data) == VK_SUCCESS) {
        mkdir("cache", 0755);
        FILE *f = fopen("cache/vk_pipelines.bin.tmp", "wb");
        if (f) {
            bool ok = fwrite(data, 1, sz, f) == sz;
            fclose(f);
            if (ok) { remove("cache/vk_pipelines.bin"); rename("cache/vk_pipelines.bin.tmp", "cache/vk_pipelines.bin"); }
        }
    }
    free(data);
}

// F7 (host_input.c): MSAA off -> 2x -> 4x -> 8x (those the GPU has) -> off, from the next pass on.
void vk_cycle_msaa(void) {
    if (g_fsr_on) { LOG("[vk] MSAA stays off while FSR is on\n"); return; }
    uint32_t s = g_vk.msaa;
    do s = s >= 8 ? 1 : s * 2; while (s > 1 && !(g_vk.msaa_counts & s));
    g_vk.msaa = s;
    LOG("[vk] MSAA %ux\n", s);
}

// MHGU_CONTROL "msaa <n>": as many samples as the GPU allows up to n (test runs).
void vk_set_msaa(uint32_t n) {
    if (g_fsr_on && n > 1) { LOG("[vk] MSAA stays off while temporal processing is on\n"); return; }
    uint32_t s = 1;
    for (uint32_t c = 2; c <= 8; c *= 2) if (c <= n && (g_vk.msaa_counts & c)) s = c;
    g_vk.msaa = s;
    LOG("[vk] MSAA %ux\n", s);
}

// ================================================================== swapchain
static int swapchain_vsync = -1;
static int configured_msaa = -1;
static uint64_t watch_extent;
static uint64_t watch_flags;
static int watch_mode = -1;
static const char *present_mode_name(int mode) {
    return mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" :
           mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : mode == VK_PRESENT_MODE_FIFO_KHR ? "fifo" : "?";
}
// A stuck present, logged: the window calls that can block with no timeout of their own (vk_wait_seq logs after 10 s by
// itself). The step the presenting thread is in (written under vk_lock) and since when; stall_watch looks twice a
// second and logs once per stall after 5 s, and the call logs again when it returns. (A full screen window on an
// RX 9070 hung before the game's first frames with nothing in the log.)
enum { STEP_NONE, STEP_ACQUIRE, STEP_SWAPCHAIN, STEP_SUBMIT, STEP_PRESENT };
static const char *const step_names[] = {"", "getting a window image (vkAcquireNextImageKHR)", "making the swapchain again",
                                         "submitting the frame (vkQueueSubmit)", "presenting (vkQueuePresentKHR)"};
static int step_now;                // (__atomic)
static uint64_t step_t0, step_seq;  // (__atomic)
static const uint64_t STUCK_NS = 5000000000ull;

static void step_begin(int s) {
    __atomic_store_n(&step_t0, plat_now_ns(), __ATOMIC_RELAXED);
    __atomic_add_fetch(&step_seq, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&step_now, s, __ATOMIC_RELEASE);
}

static void step_end(void) {
    int s = __atomic_load_n(&step_now, __ATOMIC_RELAXED);
    uint64_t dt = plat_now_ns() - __atomic_load_n(&step_t0, __ATOMIC_RELAXED);
    __atomic_store_n(&step_now, STEP_NONE, __ATOMIC_RELEASE);
    if (s && dt >= STUCK_NS) LOG("[vk] %s returned after %.1f s\n", step_names[s], dt / 1e9);
}


static VkPresentModeKHR present_mode(bool dlss) {
    swapchain_vsync = config_live_vsync();
    // MAILBOX by default: no tearing, and the game paces itself (its own 30 fps vsync waits); with FIFO the game's frames
    // also queued behind the display's, dropping to ~26 fps on the R9. FIFO where there is no mailbox.
    const char *e = getenv("MHGU_VK_PRESENT"), *v = getenv("MHGU_VSYNC");
    if (!e && v) e = atoi(v) ? "fifo" : "immediate";
    // At the refresh rate, FIFO shows each frame even when the game's clock drifts past the display latch (#558).
    if (!e) e = swapchain_vsync == VSYNC_SMOOTH ? "fifo" : swapchain_vsync == VSYNC_LOW_LATENCY ? "mailbox" : "immediate";
    if (dlss) e = "immediate"; // Streamline's Vulkan frame generation has no application VSync mode.
    VkPresentModeKHR want = !strcmp(e, "fifo") ? VK_PRESENT_MODE_FIFO_KHR
                          : !strcmp(e, "immediate") ? VK_PRESENT_MODE_IMMEDIATE_KHR : VK_PRESENT_MODE_MAILBOX_KHR;
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &n, NULL);
    VkPresentModeKHR m[16];
    if (n > 16) n = 16;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &n, m);
    for (uint32_t i = 0; i < n; i++) if (m[i] == want) return want;
    // Streamline still requires immediate presentation; the native fallback can use mailbox after it is disabled.
    if (want == VK_PRESENT_MODE_IMMEDIATE_KHR && !dlss) {
        for (uint32_t i = 0; i < n; i++) {
            if (m[i] != VK_PRESENT_MODE_MAILBOX_KHR) continue;
            LOG("[vk] present mode immediate not available: mailbox\n");
            return VK_PRESENT_MODE_MAILBOX_KHR;
        }
    }
    LOG("[vk] present mode %s not available: FIFO (vsync)\n", e);
    return VK_PRESENT_MODE_FIFO_KHR;
}

static VkRenderPass sc_pass;
static VkFramebuffer sc_fb[8];
static uint64_t amd_present_count;
// HDR ([HDR] HDR = On, hdr.c): the game and the overlay draw into the composition image (sc_pass, RGBA16F, ends in
// GENERAL) instead of the window image; hdr_pass then draws it into the HDR10 / scRGB window image (hdr.c
// vk_hdr_encode). Everything that draws "into the window" (the present, the overlay, the loading screen) is unchanged.
#define COMPOSE_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT
static int swapchain_hdr = -1;  // the setting the swapchain was made for: 0 off, else HDRFormat + 1
static TexBackend compose;
static VkImageView compose_view;  // (its own: a cached view can be evicted while the framebuffer still uses it)
static VkFramebuffer compose_fb;
static VkRenderPass hdr_pass;
static VkRenderPass hdr_clear_pass;  // (hdr_pass cleared first: a frame drawn straight into the window image, frame_begin)
static VkFramebuffer hdr_fb[8];

static bool hdr_broken;  // the composition image could not be made: SDR
static int hdr_wanted(void) { return g_graphics.hdr && !hdr_broken ? g_graphics.hdr_format + 1 : 0; }

static void compose_free(void) {
    if (compose_fb) vkDestroyFramebuffer(g_vk.dev, compose_fb, NULL);
    if (compose_view) vkDestroyImageView(g_vk.dev, compose_view, NULL);
    compose_fb = VK_NULL_HANDLE;
    compose_view = VK_NULL_HANDLE;
    if (compose.image) {
        vk_views_forget(&compose);
        vk_defer_image(compose.image, compose.mem);
    }
    memset(&compose, 0, sizeof compose);
}

static bool compose_make(VkExtent2D ext) {
    if (compose.image && compose.width == ext.width && compose.height == ext.height && compose_fb) return true;
    compose_free();
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = COMPOSE_FORMAT,
                            .extent = {ext.width, ext.height, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &compose.image, &compose.mem, NULL) != VK_SUCCESS) {
        memset(&compose, 0, sizeof compose);
        return false;
    }
    compose.format = COMPOSE_FORMAT, compose.base_type = VK_IMAGE_VIEW_TYPE_2D;
    compose.width = ext.width, compose.height = ext.height;
    compose.depth = compose.layers = compose.levels = compose.samples = 1;
    compose.aspect = VK_IMAGE_ASPECT_COLOR_BIT, compose.gpu_owned = true;
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = compose.image,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = COMPOSE_FORMAT,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(g_vk.dev, &vi, NULL, &compose_view) != VK_SUCCESS) compose_view = VK_NULL_HANDLE;
    VkFramebufferCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = sc_pass, .attachmentCount = 1,
                                  .pAttachments = &compose_view, .width = ext.width, .height = ext.height, .layers = 1};
    if (!compose_view || vkCreateFramebuffer(g_vk.dev, &fi, NULL, &compose_fb) != VK_SUCCESS) {
        compose_fb = VK_NULL_HANDLE;
        compose_free();
        return false;
    }
    return true;
}

// The window format for HDR: HDR10 (A2B10G10R10 / A2R10G10B10 + ST.2084) or scRGB (RGBA16F + extended sRGB linear),
// as HDRFormat asks and the surface offers. -1: none (SDR).
static int hdr_surface_format(const VkSurfaceFormatKHR *fmts, uint32_t nf, int want, int *out) {
    int pq = -1, lin = -1;
    for (uint32_t i = 0; i < nf; i++) {
        if (fmts[i].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT &&
            (fmts[i].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || fmts[i].format == VK_FORMAT_A2R10G10B10_UNORM_PACK32) && pq < 0)
            pq = (int)i;
        if (fmts[i].colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT && fmts[i].format == VK_FORMAT_R16G16B16A16_SFLOAT && lin < 0)
            lin = (int)i;
    }
    int fmt = want - 1;  // HDR_FORMAT_*
    if (fmt == HDR_FORMAT_SCRGB && lin >= 0) return *out = HDR_OUT_SCRGB, lin;
    if (pq >= 0) return *out = HDR_OUT_PQ, pq;
    if (lin >= 0) return *out = HDR_OUT_SCRGB, lin;
    return *out = HDR_OUT_NONE, -1;
}

static void hdr_send_metadata(bool force) {
    static float sent_peak = -1, sent_avg = -1;
    if (!set_hdr_metadata || !g_hdr_out || !g_vk.swapchain) return;
    float peak, avg;
    vk_hdr_metadata_values(&peak, &avg);
    if (!force && peak == sent_peak && avg == sent_avg) return;
    VkHdrMetadataEXT md = {.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT,
                           .displayPrimaryRed = {0.708f, 0.292f}, .displayPrimaryGreen = {0.170f, 0.797f},
                           .displayPrimaryBlue = {0.131f, 0.046f}, .whitePoint = {0.3127f, 0.3290f},
                           .maxLuminance = peak, .minLuminance = 0.0f, .maxContentLightLevel = peak,
                           .maxFrameAverageLightLevel = avg};
    set_hdr_metadata(g_vk.dev, 1, &g_vk.swapchain, &md);
    sent_peak = peak, sent_avg = avg;
}



static int64_t read_vendor_presents(void) {
    if (fg_backend == FG_DLSS) return vk_dlss_fg_presented();
    uint64_t count;
    if (!vk_fsr_fg_present_count(g_vk.swapchain, &count)) return -1;
    const uint64_t previous = amd_present_count;
    amd_present_count = count;
    return count >= previous ? (int64_t)(count - previous) : -1;
}

static void accumulate_presents(int64_t count) {
    if (count >= 0) sampled_presented += (uint64_t)count;
    else ++sampled_unknown_counts;
}

bool vk_sl_active(void) { return sl_ready; }
static bool want_present_proxy(void) { return !g_graphics.hdr && (fg_backend == FG_FSR || sl_present); }
static bool use_present_proxy(void) { return sc_proxy; }

static void release_swapchain_views(void) {
    for (uint32_t i = 0; i < g_vk.sc_count; i++) {
        vkDestroyFramebuffer(g_vk.dev, sc_fb[i], NULL);
        vkDestroyFramebuffer(g_vk.dev, hdr_fb[i], NULL);
        sc_fb[i] = hdr_fb[i] = VK_NULL_HANDLE;
        vkDestroyImageView(g_vk.dev, g_vk.sc_views[i], NULL);
        g_vk.sc_views[i] = VK_NULL_HANDLE;
    }
    g_vk.sc_count = 0;
}

// The window's render passes, one per (format, load, final layout), kept for good: the overlay and the present
// pipeline are remade when the pass they were made for changes, which a destroyed pass's handle, reused, would hide.
// clear: cleared first (the game's picture is drawn into it), else every pixel is drawn (HDR: hdr.c).
static VkRenderPass window_pass(VkFormat fmt, bool clear, VkImageLayout final) {
    typedef struct { VkFormat fmt; bool clear; VkImageLayout final; VkRenderPass rp; } Made;
    static Made made[8];
    static int nmade;
    for (int i = 0; i < nmade; i++)
        if (made[i].fmt == fmt && made[i].clear == clear && made[i].final == final) return made[i].rp;
    VkAttachmentDescription a = {.format = fmt, .samples = VK_SAMPLE_COUNT_1_BIT,
                                 .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                 .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                 .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                 .finalLayout = final};
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &ref};
    // A screenshot must wait for the window pass to finish the transition to its final layout.
    VkSubpassDependency dep[2] = {
        {.srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0,
         .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
         .srcAccessMask = VK_ACCESS_ALL_WRITES,
         .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT},
        {.srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
         .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
         .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT}};
    VkRenderPassCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = &a,
                                 .subpassCount = 1, .pSubpasses = &sp, .dependencyCount = 2, .pDependencies = dep};
    VkRenderPass rp;
    VK_CHECK(vkCreateRenderPass(g_vk.dev, &ci, NULL, &rp));
    if (nmade < 8) made[nmade++] = (Made){fmt, clear, final, rp};
    return rp;
}

// The previous handle can survive a zero-sized surface, but must not be acquired again.
static bool swapchain_ready;

static void create_swapchain(void) {
    swapchain_ready = false;
    VkSurfaceCapabilitiesKHR caps;
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.phys, g_vk.surface, &caps));
    int w, h;
    SDL_GetWindowSizeInPixels(ui_window(), &w, &h);
    VkExtent2D ext = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : (VkExtent2D){(uint32_t)w, (uint32_t)h};
    if (!ext.width || !ext.height) return;  // minimised
    uint32_t nf = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, NULL);
    VkSurfaceFormatKHR fmts[64];
    if (nf > 64) nf = 64;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, fmts);
    // scanout shows the bytes the game wrote: a UNORM swapchain (sRGB game images are read through UNORM views)
    VkSurfaceFormatKHR sf = fmts[0];
    for (uint32_t i = 0; i < nf; i++)
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM && fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { sf = fmts[i]; break; }
    // HDR: an HDR10 / scRGB window image where the surface offers one (hdr.c draws the composition into it)
    int want_hdr = hdr_wanted(), out = HDR_OUT_NONE;
    if (want_hdr) {
        int i = hdr_surface_format(fmts, nf, want_hdr, &out);
        if (i >= 0) sf = fmts[i];
        if (want_hdr != swapchain_hdr) {
            if (out) {
                LOG("[hdr] on: %s window image (format %d, colour space %d)\n", out == HDR_OUT_PQ ? "HDR10 (PQ)" : "scRGB",
                    sf.format, sf.colorSpace);
            } else {
                LOG("[hdr] the display offers no HDR format (%s): SDR\n",
                    colorspace_ext ? "is HDR on in the system's display settings?" : "no VK_EXT_swapchain_colorspace");
                overlay_notice("HDR", settings_text(config_language(),
                    "This display offers no HDR output. Enable HDR in the system display settings, then toggle HDR here."));
            }
        }
    } else if (swapchain_hdr > 0) {
        LOG("[hdr] off\n");
    }
    swapchain_hdr = want_hdr;
    uint32_t count = caps.minImageCount + 1 < 3 ? 3 : caps.minImageCount + 1;
    if (caps.maxImageCount && count > caps.maxImageCount) count = caps.maxImageCount;
    if (count > 8) count = 8;
    VkSwapchainKHR old = g_vk.swapchain;
    bool proxy = want_present_proxy();
    if (old && (sc_proxy || proxy)) {
        vk_fg_clear_scene();
        release_swapchain_views();
        if (!sc_proxy) vkDestroySwapchainKHR(g_vk.dev, old, NULL);
        else if (fg_backend == FG_FSR) vk_fsr_fg_destroy(old);
        else vk_dlss_fg_swapchain_destroy()(g_vk.dev, old, NULL);
        g_vk.swapchain = old = VK_NULL_HANDLE;
    }
    VkSwapchainCreateInfoKHR ci = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = g_vk.surface, .minImageCount = count,
        .imageFormat = sf.format, .imageColorSpace = sf.colorSpace, .imageExtent = ext, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = caps.currentTransform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, .presentMode = present_mode(proxy && fg_backend == FG_DLSS), .clipped = VK_TRUE,
        .oldSwapchain = old};
    FullScreenExclusiveInfo fse = {.sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT,
                                   .fullScreenExclusive = FULL_SCREEN_EXCLUSIVE_DISALLOWED};
    if (no_exclusive) ci.pNext = &fse;
    VkResult result = VK_SUCCESS;
    if (proxy) {
        if (fg_backend == FG_FSR) {
            result = vk_fsr_fg_create(&ci, &g_vk.swapchain, &fg_api);
            amd_present_count = 0;
        } else {
            if (fg_backend != FG_DLSS || ci.presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR)
                result = vk_dlss_fg_swapchain_create()(g_vk.dev, &ci, NULL, &g_vk.swapchain);
            else result = VK_ERROR_FEATURE_NOT_PRESENT;
        }
        if (result != VK_SUCCESS) {
            LOG("[fg] vendor swapchain failed (%d); using native presentation\n", result);
            if (fg_backend == FG_DLSS) vk_dlss_fg_pause();
            fg_backend = FG_OFF;
            fg_max_frames = 0;
            sl_present = false;
            config_fg_report(g_config.frame_generation ? FG_STATUS_UNAVAILABLE : FG_STATUS_OFF, 0, 0, 0);
            proxy = false;
            ci.presentMode = present_mode(false);
        }
    }
    sc_proxy = proxy;
    if (!sc_proxy) VK_CHECK(vkCreateSwapchainKHR(g_vk.dev, &ci, NULL, &g_vk.swapchain));
    release_swapchain_views();
    if (old) vkDestroySwapchainKHR(g_vk.dev, old, NULL);
    g_hdr_out = out;
    // (HDR: the game draws into the composition image, which stays in GENERAL to be sampled)
    VkFormat wfmt = out ? COMPOSE_FORMAT : sf.format;
    VkRenderPass pass = window_pass(wfmt, true, out ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    if (pass != sc_pass || !out) compose_free();  // (its framebuffer was made for the old pass)
    sc_pass = pass;
    if (out) {
        hdr_pass = window_pass(sf.format, false, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        hdr_clear_pass = window_pass(sf.format, true, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);  // (compatible: hdr_fb serves both)
    }
    g_vk.sc_format = sf.format;
    g_vk.sc_extent = ext;
    if (out && !compose_make(ext)) {  // (no memory for it: SDR from now on, the swapchain made again)
        LOG("[hdr] could not create the %ux%u composition image: SDR\n", ext.width, ext.height);
        hdr_broken = true;
        create_swapchain();
        return;
    }
    PFN_vkGetSwapchainImagesKHR images = use_present_proxy() ? fg_api.images : vkGetSwapchainImagesKHR;
    VK_CHECK(images(g_vk.dev, g_vk.swapchain, &g_vk.sc_count, NULL));
    if (!g_vk.sc_count || g_vk.sc_count > sizeof g_vk.sc_images / sizeof *g_vk.sc_images)
        FATAL("[vk] unsupported swapchain image count %u\n", g_vk.sc_count);
    VK_CHECK(images(g_vk.dev, g_vk.swapchain, &g_vk.sc_count, g_vk.sc_images));
    for (uint32_t i = 0; i < g_vk.sc_count; i++) {
        VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_vk.sc_images[i],
                                    .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = sf.format,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VK_CHECK(vkCreateImageView(g_vk.dev, &vi, NULL, &g_vk.sc_views[i]));
        VkFramebufferCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                      .renderPass = out ? hdr_pass : sc_pass, .attachmentCount = 1,
                                      .pAttachments = &g_vk.sc_views[i], .width = ext.width, .height = ext.height, .layers = 1};
        VK_CHECK(vkCreateFramebuffer(g_vk.dev, &fi, NULL, out ? &hdr_fb[i] : &sc_fb[i]));
    }
    if (out) hdr_send_metadata(true);
    swapchain_ready = true;
    __atomic_store_n(&watch_extent, ((uint64_t)ext.width << 32) | ext.height, __ATOMIC_RELAXED);
    __atomic_store_n(&watch_mode, ci.presentMode, __ATOMIC_RELAXED);
    LOG("[vk] swapchain %ux%u, %u images, format %d%s, %s\n", ext.width, ext.height, g_vk.sc_count, sf.format,
        out == HDR_OUT_PQ ? " (HDR10)" : out == HDR_OUT_SCRGB ? " (scRGB)" : "", present_mode_name(ci.presentMode));
}

static void recreate_swapchain(void) {
    step_begin(STEP_SWAPCHAIN);
    vk_wait_seq(vk_pending_seq() - 1);
    vk_fg_wait();
    VK_CHECK(vkDeviceWaitIdle(g_vk.dev));
    // The vendor can finish queued presents while the old swapchain drains.
    if (fg_backend && sc_proxy && g_vk.swapchain) accumulate_presents(read_vendor_presents());
    create_swapchain();
    step_end();
}

VkRenderPass vk_window_pass(void) { return sc_pass; }

// ================================================================== frames
// Acquire semaphores rotate per frame in flight; a slot is reused once the submission that waited on it is done.
#define FRAMES 3
static VkSemaphore acquire_sem[FRAMES], done_sem[8];
static uint64_t slot_seq[FRAMES];
static int slot;

static VkSemaphore binary_semaphore(void) {
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore s;
    VK_CHECK(vkCreateSemaphore(g_vk.dev, &si, NULL, &s));
    return s;
}

typedef struct { uint32_t image; VkSemaphore acquired; bool direct; } Frame;
static Frame cur_frame;

// A window can be minimised after frame_begin checked it. While waiting under vk_lock, give exit_handler a
// chance to drain the device. Only retry when no image was acquired and the semaphore is still unsignalled.
static VkResult acquire_window_image(void) {
    PFN_vkAcquireNextImageKHR acquire = use_present_proxy() ? fg_api.acquire : vkAcquireNextImageKHR;
    VkResult r;
    step_begin(STEP_ACQUIRE);
    while ((r = acquire(g_vk.dev, g_vk.swapchain, 100000000ull, acquire_sem[slot], VK_NULL_HANDLE, &cur_frame.image)) == VK_TIMEOUT ||
           r == VK_NOT_READY) {
        if (vk_exiting()) break;
        if (SDL_GetWindowFlags(ui_window()) & SDL_WINDOW_MINIMIZED) {
            swapchain_ready = false;
            break;
        }
        if (r == VK_NOT_READY) SDL_DelayNS(200000);
    }
    step_end();
    return r;
}

// Acquire the next window image and begin its render pass (cleared to black). false: nothing to draw into.
static bool frame_begin(bool direct) {
    int w, h;
    SDL_GetWindowSizeInPixels(ui_window(), &w, &h);
    SDL_WindowFlags flags = SDL_GetWindowFlags(ui_window());
    __atomic_store_n(&watch_flags, flags, __ATOMIC_RELAXED);
    if (!w || !h || (flags & SDL_WINDOW_MINIMIZED)) {
        swapchain_ready = false;
        return false;
    }
    // All GPU mutations happen here under vk_lock(), after resolving the old
    // scene. Existing attachment caches defer old image destruction safely.
    int msaa = config_live_msaa();
    if (configured_msaa < 0) configured_msaa = g_graphics.msaa;
    if (msaa != configured_msaa && (!g_fsr_on || msaa == 1)) { vk_set_msaa((uint32_t)msaa); configured_msaa = msaa; }
    if (!swapchain_ready || !g_vk.swapchain || (uint32_t)w != g_vk.sc_extent.width || (uint32_t)h != g_vk.sc_extent.height ||
        config_live_vsync() != swapchain_vsync || hdr_wanted() != swapchain_hdr) recreate_swapchain();
    if (!swapchain_ready || !g_vk.swapchain) return false;
    slot = (slot + 1) % FRAMES;
    if (!acquire_sem[slot]) acquire_sem[slot] = binary_semaphore();
    vk_wait_seq(slot_seq[slot]);
    VkResult r = acquire_window_image();
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        recreate_swapchain();
        if (!swapchain_ready || !g_vk.swapchain) return false;
        r = acquire_window_image();  // reselect the owner after recreation
    }
    if (r == VK_TIMEOUT || r == VK_NOT_READY) return false;  // exiting or minimised, no image acquired
    if (r == VK_ERROR_DEVICE_LOST) vk_lost_report("device lost during acquire");
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { LOG("[vk] acquire failed: %d\n", r); return false; }
    cur_frame.acquired = acquire_sem[slot];
    slot_seq[slot] = vk_pending_seq();
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);  // (the game's image is complete before it is sampled)
    vk_step(cb, "the window picture, %ux%u", g_vk.sc_extent.width, g_vk.sc_extent.height);
    VkClearValue black = {.color.float32 = {0, 0, 0, 1}};
    cur_frame.direct = direct && g_hdr_out && !sc_proxy;
    VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = cur_frame.direct ? hdr_clear_pass : sc_pass,
                                .framebuffer = cur_frame.direct ? hdr_fb[cur_frame.image] : g_hdr_out ? compose_fb : sc_fb[cur_frame.image],
                                .renderArea = {{0, 0}, g_vk.sc_extent}, .clearValueCount = 1, .pClearValues = &black};
    vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp = {0, 0, (float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, 0, 1};
    VkRect2D sc = {{0, 0}, g_vk.sc_extent};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    return true;
}

// A screenshot being written: the window image's pixels (B8G8R8A8 or R8G8B8A8), made RGBA and saved as PNG.
typedef struct { char path[300]; uint8_t *px; uint32_t w, h; bool bgr, notify; uint16_t *half; } ShotJob;
static float half_to_float(uint16_t h) {
    uint32_t e = (h >> 10) & 31, m = h & 1023;
    float v = e == 0 ? ldexpf((float)m, -24) : e == 31 ? 65504.0f : ldexpf((float)(m | 1024), (int)e - 25);
    return h & 0x8000 ? -v : v;
}
static void *shot_thread(void *arg) {
    ShotJob *j = arg;
    if (j->px) {
        uint64_t n = (uint64_t)j->w * j->h;
        if (j->half) {
            for (uint64_t i = 0; i < n; i++) {
                for (int k = 0; k < 3; k++) {
                    float f = half_to_float(j->half[i * 4 + k]);
                    j->px[i * 4 + k] = !(f > 0.f) ? 0 : f >= 1.f ? 255 : (uint8_t)(f * 255.f + 0.5f);
                }
            }
        }
        for (uint64_t i = 0; j->bgr && i < n; i++) { uint8_t t = j->px[i * 4]; j->px[i * 4] = j->px[i * 4 + 2]; j->px[i * 4 + 2] = t; }
        for (uint64_t i = 0; i < n; i++) j->px[i * 4 + 3] = 255;
        if (vk_save_png(j->path, j->px, j->w, j->h) && j->notify) {
            int lang = config_language();
            overlay_notice_replace(settings_text(lang, "Screenshot saved"), j->path, 3000);  // (path: shots/<name>.png)
        }
    } else {
        LOG("[vk] saving %s failed: out of memory\n", j->path);
    }
    free(j->half);
    free(j->px);
    free(j);
    return NULL;
}

// End the window image's render pass and present it. shot_path: also save the window image as PNG.
static int64_t frame_end(const char *shot_path, bool shot_notify, bool *generated) {
    VkCommandBuffer cb = vk_cmd();
    vkCmdEndRenderPass(cb);
    bool native_hdr = g_hdr_out != HDR_OUT_NONE;
    bool fg = sc_proxy && vk_fg_available();
    VkFormat captured_format = g_vk.sc_format;
    uint32_t capture_w = g_vk.sc_extent.width, capture_h = g_vk.sc_extent.height;
    const FgFrame *scene = fg_scene_valid && !overlay_menu_open() && fg_scene.color.width == g_vk.sc_extent.width &&
                           fg_scene.color.height == g_vk.sc_extent.height ? &fg_scene : NULL;
    if (generated && fg && fg_backend == FG_DLSS) {
        int frames = g_config.dlss_frames < fg_max_frames ? g_config.dlss_frames : fg_max_frames;
        *generated = vk_dlss_fg_tag(cb, scene, frames, g_vk.sc_count);
    } else if (generated && fg && fg_backend == FG_FSR) {
        *generated = vk_fsr_fg_prepare(cb, scene, g_frames + 1, scene != NULL);
    }
    VkSpan shot = {0};
    uint32_t img = cur_frame.image;
    if (shot_path && native_hdr) {  // (HDR) the composition image (GENERAL): the SDR picture with the overlay
        uint32_t w = compose.width, h = compose.height;
        shot = vk_readback((uint64_t)w * h * 8);
        VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        VkBufferImageCopy rg = {.bufferOffset = shot.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
        vkCmdCopyImageToBuffer(cb, compose.image, VK_IMAGE_LAYOUT_GENERAL, shot.buf, 1, &rg);
    }
    if (native_hdr && cur_frame.direct) {
        hdr_send_metadata(false);
    } else if (native_hdr) {  // (HDR) the composition -> the window image (hdr.c)
        vk_full_barrier(cb);
        VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = hdr_pass,
                                    .framebuffer = hdr_fb[img], .renderArea = {{0, 0}, g_vk.sc_extent}};
        vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
        vk_hdr_encode(cb, hdr_pass, &compose);
        vkCmdEndRenderPass(cb);
        hdr_send_metadata(false);
    }
    if (shot_path && !native_hdr) {  // PRESENT_SRC -> TRANSFER_SRC, copy, back
        uint32_t w = g_vk.sc_extent.width, h = g_vk.sc_extent.height;
        shot = vk_readback((uint64_t)w * h * 4);
        VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                  .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                                  .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = g_vk.sc_images[img],
                                  .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        VkBufferImageCopy rg = {.bufferOffset = shot.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
        vkCmdCopyImageToBuffer(cb, g_vk.sc_images[img], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, shot.buf, 1, &rg);
        b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.dstAccessMask = 0;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    }
    if (!done_sem[img]) done_sem[img] = binary_semaphore();
    uint64_t seq = vk_pending_seq();
    if (generated && fg && fg_backend == FG_DLSS) vk_dlss_fg_submit_marker(true);
    step_begin(STEP_SUBMIT);
    vk_submit_extra(cur_frame.acquired, done_sem[img]);
    step_end();
    if (generated && fg && fg_backend == FG_DLSS) vk_dlss_fg_submit_marker(false);
    VkPresentInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .pWaitSemaphores = &done_sem[img],
                           .swapchainCount = 1, .pSwapchains = &g_vk.swapchain, .pImageIndices = &img};
    PFN_vkQueuePresentKHR present = use_present_proxy() ? fg_api.present : vkQueuePresentKHR;
    if (generated && fg && fg_backend == FG_DLSS) vk_dlss_fg_present_marker(true);
    step_begin(STEP_PRESENT);
    VkResult r = present(g_vk.queue, &pi);
    step_end();
    if (r == VK_ERROR_DEVICE_LOST) vk_lost_report("device lost during present");
    if (generated && fg && fg_backend == FG_DLSS) vk_dlss_fg_present_marker(false);
    // Read completed vendor presents even if this particular submit did not reach the screen.
    const int64_t presented = fg ? read_vendor_presents() : (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) recreate_swapchain();
    if (shot_path) {  // (the copy is taken here; the PNG is made on a thread of its own: encoding the window's size
                      // stalled the game ~0.8 s on a Retina Mac)
        vk_wait_seq(seq);
        ShotJob *j = malloc(sizeof *j);
        if (!j) { LOG("[vk] saving %s failed: out of memory\n", shot_path); return presented; }
        j->w = capture_w, j->h = capture_h;
        j->bgr = !native_hdr && (captured_format == VK_FORMAT_B8G8R8A8_UNORM || captured_format == VK_FORMAT_B8G8R8A8_SRGB);
        size_t pixels = (size_t)j->w * j->h;
        j->px = malloc(pixels * 4);
        j->half = native_hdr ? malloc(pixels * 8) : NULL;
        if (native_hdr && !j->half) { free(j->px); j->px = NULL; }
        if (j->half) memcpy(j->half, shot.ptr, pixels * 8);
        snprintf(j->path, sizeof j->path, "%s", shot_path);
        j->notify = shot_notify;
        pthread_t th;
        if (j->px && !native_hdr) memcpy(j->px, shot.ptr, (size_t)j->w * j->h * 4);
        if (!j->px || pthread_create(&th, NULL, shot_thread, j) != 0) shot_thread(j);
        else pthread_detach(th);
    }
    return presented;
}

static void *loading_screen(void *unused) {
    (void)unused;
    unsigned frames = 0;
    for (;;) {
        vk_lock();
        if (g_frames || !config_loading_indicator()) {
            vk_unlock();
            LOG("[vk] loading indicator: %u startup frame(s)\n", frames);
            return NULL;
        }
        if (frame_begin(false)) {
            OverlayTarget target = {g_vk.inst, g_vk.phys, g_vk.dev, g_vk.qfam, g_vk.queue, g_vk.pcache, sc_pass,
                                    g_vk.sc_extent.width, g_vk.sc_extent.height};
            overlay_loading(vk_cmd(), &target);
            frame_end(NULL, false, NULL);
            frames++;
        }
        vk_unlock();
        SDL_Delay(33);
    }
}

void backend_loading_screen(void) {
    if (!config_loading_indicator() || getenv("MHGU_NO_LOADING_SCREEN")) return;
    pthread_t thread;
    if (pthread_create(&thread, NULL, loading_screen, NULL) == 0) pthread_detach(thread);
}

static void sample_frame_rates(int64_t presented, bool generated) {
    uint64_t now = plat_now_ns();
    if (!sample_start_ns || now - sample_start_ns > 3000000000ull) {
        sample_start_ns = now;
        sampled_rendered = sampled_presented = 0;
        sampled_fg_frames = sampled_unknown_counts = 0;
        fg_in_last_sample = false;
        render_fps = present_fps = 0;
    } else {
        ++sampled_rendered;
        accumulate_presents(presented);
        sampled_fg_frames += generated;
        uint64_t elapsed = now - sample_start_ns;
        if (elapsed >= 1000000000ull) {
            render_fps = (int)((sampled_rendered * 1000000000ull + elapsed / 2) / elapsed);
            present_fps = sampled_unknown_counts ? -1 :
                          (int)((sampled_presented * 1000000000ull + elapsed / 2) / elapsed);
            fg_in_last_sample = sampled_fg_frames != 0;
            if (fg_backend && getenv("MHGU_FPS"))
                LOG("[fg] %s: %d rendered fps, %d presented fps (%u/%llu frames submitted for generation, %u unavailable counts)\n",
                    fg_backend == FG_DLSS ? "DLSS" : "FSR", render_fps, present_fps, sampled_fg_frames,
                    (unsigned long long)sampled_rendered, sampled_unknown_counts);
            sampled_rendered = sampled_presented = 0;
            sampled_fg_frames = sampled_unknown_counts = 0;
            sample_start_ns = now;
        }
    }
    int status = g_graphics.hdr ? FG_STATUS_HDR : !fg_backend ? (g_config.frame_generation ? FG_STATUS_UNAVAILABLE : FG_STATUS_OFF)
               : fg_in_last_sample ? FG_STATUS_ACTIVE : FG_STATUS_WAITING;
    config_fg_report(status, vk_fg_available() ? fg_max_frames + 1 : 0, render_fps, present_fps);
}

bool vk_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    SDL_Surface *s = SDL_CreateSurfaceFrom((int)w, (int)h, SDL_PIXELFORMAT_ABGR8888, (void *)rgba, (int)w * 4);
    bool ok = s && SDL_SavePNG(s, path);
    if (!ok) LOG("[vk] saving %s failed: %s\n", path, SDL_GetError());
    else LOG("[vk] saved %s (%ux%u)\n", path, w, h);
    SDL_DestroySurface(s);
    return ok;
}

// ================================================================== presentation (nvnQueuePresentTexture)
void vk_present_draw(VkCommandBuffer cb, TexBackend *b, float vx, float vy, float vw, float vh);  // (exec.c)

void vk_present_draw_hdr(VkCommandBuffer cb, VkRenderPass rp, TexBackend *b, float vx, float vy, float vw, float vh);

uint64_t vk_frame_counter(void) { return __atomic_load_n(&g_frames, __ATOMIC_RELAXED); }

// The MHGU_SHOT_AT list: is this frame one of them?
static bool shot_frame(uint64_t f) {
    static const char *list = (const char *)1;
    if (list == (const char *)1) list = getenv("MHGU_SHOT_AT");
    for (const char *p = list; p && *p;) {
        if ((uint64_t)strtoull(p, (char **)&p, 10) == f) return true;
        if (*p == ',') p++; else break;
    }
    return false;
}

static VkImageView user_texture_view(uint32_t texture, const void *view) {
    if (!kernel_mapped(texture, 8)) return VK_NULL_HANDLE;
    NvnTexture *t = HOST(NvnTexture, texture);
    if (!t) return VK_NULL_HANDLE;
    vk_ms_resolve(vk_tex(t, false));
    return vk_view(t, (const NvnTextureView *)view, view != NULL, false, TEXTYPE_2D);
}

void backend_present(NvnTexture *t) {
    extern void vi_apply_framerate(void);
    vi_apply_framerate();
    vk_lock();
    vk_fg_begin_scene();
    if (vk_hdr_tracking()) vk_hdr_present(t);
    if (g_fsr_on) t = vk_fsr_present(t);  // FSR: its output-size picture with the HUD (fsr.c)
    TexBackend *b = vk_tex(t, true);
    b->presented = true;
    vk_end_pass();
    vk_ms_resolve(b);
    vk_hdr_analyze(vk_cmd(), b);
    overlay_user_textures_prepare(user_texture_view);
    static int force_compose = -1;
    if (force_compose < 0) force_compose = getenv("MHGU_HDR_COMPOSE") != NULL;
    bool direct = g_hdr_out && !sc_proxy && !force_compose && !g_graphics.hdr_analysis &&
                  !overlay_busy() && !host_input_screenshot_pending() && !shot_frame(g_frames + 1);
    int64_t presented = 0;
    bool generated = false;
    if (frame_begin(direct)) {
        // the game's image, as large as fits with its aspect ratio, centred
        double ww = g_vk.sc_extent.width, wh = g_vk.sc_extent.height, s = fmin(ww / b->width, wh / b->height);
        double vw = b->width * s, vh = b->height * s;
        float x = (float)((ww - vw) / 2), y = (float)((wh - vh) / 2);
        if (cur_frame.direct) {
            vk_present_draw_hdr(vk_cmd(), hdr_clear_pass, b, x, y, (float)vw, (float)vh);
        } else {
            vk_present_draw(vk_cmd(), b, x, y, (float)vw, (float)vh);
            OverlayTarget ot = {g_vk.inst, g_vk.phys, g_vk.dev, g_vk.qfam, g_vk.queue, g_vk.pcache, sc_pass,
                                g_vk.sc_extent.width, g_vk.sc_extent.height};
            overlay_draw(vk_cmd(), &ot);  // (Forge plugins' ImGui overlay, over the game: runtime/overlay.cpp)
            char path[300];
            static unsigned shot_held;
            bool notify;
            int request = host_input_screenshot(path, sizeof path, shot_held < 8 && overlay_notice_drawn(), &notify);
            bool shot = request == HOST_SHOT_READY;
            if (request == HOST_SHOT_WAIT) {
                shot_held++;
                overlay_notice_hold(true);
            } else {
                if (shot_held) {
                    shot_held = 0;
                    overlay_notice_hold(false);
                }
                if (!shot && shot_frame(g_frames + 1)) {
                    snprintf(path, sizeof path, "shots/frame_%05llu.png", (unsigned long long)(g_frames + 1));
                    shot = true;
                }
            }
            if (shot) mkdir("shots", 0755);
            presented = frame_end(shot ? path : NULL, notify, &generated);
        }
        if (cur_frame.direct) presented = frame_end(NULL, false, &generated);
    } else {
        vk_submit_extra(VK_NULL_HANDLE, VK_NULL_HANDLE);
    }
    sample_frame_rates(presented, generated);
    vk_fg_clear_scene();
    fg_token = false;
    g_present_count = __atomic_add_fetch(&g_frames, 1, __ATOMIC_RELAXED);
    vk_graphics_apply();
    if (!g_graphics.hdr) hdr_broken = false;
    if (swapchain_ready && hdr_wanted() != swapchain_hdr) recreate_swapchain();
    {   // (debug) MHGU_CONTROL "dump": the next whole frame's passes (exec.c dump_pass)
        extern volatile int g_dump_active, g_dump_request;
        extern int g_dump_no, g_dump_frame;
        static int left;
        if (g_dump_active) {
            LOG("[dump] frame %d done\n", g_dump_frame);
            if (--left > 0) { g_dump_frame++; g_dump_no = 0; }
            else g_dump_active = 0;
        } else if (g_dump_request) { left = g_dump_request; g_dump_request = 0; g_dump_no = 0; g_dump_frame = 0; g_dump_active = 1; }
    }
    {   // (debug) MHGU_CONTROL "hudtrace": the next whole frame's HUD quads (exec.c cbuf_info)
        extern volatile int g_hudtrace_active, g_hudtrace_request;
        if (g_hudtrace_active) { LOG("[hud] frame done\n"); g_hudtrace_active--; }  // (2: the frame recorded next may run late)
        else if (g_hudtrace_request) { g_hudtrace_request = 0; g_hudtrace_active = 2; }
    }
    { void vk_gpuprof_frame(void); vk_gpuprof_frame(); }  // (debug) MHGU_CONTROL "gpuprof"
    vk_unlock();
    static int fps = -1;
    if (fps < 0) fps = getenv("MHGU_FPS") != NULL;
    static uint64_t t0, n0;
    uint64_t now = plat_now_ns();
    if (!t0) t0 = now;
    if (now - t0 >= 2000000000ull) {
        if (fps) LOG("[vk] %.1f fps (frame %llu)\n", (g_frames - n0) * 1e9 / (double)(now - t0), (unsigned long long)g_frames);
        t0 = now, n0 = g_frames;
    }
}

// ================================================================== init
void vk_exec_init(void);
void vk_shaders_init(void);

// exit() from any thread. The atexit chain is the danger: SDL_Quit and libnvidia's own destructors tear the
// driver down while other threads are still inside nvnQueueSubmitCommands / vkWaitSemaphores (the exit-time
// SIGSEGV in libnvidia-glcore). So: park the guest threads (vk_lock), drain what is in flight, let the GPU
// finish, keep the pipeline cache, and terminate before DLL detach can reenter the driver.
static void exit_handler(void) {
    vk_exit_thread = pthread_self();
    __atomic_store_n(&exiting, true, __ATOMIC_RELEASE);
    if (g_vk.dev && !vk_held) {  // (inside a submission already: the holder is us, don't self-lock)
        pthread_mutex_lock(&g_vk_mutex);
        pthread_mutex_unlock(&g_vk_mutex);
    }
    if (g_vk.dev) {
        vk_fg_wait();
        vkDeviceWaitIdle(g_vk.dev);
        pipeline_cache_save();
    }
    engine_modules_shutdown();
    fflush(stdout);
    fflush(stderr);
    plat_exit_without_teardown(rt_exit_status());
}

static void window_state(char *out, size_t n) {
    uint64_t ext = __atomic_load_n(&watch_extent, __ATOMIC_RELAXED);
    uint64_t flags = __atomic_load_n(&watch_flags, __ATOMIC_RELAXED);
    const char *mode = present_mode_name(__atomic_load_n(&watch_mode, __ATOMIC_RELAXED));
    snprintf(out, n, "swapchain %ux%u %s; window %s, %s%s%s", (unsigned)(ext >> 32), (unsigned)ext, mode,
             flags & SDL_WINDOW_FULLSCREEN ? "fullscreen" : "windowed",
             flags & SDL_WINDOW_INPUT_FOCUS ? "focused" : "not focused",
             flags & SDL_WINDOW_MINIMIZED ? ", minimised" : "", flags & SDL_WINDOW_OCCLUDED ? ", occluded" : "");
}

// Twice a second: a window call stuck for 5 s (once per stall), and once the game has presented, no frame for 10 s
// while no window call is stuck (once per stall: the game waits elsewhere), with whether the renderer's lock is free.
static void *stall_watch(void *arg) {
    (void)arg;
    uint64_t told_seq = 0, frames = 0, frames_t = plat_now_ns();
    bool told_frames = false;
    for (;;) {
        SDL_Delay(500);
        if (vk_exiting()) return NULL;
        uint64_t now = plat_now_ns(), f = __atomic_load_n(&g_frames, __ATOMIC_RELAXED);
        int s = __atomic_load_n(&step_now, __ATOMIC_ACQUIRE);
        uint64_t seq = __atomic_load_n(&step_seq, __ATOMIC_RELAXED), t0 = __atomic_load_n(&step_t0, __ATOMIC_RELAXED);
        char state[200];
        if (s && seq != told_seq && now > t0 && now - t0 >= STUCK_NS) {
            told_seq = seq;
            window_state(state, sizeof state);
            LOG("[vk] stuck %.0f s %s: %s\n", (now - t0) / 1e9, step_names[s], state);
        }
        if (f != frames) {
            if (told_frames) LOG("[vk] frames again after %.1f s\n", (now - frames_t) / 1e9);
            frames = f, frames_t = now, told_frames = false;
        } else if (f && !s && !told_frames && now - frames_t >= 2 * STUCK_NS) {
            told_frames = true;
            bool free = pthread_mutex_trylock(&g_vk_mutex) == 0;
            if (free) pthread_mutex_unlock(&g_vk_mutex);
            window_state(state, sizeof state);
            LOG("[vk] no frame for 10 s, not in a window call (renderer lock %s): %s\n", free ? "free" : "held", state);
        }
    }
}

void backend_init(void) {
    static bool done;
    if (done) return;
    done = true;
    vk_graphics_init();
    if (!ui_window()) FATAL("no window\n");
    fsr_fg_loaded = g_config.frame_generation == FG_FSR && vk_fsr_fg_load();
    // Only one interposer can own Vulkan presentation. Start Streamline for SR even with FG off.
    bool sl_available = vk_sl_load(g_config.frame_generation == FG_DLSS, vk_ngx_official_nr_path());
    sl_loaded = sl_available && !fsr_fg_loaded;
    if (g_config.frame_generation != FG_OFF && !sl_loaded && !fsr_fg_loaded)
        LOG("[fg] selected Vulkan frame-generation runtime unavailable\n");
    create_instance();
#ifdef _WIN32
    if (sl_loaded) {
        void *hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(ui_window()), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
        if (!vk_sl_window_surface(g_vk.inst, hwnd, &g_vk.surface)) {
            LOG("[streamline] could not register the Vulkan window surface\n");
            sl_loaded = false;
        }
    }
#endif
    if (!g_vk.surface && !SDL_Vulkan_CreateSurface(ui_window(), g_vk.inst, NULL, &g_vk.surface))
        FATAL("SDL_Vulkan_CreateSurface: %s\n", SDL_GetError());
    pick_device();
    if (sl_available) vk_sl_probe(g_vk.phys);
    create_device();
    vk_ngx_probe_nr();
    bool dlss_sr = g_vk.fsr_storage_wo_format &&
                   ((vk_sl_active() && vk_sl_sr_available()) || (vk_ngx_init() && vk_ngx_sr_ready()));
    config_dlss_support(dlss_sr, vk_sl_fg_supported());
    vk_exec_init();
    vk_shaders_init();
    vk_fsr_init();  // shared scene preparation and the selected upscaler
    // The guest caches this once at boot. Subsequent size changes are host-side.
    if (config_temporal_for(&g_graphics)) memcpy(g_render_size, g_graphics_render, sizeof g_render_size);
    vk_graphics_update_scale();
    config_graphics_dimensions(g_graphics_render, g_graphics_output, true);
    pthread_t watch;
    if (pthread_create(&watch, NULL, stall_watch, NULL) == 0) pthread_detach(watch);
    step_begin(STEP_SWAPCHAIN);
    create_swapchain();
    step_end();
    config_fg_report(g_graphics.hdr ? FG_STATUS_HDR : fg_backend ? FG_STATUS_WAITING : g_config.frame_generation ? FG_STATUS_UNAVAILABLE : FG_STATUS_OFF,
                     vk_fg_available() ? fg_max_frames + 1 : 0, 0, 0);
    atexit(exit_handler);
}
