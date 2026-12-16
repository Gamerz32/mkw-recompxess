"""Intel XeSS Super Resolution (runtime/gfx/vk/exec/vk_tmp_xess.c): quality mapping, HDR/LDR init flags, and
library manifest pins for XeSS, XeFG, and XeLL in tools/prepare/libs.tsv.

Why: ensures MKW_TEMPORAL_QUALITY names map to the expected Intel XeSS SDK quality enum values, SDR sets
XESS_INIT_FLAG_LDR_INPUT_COLOR while HDR leaves it clear, and libs.tsv pins all three official Intel DLLs.
Usage: uv run pytest tests/runtime/gfx/vk/exec/test_vk_tmp_xess.py
"""

from pathlib import Path

import pytest
import srccut

ROOT = Path(__file__).resolve().parents[5]
SOURCE = ROOT / "runtime/gfx/vk/exec/vk_tmp_xess.c"
XESS_INC = ROOT / "runtime/third_party/xess_sdk"
LIBS_TSV = ROOT / "tools/prepare/libs.tsv"

HARNESS = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define XESS_TYPES_ONLY
#include "xess/xess.h"
#include "xess_helpers.inc"
int main(int argc, char **argv) {
    if (argc < 3) return 2;
    if (!strcmp(argv[1], "quality")) {
        printf("%d\n", vk_tmp_xess_quality_for_name(argv[2]));
        return 0;
    }
    if (!strcmp(argv[1], "flags")) {
        printf("%u\n", (unsigned)vk_tmp_xess_init_flags(atoi(argv[2])));
        return 0;
    }
    return 2;
}
"""


@pytest.fixture(scope="module")
def xess_exe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    cut = srccut.function(SOURCE, "int vk_tmp_xess_quality_for_name(") + srccut.function(
        SOURCE, "uint32_t vk_tmp_xess_init_flags("
    )
    flags = ("-std=gnu11", "-Wall", "-Werror", "-isystem", str(XESS_INC))
    return srccut.build(tmp_path_factory.mktemp("vk_tmp_xess"), HARNESS, {"xess_helpers.inc": cut}, flags=flags)


@pytest.mark.parametrize(
    ("name", "expected"),
    [
        ("native", 106),  # XESS_QUALITY_SETTING_AA
        ("quality", 103),  # XESS_QUALITY_SETTING_QUALITY
        ("balanced", 102),  # XESS_QUALITY_SETTING_BALANCED
        ("performance", 101),  # XESS_QUALITY_SETTING_PERFORMANCE
        ("ultra", 100),  # XESS_QUALITY_SETTING_ULTRA_PERFORMANCE
        ("unknown", 103),  # fallback to quality
    ],
)
def test_xess_quality_mapping(xess_exe: Path, name: str, expected: int) -> None:
    r = srccut.run(xess_exe, "quality", name)
    assert r.returncode == 0, r.stderr
    assert r.stdout.strip() == str(expected)


def test_xess_init_flags_hdr_vs_sdr(xess_exe: Path) -> None:
    sdr = srccut.run(xess_exe, "flags", "0")
    hdr = srccut.run(xess_exe, "flags", "1")
    assert sdr.returncode == 0 and hdr.returncode == 0
    assert sdr.stdout.strip() == str(1 << 6)  # XESS_INIT_FLAG_LDR_INPUT_COLOR
    assert hdr.stdout.strip() == "0"  # XESS_INIT_FLAG_NONE


def test_libs_tsv_pins_xess_xefg_xell() -> None:
    rows = {}
    for line in LIBS_TSV.read_text(encoding="utf-8").splitlines()[1:]:
        if not line.strip():
            continue
        feat, os_name, filename, size, sha, url = line.split("\t")
        rows[(feat, os_name)] = (filename, int(size), sha, url)
    assert rows[("xess", "windows")][0] == "libxess.dll"
    assert rows[("xefg", "windows")][0] == "libxess_fg.dll"
    assert rows[("xell", "windows")][0] == "libxell.dll"
    for feat in ("xess", "xefg", "xell"):
        _, size, sha, url = rows[(feat, "windows")]
        assert size > 0 and len(sha) == 64 and url.startswith("https://raw.githubusercontent.com/intel/xess/")
