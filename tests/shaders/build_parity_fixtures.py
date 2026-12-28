"""Compiles parity/parity.hlsl into the shaders spirv_parity_test reads: SM5, SM6, and SPIR-V 1.0 and 1.6.

Never run by CMake or CTest. Usage: python build_parity_fixtures.py <path to fxc.exe> <path to dxc.exe>
"""

import subprocess
import sys
from pathlib import Path

ENTRIES = {
    "vs": ["vertex", "vertex_wide", "vertex_last", "vertex_dither"],
    "ps": ["plain", "bare", "clamped", "early", "logged", "cut", "graded", "dithered"],
}
SPIRV = {"1_0": "vulkan1.0", "1_6": "vulkan1.3"}


def main():
    fxc = sys.argv[1] if len(sys.argv) > 1 else "fxc"
    dxc = sys.argv[2] if len(sys.argv) > 2 else "dxc"
    here = Path(__file__).resolve().parent / "parity"
    source = str(here / "parity.hlsl")
    for stage, entries in ENTRIES.items():
        for entry in entries:
            name = here / entry
            subprocess.run([fxc, "/nologo", "/T", f"{stage}_5_0", "/E", entry, source, "/Fo", f"{name}.{stage}_5_0.cso"], check=True, stdout=subprocess.DEVNULL)
            subprocess.run([dxc, "-nologo", "-validator-version", "1.8", "-T", f"{stage}_6_0", "-E", entry, source, "-Fo", f"{name}.{stage}_6_0.cso"], check=True)
            for version, target in SPIRV.items():
                subprocess.run(
                    [dxc, "-nologo", "-spirv", f"-fspv-target-env={target}", "-T", f"{stage}_6_0", "-E", entry, source, "-Fo", f"{name}.{version}.spv"],
                    check=True,
                )


if __name__ == "__main__":
    main()
