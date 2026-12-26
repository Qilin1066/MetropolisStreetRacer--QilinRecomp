# shellcheck shell=sh disable=SC2034,SC2154
# The game's details for the packaging and check scripts (sourced, with
# $here set to tools/player-kit and $game to the game's id). The same file in
# every project: what differs is in tools/game.conf, which this reads.
# Everything game-specific in a download comes from there: the README
# templates' @NAME@ places and @IF@ blocks (fill), the licences the game adds
# (add_licences) and kit/game.txt (write_game_txt), which is all the launcher
# knows about the game (tools/player-kit/launcher/ADOPTING.md).

# What game.conf may leave out (its header says what each is).
game_defaults() {
    TITLE=; PACKAGE=; EXE=; BOOT=; BUILD_TITLE=; RELEASE=; PRODUCT=; DISC_VERSION=; STUDIO=
    TAG_PREFIX=v; VERSION_SED=; CHANGELOG=CHANGELOG.md
    COMPILE_MEMORY_MB=1200; DATA_FOLDER=
    KIT_CMAKE_ARGS=; KIT_HEADERS=guest.hpp; EXTRA_LICENCES=; EXTRA_COMPONENTS=
    DUMP_NOTE=; DEVELOPMENT=; RECOMPILES=program
    USAGE_EXIT=1; IDENTIFY_STANDIN_EXIT=2; INFO_STANDIN_EXIT=0; IOS_SELFTEST_LINES=
}
game_licences() { :; }
CI_SANITIZE=0
CI_TSAN=0
ci_checks() { :; }

# The oldest macOS the download is for, which the README names and Finder checks (Info.plist): that of the
# command line tools the game is compiled with (Xcode 16's). check-macos.sh sees that no part needs a newer one.
MACOS_MINIMUM=14.5
. "$here/../game.conf"
[ -n "${REPO:-}" ] && [ -n "${GAMES:-}" ] || { echo "tools/game.conf sets no REPO or GAMES" >&2; exit 2; }
game_known=no
for known in $GAMES; do [ "$known" = "${game:-}" ] && game_known=yes; done
[ "$game_known" = yes ] || { echo "unknown game '${game:-}' (one of: $GAMES)" >&2; exit 2; }
game_defaults
game_details
for v in TITLE PACKAGE EXE BOOT BUILD_TITLE RELEASE PRODUCT DISC_VERSION STUDIO VERSION_SED; do
    eval "[ -n \"\${$v}\" ]" || { echo "tools/game.conf gives $game no $v" >&2; exit 2; }
done

