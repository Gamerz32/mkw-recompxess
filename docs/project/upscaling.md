# DLSS, FSR 3.1, FSR 4, frame generation and Reflex

Optional, off by default. Settings in `mkw.ini` (section `[display]`) or the F1 menu's Screen tab. DLSS, DLSS Frame
Generation and Reflex need NVIDIA's driver pieces loaded when the game starts: turned on from off in the menu, they
apply after a restart, and the menu says so under their row ("Not available on this PC" when the GPU or driver cannot
run them; the game's own picture and pacing stay).

| Setting | Values | What it does |
|---|---|---|
| `temporal` | `off`, `dlss`, `fsr3`, `fsr4`, `xess` | NVIDIA DLSS Super Resolution (RTX GPUs; `nvngx_dlss.dll`), AMD FSR 3.1 (any GPU; on Windows `amd_fidelityfx_loader_vk.dll` and `amd_fidelityfx_upscaler_vk.dll`, or the older `amd_fidelityfx_vk.dll`; built in on Linux), AMD FSR 4 (Radeon GPUs; [below](#fsr-4)) or Intel XeSS (any Vulkan 1.3 GPU; `libxess.dll` on Windows, optional `libxess.so` on Linux) in the place of the game's own upscale. FSR 3.1 and FSR 4 live (FSR 4 on Linux at the next start when the game started without it); DLSS and XeSS at the next start when the game started without them. Without a usable engine the game keeps its own resolution and the log says why |
| `temporal_quality` | `native`, `quality`, `balanced`, `performance`, `ultra` | The share of the screen's lines the race renders at (100, 67, 58, 50, 33 %). The game renders at most 1440 lines. At the next start |
| `dlss_preset` | `default`, `j`, `k`, `l`, `m` | DLSS's model. Live |
| `temporal_sharpness` | `0`..`100` | FSR 3.1's and FSR 4's sharpening. Live |
| `cas` | `off`, `on` | AMD's contrast adaptive sharpening (CAS) of the race after DLSS, DLAA, FSR 3.1 or XeSS, before the HUD. Needs `temporal` on. Live |
| `cas_sharpness` | `0`..`100` | CAS's strength. Live |
| `framegen` | `off`, `auto`, `2`, `3`, `4`, `120` | Frames shown per game frame, or a 120 fps display target. The target and Auto respect the display, swapchain and selected engine's limit |
| `fg_engine` | `flow`, `dlss`, `fsr3`, `xefg` | Who makes those frames: the port's optical flow, DLSS Frame Generation (RTX 40/50; `nvngx_dlssg.dll`; up to 4x on RTX 50), FSR 3.1 frame generation (one generated frame, 2x; `amd_fidelityfx_framegeneration_vk.dll`) or Intel XeSS Frame Generation (`libxess_fg.dll` + `libxell.dll` on Windows via Vulkan ↔ D3D12 interop; up to 4x on Intel Arc, 2x on other GPUs). DLSS-G, FSR FG and XeSS-FG need `temporal` on: they use its depth and motion vectors. Live, but DLSS-G and XeSS-FG at the next start when the game started without them |
| `reflex` | `off`, `on`, `boost` | NVIDIA Reflex through `VK_NV_low_latency2`. Live once the game started with it on; from off, at the next start |
| `antilag` | `off`, `on` | AMD Anti-Lag 2 through `VK_AMD_anti_lag`, Reflex's counterpart on Radeon drivers. The extension is only enabled with it on at start: first turned on in the menu, after a restart |
| `xell` | `off`, `on` | Intel Xe Low Latency (`libxell.dll` on Windows via D3D12 interop), Reflex's counterpart on Intel Arc GPUs and required alongside XeSS-FG. First turned on in the menu, after a restart |

On Linux, DLSS needs NVIDIA's proprietary driver (its `libnvidia-ngx.so.1`) and the DLSS model,
`libnvidia-ngx-dlss.so.<version>` from [NVIDIA's DLSS repository](https://github.com/NVIDIA/DLSS/tree/main/lib/Linux_x86_64/rel)
(the file as it is, or renamed `libnvidia-ngx-dlss.so`), in the game folder (the one with `mkw.ini`) or next to `mkw`.
Picking DLSS or DLSS frame generation in the launcher or the in-game menu downloads it into the game folder, as on
Windows (below); by hand, for instance:

```sh
url=$(curl -s https://api.github.com/repos/NVIDIA/DLSS/contents/lib/Linux_x86_64/rel |
      grep -oE 'https://raw\.githubusercontent\.com/[^"]+libnvidia-ngx-dlss\.so[^"]*' | head -n 1)
curl -fL "$url" -o "<game folder>/libnvidia-ngx-dlss.so"
```

With `resolution = 2160` (or a window taller than 1440 lines with `temporal` on), the upscaler writes the full output
resolution and the HUD is drawn at it too (`MKW_TEMPORAL_RETARGET=0` turns that off).

The libraries are not in the package (NVIDIA's licence forbids shipping DLSS's files on their own): picking DLSS, FSR
3.1 or their frame generation in the launcher or the in-game menu downloads them from NVIDIA's and AMD's official
releases next to `mkw.exe` (`tools/prepare/libs.py`, the files and their sha256 in `libs.tsv`), and the option row
shows the progress; they load at the next start. A file already there is kept, so a newer DLSS put there by hand
stays. On Linux only DLSS and DLSS frame generation, into the game folder (the AppImage's own folder is read-only):
FSR 3.1's upscaler needs no download there, it is built into the runtime (AMD's FidelityFX SDK 1.1.4,
`third_party/FidelityFX`), also per view in 3-4 player split screen; FSR frame generation has no Linux library.

## FSR 4

`temporal = fsr4` asks AMD's FidelityFX API for its newest FSR 4 (4.x) by name and gives it what FSR 3.1 gets: the same
images, jitter, quality shares, sharpness, CAS and retarget. `fsr3` asks for the newest 3.x by name in the same way, so
each entry runs what it says, and the log names the provider in use when a context is made:

```
ffx[sr]: selected provider 4.1.1 Vulkan INT8 (id 17700776144959180801)
```

Where FSR 4 cannot run (no library, no 4.x for this GPU, a context or dispatch refused), FSR 3.1 runs in its place and
one `ffx[fsr4]:` line says why, for instance `ffx[fsr4]: FSR 4 did not run: FSR 3.1 in its place until MKW_TEMPORAL
changes`. Picking another value and `fsr4` again tries FSR 4 again. The performance overlay names the engine that made
the frame, FSR 3.1 when it ran in FSR 4's place. In split screen FSR 4 makes one full-screen pass, as the API's FSR 3.1
does on Windows.

`temporal_quality = native` (the menu's "Native AA" with FSR picked, AMD's name for it; "Native (DLAA)" with DLSS) runs FSR 4 as anti-aliasing at the full resolution, as it does
DLSS: in a time trial at 1440p the context was `2560x1440 -> 2560x1440` and every frame went through it (RX 7900 XTX,
RADV, fsr4-vk 4.1.2, 08/12/2026). On Linux FSR 4 also ran with the game drawing HDR, which the built-in FSR 3.1 does not
(its shaders are SDR only, `MKW_HDR=off`): there, where FSR 4 cannot run, the game's own upscale takes its place.

Seen in races on that machine (08/12/2026, HDR off): with `MKW_FFX_COMPUTE_DERIV=0` the entry was refused and the
built-in FSR 3.1 upscaled in its place; `fsr4` picked during a race that started with `fsr3` logged "FSR 4 from the
next start" and FSR 3.1 went on; from `fsr4` to `fsr3` and back, each engine took over at once and FSR 4's context
was the one it had; two-player split screen ran FSR 4 as one full-screen pass (921 frames, no failure).

**Windows.** The same two DLLs as FSR 3.1 (AMD's SDK 2.4.0, the `fsr3` rows of `libs.tsv`), downloaded when FSR 4 is
picked. AMD's manual for FSR Upscaling 4 lists the Radeon RX 9000, RX 7000 and RX 6000 series and some Ryzen processors
with Radeon graphics. Not run on Windows with AMD's driver. The Windows build was run on Linux instead (RX 7900 XTX,
RADV), with `mkw.exe --probe-fsr4` and AMD's two DLLs:

- Under GE-Proton 11-3 the library offered `4.1.2, 3.1.6, 2.3.4`. `MKW_TEMPORAL=fsr4` pinned `4.1.2`, made its context
  (`selected provider 4.1.2`, 181 MiB of VRAM) and upscaled the probe's 12 frames (mean error against the pattern
  0.0019); `MKW_TEMPORAL=fsr3` pinned `3.1.6` from the same list (102 MiB), the case the pin is for.
- Under Wine 11.0 it offered `3.1.6, 2.3.4` and no 4.x, so FSR 3.1 ran in FSR 4's place, and `fsr3` pinned `3.1.6`.

**Linux.** AMD publishes no FSR 4 library for Linux, and the project ships none, downloads none and answers for none.
A Vulkan build of the FidelityFX API library named `amd_fidelityfx_upscaler_vk.so` is looked for in this order:
`MKW_FSR4_LIBRARY` (an absolute path to the file, for testing a build kept elsewhere), the game folder (the one with
`mkw.ini`), then the folder of `mkw`. The menu says under the row when none is found. It was tested with two builds
of fsr4-vk, with `--probe-fsr4` on an RX 7900 XTX (RADV, Mesa 26.3.1):

| Build | File | Its list, in its order | Picked | Ran as |
|---|---|---|---|---|
| 4.1.1 | 12798632 bytes, SHA-256 `0927fd4be93df80d8c4c428cc1b89359413f1a11b7e0af3c39d0b19bed4d1dde` | `4.1.1 Vulkan Auto`, `4.1.1 Vulkan INT8`, `4.1.1 Vulkan FP8` | `4.1.1 Vulkan Auto` | `4.1.1 Vulkan INT8` |
| 4.1.2 | 11129992 bytes, SHA-256 `f22093f9814c0368740c62d5d824fc772575325de63068f3516271ff47b3aaa5` | `4.1.2 Vulkan (auto, model chosen per device)`, `4.1.2 Vulkan INT8 (experimental)`, `4.1.2 Vulkan FP8 (experimental)`, `4.1.2 Vulkan (reference id, model chosen per device)` | `4.1.2 Vulkan (auto, model chosen per device)` | `4.1.2 Vulkan INT8 (experimental)` |

Both upscaled the probe's frames with the same result (below). What follows was seen with both unless it names one.

Such a library records with descriptor buffers, and its INT8 model uses linear compute derivatives. So
`temporal = fsr4` must be set when the game starts, with the library in place: only then is the device made with
`VK_EXT_descriptor_buffer` and `VK_KHR_compute_shader_derivatives` (`MKW_FFX_COMPUTE_DERIV=0` keeps the second off),
and the log says so:

```
vk: FSR 4 asked for at the start, its library found: descriptor buffers on, linear compute derivatives on
```

Chosen later in the menu, it applies at the next start and FSR 3.1 runs until then. The other cases each get one line:

| Case | Line |
|---|---|
| Not asked for at the start | `ffx[fsr4]: MKW_TEMPORAL was not fsr4 when the device was made: FSR 4 from the next start` |
| No library | `ffx[fsr4]: no amd_fidelityfx_upscaler_vk.so in the game folder (...) or mkw's (...)` |
| Device without linear compute derivatives | `ffx[fsr4]: 4.1.2 Vulkan (auto, model chosen per device) needs linear compute derivatives, which this device was made without` |
| Driver without descriptor buffers | `ffx[fsr4]: the context was refused: this GPU's driver lacks VK_EXT_descriptor_buffer` |

The first three were seen with `--probe-fsr4` (`MKW_TEMPORAL=off`, `MKW_FSR4_LIBRARY=/nonexistent`,
`MKW_FFX_COMPUTE_DERIV=0`; the first with 4.1.1 in place, the third with each build, naming its picked entry), each
followed by FSR 3.1; the last only in the tests, as no such driver was at hand. Without the derivatives an entry whose
name contains `Vulkan` is refused unless it names `FP8`: the assumption is that in these builds any other entry may
resolve to the INT8 model, as both builds' auto entry did here. The pick does not move on to FP8.

The probe showed two needs of both builds, and only the Linux library gets them, AMD's library on Windows being given
what it had before. Each build checks the state each image is said to be in and refused `COMMON`, so it is told
`COMPUTE_READ` for colour, depth and motion vectors and `UNORDERED_ACCESS` for its output (each is in `GENERAL` either
way). Each also refused a dispatch without an exposure image, so it gets a 1x1 `R32_FLOAT` holding 1.0, the exposure
FSR 3.1 uses when it has none. No colour clean-up or depth flag was needed. The device's descriptor buffers are made
without push descriptors or ignored image layouts, and both builds ran that way.

fsr4-vk writes its own log, `fsr4.log`, into the working folder; `FSR4_VK_LOG_PATH=<file>` writes it to that file
instead. Both were seen with both builds. The runtime does not set `FSR4_VK_LOG_PATH`.

**Probe.** `--probe-fsr4` runs FSR 4 through the runtime's own FSR 4 path without the game: 12 synthetic frames, 1280x720 to
2560x1440, a pattern moving by a known vector with its motion vectors, a depth ramp and the runtime's jitter. It exits
1 with one line on FSR 4 not available (the reason), a context or dispatch error, a non-finite value, a single-valued
output or a mean far from the input's. Run it with `MKW_TEMPORAL=fsr4` so the device is made for FSR 4; with
`MKW_TEMPORAL=fsr3` the same frames go through FSR 3.1 as `fsr3` runs it;
`MKW_FSR4_PROBE_OUT=<file.ppm>` writes the picture. On the RX 7900 XTX it passed with both builds: output mean 0.4982
against the input's 0.5000, mean error against the pattern 0.0019, no non-finite value.

## With everything off

Nothing of this changes the game: the device is made with the same extensions and one queue, the game's tick is the
console's 60 Hz, and NGX is not loaded. What frame generation needs is taken only when it is asked for:

| Switch | Unset | What it does |
|---|---|---|
| `MKW_VSYNC_LOCK` | on with frame generation | The game's tick locked to the display's refresh (59.94 or 119.88 Hz: the game runs 0.1 % slower), so frames do not drift across its vblanks. `1` always, `0` never |
| `MKW_PHASE_LOCK` | on with frame generation at start | A thread waits for each present (`VK_KHR_present_wait`) and moves the flips half a refresh away from a vblank. `1` always, `0` never. Off with `MKW_VK_PRESENT=immediate`, which shows each flip at once: the flips go at their time (`MKW_IMMEDIATE_AT_TIME=0` keeps it there) |
| `MKW_FG_QUEUE` | on with frame generation at start | Frame generation's work on a second queue of the graphics family. `1` always, `0` one queue |
| `MKW_ACQUIRE_HIRES` | off | The wait for a swapchain image with the high-resolution timer instead of millisecond sleeps (measured on one Windows machine: waits for an A/B on more) |
| `MKW_TEMPORAL_NGX` | with DLSS or DLSS-G at start | Load NGX. `1` always, `0` never |

## How it works

MKW renders its 3D scene and its screen (HUD) at two resolutions of its own (`GamePerformanceGraphicsConfigGParam` in
the RomFS). With the 3D lines below the screen's, it renders the scene smaller and scales it with one compute dispatch
after SMAA; with them equal, SMAA writes the screen target directly. `runtime/gfx/vk/exec/vk_temporal.c` takes the
place of that dispatch (or of the SMAA blend: DLAA), with:

- jitter: a Halton (2, 3) sub-pixel offset of the viewport of the draws that read the scene's camera block;
- motion vectors: every depth pixel reprojected through the game's own previous view-projection, which its camera
  block keeps (rows 21-31) beside this frame's (`runtime/shaders/temporal/tmp_mv.comp`);
- the tonemapped scene before SMAA as colour, the scene's D32 depth.

DLSS and DLSS Frame Generation go through NGX, loaded from the NVIDIA driver at run time (no NVIDIA SDK in the build);
FSR 3.1 through AMD's FidelityFX API DLLs on Windows (`runtime/third_party/ffx_sdk`, MIT headers) and on Linux through
the SDK's upscaler built in (`vk_tmp_fsr3_sdk.cpp`, one context per split-screen view). Frame generation keeps the
port's presenter (`vk_framegen.c`): only the frame synthesis changes. Reflex: `vk_reflex.c` / `vk_latency.c`.

**Anti-Lag 2** (`vk_antilag.c`) is a driver extension, with no library to fetch: the device is made with
`VK_AMD_anti_lag` wherever the driver has it, which changes nothing until the row is on. The driver is then told two
moments of each game frame: the input stage on the game thread before the game's frame update (where Reflex sleeps;
the driver may wait there), and the present stage on the present thread right before that frame's
`vkQueuePresentKHR`, with the same frame id. Frames made by frame generation are not reported, and `maxFPS` is 0:
the game paces itself. Where NVIDIA Reflex runs it stays off; without the extension the row says "not available".
RADV of Mesa 26.3.1 offers the extension itself; a Mesa that has it only in its
`VK_LAYER_MESA_anti_lag` layer needs `ENABLE_LAYER_MESA_ANTI_LAG=1` set by the player. Not run on Windows with
AMD's driver.

Measured (09/12/2026, RX 7900 XTX, RADV of Mesa 26.3.1, Grand Prix races, `MKW_LATENCY=1`, the median from the
game's read to the screen over 5 s windows, the window after each change left out):

| Race | Frame interval | Off | On |
|---|---|---|---|
| 1440 lines, 60 fps held, the row changed three times in 70 s | 16.7 ms | 40 to 48 ms | 43 to 45 ms |
| 2880 lines (3D at 4431), GPU-bound at 0.95x speed, changed every 600 frames for 125 s | 17.1 ms | 43.2 ms (8 windows) | 45.1 ms (9 windows) |

So no gain here in either case, and about 2 ms more with it on in the GPU-bound one. Why is not established; a guess is that
the port's presenter already shows each frame at a display time of its own choosing, which leaves the driver little
queue to shorten. Moving the input stage did not change it (the same GPU-bound race, one run each, not kept in the
code): at the game's first controller read of the frame, 42.5 ms off and 42.6 ms on; right after the game hands its
frame to the presenter, 41.3 ms off and 42.9 ms on. Each change
took at its next frame and the frame interval did not move. The Windows build finds the extension and its entry
point under GE-Proton 11-3 and Wine 11.0 on the same card (the device's start only: no frame was run there).

The player's kart moves with the camera, so camera motion is wrong for it: near pixels in the kart's part of the screen
that match the last frame's picture better standing still than moved with the camera get no motion (a circle around
the kart's place on the first frame; `MKW_TEMPORAL_KART_CIRCLE=1` keeps the circle).

Known: with the NVIDIA App's DLSS Frame Generation override on (NVIDIA App > Graphics > DLSS Override - Frame
Generation), NGX loads the App's model with its render preset 3 and the made frames come out as an even blend of the two
game frames, whatever depth, motion vectors or camera they are given (measured with `MKW_FG_DUMP`). With the override off,
the `nvngx_dlssg.dll` next to `mkw.exe` interpolates properly. `MKW_NGX_LOG=1` logs which model was loaded.

Diagnostics: `MKW_TEMPORAL_DEBUG=mv|nojitter`, `MKW_TEMPORAL_JSIGN`, `MKW_TEMPORAL_TRACE=<frame>`, `MKW_TEMPORAL_KART=0`,
`MKW_NGX_LOG=1|2` (NGX's own log lines in ours), `MKW_DLSSG_EXP=<mask>` (vk_temporal.c vk_tmp_dlssg), `MKW_FG_DUMP`.

## Frame-generation diagnostics under development

`--probe-fsr-fg` runs the real FSR provider without game assets or a window, using an analytical moving plane and a
fixed foreground object and shadow. `MKW_FSR_PROBE_MV=geometry|image|zero` selects the known motion input;
`MKW_FSR_PROBE_SHIFT=0,-64` sets integer pixel displacement, and `MKW_FSR_PROBE_OPAQUE=1` makes the shadow a constant
opaque patch with unambiguous zero image motion. `MKW_FSR_PROBE_OUT=<file.ppm>` writes the generated midpoint.
`MKW_FSR_PROBE_SHADOW_LIMIT=2` enables a quality gate against the analytical midpoint, in addition to the integration
check. On provider 3.1.6, the opaque image-motion case passes at `(0,-8)` but fails at `(0,-64)`: the body remains exact,
while shadow mean error rises from 0.225 to 41.429 levels of 255. A successful SDK dispatch alone is not quality acceptance.
`MKW_FSR_PROBE_STILL=1` freezes the endpoint images while retaining the injected motion, intentionally testing an
inconsistent game field against stationary SDK optical flow. `MKW_FFX_LIBRARY=<absolute DLL path>` selects an isolated
experimental API provider; a failed explicit load does not fall back to the installed DLL. An FG-only provider cannot
also supply FSR upscaling through this override.
On supported devices that explicit override also enables `VK_KHR_compute_shader_derivatives`: current DXC emits linear
compute-quad operations for the SDK's SPD shaders. The RTX 5080 reports both linear and quad support. Validation must be
confirmed active in the log; an elevated Windows loader ignores `VK_LAYER_PATH` and needs explicit layer registration.
The standalone provider harness uses `MKW_PROBE_NO_NGX=1`, `MKW_VK_TEX_POOL_MIN=0`, and `MKW_VRAM_HEADROOM=0` to avoid
initializing unrelated NGX state and game memory pools. `MKW_FSR_PROBE_SHUTDOWN=1` then tears down the device explicitly,
which avoids validation-loader teardown stalls and is separate from the measured interpolation result.

FSR frame generation's motion: on devices with `VK_NV_optical_flow` the hardware optical-flow queue supplies the image
motion of objects that camera reprojection cannot (rivals, the kart's wheels); on by default, `MKW_FG_NVOF=0` opts out,
`MKW_FG_NVOF_GRID=1|2|4` changes its vector grid (default 4). The provider's game-vector field stage is replaced by a
source-built kernel (`runtime/gfx/vk/spv/ffx_game_field_spv.h`, reproducible with `tools/ffx/builder/build.py`, matched to the
official shader by SHA-256 before it is substituted) that keeps verified stationary surfaces still: the asset-free
64-pixel-motion probe's shadow error falls from 41.429/255 to zero. `MKW_FG_NVOF_GEOMETRY`, `MKW_FG_NVOF_REFINE`, and
`MKW_FG_NVOF_CAMERA` (default off) test depth classification, endpoint correspondence, and camera agreement respectively;
race captures still show artifacts with each of them, none is an accepted quality fix. `MKW_FSR_FG_FLAT_DEPTH=1` supplies a
separate constant depth image to isolate SDK reconstruction; it never changes the game's depth and also does not fix the
shadow defect. These controls are diagnostic experiments, not recommended player settings.
