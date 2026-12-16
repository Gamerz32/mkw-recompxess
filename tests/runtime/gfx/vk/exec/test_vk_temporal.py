"""Sizes and engine the temporal upscaler (DLSS, FSR) works with in runtime/gfx/vk/exec/vk_temporal.c, cut from the real
source (functions, and the sections of run_upscaler and dlss_feature between their comments):

- split_target: three- and four-player views share the full-size upscale image with one dispatch per quadrant, each
  upscaled into its quadrant, not the whole image (#949); two players (no upscale), a scene at full resolution or a
  frame that is not a quadrant's share keep the whole target.
- the upscaler's picture above 16:9: DLSS keeps one ratio for both sides, so it upscales to the scene's shape at the
  output's height and the blit stretches the rest (#893: 1120x630 into 2520x1080 failed every evaluation); within 3 %
  it is the same shape; FSR keeps the output's.
- the DLSS feature's render size is the setting's share of the game's screen, not of the retargeted output (#952:
  2628x1479 for 1707x960 frames failed every evaluation), within the frame and the output; a share that would be DLAA
  for a frame that is not gets the frame's own size, and so does a frame under half the output (#1261: the screen
  changed in the menu, the 3D lines only at the next start).
- MKW_TEMPORAL's text to the engine (fsr4 appended; an unlisted text is off) and the row of cfg.c that lists it; the
  engine that runs for the one asked (engine_in_use, one test per row): FSR 4 where it can run, else FSR 3.1 in its
  place, else off; and FSR 4 failing at run time (read_cfg, fsr4_failed): FSR 3.1 from the next frame, said once, kept
  through other settings' changes, undone when MKW_TEMPORAL changes.
- use_fence_max: T.use_fence raised from several threads at once keeps the largest fence (#1227's shared texture lock
  lets chunk threads reach vk_tmp_sampled together).

Usage: uv run pytest tests/runtime/gfx/vk/exec/test_vk_temporal.py
"""

from __future__ import annotations

from pathlib import Path
import re
import sys

import pytest

import srccut

ROOT = Path(__file__).resolve().parents[5]
SOURCE = ROOT / "runtime/gfx/vk/exec/vk_temporal.c"
HEADER = ROOT / "runtime/gfx/vk/exec/vk_temporal.h"
CFG = ROOT / "runtime/core/base/cfg.c"

# vk_tmp_engine with the header's own engine values, and MKW_TEMPORAL's text as cfg_value hands it over
ENGINE = r"""
#include <stdio.h>
#include <string.h>
static const char *value;
static const char *cfg_value(const char *key) { return strcmp(key, "MKW_TEMPORAL") ? "" : value; }
#include "engine.inc"
int main(int argc, char **argv) {
    (void)argc;
    value = argv[1];
    printf("%d\n", vk_tmp_engine());
    return 0;
}
"""

# read_cfg with engine_in_use and fsr4_failed: which engine runs for the one asked, and FSR 4's run-time fallback, over
# stand-ins for the settings and the libraries. Steps on the command line: a value of MKW_TEMPORAL (a new setting),
# "other" (another setting changed), "frame" (read_cfg at a present, then the engine), "fail" (vk_tmp_fsr4_upscale
# returned 0); "engine A D F3 F4" prints engine_in_use alone.
MACHINE = r"""
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static struct {
    int engine, asked, fsr4_failed, warned_scene, kart, debug, preset;
    unsigned cfg_seen;
    float jsign[2], sharp, cas;
} T = {.cfg_seen = ~0u};
static struct { int dlss; } N;
static int version, ffx_ok = 1, fsr4_ok = 1, xess_ok = 1, fsr4_loads, vk_usnap_host_wanted;
static const char *temporal = "off";
static unsigned cfg_version(void) { return (unsigned)version; }
static int vk_tmp_engine(void) {
    return !strcmp(temporal, "dlss") ? 1 : !strcmp(temporal, "fsr3") ? 2 : !strcmp(temporal, "fsr4") ? 3 : !strcmp(temporal, "xess") ? 4 : 0;
}
static int vk_tmp_ffx_load(void) { return ffx_ok; }
static int vk_tmp_fsr4_load(const char **why) { (void)why; fsr4_loads++; return fsr4_ok; }
static int vk_tmp_xess_available(void) { return xess_ok; }
static int romfs_resolution_scene_permille(void) { return 667; }
static int vk_tmp_scene_permille(void) { return 667; }
static int cfg_bool(const char *k) { (void)k; return 0; }
static int cfg_int(const char *k) { (void)k; return 0; }
static const char *cfg_get(const char *k) { (void)k; return NULL; }
static const char *cfg_value(const char *k) { return !strcmp(k, "MKW_TEMPORAL") ? temporal : "off"; }
static void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("log ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
#include "machine.inc"
int main(int argc, char **argv) {
    (void)vk_usnap_host_wanted;   // read_cfg sets it; read here so clang's -Wunused-but-set-global passes
    if (argc == 7 && !strcmp(argv[1], "engine")) {
        printf("%d\n", engine_in_use(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), atoi(argv[5]), atoi(argv[6])));
        return 0;
    }
    for (int i = 1; i < argc; i++) {
        const char *s = argv[i];
        if (!strcmp(s, "frame")) {
            read_cfg();
            printf("engine %d\n", T.engine);
        } else if (!strcmp(s, "fail")) {
            fsr4_failed();
        } else if (!strcmp(s, "other")) {
            version++;
        } else if (!strcmp(s, "noffx")) {
            ffx_ok = 0;
        } else {
            temporal = s, version++;
        }
    }
    printf("fsr4 asked %d times\n", fsr4_loads);
    return 0;
}
"""

HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint32_t w, h; } Img;
enum { VK_TMP_OFF, VK_TMP_DLSS, VK_TMP_FSR };
static struct { int engine; } T;
static int permille;
static int romfs_resolution_scene_permille(void) { return permille; }
static int vk_tmp_scene_permille(void) { return permille; }

#include "fns.inc"

static void shape(uint32_t w, uint32_t h, uint32_t ow, uint32_t oh) {
#include "shape.inc"
    printf("%ux%u\n", uw, uh);
}
static void feature(uint32_t w, uint32_t h, uint32_t sw, uint32_t sh, uint32_t ow, uint32_t oh) {
#include "feature.inc"
    printf("%ux%u\n", mw, mh);
}

int main(int argc, char **argv) {
    (void)argc;
    const char *s = argv[1];
    permille = atoi(argv[2]);
    uint32_t a[6] = {0};
    for (int i = 0; i < 6 && 3 + i < argc; i++) a[i] = (uint32_t)atoi(argv[3 + i]);
    if (!strcmp(s, "split")) {
        Img in = {a[0], a[1]}, out = {a[2], a[3]};
        int r = split_target(&in, &out);
        printf("%d %ux%u\n", r, out.w, out.h);
    }
    if (!strcmp(s, "shape")) T.engine = (int)a[4], shape(a[0], a[1], a[2], a[3]);
    if (!strcmp(s, "feature")) feature(a[0], a[1], a[2], a[3], a[4], a[5]);
    return 0;
}
"""


@pytest.fixture(scope="module")
def exe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    cuts = {
        "fns.inc": srccut.function(SOURCE, "static int split_target(const Img *in, Img *out) {")
        + srccut.function(SOURCE, "static int perf_quality("),
        "shape.inc": srccut.between(SOURCE, "    uint32_t uw = ow, uh = oh;", "    // the camera: this frame's"),
        "feature.inc": srccut.between(SOURCE, "    int pm = vk_tmp_scene_permille();", "    ftick++;"),
    }
    flags = ("-std=gnu11", "-Wall", "-Werror", "-Wno-unused-function")
    return srccut.build(tmp_path_factory.mktemp("vk_temporal"), HARNESS, cuts, flags=flags)


def out(exe: Path, *args: object) -> str:
    r = srccut.run(exe, *map(str, args))
    assert r.returncode == 0, r.stderr
    return r.stdout.strip()


@pytest.mark.parametrize(
    ("pm", "inp", "target", "line"),
    [
        (667, (640, 360), (1920, 1080), "1 960x540"),  # four players at 1080p quality: a quadrant each (#949)
        (667, (1280, 720), (1920, 1080), "0 1920x1080"),  # one view: the whole image
        (1000, (640, 360), (1920, 1080), "0 1920x1080"),  # full resolution: no upscale
        (667, (500, 360), (1920, 1080), "0 1920x1080"),  # not a quadrant's share
    ],
)
def test_split_screen_views_upscale_into_their_quadrant(exe: Path, pm: int, inp, target, line: str) -> None:
    assert out(exe, "split", pm, *inp, *target) == line


@pytest.mark.parametrize(
    ("args", "line"),
    [
        ((1120, 630, 2520, 1080, 1), "1920x1080"),  # #893: the scene's 16:9 at the output's height
        ((1280, 720, 1920, 1080, 1), "1920x1080"),  # same shape
        ((832, 464, 1280, 720, 1), "1280x720"),  # within 3 %: the dynamic resolution's rounding
        ((1280, 720, 1920, 1200, 1), "1920x1080"),  # taller output: the scene's shape at its width
        ((1120, 630, 2520, 1080, 2), "2520x1080"),  # FSR: the output's
    ],
)
def test_dlss_upscales_to_the_scenes_shape(exe: Path, args, line: str) -> None:
    assert out(exe, "shape", 0, *args) == line


@pytest.mark.parametrize(
    ("pm", "args", "line"),
    [
        (667, (1707, 960, 2560, 1440, 3940, 2216), "1708x961"),  # #952: of the screen, not the retargeted output
        (667, (1280, 720, 2560, 1440, 2560, 1440), "1708x961"),  # a smaller frame runs on the setting's feature
        (500, (1707, 960, 2560, 1440, 3940, 2216), "1707x960"),  # never under the frame
        (1000, (2560, 1440, 2560, 1440, 3840, 1820), "2560x1440"),  # "native" of a screen under a retargeted output
        (1000, (1280, 720, 1280, 720, 1300, 730), "1280x720"),  # DLAA's band for a frame that is in it
        (0, (1600, 900, 2560, 1440, 2560, 1440), "1600x900"),  # no setting: the frame's
        (667, (1746, 982, 3840, 2160, 3840, 2160), "1746x982"),  # #1261: screen changed in the menu, 3D not yet
    ],
)
def test_dlss_feature_render_size(exe: Path, pm: int, args, line: str) -> None:
    assert out(exe, "feature", pm, *args) == line


@pytest.fixture(scope="module")
def engine(tmp_path_factory: pytest.TempPathFactory) -> Path:
    cut = (
        srccut.between(HEADER, "enum { VK_TMP_OFF", "\n") + "\n" + srccut.function(SOURCE, "int vk_tmp_engine(void) {")
    )
    flags = ("-std=gnu11", "-Wall", "-Werror")
    return srccut.build(tmp_path_factory.mktemp("vk_tmp_engine"), ENGINE, {"engine.inc": cut}, flags=flags)


@pytest.mark.parametrize(
    ("value", "number"),
    [
        ("off", 0),
        ("dlss", 1),
        ("fsr3", 2),
        ("fsr4", 3),  # appended: the others keep their numbers
        ("xess", 4),
        ("fsr5", 0),  # a text the setting does not list: off, as cfg_value hands it over unchecked
    ],
)
def test_the_settings_text_to_the_engine(engine: Path, value: str, number: int) -> None:
    assert out(engine, value) == str(number)


def test_the_setting_lists_fsr4() -> None:
    # the row of runtime/core/base/cfg.c: the console's default (off), live like the other engines
    row = re.search(r'S\("TEMPORAL", "display", "([^"]*)", "([^"]*)", (\w+)\)', CFG.read_text(encoding="utf-8"))
    assert row and row.groups() == ("off", "off|dlss|fsr3|fsr4|xess", "LIVE")


@pytest.fixture(scope="module")
def machine(tmp_path_factory: pytest.TempPathFactory) -> Path:
    cut = srccut.between(HEADER, "enum { VK_TMP_OFF", "\n") + "\n"
    for head in ("static int engine_in_use(", "static void fsr4_failed(void) {", "static void read_cfg(void) {"):
        cut += srccut.function(SOURCE, head)
    flags = ("-std=gnu11", "-Wall", "-Werror", "-Wno-unused-function")
    return srccut.build(tmp_path_factory.mktemp("vk_tmp_machine"), MACHINE, {"machine.inc": cut}, flags=flags)


# engine_in_use(asked, dlss_ok, fsr3_ok, fsr4_ok, xess_ok), one row each: 0 off, 1 DLSS, 2 FSR 3.1, 3 FSR 4, 4 XeSS
@pytest.mark.parametrize(
    ("args", "engine"),
    [
        ((4, 0, 1, 1, 1), 4),  # xess, and it can run
        ((4, 1, 1, 1, 0), 0),  # xess unavailable: off
        ((3, 0, 1, 1, 0), 3),  # fsr4, and it can run
        ((3, 0, 0, 1, 0), 3),  # fsr4 runs without the FSR 3.1 it would fall back to
        ((3, 0, 1, 0, 0), 2),  # fsr4 cannot run, FSR 3.1 can: FSR 3.1 in its place
        ((3, 0, 0, 0, 0), 0),  # neither
        ((2, 0, 1, 0, 0), 2),  # fsr3 is FSR 3.1 whatever FSR 4 can do
        ((2, 0, 1, 1, 0), 2),
        ((2, 0, 0, 1, 0), 0),  # fsr3 without FSR 3.1: off, as before
        ((1, 1, 1, 1, 1), 1),  # DLSS as before
        ((1, 0, 1, 1, 1), 0),
        ((0, 1, 1, 1, 1), 0),
    ],
)
def test_the_engine_in_use(machine: Path, args: tuple[int, ...], engine: int) -> None:
    assert out(machine, "engine", *args) == str(engine)


def line(engine: str, asked: str) -> str:
    return f"log temporal: {engine} (MKW_TEMPORAL {asked}, quality off, 3D at 667/1000 of the screen's lines)"


def test_fsr4_failing_at_run_time_falls_back_until_the_setting_changes(machine: Path) -> None:
    # Review Focus 2 and 3: FSR 3.1 from the frame after, said once; another setting keeps it; fsr3 then fsr4 again
    # undoes the mark and FSR 4 is asked again
    steps = ("fsr4", "frame", "fail", "frame", "fail", "frame", "other", "frame", "fsr3", "frame", "fsr4", "frame")
    assert out(machine, *steps).splitlines() == [
        line("FSR 4", "fsr4"),
        "engine 3",
        "log ffx[fsr4]: FSR 4 did not run: FSR 3.1 in its place until MKW_TEMPORAL changes",
        "engine 2",
        "engine 2",
        line("FSR 3.1", "fsr4"),
        "engine 2",
        line("FSR 3.1", "fsr3"),
        "engine 2",
        line("FSR 4", "fsr4"),
        "engine 3",
        "fsr4 asked 2 times",
    ]


def test_fsr4_failing_without_fsr3_leaves_the_games_upscale(machine: Path) -> None:
    assert out(machine, "noffx", "fsr4", "frame", "fail", "frame").splitlines()[1:4] == [
        "engine 3",
        "log ffx[fsr4]: FSR 4 did not run: the game's own upscale until MKW_TEMPORAL changes",
        "engine 0",
    ]


# vk_tmp_menu_state and vk_tmp_engine_usable for fsr4, over stand-ins: "menu VALUE FFX FSR4 WHY DEVICE LIBRARY" and
# "usable VALUE FFX LIBRARY" (WHY "-": none). The device is an AMD one; DLSS's own files are never there.
STATE = r"""
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <dirent.h>
#include <unistd.h>
#endif
static const char *value, *fsr4_why;
static int ffx_ok, fsr4_ok, has_device, lib_found;
static const char *cfg_value(const char *key) { (void)key; return value; }
static int vk_tmp_ffx_load(void) { return ffx_ok; }
static int vk_tmp_fsr4_load(const char **why) { if (why) *why = fsr4_why; return fsr4_ok; }
#define PLAT_PATH_MAX 4096
static int vk_tmp_fsr4_library_path(char *out, size_t cap) { if (cap) *out = 0; return lib_found; }
static int vk_tmp_xess_library_path(char *out, size_t cap) { if (cap) *out = 0; return lib_found; }
static int vk_tmp_xess_load(void) { return 0; }
static int vk_tmp_xess_menu_state(void) { return lib_found ? 0 : 2; }
static int vk_tmp_xefg_menu_state(void) { return lib_found ? 0 : 2; }
typedef struct { struct { uint32_t vendorID; } props; } VkCtx;
static const VkCtx amd = {{0x1002}};
static const VkCtx *vk_ctx(void) { return has_device ? &amd : NULL; }
static struct { int loaded, wanted_at_start, up, fg_max, dlss; } N;
static int core_load(void) { return 0; }
static void rt_log(const char *f, ...) { (void)f; }
#include "menu.inc"
#ifndef _WIN32
static const char *const *ngx_dirs(void) { static const char *const d[2] = {"", ""}; return d; }
#include "usable.inc"
#endif
int main(int argc, char **argv) {
    (void)argc;
    value = argv[2], ffx_ok = atoi(argv[3]);
    if (!strcmp(argv[1], "menu")) {
        fsr4_ok = atoi(argv[4]), fsr4_why = strcmp(argv[5], "-") ? argv[5] : NULL;
        has_device = atoi(argv[6]), lib_found = atoi(argv[7]);
        printf("%d\n", vk_tmp_menu_state("MKW_TEMPORAL"));
    }
#ifndef _WIN32
    else {
        lib_found = atoi(argv[4]);
        printf("%d\n", vk_tmp_engine_usable());
    }
#endif
    return 0;
}
"""
WINDOWS = sys.platform == "win32"


@pytest.fixture(scope="module")
def state(tmp_path_factory: pytest.TempPathFactory) -> Path:
    enum = srccut.between(HEADER, "enum { VK_TMP_OFF", "\n") + "\n"
    cuts = {
        "menu.inc": enum + srccut.function(SOURCE, "int vk_tmp_menu_state(const char *key) {"),
        "usable.inc": srccut.function(SOURCE, "int vk_tmp_engine(void) {")
        + srccut.function(SOURCE, "int vk_tmp_engine_usable(void) {"),
    }
    flags = ("-std=gnu11", "-Wall", "-Werror", "-Wno-unused-function", "-Wno-unused-variable")
    return srccut.build(tmp_path_factory.mktemp("vk_tmp_state"), STATE, cuts, flags=flags)


# The menu's note under the row for fsr4: 0 none, 1 "from the next start", 2 "not available on this PC".
@pytest.mark.parametrize(
    ("ffx", "fsr4", "why", "device", "library", "note"),
    [
        (1, 1, "-", 1, 1, 0),  # it runs
        (0, 0, "next start", 1, 1, 1),  # Linux, picked after the start: the device was not made for it
        (1, 0, "no library", 1, 0, 2),
        (1, 0, "no FSR 4 for this GPU", 1, 1, 2),
        (1, 0, "no compute derivatives", 1, 1, 2),
        (0, 0, "no AMD library", 1, 0, 2),
        (1, 0, "-", 1, 1, 2),  # refused with no reason given: not "next start"
        # before the device (the start screen) the version list cannot be asked: Linux goes by its library being
        # found, Windows by AMD's library loading
        (0, 0, "no device yet", 0, 1, 2 if WINDOWS else 0),
        (1, 0, "no device yet", 0, 0, 0 if WINDOWS else 2),
        (0, 0, "no device yet", 0, 0, 2),
        (1, 0, "no device yet", 0, 1, 0),
    ],
)
def test_the_menus_note_for_fsr4(
    state: Path, ffx: int, fsr4: int, why: str, device: int, library: int, note: int
) -> None:
    assert out(state, "menu", "fsr4", ffx, fsr4, why, device, library) == str(note)


@pytest.mark.parametrize(("device", "note"), [(0, 0), (1, 2)])
def test_the_menus_note_for_dlss(state: Path, device: int, note: int) -> None:
    # #1261: before the device (the start screen) NGX is never loaded, so no "after a restart" there; a device that is
    # not NVIDIA's (the harness's) says "not available"
    assert out(state, "menu", "dlss", 0, 0, "-", device, 0) == str(note)


# Whether the scene is made smaller for the engine asked: fsr4 when FSR 3.1 can come up (it takes FSR 4's place) or
# FSR 4's own library is found; fsr3 only on its own library.
@pytest.mark.skipif(WINDOWS, reason="the cut's DLSS part is the POSIX one; the fsr4 lines above it are the same")
@pytest.mark.parametrize(
    ("value", "ffx", "library", "usable"),
    [
        ("fsr4", 1, 0, 1),
        ("fsr4", 0, 1, 1),
        ("fsr4", 1, 1, 1),
        ("fsr4", 0, 0, 0),
        ("fsr3", 0, 1, 0),  # FSR 4's library is of no use to fsr3
        ("fsr3", 1, 0, 1),
        ("off", 1, 1, 0),
    ],
)
def test_the_scene_is_scaled_for_fsr4_when_something_can_upscale_it(
    state: Path, value: str, ffx: int, library: int, usable: int
) -> None:
    assert out(state, "usable", value, ffx, library) == str(usable)


SPLITS = r"""
#include <stdio.h>
#include <stdlib.h>
#include "splits.inc"
int main(int argc, char **argv) { printf("%d\n", splits_views(atoi(argv[1]))); return 0; }
"""


@pytest.mark.parametrize("windows", [0, 1])
def test_only_an_engine_with_a_history_per_view_upscales_split_views(tmp_path: Path, windows: int) -> None:
    # #1145, #1222 (11/12/2026): FSR 3.1 on Windows ran on each 3-4 player quadrant as if it were the whole screen,
    # player 1 drawn over the others and the karts shaking; clean with temporal = off, the game's own upscale
    cut = srccut.between(HEADER, "enum { VK_TMP_OFF", "\n") + "\n"
    cut += f"#define FSR_SPLIT {0 if windows else 1}\n" + srccut.function(
        SOURCE, "static int splits_views(int engine) {"
    )
    exe = srccut.build(tmp_path, SPLITS, {"splits.inc": cut}, flags=("-std=gnu11", "-Wall", "-Werror"))
    got = [srccut.run(exe, str(e)).stdout.strip() for e in range(4)]  # off, DLSS, FSR 3.1, FSR 4
    assert got == ["0", "1", "0" if windows else "1", "0"]


def test_a_split_view_the_engine_cannot_keep_goes_to_the_games_upscale() -> None:
    body = srccut.function(SOURCE, "int vk_tmp_dispatch(VkExec *ex, const GfxShader *cs) {")
    assert (
        "if (split && !splits_views(T.engine))" in body
        and "return 0;" in body.split("splits_views(T.engine))")[1][:600]
    )


# use_fence_max on real threads (Win32's on Windows): every thread raises T.use_fence to its own fences at once, as
# chunk threads do under the shared texture lock since #1227; the last value must be the largest any of them gave.
FENCE = r"""
#include <stdint.h>
#include <stdio.h>
static struct { uint64_t use_fence; } T;
#include "fence.inc"
#define THREADS 8
#define STEPS 200000
static void *raise_all(void *arg) {
    uint64_t k = (uint64_t)(uintptr_t)arg;
    for (uint64_t i = 0; i < STEPS; i++) use_fence_max(i * THREADS + k);
    return NULL;
}
#ifdef _WIN32
#include <windows.h>
static DWORD WINAPI start(LPVOID a) { raise_all(a); return 0; }
int main(void) {
    HANDLE h[THREADS];
    for (int k = 0; k < THREADS; k++) h[k] = CreateThread(NULL, 0, start, (LPVOID)(uintptr_t)k, 0, NULL);
    WaitForMultipleObjects(THREADS, h, TRUE, INFINITE);
#else
#include <pthread.h>
int main(void) {
    pthread_t t[THREADS];
    for (int k = 0; k < THREADS; k++) pthread_create(&t[k], NULL, raise_all, (void *)(uintptr_t)k);
    for (int k = 0; k < THREADS; k++) pthread_join(t[k], NULL);
#endif
    printf("%llu\n", (unsigned long long)T.use_fence);
    return 0;
}
"""


def test_use_fence_keeps_the_largest_across_threads(tmp_path: Path) -> None:
    cut = srccut.function(SOURCE, "static void use_fence_max(uint64_t f) {")
    flags = ("-std=gnu11", "-Wall", "-Werror") + (() if sys.platform == "win32" else ("-pthread",))
    exe = srccut.build(tmp_path, FENCE, {"fence.inc": cut}, flags=flags)
    assert srccut.run(exe).stdout.strip() == str(199999 * 8 + 7)
    for site in ("vk_tmp_sampled", "int vk_tmp_target("):
        head = "void vk_tmp_sampled(" if site == "vk_tmp_sampled" else site
        assert "use_fence_max(" in srccut.function(SOURCE, head), site  # no plain read-modify-write left
