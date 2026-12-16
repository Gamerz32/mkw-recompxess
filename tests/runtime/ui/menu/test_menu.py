"""The performance overlay's counter, its upscaler's name and the overlay's Vulkan error log in
runtime/ui/menu/menu.cpp, cut from the real source and built as C++ without ImGui or Vulkan:

- perf_tick: the frame rate over half-second windows of presents; with frame generation the game's frames and the
  presents ("60/120 fps"), a present of a made frame keeping the game's frame number; the full panel counts them too
  (78bbaae6: it showed the game's rate only); a stall over 2 s starts the window again, and the game frames' lows
  follow the rate.
- the mode follows MKW_PERF_OVERLAY (off, fps, full; F10 cycles them), a change clearing the line, and the full
  panel names the GPU once.
- vk_check: a failed call of ImGui's Vulkan back end is logged, the first 20 (#950, #1103: a failed buffer
  allocation crashed in vkMapMemory with nothing said).
- upscale_engine_name: the full panel names the upscaler that made the frame (vk_tmp_upscale_sizes: the engine that
  ran), FSR 4 included, and FSR 3.1 when it ran in FSR 4's place.

Usage: uv run pytest tests/runtime/ui/menu/test_menu.py
"""

from __future__ import annotations

from pathlib import Path

import pytest

import srccut

ROOT = Path(__file__).resolve().parents[4]
SOURCE = ROOT / "runtime/ui/menu/menu.cpp"

HARNESS = r"""
// C headers: the Windows CI's clang is older than the MSVC STL's <cstdio> accepts (STL1000)
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace std {
template <class T> struct atomic {
    T v;
    void store(T x) { v = x; }
    T load() const { return v; }
};
}

typedef int VkResult;
enum { VK_SUCCESS = 0, VK_ERROR_OUT_OF_DEVICE_MEMORY = -2 };
struct MenuTarget { int unused; };
enum UiTextId { UI_PERF_LINE_FPS, UI_PERF_LINE_FPS_FG };
static const char *menu_text(UiTextId id) { return id == UI_PERF_LINE_FPS ? "%.0f FPS" : "%.0f/%.0f fps"; }
static void rt_log(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    printf("log: ");
    vprintf(f, ap);
    printf("\n");
    va_end(ap);
}

// mkw.ini: the overlay's mode and frame generation, its version bumped by each set
static char overlay[16] = "off", framegen[16] = "off";
static unsigned version;
static unsigned cfg_version(void) { return version; }
static const char *cfg_value(const char *k) { return !strcmp(k, "MKW_FRAMEGEN") ? framegen : overlay; }
static void cfg_set(const char *k, const char *v) {
    snprintf(!strcmp(k, "MKW_FRAMEGEN") ? framegen : overlay, 16, "%s", v);
    version++;
}

// perfmon: the lows and the mode, printed when they change
static int lows;
static void perf_lows_reset(void) { printf("lows reset\n"); }
static void perf_lows_add(uint64_t ns) { (void)ns; lows++; }
static int perf_lows_fps(float *l1, float *l01) {
    if (!lows) return 0;
    *l1 = 41, *l01 = 28;
    return 1;
}
static void perfmon_mode(int m) { printf("perfmon mode %d\n", m); }
static void perf_gpu_once(const MenuTarget *t) { (void)t; printf("gpu named\n"); }

#include "menu.inc"

// presents every `step` ns, `per` presents per game frame, n presents from `at`
static uint64_t at = 1000000000ull, frame_no;
static void run(int n, uint64_t step, int per, const MenuTarget *t) {
    for (int i = 0; i < n; i++) {
        if (i % per == 0) frame_no++;
        at += step;
        perf_tick(at, frame_no, t);
        if (g_perf_text[0]) printf("%s\n", g_perf_text), g_perf_text[0] = 0;
    }
}

int main(int argc, char **argv) {
    (void)argc;
    MenuTarget t = {0};
    const char *s = argv[1];
    if (!strcmp(s, "fps")) {   // 60 game frames a second; argv[2] mode, argv[3] frame generation
        cfg_set("MKW_PERF_OVERLAY", argv[2]), cfg_set("MKW_FRAMEGEN", argv[3]);
        int fg = strcmp(argv[3], "off") != 0;
        run(fg ? 62 : 31, fg ? 8333334 : 16666667, fg ? 2 : 1, &t);
        if (!strcmp(argv[2], "full")) printf("game %.0f shown %.0f\n", g_perf_game_fps, g_perf_shown_fps);
    }
    if (!strcmp(s, "stall")) {   // 20 frames, 3 s without one, 31 frames at 30
        cfg_set("MKW_PERF_OVERLAY", "fps");
        run(20, 16666667, 1, &t);
        at += 3000000000ull;
        run(1, 0, 1, &t);
        run(16, 33333334, 1, &t);
    }
    if (!strcmp(s, "cycle")) {   // F10 three times from off
        for (int i = 0; i < 3; i++) {
            menu_perf_cycle();
            run(1, 16666667, 1, &t);
            printf("mode %s %d saved %d\n", overlay, g_perf_mode, g_perf_save.load());
        }
    }
    if (!strcmp(s, "vk")) {   // a success, then 25 failures
        vk_check(VK_SUCCESS);
        for (int i = 0; i < 25; i++) vk_check(VK_ERROR_OUT_OF_DEVICE_MEMORY);
    }
    return 0;
}
"""


