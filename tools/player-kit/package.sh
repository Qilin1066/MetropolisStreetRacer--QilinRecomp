#!/bin/sh
# Builds a game's Windows download (as Punch-Out's):
#   tools/player-kit/package.sh <game> <version> <out.zip>
# (<game>: one of tools/game.conf's GAMES.)
#
# Cross-compiles on Linux with llvm-mingw, then lays out:
#   <Package>/Play <Title>.exe, README.txt, LICENSES/
#   <Package>/kit/  qilin.exe, lib/lib<game>_kit.a, lib/icon.o, include/,
#                   build-flags.txt, game.txt, files.txt, VERSION,
#                   toolchain/ (llvm-mingw, trimmed)
# Nothing in it is made from the game: the player's PC takes the game's
# program from their own disc image, lifts it and compiles that code with
# the bundled compiler (Play <Title>.exe, the launcher:
# tools/player-kit/launcher, which reads kit/game.txt).
#
# Environment:
#   LLVM_MINGW_CROSS    the Linux-hosted llvm-mingw release, unpacked
#   LLVM_MINGW_WINDOWS  the x86_64 Windows-hosted release of the same version, unpacked
#   ZSTD_LICENSE        zstd v1.5.7's LICENSE file (its BSD licence, for LICENSES/libchdr)
#   BUILD_DIR           where to build (default build-player-kit)
#   CMAKE_EXTRA         more cmake arguments (e.g. -DFETCHCONTENT_SOURCE_DIR_IMGUI=...)
set -eu
[ $# -eq 3 ] || { echo "usage: tools/player-kit/package.sh <game> <version> <out.zip>" >&2; exit 2; }
game=$1
version=$2
out=$(cd "$(dirname "$3")" && pwd)/$(basename "$3")
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
. "$here/games.sh"
build=${BUILD_DIR:-$root/build-player-kit}
stage=$(mktemp -d)
trap 'rm -rf "$stage"; if [ -n "${archive_stage:-}" ]; then rm -rf "$archive_stage"; fi' EXIT
pkg="$stage/$PACKAGE"

# shellcheck disable=SC2086
"$here/try-again.sh" cmake -S "$root" -B "$build" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$here/mingw-cross.cmake" \
      -DCMAKE_BUILD_TYPE=Release -DQILIN_PLAYER_KIT=ON -DQILIN_WERROR=ON $KIT_CMAKE_ARGS ${CMAKE_EXTRA:-}
cmake --build "$build" --target qilin qilin_launcher "${game}_kit" "${game}_kit_link_check" --parallel
cmake --install "$build" --component "$game" --prefix "$pkg"

"$here/trim-toolchain.sh" "$LLVM_MINGW_WINDOWS" "$pkg/kit/toolchain"
cp "$build/qilin_launcher.exe" "$pkg/Play $TITLE.exe"
manifest="$root/recomplauncher.json"
if [ "$game" = toyracer ]; then manifest="$here/recomplauncher-toyracer.json"; fi
cp "$manifest" "$pkg/recomplauncher.json"
# What the launcher needs to know about the game (games.sh), and the
# compiler: the bundled llvm-mingw.
GAME_TXT_CRLF=1 write_game_txt "$pkg/kit/game.txt" "$EXE" "toolchain/bin/x86_64-w64-mingw32-clang++.exe"
# (Filled first, then given Windows line ends: in one pipeline, fill's failure on a template
# mistake was lost behind sed's success, and a cut-off README.txt shipped.)
fill "$here/README.txt.in" > "$stage/README.lf"
sed 's/$/\r/' "$stage/README.lf" > "$pkg/README.txt"
printf '%s\n' "$version" > "$pkg/kit/VERSION"

# Every licence of what's included, by component (games.sh), and llvm-mingw's.
lic="$pkg/LICENSES"
add_licences "$lic" "$build" "$root"
sed 's/$/\r/' "$root/LICENSE" > "$lic/$PACKAGE/LICENSE.txt"  # the project's LICENSE, with Windows line ends
mkdir -p "$lic/llvm-mingw"
mv "$pkg/kit/toolchain/licenses/"* "$lic/llvm-mingw/"
rmdir "$pkg/kit/toolchain/licenses"

# Every file the release holds (itself too): the launcher removes anything
# else from kit\ and LICENSES\, which an older version unpacked over this
# one left behind (tools/player-kit/launcher/tidy.hpp).
# Build the manifest only after a complete file scan.
(cd "$pkg" && find . -type f) > "$stage/files.raw"
printf '%s\n' './kit/files.txt' >> "$stage/files.raw"
LC_ALL=C sort -u "$stage/files.raw" > "$stage/files.sorted"
sed -e 's|^\./||' -e 's/$/\r/' "$stage/files.sorted" > "$pkg/kit/files.txt"

# Create beside the destination so a failed pack leaves its previous archive intact.
archive_stage=$(mktemp -d "$(dirname "$out")/.qilin-package.XXXXXXXX")
(cd "$stage" && zip -q -r -9 "$archive_stage/package.zip" "$PACKAGE")
mv -fT "$archive_stage/package.zip" "$out"
echo "Packaged $out ($(du -h "$out" | cut -f1))"
