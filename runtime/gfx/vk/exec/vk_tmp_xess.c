// Intel XeSS Super Resolution (MKW_TEMPORAL=xess) through Intel's native Vulkan API (libxess.dll on Windows,
// optional libxess.so on Linux), using the MIT-licensed public headers in runtime/third_party/xess_sdk/.
//
// XeSS runs on any Vulkan 1.3 GPU (Intel XMX on Arc, DP4a on AMD, NVIDIA and older Intel). Unlike FSR 3.1, XeSS
// asks for its own Vulkan instance/device extensions and features before device creation, so turning MKW_TEMPORAL
// to xess from another engine applies at the next start (the same rule as DLSS and Linux FSR 4).
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

#define XESS_TYPES_ONLY
#include "xess/xess_vk.h"

#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include "vk.h"
#include "vk_temporal.h"

#define XESS_MAX_VIEWS 4

typedef xess_result_t (*PFN_xessGetVersion)(xess_version_t *);
typedef xess_result_t (*PFN_xessVKGetRequiredInstanceExtensions)(uint32_t *, const char *const **, uint32_t *);
typedef xess_result_t (*PFN_xessVKGetRequiredDeviceExtensions)(VkInstance, VkPhysicalDevice, uint32_t *,
                                                               const char *const **);
typedef xess_result_t (*PFN_xessVKGetRequiredDeviceFeatures)(VkInstance, VkPhysicalDevice, void **);
typedef xess_result_t (*PFN_xessVKCreateContext)(VkInstance, VkPhysicalDevice, VkDevice, xess_context_handle_t *);
typedef xess_result_t (*PFN_xessVKInit)(xess_context_handle_t, const xess_vk_init_params_t *);
typedef xess_result_t (*PFN_xessVKExecute)(xess_context_handle_t, VkCommandBuffer, const xess_vk_execute_params_t *);
typedef xess_result_t (*PFN_xessDestroyContext)(xess_context_handle_t);
typedef xess_result_t (*PFN_xessSetJitterScale)(xess_context_handle_t, float, float);
typedef xess_result_t (*PFN_xessSetVelocityScale)(xess_context_handle_t, float, float);
typedef xess_result_t (*PFN_xessSetLoggingCallback)(xess_context_handle_t, xess_logging_level_t,
                                                    xess_app_log_callback_t);

typedef struct {
    xess_context_handle_t ctx;
    uint32_t ow, oh;
    xess_quality_settings_t quality;
    int hdr;
} XessView;

static struct {
    int tried;
    int loaded;
    int device_ready;   // device created with XeSS's required extensions and features
    int failed;         // fatal init/context error on this device: do not spam every frame
    int fails;
    void *lib;
    xess_version_t ver;
    PFN_xessGetVersion get_version;
    PFN_xessVKGetRequiredInstanceExtensions req_inst_exts;
    PFN_xessVKGetRequiredDeviceExtensions req_dev_exts;
    PFN_xessVKGetRequiredDeviceFeatures req_dev_feats;
    PFN_xessVKCreateContext create_ctx;
    PFN_xessVKInit init_ctx;
    PFN_xessVKExecute execute;
    PFN_xessDestroyContext destroy_ctx;
    PFN_xessSetJitterScale set_jitter_scale;
    PFN_xessSetVelocityScale set_vel_scale;
    PFN_xessSetLoggingCallback set_log_cb;
    XessView views[XESS_MAX_VIEWS];
} X;

static int file_exists(const char *path) {
    if (!path || !*path) return 0;
#ifdef _WIN32
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
#else
    return access(path, R_OK) == 0;
#endif
}

