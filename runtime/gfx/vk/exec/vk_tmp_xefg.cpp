// Intel XeSS Frame Generation (MKW_FG_ENGINE=xefg) through libxess_fg.dll and the Windows Vulkan <-> D3D12 interop
// bridge (vk_d3d12_bridge.h), using the MIT-licensed public headers in runtime/third_party/xess_sdk/.
//
// Intel's XeSS-FG SDK exposes only a D3D12 DXGI swapchain wrapper (xefg_swapchain_d3d12.h). To keep mkw-recomp's
// Vulkan swapchain, frame pacing, phase lock, VRR and F1 overlay intact, we supply XeFG with a minimal COM
// IDXGISwapChain3 stub backed by shared Vulkan <-> D3D12 textures (VK_KHR_external_memory_win32) and synchronize
// both queues via a shared timeline semaphore (VK_KHR_external_semaphore_win32 <-> ID3D12Fence).
//
// On non-Windows platforms every entry point is a clean no-op stub.
#include <stdio.h>
#include <string.h>

extern "C" {
#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include "vk.h"
#include "vk_d3d12_bridge.h"
#include "vk_temporal.h"
#include "vk_xell.h"
}

#ifndef _WIN32

extern "C" {
int vk_tmp_xefg_available(void) { return 0; }
int vk_tmp_xefg_menu_state(void) { return 2; }
int vk_tmp_xefg_max(void) { return 0; }
int vk_tmp_xefg(VkCommandBuffer cb, const VkTmpFgInputs *in, const VkTmpPic *bb, const VkTmpPic *hl,
                const VkTmpPic *out, int count) {
    (void)cb; (void)in; (void)bb; (void)hl; (void)out; (void)count;
    return 0;
}
int vk_tmp_xefg_wait_sem(VkSemaphore *sem, uint64_t *val) {
    (void)sem; (void)val;
    return 0;
}
void vk_tmp_xefg_shutdown(void) {}
}

#else

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include "xess_fg/xefg_swapchain_d3d12.h"

#define XEFG_BB_COUNT 4
#define XEFG_MAX_PRESENTED 8

typedef xefg_swapchain_result_t (*PFN_xefgSwapChainGetVersion)(xefg_swapchain_version_t *);
typedef xefg_swapchain_result_t (*PFN_xefgSwapChainD3D12CreateContext)(ID3D12Device *, xefg_swapchain_handle_t *);
typedef xefg_swapchain_result_t (*PFN_xefgSwapChainD3D12InitFromSwapChain)(xefg_swapchain_handle_t,
                                                                           ID3D12CommandQueue *,
                                                                           const xefg_swapchain_d3d12_init_params_t *);
typedef xefg_swapchain_result_t (*PFN_xefgSwapChainD3D12GetSwapChainPtr)(xefg_swapchain_handle_t, REFIID, void **);
typedef xefg_swapchain_result_t (*PFN_xefgSwapChainD3D12TagFrameResource)(
    xefg_swapchain_handle_t, ID3D12CommandList *, uint32_t, const xefg_swapchain_d3d12_resource_data_t *);
typedef xefg_swapchain_result_t (*PFN_xefgSwapChainTagFrameConstants)(xefg_swapchain_handle_t, uint32_t,
                                                                      const xefg_swapchain_frame_constant_data_t *);
typedef xefg_swapchain_result_t (*PFN_xefgSwapChainSetEnabled)(xefg_swapchain_handle_t, uint32_t);
typedef xefg_swapchain_result_t (*PFN_xefgSwapChainSetPresentId)(xefg_swapchain_handle_t, uint32_t);
typedef xefg_swapchain_result_t (*PFN_xefgSwapChainSetLatencyReduction)(xefg_swapchain_handle_t, void *);
typedef xefg_swapchain_result_t (*PFN_xefgSwapChainGetProperties)(xefg_swapchain_handle_t,
                                                                  xefg_swapchain_properties_t *);
