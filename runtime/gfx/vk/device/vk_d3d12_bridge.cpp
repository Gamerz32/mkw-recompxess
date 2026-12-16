// Vulkan <-> D3D12 interop bridge (Windows). On non-Windows platforms every entry point is a clean no-op stub.
#include "vk_d3d12_bridge.h"

#include <string.h>

extern "C" {
#include "cfg.h"
#include "host.h"
#include "vk.h"
}

#ifndef _WIN32

extern "C" {
void vk_d3d12_device_exts(const VkExtensionProperties *have, uint32_t nhave, const char **ext, uint32_t *n,
                          uint32_t max) {
    (void)have; (void)nhave; (void)ext; (void)n; (void)max;
}
int vk_d3d12_init(void) { return 0; }
int vk_d3d12_ready(void) { return 0; }
int vk_d3d12_interop_ready(void) { return 0; }
void *vk_d3d12_device(void) { return nullptr; }
void *vk_d3d12_queue(void) { return nullptr; }
void *vk_d3d12_dxgi_factory(void) { return nullptr; }
int vk_d3d12_tex_create(VkD3d12Tex *out, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage) {
    (void)out; (void)w; (void)h; (void)fmt; (void)usage;
    return 0;
}
void vk_d3d12_tex_destroy(VkD3d12Tex *tex) { (void)tex; }
int vk_d3d12_sync_create(VkD3d12Sync *out) { (void)out; return 0; }
void vk_d3d12_sync_destroy(VkD3d12Sync *sync) { (void)sync; }
int vk_d3d12_sync_wait_on_d3d(VkD3d12Sync *sync, uint64_t val) { (void)sync; (void)val; return 0; }
int vk_d3d12_sync_signal_from_d3d(VkD3d12Sync *sync, uint64_t val) { (void)sync; (void)val; return 0; }
void vk_d3d12_shutdown(void) {}
}

#else

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <vulkan/vulkan_win32.h>

typedef HRESULT(WINAPI *PFN_D3D12CreateDevice)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
typedef HRESULT(WINAPI *PFN_CreateDXGIFactory1)(REFIID, void **);

static struct {
    int tried;
    int ready;
    int interop_exts;
    HMODULE d3d12_dll;
    HMODULE dxgi_dll;
    IDXGIFactory4 *factory;
    ID3D12Device *device;
    ID3D12CommandQueue *queue;
    PFN_vkGetMemoryWin32HandleKHR get_mem_handle;
    PFN_vkGetSemaphoreWin32HandleKHR get_sem_handle;
} B;

static int has_ext(const VkExtensionProperties *have, uint32_t nhave, const char *name) {
    for (uint32_t i = 0; i < nhave; i++)
        if (!strcmp(have[i].extensionName, name)) return 1;
    return 0;
}

static void add_ext_unique(const char **ext, uint32_t *n, uint32_t max, const char *name) {
    for (uint32_t i = 0; i < *n; i++)
        if (!strcmp(ext[i], name)) return;
    if (*n < max) ext[(*n)++] = name;
}

static uint32_t find_mem_type(uint32_t bits, VkMemoryPropertyFlags flags) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(vk_ctx()->phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & flags) == flags) return i;
    return UINT32_MAX;
}