// Search order: MKW_XESS_LIBRARY override, beside mkw(.exe) on Windows (or game folder first on Linux, where the
// AppImage directory is read-only), then the other folder.
int vk_tmp_xess_library_path(char *out, size_t cap) {
    const char *ov = cfg_get("MKW_XESS_LIBRARY");
    if (ov && *ov) {
        if (file_exists(ov)) {
            snprintf(out, cap, "%s", ov);
            return 1;
        }
        return 0;
    }
    char exe_dir[PLAT_PATH_MAX] = "";
    if (plat_exe_path(exe_dir, sizeof exe_dir)) {
        char *sep = plat_last_sep(exe_dir);
        if (sep) *sep = 0;
        else exe_dir[0] = 0;
    }
    const char *game_dir = cfg_game_dir();
#ifdef _WIN32
    const char *dirs[2] = {exe_dir, game_dir};
    const char *name = "libxess.dll";
    const char sep = '\\';
#else
    const char *dirs[2] = {game_dir, exe_dir};
    const char *name = "libxess.so";
    const char sep = '/';
#endif
    for (int i = 0; i < 2; i++) {
        if (!dirs[i] || !*dirs[i]) continue;
        snprintf(out, cap, "%s%c%s", dirs[i], sep, name);
        if (file_exists(out)) return 1;
    }
    return 0;
}

static void *lib_sym(void *lib, const char *name) {
#ifdef _WIN32
    return (void *)GetProcAddress((HMODULE)lib, name);
#else
    return dlsym(lib, name);
#endif
}

int vk_tmp_xess_load(void) {
    if (X.tried) return X.loaded;
    X.tried = 1;
    char path[PLAT_PATH_MAX] = "";
    int found = vk_tmp_xess_library_path(path, sizeof path);
#ifdef _WIN32
    if (!found) {
        rt_log("xess: libxess.dll not found (selecting XeSS in the menu downloads it)");
        return 0;
    }
    X.lib = (void *)LoadLibraryA(path);
#else
    if (found) X.lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    else X.lib = dlopen("libxess.so", RTLD_NOW | RTLD_LOCAL);
#endif
    if (!X.lib) {
        if (found) rt_log("xess: failed to load %s", path);
        return 0;
    }
    X.get_version = (PFN_xessGetVersion)lib_sym(X.lib, "xessGetVersion");
    X.req_inst_exts = (PFN_xessVKGetRequiredInstanceExtensions)lib_sym(X.lib, "xessVKGetRequiredInstanceExtensions");
    X.req_dev_exts = (PFN_xessVKGetRequiredDeviceExtensions)lib_sym(X.lib, "xessVKGetRequiredDeviceExtensions");
    X.req_dev_feats = (PFN_xessVKGetRequiredDeviceFeatures)lib_sym(X.lib, "xessVKGetRequiredDeviceFeatures");
    X.create_ctx = (PFN_xessVKCreateContext)lib_sym(X.lib, "xessVKCreateContext");
    X.init_ctx = (PFN_xessVKInit)lib_sym(X.lib, "xessVKInit");
    X.execute = (PFN_xessVKExecute)lib_sym(X.lib, "xessVKExecute");
    X.destroy_ctx = (PFN_xessDestroyContext)lib_sym(X.lib, "xessDestroyContext");
    X.set_jitter_scale = (PFN_xessSetJitterScale)lib_sym(X.lib, "xessSetJitterScale");
    X.set_vel_scale = (PFN_xessSetVelocityScale)lib_sym(X.lib, "xessSetVelocityScale");
    X.set_log_cb = (PFN_xessSetLoggingCallback)lib_sym(X.lib, "xessSetLoggingCallback");
    if (!X.req_inst_exts || !X.req_dev_exts || !X.req_dev_feats || !X.create_ctx || !X.init_ctx || !X.execute ||
        !X.destroy_ctx) {
        rt_log("xess: %s is missing Vulkan entry points", found ? path : "libxess.so");
#ifdef _WIN32
        FreeLibrary((HMODULE)X.lib);
#else
        dlclose(X.lib);
#endif
        X.lib = NULL;
        return 0;
    }
    if (X.get_version) X.get_version(&X.ver);
    X.loaded = 1;
    rt_log("xess: loaded %s (SDK %u.%u.%u)", found ? path : "libxess.so", X.ver.major, X.ver.minor, X.ver.patch);
    return 1;
}