typedef xefg_swapchain_result_t (*PFN_xefgSwapChainSetNumInterpolatedFrames)(xefg_swapchain_handle_t, uint32_t);
typedef xefg_swapchain_result_t (*PFN_xefgSwapChainGetLastPresentStatus)(xefg_swapchain_handle_t,
                                                                         xefg_swapchain_present_status_t *);
typedef xefg_swapchain_result_t (*PFN_xefgSwapChainSetLoggingCallback)(xefg_swapchain_handle_t,
                                                                       xefg_swapchain_logging_level_t,
                                                                       xefg_swapchain_app_log_callback_t, void *);
typedef xefg_swapchain_result_t (*PFN_xefgSwapChainDestroy)(xefg_swapchain_handle_t);

static DXGI_FORMAT vk_to_dxgi_fmt(VkFormat fmt) {
    switch (fmt) {
    case VK_FORMAT_B8G8R8A8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    case VK_FORMAT_R8G8B8A8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_R8G8B8A8_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case VK_FORMAT_R16G16B16A16_SFLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}

// Minimal COM IDXGISwapChain3 stub backed by shared Vulkan <-> D3D12 backbuffers.
// XeFG wraps this object via xefgSwapChainD3D12InitFromSwapChain and calls Present() on it for each generated
// frame and finally for the real game frame.
class XefgStubSwapChain final : public IDXGISwapChain3 {
  public:
    LONG ref_count = 1;
    uint32_t width = 0, height = 0;
    DXGI_FORMAT dxgi_fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
    VkFormat vk_fmt = VK_FORMAT_R8G8B8A8_UNORM;
    VkD3d12Tex bb[XEFG_BB_COUNT] = {};
    UINT cur_idx = 0;
    UINT presented_idx[XEFG_MAX_PRESENTED] = {};
    int presented_count = 0;

    int allocate_buffers(uint32_t w, uint32_t h, VkFormat fmt) {
        free_buffers();
        width = w;
        height = h;
        vk_fmt = fmt;
        dxgi_fmt = vk_to_dxgi_fmt(fmt);
        VkImageUsageFlags u = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        for (int i = 0; i < XEFG_BB_COUNT; i++) {
            if (!vk_d3d12_tex_create(&bb[i], w, h, fmt, u)) {
                free_buffers();
                return 0;
            }
        }
        cur_idx = 0;
        return 1;
    }

    void free_buffers() {
        for (int i = 0; i < XEFG_BB_COUNT; i++) vk_d3d12_tex_destroy(&bb[i]);
    }

    ~XefgStubSwapChain() { free_buffers(); }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIObject) || riid == __uuidof(IDXGIDeviceSubObject) ||
            riid == __uuidof(IDXGISwapChain) || riid == __uuidof(IDXGISwapChain1) ||
            riid == __uuidof(IDXGISwapChain2) || riid == __uuidof(IDXGISwapChain3)) {
            *ppv = static_cast<IDXGISwapChain3 *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_count); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&ref_count);
        if (r == 0) delete this;
        return r;
    }

    // IDXGIObject
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT *, void *) override { return DXGI_ERROR_NOT_FOUND; }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void **ppParent) override {
        IDXGIFactory4 *f = (IDXGIFactory4 *)vk_d3d12_dxgi_factory();
        return f ? f->QueryInterface(riid, ppParent) : E_NOINTERFACE;
    }

    // IDXGIDeviceSubObject
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void **ppDevice) override {
        ID3D12Device *d = (ID3D12Device *)vk_d3d12_device();
        return d ? d->QueryInterface(riid, ppDevice) : E_NOINTERFACE;
    }

    // IDXGISwapChain
    HRESULT STDMETHODCALLTYPE Present(UINT, UINT) override {
        if (presented_count < XEFG_MAX_PRESENTED) presented_idx[presented_count++] = cur_idx;
        cur_idx = (cur_idx + 1) % XEFG_BB_COUNT;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBuffer(UINT Buffer, REFIID riid, void **ppSurface) override {
        if (Buffer >= XEFG_BB_COUNT || !bb[Buffer].d3d_res || !ppSurface) return DXGI_ERROR_INVALID_CALL;
        return ((ID3D12Resource *)bb[Buffer].d3d_res)->QueryInterface(riid, ppSurface);
    }
    HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL, IDXGIOutput *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL *pFS, IDXGIOutput **ppTarget) override {
        if (pFS) *pFS = FALSE;
        if (ppTarget) *ppTarget = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC *pDesc) override {
        if (!pDesc) return E_INVALIDARG;
        memset(pDesc, 0, sizeof *pDesc);
        pDesc->BufferDesc.Width = width;
        pDesc->BufferDesc.Height = height;
        pDesc->BufferDesc.Format = dxgi_fmt;
        pDesc->SampleDesc.Count = 1;
        pDesc->BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        pDesc->BufferCount = XEFG_BB_COUNT;
        pDesc->Windowed = TRUE;
        pDesc->SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT, UINT w, UINT h, DXGI_FORMAT, UINT) override {
        if (w && h && (w != width || h != height)) return allocate_buffers(w, h, vk_fmt) ? S_OK : E_OUTOFMEMORY;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput **ppOutput) override {
        if (ppOutput) *ppOutput = nullptr;
        return DXGI_ERROR_UNSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS *) override { return DXGI_ERROR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT *pCount) override {
        if (pCount) *pCount = 0;
        return S_OK;
    }

    // IDXGISwapChain1
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1 *pDesc) override {
        if (!pDesc) return E_INVALIDARG;
        memset(pDesc, 0, sizeof *pDesc);
        pDesc->Width = width;
        pDesc->Height = height;
        pDesc->Format = dxgi_fmt;
        pDesc->SampleDesc.Count = 1;
        pDesc->BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        pDesc->BufferCount = XEFG_BB_COUNT;
        pDesc->Scaling = DXGI_SCALING_STRETCH;
        pDesc->SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        pDesc->AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC *pDesc) override {
        if (!pDesc) return E_INVALIDARG;
        memset(pDesc, 0, sizeof *pDesc);
        pDesc->Windowed = TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetHwnd(HWND *pHwnd) override {
        if (pHwnd) *pHwnd = NULL;
        return DXGI_ERROR_INVALID_CALL;
    }
    HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID, void **) override { return DXGI_ERROR_INVALID_CALL; }
    HRESULT STDMETHODCALLTYPE Present1(UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS *) override {
        return Present(SyncInterval, PresentFlags);
    }
    BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return FALSE; }
    HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput **ppOutput) override {
        if (ppOutput) *ppOutput = nullptr;
        return DXGI_ERROR_NOT_FOUND;
    }
    HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA *pColor) override {
        if (pColor) memset(pColor, 0, sizeof *pColor);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION *pRot) override {
        if (pRot) *pRot = DXGI_MODE_ROTATION_IDENTITY;
        return S_OK;
    }

    // IDXGISwapChain2
    HRESULT STDMETHODCALLTYPE SetSourceSize(UINT, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT *pw, UINT *ph) override {
        if (pw) *pw = width;
        if (ph) *ph = height;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT *pMax) override {
        if (pMax) *pMax = 2;
        return S_OK;
    }
    HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return NULL; }
    HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F *pMat) override {
        if (pMat) memset(pMat, 0, sizeof *pMat);
        return S_OK;
    }

    // IDXGISwapChain3
    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return cur_idx; }
    HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE, UINT *pSupport) override {
        if (pSupport) *pSupport = DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl, const UINT *,
                                             IUnknown *const *) override {
        return ResizeBuffers(n, w, h, f, fl);
    }
};

