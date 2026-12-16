"""The frame rate and game clock of runtime/core/boot/game.c, cut from the real source and built with stubs for the
game, the settings and the race state:

- host_frame_update: MKW_FPS 60/30/20/15 write the game's fixed interval and this frame's; 20 and 15 only in a race,
  30 at most outside one (ff023bf7); a cup opening goes at 1 and a movie at the game's own choice (b1da7f91); auto
  leaves 1-2 to the game and writes 3-4 in a race (abb6f092), its whole interval with frame generation; back to the
  game's value when nothing is forced; auto while a plugin holds the hacks' lock (#442).
- frame_logic_hz: MKW_LOGIC_HZ only from the environment, a value in mkw.ini ignored (#817), 60 out of 30..480, with
  MKW_LAN, and in time trial unless MKW_LOGIC_HZ_TT.
- frame_step_present: the game clock in 60 Hz ticks whatever the step rate.
- frame_ab_clock_us: without MKW_SEQ_UNTIL the A/B blocks count from the first race frame (#590).

Usage: uv run pytest tests/runtime/core/boot/test_game.py
"""

from __future__ import annotations

from pathlib import Path

import pytest

import srccut

ROOT = Path(__file__).resolve().parents[4]
SOURCE = ROOT / "runtime/core/boot/game.c"

HARNESS = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint64_t x[31]; } Cpu;
typedef struct { uint64_t frame_update; } RtVersion;
static const RtVersion version = {0x1000};
static const RtVersion *rt_version(void) { return &version; }
static uint64_t rt_main_addr(uint64_t a) { return a; }
static int calls;
static uint64_t rt_call(Cpu *c, uint64_t fn, int n, uint64_t a) { (void)c, (void)fn, (void)n, (void)a; return ++calls; }
static void lat_mark(const char *s) { (void)s; }
static void vk_rfx_frame_start(uint64_t id) { (void)id; }
static void vk_rfx_frame_end(void) {}
static void vk_al_frame_start(uint64_t id) { (void)id; }
static void vk_xell_frame_start(uint64_t id) { (void)id; }
static void vk_xell_frame_end(uint64_t id) { (void)id; }
static uint64_t vk_be_next_frame_id(void) { return 0; }
static void frame_trace(uint64_t obj, uint64_t t0) { (void)obj, (void)t0; }
static void speed_note(int interval) { (void)interval; }
static void rt_log(const char *fmt, ...) { (void)fmt; }

// settings: from the environment ("env") or mkw.ini ("ini")
static const char *ini_fps = "auto", *ini_framegen = "off", *logic = NULL, *seq = NULL;
static int logic_from_env, lan, logic_tt, locked, in_race, time_trial, movie, opening, auto_iv = 1;
static uint64_t now_ns, seq_us;
static const char *cfg_get(const char *k) {
    return !strcmp(k, "MKW_LOGIC_HZ") ? logic : !strcmp(k, "MKW_SEQ_UNTIL") ? seq : NULL;
}
static const char *cfg_value(const char *k) { return !strcmp(k, "MKW_FPS") ? ini_fps : ini_framegen; }
static int cfg_from_env(const char *k) { (void)k; return logic_from_env; }
static int cfg_bool(const char *k) { (void)k; return lan; }
static int rt_knob(const char *k, const char *d) { (void)k, (void)d; return logic_tt; }
static int hacks_locked(void) { return locked; }
static int race_scene_on(void) { return in_race; }
static int race_scene_time_trial(void) { return time_trial; }
static int ov_movie_playing(void) { return movie; }
static int skip_opening_playing(void) { return opening; }
static uint64_t kern_now_ns(void) { return now_ns; }
static int64_t seqwatch_since_us(void) { return (int64_t)seq_us; }
static int auto_interval(uint64_t obj) { (void)obj; return auto_iv; }   // fps_auto.c's controller, tested on its own

#include "defines.inc"
#include "clock.inc"
#include "logic.inc"
#include "fps_setting.inc"
#include "present.inc"
#include "fixed.inc"
#include "auto_want.inc"
#include "update.inc"
#include "ab.inc"

static uint32_t obj[0x400];   // the game's frame object: [+0x210] fixed interval, [+0x214] this frame's

static void frame(const char *fps, uint32_t game_fixed, uint32_t want_fixed, uint32_t want_iv) {
    Cpu c = {{(uint64_t)(uintptr_t)obj}};
    ini_fps = fps;
    obj[FRAME_FIXED / 4] = game_fixed, obj[FRAME_INTERVAL / 4] = 7;
    host_frame_update(&c);
    if (obj[FRAME_FIXED / 4] != want_fixed || obj[FRAME_INTERVAL / 4] != want_iv) {
        printf("MKW_FPS %s race %d movie %d opening %d auto %d: fixed %u interval %u, want %u %u\n", fps, in_race,
               movie, opening, auto_iv, obj[FRAME_FIXED / 4], obj[FRAME_INTERVAL / 4], want_fixed, want_iv);
        exit(1);
    }
}