static int xess_wants_start(void) {
    const char *ov = cfg_get("MKW_XESS_INIT");
    if (ov && !strcmp(ov, "0")) return 0;
    if (ov && !strcmp(ov, "1")) return 1;
    return vk_tmp_engine() == VK_TMP_XESS;
}

int vk_tmp_xess_available(void) { return X.loaded && X.device_ready && !X.failed; }

int vk_tmp_xess_menu_state(void) {
    if (vk_tmp_xess_available()) return 0;
    char path[PLAT_PATH_MAX];
    int has_lib = X.loaded || vk_tmp_xess_library_path(path, sizeof path);
    if (!has_lib) return 2;
    if (vk_ctx() && !X.device_ready) return 1;   // library is present; device was created without XeSS extensions
    return X.failed ? 2 : 0;
}

static void add_ext_unique(const char **ext, uint32_t *n, uint32_t max, const char *name) {
    for (uint32_t i = 0; i < *n; i++)
        if (!strcmp(ext[i], name)) return;
    if (*n < max) ext[(*n)++] = name;
}

static int ext_in_list(const VkExtensionProperties *have, uint32_t nhave, const char *name) {
    for (uint32_t i = 0; i < nhave; i++)
        if (!strcmp(have[i].extensionName, name)) return 1;
    return 0;
}

void vk_tmp_xess_instance_exts(const char **ext, uint32_t *n, uint32_t max) {
    if (!xess_wants_start() || !vk_tmp_xess_load()) return;
    uint32_t cnt = 0, min_api = 0;
    const char *const *req = NULL;
    xess_result_t r = X.req_inst_exts(&cnt, &req, &min_api);
    if (r != XESS_RESULT_SUCCESS) {
        rt_log("xess: xessVKGetRequiredInstanceExtensions failed (%d)", (int)r);
        return;
    }
    for (uint32_t i = 0; i < cnt; i++) add_ext_unique(ext, n, max, req[i]);
    rt_log("xess: added %u Vulkan instance extension(s)", cnt);
}

void vk_tmp_xess_device_exts(VkInstance inst, VkPhysicalDevice phys, const VkExtensionProperties *have, uint32_t nhave,
                             const char **ext, uint32_t *n, uint32_t max) {
    if (!xess_wants_start() || !vk_tmp_xess_load()) return;
    uint32_t cnt = 0;
    const char *const *req = NULL;
    xess_result_t r = X.req_dev_exts(inst, phys, &cnt, &req);
    if (r != XESS_RESULT_SUCCESS) {
        rt_log("xess: xessVKGetRequiredDeviceExtensions failed (%d)", (int)r);
        X.failed = 1;
        return;
    }
    uint32_t missing = 0;
    for (uint32_t i = 0; i < cnt; i++) {
        if (!ext_in_list(have, nhave, req[i])) {
            rt_log("xess: GPU driver lacks required device extension %s", req[i]);
            missing++;
            continue;
        }
        add_ext_unique(ext, n, max, req[i]);
    }
    if (missing) {
        X.failed = 1;
        return;
    }
    X.device_ready = 1;
    rt_log("xess: added %u Vulkan device extension(s)", cnt);
}

void vk_tmp_xess_device_features(VkInstance inst, VkPhysicalDevice phys, void **features_chain) {
    if (!X.loaded || !X.device_ready || X.failed) return;
    xess_result_t r = X.req_dev_feats(inst, phys, features_chain);
    if (r != XESS_RESULT_SUCCESS) {
        rt_log("xess: xessVKGetRequiredDeviceFeatures failed (%d)", (int)r);
        X.device_ready = 0;
        X.failed = 1;
    }
}