static struct {
    int tried;
    int loaded;
    int failed;
    HMODULE lib;
    PFN_xefgSwapChainGetVersion get_version;
    PFN_xefgSwapChainD3D12CreateContext create_ctx;
    PFN_xefgSwapChainD3D12InitFromSwapChain init_from_sc;
    PFN_xefgSwapChainD3D12GetSwapChainPtr get_sc_ptr;
    PFN_xefgSwapChainD3D12TagFrameResource tag_res;
    PFN_xefgSwapChainTagFrameConstants tag_const;
    PFN_xefgSwapChainSetEnabled set_enabled;
    PFN_xefgSwapChainSetPresentId set_present_id;
    PFN_xefgSwapChainSetLatencyReduction set_latency;
    PFN_xefgSwapChainGetProperties get_props;
    PFN_xefgSwapChainSetNumInterpolatedFrames set_num_interp;
    PFN_xefgSwapChainGetLastPresentStatus get_status;
    PFN_xefgSwapChainSetLoggingCallback set_log_cb;
    PFN_xefgSwapChainDestroy destroy;

    xefg_swapchain_handle_t ctx;
    XefgStubSwapChain *stub;
    IDXGISwapChain3 *proxy_sc;
    uint32_t max_interp;
    uint32_t cur_interp;
    uint32_t bb_w, bb_h;
    VkFormat bb_fmt;