static void update(void) {
    frame("auto", 0, 0, 7);              // auto at 1: the game picks, nothing written
    frame("60", 0, 1, 1);
    frame("30", 0, 2, 2);
    frame("15", 0, 2, 2);                // out of a race: 30 at most
    in_race = 1;
    frame("15", 0, 4, 4);
    frame("20", 0, 3, 3);
    movie = 1;
    frame("15", 0, 0, 7);                // a movie: the game's own choice, its value (0) back
    movie = 0, opening = 1;
    frame("15", 0, 1, 1);                // a cup opening at 1
    opening = 0, auto_iv = 2;
    frame("auto", 0, 0, 7);              // 30 fps: still the game's choice
    auto_iv = 3;
    frame("auto", 0, 3, 3);              // below 30 in a race: the controller's
    in_race = 0;
    frame("auto", 0, 0, 7);
    ini_framegen = "auto", auto_iv = 2;
    frame("auto", 0, 2, 2);              // frame generation keeps the controller's whole interval
    ini_framegen = "off", in_race = 1, locked = 1, auto_iv = 1;
    frame("15", 0, 0, 7);                // a plugin's lock: auto whatever MKW_FPS says
    locked = 0;
    frame("game", 1, 1, 7);              // the game's own fixed value untouched
    puts("ok");
}

static int hz_with(const char *v, int env) {
    logic = v, logic_from_env = env;
    frame_logic_hz_reread();
    return frame_logic_hz();
}

static void logic_rate(void) {
    assert(hz_with(NULL, 0) == 60);
    assert(hz_with("120", 1) == 120);
    assert(hz_with("120", 0) == 60);     // mkw.ini: ignored (#817)
    assert(hz_with("1000", 1) == 60 && hz_with("20", 1) == 60);
    lan = 1;
    assert(hz_with("120", 1) == 60);
    lan = 0, time_trial = 1;
    assert(hz_with("120", 1) == 60 && frame_logic_hz_set() == 120);
    logic_tt = 1;
    assert(hz_with("120", 1) == 120);
    logic_tt = time_trial = 0;
    puts("ok");
}

static void ticks_at(const char *v, int interval, int frames) {
    logic = v, logic_from_env = 1;
    frame_logic_hz_reread();
    uint64_t t0 = frame_step_ticks();
    for (int i = 0; i < frames; i++) frame_step_present(0, interval);
    printf("%llu %d\n", (unsigned long long)(frame_step_ticks() - t0), frame_present_interval());
}

static void ab_clock(void) {
    seq_us = 123;
    now_ns = 5000000;
    printf("%lld", (long long)frame_ab_clock_us());
    in_race = 1;
    printf(" %lld", (long long)frame_ab_clock_us());
    now_ns += 2000000;
    in_race = 0;
    printf(" %lld\n", (long long)frame_ab_clock_us());   // from the first race frame on, in a race or not
}

int main(int argc, char **argv) {
    if (!strcmp(argv[1], "update")) update();
    if (!strcmp(argv[1], "logic")) logic_rate();
    if (!strcmp(argv[1], "ticks")) ticks_at(argv[2], atoi(argv[3]), atoi(argv[4]));
    if (!strcmp(argv[1], "ab")) seq = argc > 2 ? argv[2] : NULL, ab_clock();
    return 0;
}
"""


@pytest.fixture(scope="module")
def exe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    cuts = {
        "defines.inc": srccut.between(SOURCE, "#define FRAME_FIXED", "#define SPEED_WINDOW_NS"),
        "clock.inc": srccut.between(SOURCE, "static _Atomic uint64_t ticks;", "// MKW has no save-load point"),
        "logic.inc": srccut.between(SOURCE, "static int hz, hz_tt;", "// MKW_FPS in effect"),
        "fps_setting.inc": srccut.function(SOURCE, "static const char *fps_setting("),
        "present.inc": srccut.between(SOURCE, "static _Atomic int last_interval", "// MKW_FRAME_TRACE"),
        "fixed.inc": srccut.function(SOURCE, "static int fixed_interval("),
        "auto_want.inc": srccut.function(SOURCE, "static int auto_want("),
        "update.inc": srccut.function(SOURCE, "static void host_frame_update("),
        "ab.inc": srccut.function(SOURCE, "int64_t frame_ab_clock_us("),
    }
    cuts["clock.inc"] += srccut.function(SOURCE, "uint64_t frame_step_ticks(")
    return srccut.build(tmp_path_factory.mktemp("game"), HARNESS, cuts, flags=("-std=gnu11", "-Wall", "-Werror",
                        "-Wno-unused-function", "-Wno-unused-variable"))  # fmt: skip


def test_frame_update_intervals(exe: Path) -> None:
    r = srccut.run(exe, "update")
    assert r.returncode == 0 and r.stdout == "ok\n", r.stdout + r.stderr


def test_logic_rate(exe: Path) -> None:
    r = srccut.run(exe, "logic")
    assert r.returncode == 0 and r.stdout == "ok\n", r.stdout + r.stderr


@pytest.mark.parametrize(("hz", "interval", "frames", "ticks"), [
    ("60", 1, 10, 10), ("60", 2, 10, 20), ("120", 1, 10, 5), ("120", 3, 4, 6), ("90", 1, 3, 2),
])  # fmt: skip
def test_game_clock_in_60_hz_ticks(exe: Path, hz: str, interval: int, frames: int, ticks: int) -> None:
    assert srccut.run(exe, "ticks", hz, str(interval), str(frames)).stdout == f"{ticks} {interval}\n"


def test_ab_clock(exe: Path) -> None:
    assert srccut.run(exe, "ab").stdout == "-1 0 2000\n"  # from the first race frame (#590)
    assert srccut.run(exe, "ab", "race").stdout == "123 123 123\n"  # MKW_SEQ_UNTIL: the world clock
