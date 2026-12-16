// Intel Xe Low Latency (MKW_XELL=off|on) through libxell.dll on Windows (via vk_d3d12_bridge.h).
//
// Follows the same lock-free enter()/leave() shutdown scheme as vk_antilag.c and vk_reflex_frame.c so xellSleep() on
// the game thread never blocks presents on the present thread.
#include "vk_xell.h"

#include <stdio.h>
#include <string.h>

extern "C" {
#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include "vk.h"
#include "vk_d3d12_bridge.h"
#include "vk_reflex_frame.h"
}

#ifndef _WIN32

extern "C" {
void vk_xell_init(void) {}
int vk_xell_available(void) { return 0; }
int vk_xell_menu_state(void) {
    return strcmp(cfg_value("MKW_XELL"), "on") ? 0 : 2;
}
void *vk_xell_context(void) { return nullptr; }
void vk_xell_frame_start(uint64_t id) { (void)id; }
void vk_xell_frame_end(uint64_t id) { (void)id; }
void vk_xell_submitted(uint64_t id) { (void)id; }
void vk_xell_present_start(uint64_t id) { (void)id; }
void vk_xell_present_end(uint64_t id) { (void)id; }
void vk_xell_shutdown(void) {}
}

#else

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>

#include "xell/xell_d3d12.h"

typedef xell_result_t (*PFN_xellD3D12CreateContext)(ID3D12Device *, xell_context_handle_t *);
typedef xell_result_t (*PFN_xellDestroyContext)(xell_context_handle_t);
typedef xell_result_t (*PFN_xellSetSleepMode)(xell_context_handle_t, const xell_sleep_params_t *);
typedef xell_result_t (*PFN_xellSleep)(xell_context_handle_t, uint32_t);
typedef xell_result_t (*PFN_xellAddMarkerData)(xell_context_handle_t, uint32_t, xell_latency_marker_type_t);
typedef xell_result_t (*PFN_xellGetVersion)(xell_version_t *);

static struct {
    HMODULE lib;
    xell_context_handle_t ctx;
    PFN_xellD3D12CreateContext create_ctx;
    PFN_xellDestroyContext destroy_ctx;
    PFN_xellSetSleepMode set_sleep_mode;
    PFN_xellSleep sleep_fn;
    PFN_xellAddMarkerData add_marker;
    PFN_xellGetVersion get_version;
    unsigned cfg_seen;
    int want;
    int on;
    int init_attempted;
    int init_failed;
    uint64_t first;
    uint64_t frames;
} L = {.cfg_seen = ~0u};

static int users, closing;

static int enter(void) {
    __atomic_add_fetch(&users, 1, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&closing, __ATOMIC_SEQ_CST) && __atomic_load_n(&L.ctx, __ATOMIC_ACQUIRE)) return 1;
    __atomic_sub_fetch(&users, 1, __ATOMIC_RELEASE);
    return 0;
}

static void leave(void) { __atomic_sub_fetch(&users, 1, __ATOMIC_RELEASE); }