    // Shared input textures for HUD-less color, depth, and motion vectors
    VkD3d12Tex sh_hl;
    VkD3d12Tex sh_depth;
    VkD3d12Tex sh_mv;
    VkD3d12Sync sync;

    // Dedicated Vulkan command pool + buffer for copying inputs into shared D3D12 textures
    VkCommandPool xfer_pool;
    VkCommandBuffer xfer_cb;
    int pending_wait;
    uint64_t pending_wait_val;
    uint32_t present_id;
} G;

static int file_exists(const char *path) {
    if (!path || !*path) return 0;
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static int find_xefg_dll(char *out, size_t cap) {
    const char *ov = cfg_get("MKW_XEFG_LIBRARY");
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
        snprintf(out, cap, "%s\\libxess_fg.dll", dirs[i]);
        if (file_exists(out)) return 1;
    }
    return 0;
}

static int load_xefg_dll(void) {
    if (G.tried) return G.loaded;
    G.tried = 1;
    char path[PLAT_PATH_MAX] = "";
    if (!find_xefg_dll(path, sizeof path)) {
        rt_log("xefg: libxess_fg.dll not found (selecting XeFG in the menu downloads it)");
        return 0;
    }
    G.lib = LoadLibraryA(path);
    if (!G.lib) {
        rt_log("xefg: failed to load %s", path);
        return 0;
    }
    G.get_version = (PFN_xefgSwapChainGetVersion)GetProcAddress(G.lib, "xefgSwapChainGetVersion");
    G.create_ctx = (PFN_xefgSwapChainD3D12CreateContext)GetProcAddress(G.lib, "xefgSwapChainD3D12CreateContext");
    G.init_from_sc =
        (PFN_xefgSwapChainD3D12InitFromSwapChain)GetProcAddress(G.lib, "xefgSwapChainD3D12InitFromSwapChain");
    G.get_sc_ptr = (PFN_xefgSwapChainD3D12GetSwapChainPtr)GetProcAddress(G.lib, "xefgSwapChainD3D12GetSwapChainPtr");
    G.tag_res = (PFN_xefgSwapChainD3D12TagFrameResource)GetProcAddress(G.lib, "xefgSwapChainD3D12TagFrameResource");
    G.tag_const = (PFN_xefgSwapChainTagFrameConstants)GetProcAddress(G.lib, "xefgSwapChainTagFrameConstants");
    G.set_enabled = (PFN_xefgSwapChainSetEnabled)GetProcAddress(G.lib, "xefgSwapChainSetEnabled");
    G.set_present_id = (PFN_xefgSwapChainSetPresentId)GetProcAddress(G.lib, "xefgSwapChainSetPresentId");
    G.set_latency = (PFN_xefgSwapChainSetLatencyReduction)GetProcAddress(G.lib, "xefgSwapChainSetLatencyReduction");
    G.get_props = (PFN_xefgSwapChainGetProperties)GetProcAddress(G.lib, "xefgSwapChainGetProperties");
    G.set_num_interp =
        (PFN_xefgSwapChainSetNumInterpolatedFrames)GetProcAddress(G.lib, "xefgSwapChainSetNumInterpolatedFrames");
    G.get_status = (PFN_xefgSwapChainGetLastPresentStatus)GetProcAddress(G.lib, "xefgSwapChainGetLastPresentStatus");
    G.set_log_cb = (PFN_xefgSwapChainSetLoggingCallback)GetProcAddress(G.lib, "xefgSwapChainSetLoggingCallback");
    G.destroy = (PFN_xefgSwapChainDestroy)GetProcAddress(G.lib, "xefgSwapChainDestroy");
    if (!G.create_ctx || !G.init_from_sc || !G.get_sc_ptr || !G.tag_res || !G.tag_const || !G.set_enabled ||
        !G.set_present_id || !G.destroy) {
        rt_log("xefg: %s is missing required entry points", path);
        FreeLibrary(G.lib);
        G.lib = nullptr;
        return 0;
    }
    xefg_swapchain_version_t ver = {};
    if (G.get_version) G.get_version(&ver);
    G.loaded = 1;
    rt_log("xefg: loaded %s (v%u.%u.%u)", path, ver.major, ver.minor, ver.patch);
    return 1;
}