extern "C" {

void vk_d3d12_device_exts(const VkExtensionProperties *have, uint32_t nhave, const char **ext, uint32_t *n,
                          uint32_t max) {
    B.interop_exts = 0;
    const char *ov = cfg_get("MKW_XEFG_INIT");
    int want = (ov && !strcmp(ov, "1")) || !strcmp(cfg_value("MKW_FG_ENGINE"), "xefg");
    if (ov && !strcmp(ov, "0")) want = 0;
    if (!want) return;
    if (!has_ext(have, nhave, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME) ||
        !has_ext(have, nhave, VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME)) {
        rt_log("d3d12-bridge: GPU driver lacks Win32 external memory/semaphore extensions; XeFG unavailable");
        return;
    }
    add_ext_unique(ext, n, max, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
    add_ext_unique(ext, n, max, VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME);
    B.interop_exts = 1;
    rt_log("d3d12-bridge: enabled VK_KHR_external_memory_win32 and VK_KHR_external_semaphore_win32");
}

int vk_d3d12_init(void) {
    if (B.tried) return B.ready;
    B.tried = 1;
    const VkCtx *c = vk_ctx();
    if (!c || !c->phys || !c->device) return 0;

    VkPhysicalDeviceIDProperties idp = {};
    idp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
    VkPhysicalDeviceProperties2 p2 = {};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &idp;
    vkGetPhysicalDeviceProperties2(c->phys, &p2);
    if (!idp.deviceLUIDValid) {
        rt_log("d3d12-bridge: Vulkan physical device has no valid LUID");
        return 0;
    }

    B.dxgi_dll = LoadLibraryA("dxgi.dll");
    B.d3d12_dll = LoadLibraryA("d3d12.dll");
    if (!B.dxgi_dll || !B.d3d12_dll) {
        rt_log("d3d12-bridge: failed to load dxgi.dll or d3d12.dll");
        return 0;
    }
    auto pCreateDXGIFactory1 = (PFN_CreateDXGIFactory1)GetProcAddress(B.dxgi_dll, "CreateDXGIFactory1");
    auto pD3D12CreateDevice = (PFN_D3D12CreateDevice)GetProcAddress(B.d3d12_dll, "D3D12CreateDevice");
    if (!pCreateDXGIFactory1 || !pD3D12CreateDevice) {
        rt_log("d3d12-bridge: missing DXGI/D3D12 entry points");
        return 0;
    }

    if (FAILED(pCreateDXGIFactory1(IID_PPV_ARGS(&B.factory))) || !B.factory) {
        rt_log("d3d12-bridge: CreateDXGIFactory1 failed");
        return 0;
    }

    LUID luid;
    memcpy(&luid, idp.deviceLUID, sizeof luid);
    IDXGIAdapter1 *adapter = nullptr;
    if (FAILED(B.factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter))) || !adapter) {
        rt_log("d3d12-bridge: EnumAdapterByLuid failed");
        return 0;
    }

    HRESULT hr = pD3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&B.device));
    adapter->Release();
    if (FAILED(hr) || !B.device) {
        rt_log("d3d12-bridge: D3D12CreateDevice failed (0x%08lx)", (unsigned long)hr);
        return 0;
    }

    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    qd.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    hr = B.device->CreateCommandQueue(&qd, IID_PPV_ARGS(&B.queue));
    if (FAILED(hr) || !B.queue) {
        rt_log("d3d12-bridge: CreateCommandQueue failed (0x%08lx)", (unsigned long)hr);
        B.device->Release();
        B.device = nullptr;
        return 0;
    }

    if (B.interop_exts) {
        B.get_mem_handle = (PFN_vkGetMemoryWin32HandleKHR)vkGetDeviceProcAddr(c->device, "vkGetMemoryWin32HandleKHR");
        B.get_sem_handle =
            (PFN_vkGetSemaphoreWin32HandleKHR)vkGetDeviceProcAddr(c->device, "vkGetSemaphoreWin32HandleKHR");
    }

    B.ready = 1;
    rt_log("d3d12-bridge: D3D12 device ready on Vulkan adapter LUID %08lx:%08lx (interop=%d)",
           (unsigned long)luid.HighPart, (unsigned long)luid.LowPart, vk_d3d12_interop_ready());
    return 1;
}

int vk_d3d12_ready(void) { return B.ready; }
int vk_d3d12_interop_ready(void) { return B.ready && B.interop_exts && B.get_mem_handle && B.get_sem_handle; }
void *vk_d3d12_device(void) { return B.device; }
void *vk_d3d12_queue(void) { return B.queue; }
void *vk_d3d12_dxgi_factory(void) { return B.factory; }

int vk_d3d12_tex_create(VkD3d12Tex *out, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage) {
    memset(out, 0, sizeof *out);
    if (!vk_d3d12_interop_ready() || !w || !h) return 0;
    const VkCtx *c = vk_ctx();

    VkExternalMemoryImageCreateInfo emi = {};
    emi.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    emi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

    VkImageCreateInfo ici = {};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.pNext = &emi;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent = {w, h, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(c->device, &ici, NULL, &out->vk_img) != VK_SUCCESS) return 0;

    VkMemoryRequirements mr = {};
    vkGetImageMemoryRequirements(c->device, out->vk_img, &mr);
    uint32_t mt = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == UINT32_MAX) {
        vk_d3d12_tex_destroy(out);
        return 0;
    }

    VkMemoryDedicatedAllocateInfo dai = {};
    dai.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dai.image = out->vk_img;

    VkExportMemoryAllocateInfo emai = {};
    emai.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
    emai.pNext = &dai;
    emai.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

    VkMemoryAllocateInfo mai = {};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.pNext = &emai;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = mt;
    if (vkAllocateMemory(c->device, &mai, NULL, &out->vk_mem) != VK_SUCCESS) {
        vk_d3d12_tex_destroy(out);
        return 0;
    }
    if (vkBindImageMemory(c->device, out->vk_img, out->vk_mem, 0) != VK_SUCCESS) {
        vk_d3d12_tex_destroy(out);
        return 0;
    }

    VkMemoryGetWin32HandleInfoKHR ghi = {};
    ghi.sType = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR;
    ghi.memory = out->vk_mem;
    ghi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    HANDLE h_nt = NULL;
    if (B.get_mem_handle(c->device, &ghi, &h_nt) != VK_SUCCESS || !h_nt) {
        vk_d3d12_tex_destroy(out);
        return 0;
    }
    out->nt_handle = h_nt;

    ID3D12Resource *res = nullptr;
    HRESULT hr = B.device->OpenSharedHandle(h_nt, IID_PPV_ARGS(&res));
    if (FAILED(hr) || !res) {
        vk_d3d12_tex_destroy(out);
        return 0;
    }
    out->d3d_res = res;

    VkImageViewCreateInfo vci = {};
    vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image = out->vk_img;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = fmt;
    vci.subresourceRange.aspectMask =
        (fmt == VK_FORMAT_D32_SFLOAT || fmt == VK_FORMAT_D16_UNORM) ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                                    : VK_IMAGE_ASPECT_COLOR_BIT;
    vci.subresourceRange.levelCount = 1;
    vci.subresourceRange.layerCount = 1;
    if (vkCreateImageView(c->device, &vci, NULL, &out->vk_view) != VK_SUCCESS) {
        vk_d3d12_tex_destroy(out);
        return 0;
    }
    out->vk_fmt = fmt;
    out->w = w;
    out->h = h;
    return 1;
}