@pytest.fixture(scope="module")
def exe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    cuts = {
        "menu.inc": srccut.function(SOURCE, "static void vk_check(")
        + srccut.between(SOURCE, "static unsigned g_perf_ver", "// A host action's setting flipped")
        + srccut.function(SOURCE, "static void perf_tick(")
    }
    flags = ("-x", "c++", "-std=c++17", "-Wall", "-Werror", "-Wno-unused-function", "-Wno-format-security")
    return srccut.build(tmp_path_factory.mktemp("menu"), HARNESS, cuts, flags=flags)


def out(exe: Path, *args: str) -> list[str]:
    r = srccut.run(exe, *args)
    assert r.returncode == 0, r.stderr
    return r.stdout.splitlines()


def test_fps_line_over_half_second_windows(exe: Path) -> None:
    # the first present starts the window; 30 more at 60 fps close it, the lows of 29 game frames after it
    assert out(exe, "fps", "fps", "off") == ["lows reset", "perfmon mode 1", "60 FPS  1% 41  0.1% 28"]


def test_frame_generation_shows_game_frames_and_presents(exe: Path) -> None:
    assert out(exe, "fps", "fps", "2x")[-1] == "60/120 fps  1% 41  0.1% 28"


def test_full_panel_counts_the_rates_too(exe: Path) -> None:
    # 78bbaae6: the full panel's "60/120 fps" with frame generation needs the window counted in full mode
    assert out(exe, "fps", "full", "2x") == [
        "lows reset",
        "gpu named",
        "perfmon mode 2",
        "60/120 fps  1% 41  0.1% 28",
        "game 60 shown 120",
    ]


def test_a_stall_starts_the_window_again(exe: Path) -> None:
    # 20 frames at 60 do not fill the window; after 3 s without a frame, 16 at 30 fps (533 ms) give 30, not an
    # average with the stall
    assert out(exe, "stall")[2:] == ["30 FPS  1% 41  0.1% 28"]


def test_f10_cycles_off_fps_full_and_saves(exe: Path) -> None:
    assert out(exe, "cycle") == [
        "lows reset",
        "perfmon mode 1",
        "mode fps 1 saved 1",
        "lows reset",
        "gpu named",
        "perfmon mode 2",
        "mode full 2 saved 1",
        "lows reset",
        "perfmon mode 0",
        "mode off 0 saved 1",
    ]


def test_failed_overlay_vulkan_calls_are_logged_twenty_times(exe: Path) -> None:
    lines = out(exe, "vk")
    assert len(lines) == 20
    assert lines[0] == "log: menu: Vulkan call of the overlay failed: -2 (1 logged)"
    assert lines[-1] == "log: menu: Vulkan call of the overlay failed: -2 (20 logged)"


# The engine that made the frame, as vk_temporal.c publishes it (VK_TMP_DLSS 1, VK_TMP_FSR3 2, VK_TMP_FSR4 3): where
# FSR 4 could not run, FSR 3.1 made the frame and is named.
NAMES = r"""
#include <stdio.h>
#include "names.inc"
int main() {
    for (int up = 1; up <= 4; up++) printf("%d %s\n", up, upscale_engine_name(up));
    return 0;
}
"""


@pytest.fixture(scope="module")
def names_exe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    cuts = {"names.inc": srccut.function(SOURCE, "static const char *upscale_engine_name(")}
    flags = ("-x", "c++", "-std=c++17", "-Wall", "-Werror")
    return srccut.build(tmp_path_factory.mktemp("menu_names"), NAMES, cuts, flags=flags)


def test_the_overlay_names_the_upscaler_that_ran(names_exe: Path) -> None:
    assert out(names_exe) == ["1 DLSS", "2 FSR 3.1", "3 FSR 4", "4 XeSS"]
