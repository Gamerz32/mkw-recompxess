// Lightweight Vulkan <-> D3D12 interop bridge on Windows (no-op stubs on other platforms).
//
// Intel's XeSS Frame Generation (libxess_fg.dll) and Xe Low Latency (libxell.dll) expose only D3D12 APIs
// (xefg_swapchain_d3d12.h, xell_d3d12.h). This bridge creates a D3D12 device on the same GPU adapter LUID as
// mkw-recomp's Vulkan device, and shares textures and timeline semaphores via VK_KHR_external_memory_win32 and
// VK_KHR_external_semaphore_win32. Nothing is initialized unless MKW_XELL=on or MKW_FG_ENGINE=xefg.
#pragma once
#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

// Called during Vulkan device creation (vk_device.c): appends Win32 external memory/semaphore extensions when
// XeFG is requested at start.
void vk_d3d12_device_exts(const VkExtensionProperties *have, uint32_t nhave, const char **ext, uint32_t *n,
                          uint32_t max);

// Initializes the D3D12 device and direct command queue matching Vulkan's active adapter LUID.
// Safe to call multiple times (idempotent); returns 1 on success, 0 on failure or non-Windows.
int vk_d3d12_init(void);
int vk_d3d12_ready(void);
int vk_d3d12_interop_ready(void);   // 1 when Win32 external memory + semaphore extensions are also enabled

// Opaque pointers (ID3D12Device*, ID3D12CommandQueue*, IDXGIFactory4*) for C callers (vk_xell.c) and C++ (vk_tmp_xefg.cpp).
void *vk_d3d12_device(void);
void *vk_d3d12_queue(void);
void *vk_d3d12_dxgi_factory(void);

// Shared 2D texture backed by VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT and opened in D3D12.
typedef struct {
    VkImage vk_img;
    VkDeviceMemory vk_mem;
    VkImageView vk_view;
    VkFormat vk_fmt;
    uint32_t w, h;
    void *d3d_res;   // ID3D12Resource*
    void *nt_handle;
} VkD3d12Tex;

int vk_d3d12_tex_create(VkD3d12Tex *out, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage);
void vk_d3d12_tex_destroy(VkD3d12Tex *tex);

// Shared timeline semaphore (VkSemaphore <-> ID3D12Fence).
typedef struct {
    VkSemaphore vk_sem;
    void *d3d_fence;   // ID3D12Fence*
    void *nt_handle;
    uint64_t value;
} VkD3d12Sync;

int vk_d3d12_sync_create(VkD3d12Sync *out);
void vk_d3d12_sync_destroy(VkD3d12Sync *sync);
int vk_d3d12_sync_wait_on_d3d(VkD3d12Sync *sync, uint64_t val);
int vk_d3d12_sync_signal_from_d3d(VkD3d12Sync *sync, uint64_t val);

void vk_d3d12_shutdown(void);

#ifdef __cplusplus
}
#endif