static void xess_log_cb(const char *msg, xess_logging_level_t level) {
    if (level >= XESS_LOGGING_LEVEL_WARNING) rt_log("xess[sdk]: %s", msg ? msg : "");
}

int vk_tmp_xess_quality_for_name(const char *name) {
    if (!name) return XESS_QUALITY_SETTING_QUALITY;
    if (!strcmp(name, "native")) return XESS_QUALITY_SETTING_AA;
    if (!strcmp(name, "quality")) return XESS_QUALITY_SETTING_QUALITY;
    if (!strcmp(name, "balanced")) return XESS_QUALITY_SETTING_BALANCED;
    if (!strcmp(name, "performance")) return XESS_QUALITY_SETTING_PERFORMANCE;
    if (!strcmp(name, "ultra")) return XESS_QUALITY_SETTING_ULTRA_PERFORMANCE;
    return XESS_QUALITY_SETTING_QUALITY;
}

uint32_t vk_tmp_xess_init_flags(int hdr) {
    // MKW depth is 0 near, 1 far (non-inverted), motion vectors are render-res in pixels (unjittered, non-NDC).
    return hdr ? (uint32_t)XESS_INIT_FLAG_NONE : (uint32_t)XESS_INIT_FLAG_LDR_INPUT_COLOR;
}

static void defer_destroy_ctx(void *arg) {
    if (arg && X.destroy_ctx) X.destroy_ctx((xess_context_handle_t)arg);
}

static xess_context_handle_t ensure_view(unsigned view, uint32_t ow, uint32_t oh, int hdr) {
    if (view >= XESS_MAX_VIEWS) view = 0;
    XessView *v = &X.views[view];
    xess_quality_settings_t q = (xess_quality_settings_t)vk_tmp_xess_quality_for_name(cfg_value("MKW_TEMPORAL_QUALITY"));
    if (v->ctx && v->ow == ow && v->oh == oh && v->quality == q && v->hdr == hdr) return v->ctx;
    if (v->ctx) {
        vk_tmp_defer(defer_destroy_ctx, v->ctx);
        v->ctx = NULL;
    }
    const VkCtx *c = vk_ctx();
    if (!c || !c->device) return NULL;
    xess_context_handle_t ctx = NULL;
    xess_result_t r = X.create_ctx(c->instance, c->phys, c->device, &ctx);
    if (r != XESS_RESULT_SUCCESS || !ctx) {
        rt_log("xess: xessVKCreateContext failed (%d)", (int)r);
        X.failed = 1;
        return NULL;
    }
    if (X.set_log_cb) X.set_log_cb(ctx, XESS_LOGGING_LEVEL_WARNING, xess_log_cb);
    xess_vk_init_params_t ip;
    memset(&ip, 0, sizeof ip);
    ip.outputResolution.x = ow;
    ip.outputResolution.y = oh;
    ip.qualitySetting = q;
    ip.initFlags = vk_tmp_xess_init_flags(hdr);
    r = X.init_ctx(ctx, &ip);
    if (r != XESS_RESULT_SUCCESS) {
        rt_log("xess: xessVKInit (%ux%u, q=%d, hdr=%d) failed (%d)", ow, oh, (int)q, hdr, (int)r);
        X.destroy_ctx(ctx);
        X.failed = 1;
        return NULL;
    }
    if (X.set_jitter_scale) X.set_jitter_scale(ctx, 1.0f, 1.0f);
    if (X.set_vel_scale) X.set_vel_scale(ctx, 1.0f, 1.0f);
    v->ctx = ctx, v->ow = ow, v->oh = oh, v->quality = q, v->hdr = hdr;
    rt_log("xess: context view %u ready (%ux%u, quality=%s%s)", view, ow, oh, cfg_value("MKW_TEMPORAL_QUALITY"),
           hdr ? ", HDR" : "");
    return ctx;
}