void vk_d3d12_tex_destroy(VkD3d12Tex *tex) {
    if (!tex) return;
    const VkCtx *c = vk_ctx();
    if (tex->d3d_res) ((ID3D12Resource *)tex->d3d_res)->Release();
    if (tex->nt_handle) CloseHandle((HANDLE)tex->nt_handle);
    if (c && c->device) {
        if (tex->vk_view) vkDestroyImageView(c->device, tex->vk_view, NULL);
        if (tex->vk_img) vkDestroyImage(c->device, tex->vk_img, NULL);
        if (tex->vk_mem) vkFreeMemory(c->device, tex->vk_mem, NULL);
    }
    memset(tex, 0, sizeof *tex);
}

int vk_d3d12_sync_create(VkD3d12Sync *out) {
    memset(out, 0, sizeof *out);
    if (!vk_d3d12_interop_ready()) return 0;
    const VkCtx *c = vk_ctx();

    VkExportSemaphoreCreateInfo esci = {};
    esci.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO;
    esci.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;

    VkSemaphoreTypeCreateInfo stci = {};
    stci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    stci.pNext = &esci;
    stci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    stci.initialValue = 0;

    VkSemaphoreCreateInfo sci = {};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    sci.pNext = &stci;
    if (vkCreateSemaphore(c->device, &sci, NULL, &out->vk_sem) != VK_SUCCESS) return 0;

    VkSemaphoreGetWin32HandleInfoKHR ghi = {};
    ghi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR;
    ghi.semaphore = out->vk_sem;
    ghi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    HANDLE h_nt = NULL;
    if (B.get_sem_handle(c->device, &ghi, &h_nt) != VK_SUCCESS || !h_nt) {
        vk_d3d12_sync_destroy(out);
        return 0;
    }
    out->nt_handle = h_nt;

    ID3D12Fence *fence = nullptr;
    HRESULT hr = B.device->OpenSharedHandle(h_nt, IID_PPV_ARGS(&fence));
    if (FAILED(hr) || !fence) {
        vk_d3d12_sync_destroy(out);
        return 0;
    }
    out->d3d_fence = fence;
    out->value = 0;
    return 1;
}

void vk_d3d12_sync_destroy(VkD3d12Sync *sync) {
    if (!sync) return;
    const VkCtx *c = vk_ctx();
    if (sync->d3d_fence) ((ID3D12Fence *)sync->d3d_fence)->Release();
    if (sync->nt_handle) CloseHandle((HANDLE)sync->nt_handle);
    if (c && c->device && sync->vk_sem) vkDestroySemaphore(c->device, sync->vk_sem, NULL);
    memset(sync, 0, sizeof *sync);
}

int vk_d3d12_sync_wait_on_d3d(VkD3d12Sync *sync, uint64_t val) {
    if (!sync || !sync->d3d_fence || !B.queue) return 0;
    return SUCCEEDED(B.queue->Wait((ID3D12Fence *)sync->d3d_fence, val));
}

int vk_d3d12_sync_signal_from_d3d(VkD3d12Sync *sync, uint64_t val) {
    if (!sync || !sync->d3d_fence || !B.queue) return 0;
    return SUCCEEDED(B.queue->Signal((ID3D12Fence *)sync->d3d_fence, val));
}

void vk_d3d12_shutdown(void) {
    if (B.queue) B.queue->Release(), B.queue = nullptr;
    if (B.device) B.device->Release(), B.device = nullptr;
    if (B.factory) B.factory->Release(), B.factory = nullptr;
    B.ready = 0;
    B.tried = 0;
    B.interop_exts = 0;
    B.get_mem_handle = nullptr;
    B.get_sem_handle = nullptr;
}

}   // extern "C"

#endif