static void xefg_log_cb(const char *msg, xefg_swapchain_logging_level_t level, void *) {
    if (level >= XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING) rt_log("xefg[sdk]: %s", msg ? msg : "");
}

static void teardown_ctx(void) {
    if (G.proxy_sc) G.proxy_sc->Release(), G.proxy_sc = nullptr;
    if (G.ctx && G.destroy) G.destroy(G.ctx), G.ctx = nullptr;
    if (G.stub) G.stub->Release(), G.stub = nullptr;
    vk_d3d12_tex_destroy(&G.sh_hl);
    vk_d3d12_tex_destroy(&G.sh_depth);
    vk_d3d12_tex_destroy(&G.sh_mv);
    vk_d3d12_sync_destroy(&G.sync);
    const VkCtx *c = vk_ctx();
    if (c && c->device && G.xfer_pool) {
        vkDestroyCommandPool(c->device, G.xfer_pool, NULL);
        G.xfer_pool = VK_NULL_HANDLE;
        G.xfer_cb = VK_NULL_HANDLE;
    }
    G.bb_w = G.bb_h = 0;
    G.cur_interp = 0;
    G.pending_wait = 0;
}

static int ensure_ctx(uint32_t w, uint32_t h, VkFormat fmt) {
    if (G.ctx && G.bb_w == w && G.bb_h == h && G.bb_fmt == fmt) return 1;
    if (G.failed) return 0;
    if (!load_xefg_dll() || !vk_d3d12_init() || !vk_d3d12_interop_ready()) {
        G.failed = 1;
        return 0;
    }
    const VkCtx *c = vk_ctx();
    if (G.ctx) {
        vkDeviceWaitIdle(c->device);
        teardown_ctx();
    }

    if (!vk_d3d12_sync_create(&G.sync)) {
        rt_log("xefg: failed to create shared Vulkan <-> D3D12 timeline semaphore");
        G.failed = 1;
        return 0;
    }

    VkCommandPoolCreateInfo pci = {};
    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = c->gfx_family;
    if (vkCreateCommandPool(c->device, &pci, NULL, &G.xfer_pool) != VK_SUCCESS) {
        teardown_ctx();
        G.failed = 1;
        return 0;
    }
    VkCommandBufferAllocateInfo ai = {};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = G.xfer_pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(c->device, &ai, &G.xfer_cb) != VK_SUCCESS) {
        teardown_ctx();
        G.failed = 1;
        return 0;
    }

    G.stub = new XefgStubSwapChain();
    if (!G.stub->allocate_buffers(w, h, fmt)) {
        rt_log("xefg: failed to allocate shared backbuffers (%ux%u)", w, h);
        teardown_ctx();
        G.failed = 1;
        return 0;
    }

    ID3D12Device *dev = (ID3D12Device *)vk_d3d12_device();
    ID3D12CommandQueue *q = (ID3D12CommandQueue *)vk_d3d12_queue();
    xefg_swapchain_result_t r = G.create_ctx(dev, &G.ctx);
    if (r != XEFG_SWAPCHAIN_RESULT_SUCCESS || !G.ctx) {
        rt_log("xefg: xefgSwapChainD3D12CreateContext failed (%d)", (int)r);
        teardown_ctx();
        G.failed = 1;
        return 0;
    }
    if (G.set_log_cb) G.set_log_cb(G.ctx, XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING, xefg_log_cb, nullptr);

    // Attach XeLL context if available (XeFG uses XeLL for latency pacing).
    void *xell_ctx = vk_xell_context();
    if (xell_ctx && G.set_latency) G.set_latency(G.ctx, xell_ctx);

    xefg_swapchain_properties_t props = {};
    G.max_interp = 1;
    if (G.get_props && G.get_props(G.ctx, &props) == XEFG_SWAPCHAIN_RESULT_SUCCESS &&
        props.maxSupportedInterpolations >= 1) {
        G.max_interp = props.maxSupportedInterpolations;
        if (G.max_interp > 3) G.max_interp = 3;   // up to 4x total (3 generated + 1 real)
    }

    xefg_swapchain_d3d12_init_params_t ip = {};
    ip.pApplicationSwapChain = G.stub;
    ip.initFlags = XEFG_SWAPCHAIN_INIT_FLAG_NONE;   // MKW depth 0 near..1 far, render-res pixel MVs
    ip.maxInterpolatedFrames = G.max_interp;
    ip.uiMode = XEFG_SWAPCHAIN_UI_MODE_AUTO;
    r = G.init_from_sc(G.ctx, q, &ip);
    if (r != XEFG_SWAPCHAIN_RESULT_SUCCESS) {
        rt_log("xefg: xefgSwapChainD3D12InitFromSwapChain failed (%d)", (int)r);
        teardown_ctx();
        G.failed = 1;
        return 0;
    }
    r = G.get_sc_ptr(G.ctx, IID_PPV_ARGS(&G.proxy_sc));
    if (r != XEFG_SWAPCHAIN_RESULT_SUCCESS || !G.proxy_sc) {
        rt_log("xefg: xefgSwapChainD3D12GetSwapChainPtr failed (%d)", (int)r);
        teardown_ctx();
        G.failed = 1;
        return 0;
    }
    G.set_enabled(G.ctx, 1);
    G.bb_w = w;
    G.bb_h = h;
    G.bb_fmt = fmt;
    G.cur_interp = 1;
    rt_log("xefg: Intel XeSS-FG ready (%ux%u, max %ux)", w, h, G.max_interp + 1);
    return 1;
}