static int file_exists(const char *path) {
    if (!path || !*path) return 0;
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static int find_xell_dll(char *out, size_t cap) {
    const char *ov = cfg_get("MKW_XELL_LIBRARY");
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
    const char *dirs[2] = {exe_dir, cfg_game_dir()};
    for (int i = 0; i < 2; i++) {
        if (!dirs[i] || !*dirs[i]) continue;
        snprintf(out, cap, "%s\\libxell.dll", dirs[i]);
        if (file_exists(out)) return 1;
    }
    return 0;
}

static int load_xell_dll(void) {
    if (L.lib) return 1;
    char path[PLAT_PATH_MAX] = "";
    if (!find_xell_dll(path, sizeof path)) {
        rt_log("xell: libxell.dll not found (selecting XeLL or XeFG in the menu downloads it)");
        return 0;
    }
    L.lib = LoadLibraryA(path);
    if (!L.lib) {
        rt_log("xell: failed to load %s", path);
        return 0;
    }
    L.create_ctx = (PFN_xellD3D12CreateContext)GetProcAddress(L.lib, "xellD3D12CreateContext");
    L.destroy_ctx = (PFN_xellDestroyContext)GetProcAddress(L.lib, "xellDestroyContext");
    L.set_sleep_mode = (PFN_xellSetSleepMode)GetProcAddress(L.lib, "xellSetSleepMode");
    L.sleep_fn = (PFN_xellSleep)GetProcAddress(L.lib, "xellSleep");
    L.add_marker = (PFN_xellAddMarkerData)GetProcAddress(L.lib, "xellAddMarkerData");
    L.get_version = (PFN_xellGetVersion)GetProcAddress(L.lib, "xellGetVersion");
    if (!L.create_ctx || !L.destroy_ctx || !L.set_sleep_mode || !L.sleep_fn || !L.add_marker) {
        rt_log("xell: %s is missing required entry points", path);
        FreeLibrary(L.lib);
        L.lib = nullptr;
        return 0;
    }
    xell_version_t ver = {};
    if (L.get_version) L.get_version(&ver);
    rt_log("xell: loaded %s (v%u.%u.%u)", path, ver.major, ver.minor, ver.patch);
    return 1;
}

static int ensure_context(void) {
    if (__atomic_load_n(&L.ctx, __ATOMIC_ACQUIRE)) return 1;
    if (L.init_failed) return 0;
    L.init_attempted = 1;
    if (!load_xell_dll()) {
        L.init_failed = 1;
        return 0;
    }
    if (!vk_d3d12_init()) {
        rt_log("xell: D3D12 interop device unavailable");
        L.init_failed = 1;
        return 0;
    }
    ID3D12Device *dev = (ID3D12Device *)vk_d3d12_device();
    xell_context_handle_t ctx = nullptr;
    xell_result_t r = L.create_ctx(dev, &ctx);
    if (r != XELL_RESULT_SUCCESS || !ctx) {
        rt_log("xell: xellD3D12CreateContext failed (%d)", (int)r);
        L.init_failed = 1;
        return 0;
    }
    __atomic_store_n(&L.ctx, ctx, __ATOMIC_RELEASE);
    rt_log("xell: Intel Xe Low Latency context ready");
    return 1;
}

extern "C" {

void vk_xell_init(void) {
    __atomic_store_n(&closing, 1, __ATOMIC_SEQ_CST);
    L.cfg_seen = ~0u;
    L.want = 0;
    L.frames = 0;
    L.init_attempted = 0;
    L.init_failed = 0;
    __atomic_store_n(&L.on, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&L.ctx, nullptr, __ATOMIC_RELEASE);
    // Only initialize D3D12 + XeLL at startup when the player asked for XeLL or XeFG.
    int want_start = !strcmp(cfg_value("MKW_XELL"), "on") || !strcmp(cfg_value("MKW_FG_ENGINE"), "xefg");
    if (want_start) ensure_context();
    __atomic_store_n(&closing, 0, __ATOMIC_SEQ_CST);
}

int vk_xell_available(void) { return __atomic_load_n(&L.ctx, __ATOMIC_ACQUIRE) != nullptr; }

int vk_xell_menu_state(void) {
    if (strcmp(cfg_value("MKW_XELL"), "on")) return 0;
    if (vk_xell_available()) return 0;
    char path[PLAT_PATH_MAX];
    if (!find_xell_dll(path, sizeof path)) return 2;
    if (L.init_failed) return 2;
    return vk_ctx() ? 1 : 0;   // turned on live after startup: applies at next start
}

void *vk_xell_context(void) {
    if (!__atomic_load_n(&L.ctx, __ATOMIC_ACQUIRE) && !L.init_failed && !__atomic_load_n(&closing, __ATOMIC_SEQ_CST))
        ensure_context();
    return __atomic_load_n(&L.ctx, __ATOMIC_ACQUIRE);
}

static void apply_sleep_mode(int enable) {
    xell_sleep_params_t p = {};
    p.minimumIntervalUs = 0;
    p.bLowLatencyMode = enable ? 1u : 0u;
    p.bLowLatencyBoost = 0u;
    L.set_sleep_mode(L.ctx, &p);
}

void vk_xell_frame_start(uint64_t id) {
    if (!enter()) return;
    unsigned v = cfg_version();
    if (v != L.cfg_seen) {
        L.cfg_seen = v;
        int asked = !strcmp(cfg_value("MKW_XELL"), "on") || !strcmp(cfg_value("MKW_FG_ENGINE"), "xefg");
        int reflex = asked && strcmp(cfg_value("MKW_REFLEX"), "off") && vk_rfx_available() &&
                     strcmp(cfg_value("MKW_FG_ENGINE"), "xefg") != 0;
        if (reflex && !L.on) rt_log("xell: NVIDIA Reflex is running: Intel XeLL stays off");
        L.want = asked && !reflex;
    }
    int on = __atomic_load_n(&L.on, __ATOMIC_ACQUIRE);
    if (L.want != on) {
        apply_sleep_mode(L.want);
        if (L.want) __atomic_store_n(&L.first, id, __ATOMIC_RELEASE);
        __atomic_store_n(&L.on, on = L.want, __ATOMIC_RELEASE);
        rt_log("xell: Intel Xe Low Latency %s (frame %llu)", on ? "on" : "off", (unsigned long long)id);
    }
    if (on) {
        uint32_t fid = (uint32_t)id;
        L.sleep_fn(L.ctx, fid);
        L.add_marker(L.ctx, fid, XELL_SIMULATION_START);
        L.add_marker(L.ctx, fid, XELL_INPUT_SAMPLE);
        if (++L.frames % 3600 == 0) rt_log("xell: %llu frames", (unsigned long long)L.frames);
    }
    leave();
}

void vk_xell_frame_end(uint64_t id) {
    if (!id || !enter()) return;
    if (__atomic_load_n(&L.on, __ATOMIC_ACQUIRE) && id >= __atomic_load_n(&L.first, __ATOMIC_ACQUIRE))
        L.add_marker(L.ctx, (uint32_t)id, XELL_SIMULATION_END);
    leave();
}

void vk_xell_submitted(uint64_t id) {
    if (!id || !enter()) return;
    if (__atomic_load_n(&L.on, __ATOMIC_ACQUIRE) && id >= __atomic_load_n(&L.first, __ATOMIC_ACQUIRE)) {
        L.add_marker(L.ctx, (uint32_t)id, XELL_RENDERSUBMIT_START);
        L.add_marker(L.ctx, (uint32_t)id, XELL_RENDERSUBMIT_END);
    }
    leave();
}

void vk_xell_present_start(uint64_t id) {
    if (!id || !enter()) return;
    if (__atomic_load_n(&L.on, __ATOMIC_ACQUIRE) && id >= __atomic_load_n(&L.first, __ATOMIC_ACQUIRE))
        L.add_marker(L.ctx, (uint32_t)id, XELL_PRESENT_START);
    leave();
}

void vk_xell_present_end(uint64_t id) {
    if (!id || !enter()) return;
    if (__atomic_load_n(&L.on, __ATOMIC_ACQUIRE) && id >= __atomic_load_n(&L.first, __ATOMIC_ACQUIRE))
        L.add_marker(L.ctx, (uint32_t)id, XELL_PRESENT_END);
    leave();
}

void vk_xell_shutdown(void) {
    xell_context_handle_t ctx = __atomic_load_n(&L.ctx, __ATOMIC_ACQUIRE);
    if (!ctx) return;
    __atomic_store_n(&closing, 1, __ATOMIC_SEQ_CST);
    uint64_t next_report = plat_now_ns() + 500000000ull;
    while (__atomic_load_n(&users, __ATOMIC_ACQUIRE)) {
        uint64_t now = plat_now_ns();
        if (now >= next_report) {
            rt_log("xell: waiting for %d admitted call(s) before shutdown", __atomic_load_n(&users, __ATOMIC_ACQUIRE));
            next_report = now + 1000000000ull;
        }
        plat_sleep_ms(1);
    }
    __atomic_store_n(&L.ctx, nullptr, __ATOMIC_RELEASE);
    __atomic_store_n(&L.on, 0, __ATOMIC_RELEASE);
    if (L.destroy_ctx) L.destroy_ctx(ctx);
}

}   // extern "C"

#endif