# Fills a template: each @NAME@ with the value below (an unknown name stops
# it), and keeps the lines between `@IF NAME@` (or `@IF NAME=value@`, or
# `@IF !NAME@`) and `@ELSE@` or `@END@` only when that holds (a flag holds
# when it's neither empty nor 0); those three stand alone on their lines,
# unnested.
fill() {
    (
        export FILL_GAME="$game" FILL_TITLE="$TITLE" FILL_PACKAGE="$PACKAGE" FILL_EXE="$EXE" FILL_EXE_LINUX="${EXE%.exe}" \
               FILL_BOOT="$BOOT" FILL_BUILD_TITLE="$BUILD_TITLE" FILL_RELEASE="$RELEASE" FILL_STUDIO="$STUDIO" FILL_REPO="$REPO" \
               FILL_DUMP_NOTE="$DUMP_NOTE" FILL_EXTRA_COMPONENTS="$EXTRA_COMPONENTS" FILL_DEVELOPMENT="$DEVELOPMENT" \
               FILL_DATA_FOLDER="$DATA_FOLDER" FILL_RECOMPILES="$RECOMPILES" \
               FILL_MACOS_MINIMUM="$MACOS_MINIMUM"
        awk '
        function stop(text) { printf "fill: %s:%d: %s\n", FILENAME, FNR, text > "/dev/stderr"; failed = 1; exit 1 }
        function known(name) { if (!(("FILL_" name) in ENVIRON)) stop("no value for @" name "@") }
        function holds(test,   name, want, negate, equals) {
            negate = sub(/^!/, "", test)
            equals = index(test, "=")
            name = equals ? substr(test, 1, equals - 1) : test
            known(name)
            if (equals) {
                want = substr(test, equals + 1)
                return (ENVIRON["FILL_" name] == want) != negate
            }
            return (ENVIRON["FILL_" name] != "" && ENVIRON["FILL_" name] != "0") != negate
        }
        function subst(line,   out, i, rest, j, name) {
            out = ""
            while ((i = index(line, "@")) > 0) {
                rest = substr(line, i + 1)
                j = index(rest, "@")
                if (j == 0) break
                name = substr(rest, 1, j - 1)
                if (name ~ /^[A-Z][A-Z0-9_]*$/) {
                    known(name)
                    out = out substr(line, 1, i - 1) ENVIRON["FILL_" name]
                    line = substr(rest, j + 1)
                } else {
                    out = out substr(line, 1, i)
                    line = rest
                }
            }
            return out line
        }
        /^@IF [^@]*@$/ { if (open) stop("@IF@ inside @IF@"); open = 1; seen_else = 0; keep = holds(substr($0, 5, length($0) - 5)); next }
        /^@ELSE@$/     {
            if (!open) stop("@ELSE@ without @IF@")
            if (seen_else) stop("duplicate @ELSE@")
            seen_else = 1; keep = !keep; next
        }
        /^@END@$/      { if (!open) stop("@END@ without @IF@"); open = 0; next }
        !open || keep  { print subst($0) }
        END { if (!failed && open) { printf "fill: %s: @IF@ without @END@\n", FILENAME > "/dev/stderr"; exit 1 } }
        ' "$1"
    )
}

# The licences of what every download holds, by component, into <lic>
# (LICENSES/, or the app's Contents/Resources/LICENSES):
#   add_licences <lic> <build dir> <source root>
# The project's own (its LICENSE: all rights reserved); SDL3, Dear ImGui, Vulkan-Headers and volk (the
# launcher's and the game's); AMD FidelityFX FSR 1 and SMAA (the picture; MIT,
# as CMake fetched them); libchdr (the .chd reader) with what it bundles:
# LZMA, miniz, dr_flac (their licence texts are in their sources) and zstd's
# decompressor, taken under its BSD licence (ZSTD_LICENSE: that file from
# zstd's own repository); then the game's own (game.conf's game_licences,
# which must make every EXTRA_LICENCES file). The bundled compiler's are each
# script's own.
add_licences() {
    lic=$1; build=$2; src=$3
    mkdir -p "$lic/$PACKAGE" "$lic/SDL3" "$lic/Dear ImGui" "$lic/Vulkan-Headers" "$lic/volk" \
             "$lic/AMD FidelityFX FSR 1" "$lic/SMAA" "$lic/libchdr"
    cp "$src/LICENSE" "$lic/$PACKAGE/LICENSE.txt"  # the project's LICENSE
    cp "$build/_deps/sdl3-src/LICENSE.txt" "$lic/SDL3/"
    imgui=$(sed -n 's/^FETCHCONTENT_SOURCE_DIR_IMGUI:PATH=//p' "$build/CMakeCache.txt")
    [ -n "$imgui" ] || imgui="$build/_deps/imgui-src"
    cp "$imgui/LICENSE.txt" "$lic/Dear ImGui/"
    cp "$build/_deps/vulkanheaders-src/LICENSE.md" "$lic/Vulkan-Headers/" 2>/dev/null || cp "$build/_deps/vulkanheaders-src/LICENSE"* "$lic/Vulkan-Headers/"
    cp -R "$build/_deps/vulkanheaders-src/LICENSES" "$lic/Vulkan-Headers/"  # (LICENSE.md only names them)
    cp "$build/_deps/volk-src/LICENSE.md" "$lic/volk/"
    cp "$build/third_party/fsr1/LICENSE.txt" "$lic/AMD FidelityFX FSR 1/LICENSE.txt"
    cp "$build/third_party/smaa/LICENSE.txt" "$lic/SMAA/LICENSE.txt"
    chdr=$(sed -n 's/^FETCHCONTENT_SOURCE_DIR_LIBCHDR:PATH=//p' "$build/CMakeCache.txt")
    [ -n "$chdr" ] || chdr="$build/_deps/libchdr-src"
    cp "$chdr/LICENSE.txt" "$lic/libchdr/LICENSE.txt"
    cp "$chdr"/deps/lzma-*/LICENSE "$lic/libchdr/LZMA-LICENSE.txt"
    sed -n '/This is free and unencumbered/,/unlicense.org/p' "$chdr"/deps/miniz-*/miniz.c > "$lic/libchdr/miniz-LICENSE.txt"
    sed -n '/^This software is available as a choice/,$p' "$chdr/include/dr_libs/dr_flac.h" > "$lic/libchdr/dr_flac-LICENSE.txt"
    for f in miniz dr_flac; do [ -s "$lic/libchdr/$f-LICENSE.txt" ] || { echo "no licence text found for $f" >&2; exit 1; }; done
    cp "${ZSTD_LICENSE:?set ZSTD_LICENSE to zstd v1.5.7 LICENSE file}" "$lic/libchdr/zstd-LICENSE.txt"
    game_licences "$lic" "$build" "$src"
    printf '%s\n' "$EXTRA_LICENCES" | while IFS= read -r f; do
        [ -z "$f" ] || [ -s "$lic/$f" ] || { echo "game.conf's game_licences made no LICENSES/$f" >&2; exit 1; }
    done || exit 1
}