static int ensure_shared_tex(VkD3d12Tex *t, uint32_t w, uint32_t h, VkFormat fmt) {
    if (t->vk_img && t->w == w && t->h == h && t->vk_fmt == fmt) return 1;
    vk_d3d12_tex_destroy(t);
    VkImageUsageFlags u = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    return vk_d3d12_tex_create(t, w, h, fmt, u);
}

static void record_copy(VkCommandBuffer cb, VkImage src, VkImageLayout src_layout, VkImage dst, VkImageLayout dst_old,
                        uint32_t w, uint32_t h, VkImageAspectFlags aspect) {
    VkImageMemoryBarrier b = {};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = dst_old;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = dst;
    b.subresourceRange = {aspect, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
                         &b);

    VkImageCopy region = {};
    region.srcSubresource = {aspect, 0, 0, 1};
    region.dstSubresource = {aspect, 0, 0, 1};
    region.extent = {w, h, 1};
    vkCmdCopyImage(cb, src, src_layout, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1,
                         &b);
}

extern "C" {

int vk_tmp_xefg_available(void) {
    if (G.failed) return 0;
    if (G.ctx) return 1;
    char path[PLAT_PATH_MAX];
    return vk_d3d12_interop_ready() && find_xefg_dll(path, sizeof path);
}

int vk_tmp_xefg_menu_state(void) {
    if (G.failed) return 2;
    char path[PLAT_PATH_MAX];
    if (!find_xefg_dll(path, sizeof path)) return 2;
    if (vk_ctx() && !vk_d3d12_interop_ready()) return 1;   // turned on live: needs Win32 external exts at next start
    return 0;
}

int vk_tmp_xefg_max(void) {
    if (G.ctx && G.max_interp > 0) return (int)G.max_interp;
    return 3;   // up to 4x MFG on Intel Arc; clamped to actual maxSupportedInterpolations on init
}

int vk_tmp_xefg(VkCommandBuffer cb, const VkTmpFgInputs *in, const VkTmpPic *bb, const VkTmpPic *hl,
                const VkTmpPic *out, int count) {
    G.pending_wait = 0;
    if (!in || !bb || !out || count <= 0) return 0;
    if (!ensure_ctx(bb->w, bb->h, bb->fmt)) return 0;

    uint32_t want = (uint32_t)count;
    if (want > G.max_interp) want = G.max_interp;
    if (want != G.cur_interp && G.set_num_interp) {
        if (G.set_num_interp(G.ctx, want) == XEFG_SWAPCHAIN_RESULT_SUCCESS) G.cur_interp = want;
    }

    if (!ensure_shared_tex(&G.sh_depth, in->w, in->h, VK_FORMAT_R32_SFLOAT) ||
        !ensure_shared_tex(&G.sh_mv, in->w, in->h, VK_FORMAT_R16G16_SFLOAT))
        return 0;
    int use_hl = hl && hl->img && ensure_shared_tex(&G.sh_hl, hl->w, hl->h, hl->fmt);

    const VkCtx *c = vk_ctx();
    UINT bb_idx = G.stub->GetCurrentBackBufferIndex();
    if (bb_idx >= XEFG_BB_COUNT) return 0;

    // 1. Copy Vulkan inputs into shared Vulkan <-> D3D12 textures and signal the shared timeline semaphore.
    vkResetCommandBuffer(G.xfer_cb, 0);
    VkCommandBufferBeginInfo bi = {};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(G.xfer_cb, &bi);

    record_copy(G.xfer_cb, bb->img, VK_IMAGE_LAYOUT_GENERAL, G.stub->bb[bb_idx].vk_img, VK_IMAGE_LAYOUT_UNDEFINED,
                bb->w, bb->h, VK_IMAGE_ASPECT_COLOR_BIT);
    if (use_hl)
        record_copy(G.xfer_cb, hl->img, VK_IMAGE_LAYOUT_GENERAL, G.sh_hl.vk_img, VK_IMAGE_LAYOUT_UNDEFINED, hl->w,
                    hl->h, VK_IMAGE_ASPECT_COLOR_BIT);
    record_copy(G.xfer_cb, in->depth, VK_IMAGE_LAYOUT_GENERAL, G.sh_depth.vk_img, VK_IMAGE_LAYOUT_UNDEFINED, in->w,
                in->h, VK_IMAGE_ASPECT_COLOR_BIT);
    record_copy(G.xfer_cb, in->mv, VK_IMAGE_LAYOUT_GENERAL, G.sh_mv.vk_img, VK_IMAGE_LAYOUT_UNDEFINED, in->w, in->h,
                VK_IMAGE_ASPECT_COLOR_BIT);
    vkEndCommandBuffer(G.xfer_cb);

    uint64_t vk_done_val = ++G.sync.value;
    VkCommandBufferSubmitInfo cbi = {};
    cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cbi.commandBuffer = G.xfer_cb;
    VkSemaphoreSubmitInfo ssi = {};
    ssi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    ssi.semaphore = G.sync.vk_sem;
    ssi.value = vk_done_val;
    ssi.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 si = {};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    si.signalSemaphoreInfoCount = 1;
    si.pSignalSemaphoreInfos = &ssi;
    vk_queue_lock();
    VkResult vr = vkQueueSubmit2(c->gfx_queue, 1, &si, VK_NULL_HANDLE);
    vk_queue_unlock();
    if (vr != VK_SUCCESS) return 0;

    // 2. GPU-side wait on D3D12 queue for Vulkan copies to complete.
    if (!vk_d3d12_sync_wait_on_d3d(&G.sync, vk_done_val)) return 0;

    // 3. Tag frame constants & shared resources, then invoke XeFG proxy Present.
    uint32_t fid = ++G.present_id;
    G.set_present_id(G.ctx, fid);

    xefg_swapchain_frame_constant_data_t fc = {};
    // MKW camera block (vk_temporal.c): rows 0-2 are 3x4 view, rows 7-10 are 4x4 projection.
    memcpy(fc.viewMatrix, &in->cam[0], 12 * sizeof(float));
    fc.viewMatrix[12] = 0.0f;
    fc.viewMatrix[13] = 0.0f;
    fc.viewMatrix[14] = 0.0f;
    fc.viewMatrix[15] = 1.0f;
    memcpy(fc.projectionMatrix, &in->cam[28], 16 * sizeof(float));
    fc.jitterOffsetX = in->jx;
    fc.jitterOffsetY = in->jy;
    fc.motionVectorScaleX = 1.0f;
    fc.motionVectorScaleY = 1.0f;
    fc.resetHistory = in->reset ? 1u : 0u;
    fc.frameRenderTime = in->frame_ms;
    G.tag_const(G.ctx, fid, &fc);

    xefg_swapchain_d3d12_resource_data_t rd = {};
    rd.validity = XEFG_SWAPCHAIN_RV_UNTIL_NEXT_PRESENT;
    rd.incomingState = D3D12_RESOURCE_STATE_COMMON;

    rd.type = XEFG_SWAPCHAIN_RES_DEPTH;
    rd.resourceSize = {in->w, in->h};
    rd.pResource = (ID3D12Resource *)G.sh_depth.d3d_res;
    G.tag_res(G.ctx, nullptr, fid, &rd);

    rd.type = XEFG_SWAPCHAIN_RES_MOTION_VECTOR;
    rd.resourceSize = {in->w, in->h};
    rd.pResource = (ID3D12Resource *)G.sh_mv.d3d_res;
    G.tag_res(G.ctx, nullptr, fid, &rd);

    if (use_hl) {
        rd.type = XEFG_SWAPCHAIN_RES_HUDLESS_COLOR;
        rd.resourceSize = {hl->w, hl->h};
        rd.pResource = (ID3D12Resource *)G.sh_hl.d3d_res;
        G.tag_res(G.ctx, nullptr, fid, &rd);
    }

    G.stub->presented_count = 0;
    HRESULT hr = G.proxy_sc->Present(0, 0);
    if (FAILED(hr)) return 0;

    // 4. Signal D3D12 completion back to Vulkan timeline semaphore.
    uint64_t d3d_done_val = ++G.sync.value;
    if (!vk_d3d12_sync_signal_from_d3d(&G.sync, d3d_done_val)) return 0;

    // XeFG presents interpolated frames first, followed by the real frame last.
    int generated = G.stub->presented_count > 1 ? G.stub->presented_count - 1 : 0;
    if (generated > count) generated = count;
    if (generated <= 0) return 0;

    // 5. Record Vulkan copies from the shared backbuffers into vk_framegen's output images on cb.
    for (int k = 0; k < generated; k++) {
        UINT idx = G.stub->presented_idx[k];
        if (idx >= XEFG_BB_COUNT) return 0;
        record_copy(cb, G.stub->bb[idx].vk_img, VK_IMAGE_LAYOUT_GENERAL, out[k].img, VK_IMAGE_LAYOUT_GENERAL, bb->w,
                    bb->h, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    G.pending_wait = 1;
    G.pending_wait_val = d3d_done_val;
    return generated;
}

int vk_tmp_xefg_wait_sem(VkSemaphore *sem, uint64_t *val) {
    if (!G.pending_wait || !G.sync.vk_sem) return 0;
    *sem = G.sync.vk_sem;
    *val = G.pending_wait_val;
    G.pending_wait = 0;
    return 1;
}

void vk_tmp_xefg_shutdown(void) {
    teardown_ctx();
    G.failed = 0;
}

}   // extern "C"

#endif
