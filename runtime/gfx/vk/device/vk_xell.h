// Intel Xe Low Latency (MKW_XELL=off|on) through libxell.dll and the Windows D3D12 interop bridge
// (vk_d3d12_bridge.h). On non-Windows platforms all calls are clean no-ops.
//
// Also supplies the xell_context_handle_t that Intel XeSS Frame Generation (vk_tmp_xefg.cpp) requires via
// xefgSwapChainSetLatencyReduction.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void vk_xell_init(void);             // after Vulkan device creation
int vk_xell_available(void);         // 1 when libxell.dll and its D3D12 context are active
int vk_xell_menu_state(void);        // 0 ok/off, 1 after a restart, 2 not available on this PC
void *vk_xell_context(void);         // xell_context_handle_t for XeFG (NULL when unavailable)

void vk_xell_frame_start(uint64_t id);   // game thread, before frame update: xellSleep + SIMULATION_START + INPUT_SAMPLE
void vk_xell_frame_end(uint64_t id);     // game thread, after frame update: SIMULATION_END
void vk_xell_submitted(uint64_t id);     // replay thread: RENDERSUBMIT_START / RENDERSUBMIT_END
void vk_xell_present_start(uint64_t id); // present thread: PRESENT_START
void vk_xell_present_end(uint64_t id);   // present thread: PRESENT_END

void vk_xell_shutdown(void);         // waits for admitted calls, destroys XeLL context before D3D12/Vulkan shutdown

#ifdef __cplusplus
}
#endif