# Writes kit/game.txt, one name=value a line:
#   write_game_txt <file> <exe> <compiler> [<compiler_args>]
# with Windows line ends where GAME_TXT_CRLF=1. Every key is written, the
# launcher's defaults too, so the file says the whole story: the game's
# names, the disc it builds from (`build` is the recompiler's known build's
# title, which `qilin identify --build` checks), how it is recompiled
# (game.conf's game_steps), what a compile needs, how the game starts (with
# the disc image: run_args), where its saves go (data_folder, when game.conf
# sets DATA_FOLDER) and where releases are published.
write_game_txt() {
    {
        printf 'game=%s\ntitle=%s\nexe=%s\nboot=%s\n' "$game" "$TITLE" "$2" "$BOOT"
        printf 'build=%s\nproduct=%s\ndisc_version=%s\nrelease=%s\n' "$BUILD_TITLE" "$PRODUCT" "$DISC_VERSION" "$RELEASE"
        printf 'package=%s\nrepo=%s\nrelease_tag_prefix=%s\nrelease_asset_prefix=%s-\n' "$PACKAGE" "$REPO" "$TAG_PREFIX" "$PACKAGE"
        printf 'input=file\ninput_extensions=cue;gdi;chd\ninput_noun=disc\n'
        printf "input_hint=Choose your disc's .cue file (with its .bin tracks beside it), its .gdi or its .chd.\n"
        printf 'identify={qilin} identify {input} --json --build {game:build}\n'
        game_steps
        printf 'compile_memory_mb=%s\nbuild_space_mb=2048\ncache_mb=2048\nrun_args={input}\n' "$COMPILE_MEMORY_MB"
        # "Save crash report" once the game stopped with an error, with its newest F9 capture (its data folder's).
        printf 'crash_report=1\ncrash_captures=captures\n'
        if [ -n "$DATA_FOLDER" ]; then printf 'data_folder=%s\n' "$DATA_FOLDER"; fi
        printf 'compiler=%s\n' "$3"
        if [ -n "${4:-}" ]; then printf 'compiler_args=%s\n' "$4"; fi
    } | if [ "${GAME_TXT_CRLF:-0}" = 1 ]; then sed 's/$/\r/'; else cat; fi > "$1"
}