static VkImageAspectFlags aspect_for_fmt(VkFormat fmt) {
    return (fmt == VK_FORMAT_D32_SFLOAT || fmt == VK_FORMAT_D32_SFLOAT_S8_UINT || fmt == VK_FORMAT_D24_UNORM_S8_UINT ||
            fmt == VK_FORMAT_D16_UNORM)
               ? VK_IMAGE_ASPECT_DEPTH_BIT
               : VK_IMAGE_ASPECT_COLOR_BIT;
}

static xess_vk_image_view_info make_view_info(const VkTmpPic *p) {
    xess_vk_image_view_info vi;
    memset(&vi, 0, sizeof vi);
    vi.imageView = p->view;
    vi.image = p->img;
    vi.subresourceRange.aspectMask = aspect_for_fmt(p->fmt);
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    vi.format = p->fmt;
    vi.width = p->w;
    vi.height = p->h;
    return vi;
}

static void transition_inputs(VkCommandBuffer cb, const VkTmpPic *color, const VkTmpPic *depth, const VkTmpPic *mv,
                              VkImageLayout old_l, VkImageLayout new_l, VkAccessFlags src_a, VkAccessFlags dst_a) {
    VkImageMemoryBarrier b[3];
    const VkTmpPic *pics[3] = {color, depth, mv};
    for (int i = 0; i < 3; i++) {
        memset(&b[i], 0, sizeof b[i]);
        b[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b[i].srcAccessMask = src_a;
        b[i].dstAccessMask = dst_a;
        b[i].oldLayout = old_l;
        b[i].newLayout = new_l;
        b[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b[i].image = pics[i]->img;
        b[i].subresourceRange.aspectMask = aspect_for_fmt(pics[i]->fmt);
        b[i].subresourceRange.levelCount = 1;
        b[i].subresourceRange.layerCount = 1;
    }
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                         NULL, 3, b);
}

int vk_tmp_xess_upscale(VkCommandBuffer cb, const VkTmpPic *color, const VkTmpPic *depth, const VkTmpPic *mv,
                        const VkTmpPic *out, float jx, float jy, int reset, int hdr, unsigned view) {
    if (!vk_tmp_xess_available()) return 0;
    xess_context_handle_t ctx = ensure_view(view, out->w, out->h, hdr);
    if (!ctx) return 0;

    // XeSS requires SHADER_READ_ONLY_OPTIMAL for inputs and GENERAL for output.
    transition_inputs(cb, color, depth, mv, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT, VK_ACCESS_SHADER_READ_BIT);

    xess_vk_execute_params_t ep;
    memset(&ep, 0, sizeof ep);
    ep.colorTexture = make_view_info(color);
    ep.depthTexture = make_view_info(depth);
    ep.velocityTexture = make_view_info(mv);
    ep.outputTexture = make_view_info(out);
    ep.jitterOffsetX = jx;
    ep.jitterOffsetY = jy;
    ep.exposureScale = 1.0f;
    ep.resetHistory = reset ? 1u : 0u;
    ep.inputWidth = color->w;
    ep.inputHeight = color->h;

    xess_result_t r = X.execute(ctx, cb, &ep);

    transition_inputs(cb, color, depth, mv, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                      VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);

    if (r != XESS_RESULT_SUCCESS) {
        if (X.fails++ < 8) rt_log("xess: xessVKExecute failed (%d) (%ux%u -> %ux%u)", (int)r, color->w, color->h,
                                  out->w, out->h);
        return 0;
    }
    return 1;
}

void vk_tmp_xess_shutdown(void) {
    for (int i = 0; i < XESS_MAX_VIEWS; i++) {
        if (X.views[i].ctx && X.destroy_ctx) X.destroy_ctx(X.views[i].ctx);
        memset(&X.views[i], 0, sizeof X.views[i]);
    }
    X.device_ready = 0;
    X.failed = 0;
    X.fails = 0;
}
