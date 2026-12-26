#!/usr/bin/env python3
"""Compile the game's shaders (<game>/shaders/) to SPIR-V and write
<game>/src/shaders.inc; likewise host/shaders/ (the window's picture) to
host/src/shaders.inc.

The generated files are committed, so building the game needs no shader
compiler; run this (it needs glslangValidator) after changing a shader.

Each header records a SHA-256 of its sources. `--check` (CI) fails if that
hash doesn't match, meaning someone changed a shader without regenerating. It
needs no compiler, because SPIR-V bytes differ between glslang versions. If
glslangValidator is installed, it also compiles each shader, so a broken one
fails too.
"""
import pathlib
import sys

from shader_build_common import main

ROOT = pathlib.Path(__file__).resolve().parent.parent
# The game's folder: the one beside host/ that has shaders/.
GAMES = [path for path in ROOT.iterdir() if (path / "shaders/pvr.vert").is_file()]
if len(GAMES) != 1:
    sys.exit("build_shaders: expected one Dreamcast shader directory")
GAME = GAMES[0]
# (source, name in shaders.inc, extra glslang arguments)
SHADERS = [
    ("pvr.vert", "kPvrVert", []),
    ("pvr.frag", "kPvrFrag", []),
    # Punch-through polygons: texels under the alpha reference are discarded.
    ("pvr.frag", "kPvrFragPunch", ["-DPUNCH_THROUGH"]),
    # The translucent list in auto-sort mode: fragments onto per-pixel lists, then sorted and blended.
    ("pvr.frag", "kPvrFragSorted", ["-DSORTED"]),
    ("pvr.frag", "kPvrFragSortedMsaa", ["-DSORTED", "-DPOST_DEPTH_COVERAGE"]),
    ("pvr.frag", "kPvrFragSortedMsaaPerSample", ["-DSORTED", "-DPOST_DEPTH_COVERAGE", "-DPER_SAMPLE"]),  # through Metal
    ("sort.comp", "kSortComp", []),
    ("sort.comp", "kSortCompMsaa", ["-DMSAA"]),
]
HOST_SHADERS = [
    ("present.vert", "kPresentVert", []),
    ("plain.frag", "kPlainFrag", []),
    ("crt.frag", "kCrtFrag", []),
]
# (sources, generated file, shaders)
GROUPS = [
    (GAME / "shaders", GAME / "src/shaders.inc", SHADERS),
    (ROOT / "host/shaders", ROOT / "host/src/shaders.inc", HOST_SHADERS),
]

if __name__ == "__main__":
    sys.exit(main(ROOT, GROUPS))
