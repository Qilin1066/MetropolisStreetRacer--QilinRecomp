cmake_minimum_required(VERSION 3.25)
# macOS: what players run (the runtime) is built for macOS 10.15, the oldest
# macOS a Vulkan 1.3 MoltenVK runs on; so runtime code avoids std::format,
# which Apple's libc++ only has from 13.3. The developer tools (qilin, the
# tests) need 13.3 and are built for it.
if(APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 10.15 CACHE STRING "oldest macOS the runtime runs on")
endif()
# iPadOS and iOS (-DCMAKE_SYSTEM_NAME=iOS, tools/player-kit/ios.cmake): iOS
# 16, the oldest the iOS kit is built for (docs/platforms.md, the iPad).
if(CMAKE_SYSTEM_NAME STREQUAL "iOS" AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 16.0 CACHE STRING "oldest iOS the runtime runs on")
endif()
# The single source of the version number (see CHANGELOG.md for the scheme).
project(MetropolisStreetRacerQilinRecomp VERSION 0.16.0 LANGUAGES C CXX)  # C: SDL3 and volk

# The runtime's fatal messages start with the game's short name, in every target that
# compiles it.
set_property(SOURCE recomp/runtime/system.cpp APPEND PROPERTY COMPILE_DEFINITIONS [[QILIN_APP="msr"]])

# ---- Language: C++23 everywhere (recompiler, runtime, generated code) ----
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# No C++ modules anywhere: without this, Ninja builds scan every C++ source
# for them with clang-scan-deps, which zig's Clang (a Windows PC without LLVM)
# doesn't have.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# Minimum compilers for the C++23 language and library features we use:
# GCC 14, Clang 19, Xcode 16 (AppleClang 16), Visual Studio 2022 17.10
# (std::expected, std::print, std::ranges, std::string::contains).
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 14)
    message(FATAL_ERROR "GCC ${CMAKE_CXX_COMPILER_VERSION} is too old: C++23 <print> needs GCC 14 or newer")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 19)
    # Clang 18 lacks the C++20 concepts level libstdc++ requires for std::expected.
    message(FATAL_ERROR "Clang ${CMAKE_CXX_COMPILER_VERSION} is too old: needs Clang 19 or newer")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16)
    message(FATAL_ERROR "AppleClang ${CMAKE_CXX_COMPILER_VERSION} is too old: needs Xcode 16 or newer")
elseif(MSVC AND MSVC_VERSION LESS 1940)
    message(FATAL_ERROR "MSVC ${MSVC_VERSION} is too old: needs Visual Studio 2022 17.10 or newer")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "64-bit hosts only (see docs/roadmap-and-design-targets.md)")
endif()

option(QILIN_WERROR "Treat warnings in our own code as errors" OFF)

# Sanitizers (GCC and Clang): -DQILIN_SANITIZE=address,undefined builds everything with them,
# and the first report stops the program (CI's sanitizer jobs; Mario Kart: Double Dash's
# option). Never for the game or the player kit: development and tests.
set(QILIN_SANITIZE "" CACHE STRING "Sanitizers to build with, e.g. address,undefined (GCC, Clang)")
if(QILIN_SANITIZE)
    if(MSVC)
        message(FATAL_ERROR "QILIN_SANITIZE is for GCC and Clang")
    endif()
    add_compile_options(-fsanitize=${QILIN_SANITIZE} -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=${QILIN_SANITIZE})
endif()

# iPadOS and iOS: the game's runtime only (the iOS kit), for a device or the
# Simulator, as Toy Commander--QilinRecomp's. QILIN_IOS is defined for every
# compile: the host layer's iOS side (host/src/ios.cpp), the guest memory's
# Mach remaps (recomp/runtime/memory.cpp), the disc from the app's Documents
# (msr/src/main.cpp).
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(QILIN_IOS ON)
    add_compile_definitions(QILIN_IOS=1)
else()
    set(QILIN_IOS OFF)
endif()
option(QILIN_REQUIRE_LAUNCHER_TESTS "Require the launcher's build test (CI): a native build, not a cross-compile" OFF)

# ---- Warnings for our own targets ----
add_library(qilin_warnings INTERFACE)
if(MSVC)
    target_compile_options(qilin_warnings INTERFACE /W4 /permissive- /utf-8 /Zc:__cplusplus /Zc:preprocessor)
    # fopen/strerror etc. are standard C++; MSVC's "use the _s variants" advice is not.
    target_compile_definitions(qilin_warnings INTERFACE _CRT_SECURE_NO_WARNINGS)
    if(QILIN_WERROR)
        target_compile_options(qilin_warnings INTERFACE /WX)
    endif()
else()
    target_compile_options(qilin_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow)
    if(QILIN_WERROR)
        target_compile_options(qilin_warnings INTERFACE -Werror)
    endif()
endif()

# Developer tools on macOS: macOS 13.3 or later (std::format).
function(qilin_tool target)
    if(APPLE)
        target_compile_options(${target} PRIVATE -mmacosx-version-min=13.3)
        target_link_options(${target} PRIVATE -mmacosx-version-min=13.3)
    endif()
endfunction()

# ---- libchdr (BSD-3-Clause): reading .chd disc images ----
# As Toy Commander--QilinRecomp has it: v0.3.0, fetched and pinned, built
# statically with what it bundles: LZMA (public domain), miniz (Unlicense),
# zstd's decompressor (taken under its BSD licence) and dr_flac (public
# domain). Its own CMake project is added by hand (SOURCE_SUBDIR points
# nowhere) so its test programs stay out of the build.
include(FetchContent)
include(host/fetch_file.cmake)
qilin_declare_archive(libchdr https://github.com/rtissera/libchdr/archive/93d8c239ff0d4e8d7722985992649fce12d2463b.tar.gz
    f38fb1b3e907c8927271a57ad6e3c02347eaa2d5803f910880b4b3c3021b3657
    SOURCE_SUBDIR no-cmake)
FetchContent_MakeAvailable(libchdr)
set(qilin_saved_shared ${BUILD_SHARED_LIBS})
set(BUILD_SHARED_LIBS OFF)
set(WITH_SYSTEM_ZLIB OFF CACHE BOOL "" FORCE)
set(WITH_SYSTEM_ZSTD OFF CACHE BOOL "" FORCE)
set(WITH_LZMA_ASM OFF CACHE BOOL "" FORCE)  # plain C: no assembler needed on any target
add_subdirectory(${libchdr_SOURCE_DIR} ${libchdr_BINARY_DIR} EXCLUDE_FROM_ALL SYSTEM)
set(BUILD_SHARED_LIBS ${qilin_saved_shared})
set(QILIN_CHDR_LIBRARIES chdr-static chdr-lzma miniz zstd)
foreach(library IN LISTS QILIN_CHDR_LIBRARIES)
    set_target_properties(${library} PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if(MSVC)
        target_compile_options(${library} PRIVATE /W0)  # third-party code: its warnings aren't ours
    else()
        target_compile_options(${library} PRIVATE -w)
    endif()
endforeach()

# ---- Disc image, IP.BIN and boot-file loaders: runtime code too (no std::format) ----
# msr/recomp/known_builds.cpp: the game's own builds and disc, the one part that isn't shared.
# msr/recomp/game_places.cpp, signatures.cpp: the port's places found in another region's program (game_places.hpp).
add_library(qilin_disc STATIC recomp/src/gdrom.cpp recomp/src/bootfile.cpp recomp/src/sha256.cpp
    msr/recomp/known_builds.cpp msr/recomp/game_places.cpp msr/recomp/signatures.cpp)
# msr/recomp/signatures.inc's maker, run by hand: cmake --build build --target place_signatures.
add_executable(place_signatures EXCLUDE_FROM_ALL tools/place_signatures.cpp)
target_link_libraries(place_signatures PRIVATE qilin_disc qilin_warnings)
# msr/recomp: game_places.hpp, the places of the port's own parts in each known build.
target_include_directories(qilin_disc PUBLIC recomp/src recomp/runtime msr/recomp)  # recomp/runtime: path.hpp, command_line.hpp
target_link_libraries(qilin_disc PRIVATE chdr-static qilin_warnings)
if(WIN32)
    target_link_libraries(qilin_disc PUBLIC shell32)  # CommandLineToArgvW (command_line.hpp)
endif()

# ---- Recompiler core ----
add_library(qilin_core STATIC
    recomp/src/report.cpp
    recomp/src/identify.cpp
    recomp/src/decoder.cpp
    recomp/src/cfg.cpp
    recomp/src/lifter.cpp
    recomp/src/arm/decoder.cpp
    recomp/src/arm/lifter.cpp
)
target_include_directories(qilin_core PUBLIC recomp/src)
target_link_libraries(qilin_core PUBLIC qilin_disc PRIVATE qilin_warnings)
qilin_tool(qilin_core)

add_executable(qilin recomp/src/main.cpp)
target_link_libraries(qilin PRIVATE qilin_core qilin_file_store qilin_warnings)
qilin_tool(qilin)
target_compile_definitions(qilin PRIVATE QILIN_VERSION="${PROJECT_VERSION}")

# The downloads' launcher (tools/player-kit/launcher, the same files in every
# project: ADOPTING.md there): its core and tests here, its program further
# down (qilin_launcher_program, where SDL3 and Dear ImGui are known). Its
# build test runs the real build with stand-in children, and qilin's identify.
enable_testing()
if(QILIN_REQUIRE_LAUNCHER_TESTS AND CMAKE_CROSSCOMPILING)
    message(FATAL_ERROR "the launcher's build test needs a native build")
endif()
set(QILIN_LAUNCHER_QILIN qilin)
include(tools/player-kit/launcher/launcher.cmake)

# ---- What lifted code runs on: header-only, plus the dispatch table lookup ----
add_library(qilin_runtime INTERFACE)
target_include_directories(qilin_runtime INTERFACE recomp/runtime)
if(MSVC)
    target_compile_options(qilin_runtime INTERFACE /fp:precise)
else()
    # -frounding-math: FPSCR.RM changes the host's rounding mode at run time (rt::set_rounding).
    target_compile_options(qilin_runtime INTERFACE -ffp-contract=off -fno-fast-math -frounding-math)
endif()

# ---- The guest address space (recomp/runtime/memory.hpp) ----
# and fibers (recomp/runtime/fiber.hpp): the platform layer, independent of guest.hpp.
add_library(qilin_platform STATIC recomp/runtime/memory.cpp recomp/runtime/fiber.cpp)
target_include_directories(qilin_platform PUBLIC recomp/runtime)
target_link_libraries(qilin_platform PRIVATE qilin_warnings)
if(WIN32)
    # VirtualAlloc2, MapViewOfFile3, UnmapViewOfFile2 (Windows 10 1803+) are
    # found at run time (memory.cpp): no import library. MinGW's headers
    # declare them from Windows 10 1803 (RS4) only, which newer releases
    # (llvm-mingw's) don't assume by default.
    if(NOT MSVC)
        target_compile_definitions(qilin_platform PRIVATE NTDDI_VERSION=0x0A000005)
    endif()
endif()

find_package(Threads REQUIRED)

# Python, for the tests written in it. (Only shared.cmake looked for it, after the first use: those tests were never there.)
find_package(Python3 COMPONENTS Interpreter QUIET)

# ---- The shared layers' builds: the same files in every Dreamcast port ----
# host/host.cmake: the file store, and (QILIN_HOST) SDL3, Vulkan, volk, Dear ImGui, FSR 1 and
# SMAA, and the host layer per game; dreamcast/dreamcast.cmake: the Dreamcast layer's sources,
# its menu per game and its tests; tools/shared/shared.cmake: the check that they are the
if(Python3_Interpreter_FOUND)
    # The headers a kit gives the player's compiler: every one the lifted code reads, and no other.
    # The Android app's texts: every one has a phrase in each language (tools/player-kit/android, Say.java).
    add_test(NAME qilin_android_text_test COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/tools/tests/android_text_test.py)
    add_test(NAME qilin_kit_headers_test COMMAND Python3::Interpreter -B ${CMAKE_SOURCE_DIR}/tools/player-kit/check-kit-includes.py)
endif()
# master's (docs/shared-code.md).
include(host/host.cmake)
include(dreamcast/dreamcast.cmake)
include(tools/shared/shared.cmake)  # the shared files' check, a test
set(QILIN_MENU_PAGES ${CMAKE_CURRENT_SOURCE_DIR}/msr/src/retro_achievements.cpp)  # (the menu's page only this game has)
qilin_dreamcast_tests(msr "Metropolis Street Racer")

# During the bring-up: each access notes its instruction, so a stop names it
# (docs/runtime.md), and a crash report says where the game was
# (dreamcast/src/program.cpp). The lifted code is compiled with the same
# definitions (msr_game's, and the player kit's build-flags.txt).
option(QILIN_BRINGUP "Note the guest instruction of each access in the game build" ON)

if(QILIN_HOST)
    if(WIN32)
        FetchContent_Declare(rcheevos GIT_REPOSITORY https://github.com/RetroAchievements/rcheevos.git
                             GIT_TAG 1433173220a7eaede6a9ed7a18e94117be1821e0 SOURCE_SUBDIR no-cmake)
        FetchContent_MakeAvailable(rcheevos)
        set(rcheevos_src "${rcheevos_SOURCE_DIR}/src")
        file(GLOB rcheevos_sources "${rcheevos_src}/rapi/*.c" "${rcheevos_src}/rcheevos/*.c")
        add_library(msr_rcheevos STATIC ${rcheevos_sources}
            ${rcheevos_src}/rc_client.c ${rcheevos_src}/rc_compat.c
            ${rcheevos_src}/rc_util.c ${rcheevos_src}/rc_version.c ${rcheevos_src}/rhash/md5.c)
        target_include_directories(msr_rcheevos SYSTEM PUBLIC ${rcheevos_SOURCE_DIR}/include ${rcheevos_src})
        target_compile_definitions(msr_rcheevos PRIVATE RC_DISABLE_LUA)
        if(MINGW)
            # Have rcheevos use its Windows clock instead of pulling Winpthreads into the kit.
            set_property(SOURCE "${rcheevos_src}/rc_client.c" APPEND PROPERTY COMPILE_DEFINITIONS _STRICT_STDC=1)
        endif()
        # The achievements' page against a server of the test's own: nothing goes out.
        add_executable(msr_retro_achievements_test msr/tests/retro_achievements_test.cpp)
        target_include_directories(msr_retro_achievements_test PRIVATE msr/src dreamcast/src recomp/runtime host/include)
        target_link_libraries(msr_retro_achievements_test PRIVATE msr_rcheevos qilin_imgui qilin_volk SDL3::SDL3-static
                              qilin_file_store qilin_warnings)
        target_compile_definitions(msr_retro_achievements_test PRIVATE QILIN_VERSION="0.0.0" QILIN_APP="msr" QILIN_APP_TITLE="Metropolis Street Racer")
        add_test(NAME msr_retro_achievements_test COMMAND msr_retro_achievements_test)
    endif()

    # pl_mpeg (MIT, one header) decodes the intro movie's MPEG-1 video and
    # separates its streams (msr/src/movie.cpp); pinned to a commit.
    FetchContent_Declare(pl_mpeg GIT_REPOSITORY https://github.com/phoboslab/pl_mpeg
                         GIT_TAG c871f2be022ece7ef4f64230b4fb8e1fb9eb6023 SOURCE_SUBDIR no-cmake)
    FetchContent_MakeAvailable(pl_mpeg)
    add_library(qilin_pl_mpeg STATIC msr/src/pl_mpeg.c)
    target_include_directories(qilin_pl_mpeg PUBLIC ${pl_mpeg_SOURCE_DIR})
    if(MSVC)
        target_compile_options(qilin_pl_mpeg PRIVATE /W0)  # third-party code: its warnings aren't ours
    else()
        target_compile_options(qilin_pl_mpeg PRIVATE -w)
    endif()

    # The host layer and the settings menu: the game's name in messages, the
    # window's title, the data folder (qilin/msr) and the settings file (msr.ini).
    qilin_host_library(msr "Metropolis Street Racer")
    qilin_dreamcast_menu(msr ${PROJECT_VERSION})
    # The Dreamcast's hardware as the port provides it (dreamcast/, the same in every port):
    # the PowerVR2 and system bus registers, video memory, the tile accelerator, the
    # renderer, the SH-4's timer and DMA units, guest time, interrupts, the Maple bus, the
    # sound chip's channels, flash memory and the program's frame (program.cpp). Built
    # without the game, so CI compiles it.
    add_library(dreamcast_hw STATIC ${QILIN_DREAMCAST_SOURCES})
    target_include_directories(dreamcast_hw PUBLIC dreamcast/src)
    target_link_libraries(dreamcast_hw PUBLIC qilin_runtime dreamcast_menu_msr qilin_disc qilin_file_store PRIVATE SDL3::SDL3-static qilin_warnings)
    target_compile_definitions(dreamcast_hw PRIVATE QILIN_VERSION="${PROJECT_VERSION}")
    if(QILIN_BRINGUP)
        target_compile_definitions(dreamcast_hw PRIVATE QILIN_BRINGUP)  # (program.cpp: where the game was)
    endif()
    # The settings menu offers the picture's shape: MSR widens its races' world (msr/src/game.cpp).
    target_compile_definitions(dreamcast_hw PRIVATE QILIN_ASPECT_NOTE="Races and the attract demo are drawn wider. Menus and the HUD stay 4:3.")
    qilin_host_tests(msr)

    # The controls on the screen while the intro plays, before the game draws (video.cpp's show).
    if(NOT QILIN_IOS AND NOT ANDROID)
        add_executable(msr_film_test msr/tests/film_test.cpp recomp/runtime/bus.cpp recomp/runtime/dispatch.cpp recomp/runtime/system.cpp)
        target_link_libraries(msr_film_test PRIVATE dreamcast_hw qilin_platform SDL3::SDL3-static qilin_warnings)
        if(NOT MSVC)
            target_compile_options(msr_film_test PRIVATE -Wno-missing-field-initializers)  # (as video.cpp)
        endif()
        add_test(NAME msr_film_test COMMAND msr_film_test)
        set_tests_properties(msr_film_test PROPERTIES ENVIRONMENT "QILIN_HEADLESS=1" TIMEOUT 60)
    endif()

    # The sound chip with the sound CPU (shinobi/src/sound_cpu.cpp) running a stand-in driver,
    # and CD audio through the disc reader (shinobi/src/disc_audio.hpp).
    add_executable(shinobi_aica_test shinobi/tests/aica_test.cpp shinobi/src/sound_cpu.cpp recomp/runtime/bus.cpp
        recomp/runtime/dispatch.cpp recomp/runtime/system.cpp dreamcast/src/aica.cpp dreamcast/src/sound.cpp
        dreamcast/src/sh4.cpp dreamcast/src/pvr.cpp dreamcast/src/ta.cpp)
    target_include_directories(shinobi_aica_test PRIVATE shinobi/src dreamcast/src)
    target_link_libraries(shinobi_aica_test PRIVATE qilin_runtime qilin_disc qilin_host_msr
        qilin_platform qilin_warnings Threads::Threads)
    add_test(NAME shinobi_aica_test COMMAND shinobi_aica_test)
    # Extra environment for the tests that draw (VAR=value;...). CI's sanitizer run preloads the
    # Vulkan driver, so the loader's dlclose at vkDestroyInstance doesn't unmap it before the leak
    # check, which then can't name (or suppress) what the driver keeps.
    set(QILIN_GRAPHICS_TEST_ENV "" CACHE STRING "Extra environment for the tests that draw (VAR=value;...)")
    if(QILIN_GRAPHICS_TEST_ENV)
        set_property(TEST qilin_vktest qilin_first_surfaces_test qilin_padtest qilin_pipeline_cache_test dreamcast_render_test APPEND PROPERTY ENVIRONMENT ${QILIN_GRAPHICS_TEST_ENV})
    endif()

    # The downloads' launcher, `Play Metropolis Street Racer` (Windows: .exe;
    # macOS: the app's program), which reads kit/game.txt
    # (tools/player-kit/launcher/launcher.cmake).
    qilin_launcher_program(IMGUI_DIR ${imgui_SOURCE_DIR} LIBRARIES qilin_imgui qilin_volk SDL3::SDL3-static Threads::Threads)
    if(WIN32)
        # The launcher's icon for the game too, which the player's PC links
        # (the player kit's icon.o; QILIN_WINDOWS_RESOURCES is launcher.cmake's).
        if(QILIN_WINDOWS_RESOURCES)
            add_library(qilin_game_icon OBJECT tools/player-kit/game_icon.rc)
        elseif(QILIN_PLAYER_KIT)
            message(FATAL_ERROR "the player kit needs QILIN_WINDOWS_RESOURCES=ON (the game's icon)")
        endif()
    endif()
endif()

# The player kits' CMake side, the same in every project: qilin_player_kit
# (Windows and Linux there, macOS in macos.cmake; the iOS kit, iPadOS and
# iOS, a device or the Simulator, the Mac download's too, in ios.cmake).
include(tools/player-kit/player-kit.cmake)

# ---- The console below the lifted Shinobi (shinobi/src, the same in every port of the
# lifted family: docs/shared-code.md): the SH-4's on-chip registers, the boot ROM's
# system calls and font, the real-time clock and the drive, built without the lifted
# code too, so CI compiles it. (The sound CPU, shinobi/src/sound_cpu.cpp, runs the
# lifted driver: it is in msr_game.) ----
add_library(shinobi_hw STATIC shinobi/src/onchip.cpp shinobi/src/bios.cpp shinobi/src/rtc.cpp shinobi/src/drive.cpp shinobi/src/romfont.cpp)
target_include_directories(shinobi_hw PUBLIC shinobi/src)
target_link_libraries(shinobi_hw PUBLIC qilin_runtime qilin_disc PRIVATE qilin_warnings Threads::Threads)
target_include_directories(shinobi_hw PRIVATE tools/player-kit/launcher)  # shared JSON parser
if(QILIN_HOST)
    target_link_libraries(shinobi_hw PUBLIC dreamcast_hw)  # flash memory (the boot ROM's FLASHROM calls)
else()
    target_include_directories(shinobi_hw PRIVATE dreamcast/src)
    target_include_directories(shinobi_hw PUBLIC host/include)  # settings' value types, without the host implementation
    # The guest clock the real-time clock counts from (dreamcast::guest_ns), which dreamcast_hw
    # brings with the host layer.
    target_sources(shinobi_hw PRIVATE dreamcast/src/clock.cpp)
    target_sources(shinobi_hw PRIVATE shinobi/tests/no_saves.cpp)  # flash memory and the saves, which are the host layer's
endif()

# ---- The game's own port (msr/src): the launcher's replacement, the ADX decoder, the
# console settings, the frame rate, and the native routines for the scenery and the file reader,
# built without the lifted code too ----
add_library(msr_port STATIC msr/src/launcher.cpp msr/src/adx.cpp msr/src/console.cpp msr/src/frame_rate.cpp
    msr/src/scene.cpp msr/src/loading.cpp)
target_include_directories(msr_port PUBLIC msr/src)
target_link_libraries(msr_port PUBLIC shinobi_hw qilin_runtime qilin_disc PRIVATE qilin_warnings Threads::Threads)
if(QILIN_HOST)
    target_link_libraries(msr_port PUBLIC dreamcast_hw)
else()
    target_include_directories(msr_port PRIVATE dreamcast/src)
    target_include_directories(msr_port PUBLIC host/include)  # settings' value types, without the host implementation
endif()

# ---- The game's program without the lifted code (msr_game) ----
# The program players run (msr/src/main.cpp and the game's side), the runtime
# lifted code calls (dispatch, system, bus) and everything they link: built
# whether or not lifted code is here, and linked with stand-ins for it
# (msr_link_check, tools/player-kit/link_check.cpp), so CI checks the whole
# program with every compiler. The game is msr_game plus the lifted code
# (QILIN_GEN_DIR below), and the player kit is msr_game in one archive.
# (QILIN_BRINGUP: above, with the Dreamcast layer.)
option(QILIN_PLAYER_KIT "Build the player kit (tools/player-kit): the game's program without the lifted code as one archive, for the downloads" OFF)

# ---- The player kit: the downloads (tools/player-kit/player-kit.cmake) ----
# Everything but the lifted code in one archive (libmsr_kit.a): msr_game (as
# msr_game_archive) and all it links, SDL3 included.
# The lifted code's flags: what qilin_runtime and msr_game give it here, so
# both sides of the link agree (QILIN_BRINGUP changes guest.hpp's accesses).
set(QILIN_KIT_LIBRARIES msr_game_archive msr_port shinobi_hw dreamcast_hw dreamcast_menu_msr qilin_host_msr qilin_imgui qilin_volk qilin_pl_mpeg
                        qilin_disc ${QILIN_CHDR_LIBRARIES} qilin_platform qilin_file_store SDL3-static)
set(QILIN_KIT_CXXFLAGS -ffp-contract=off -fno-fast-math -frounding-math)
if(QILIN_BRINGUP)
    list(APPEND QILIN_KIT_CXXFLAGS -DQILIN_BRINGUP)
endif()
# Android's on-device build compiles the lifted code with the flags written in DeviceBuild.java
# and DeviceRecipe.java (tools/player-kit/android), not from build-flags.txt.
if(ANDROID AND QILIN_PLAYER_KIT AND NOT "${QILIN_KIT_CXXFLAGS}" STREQUAL "-ffp-contract=off;-fno-fast-math;-frounding-math")
    message(FATAL_ERROR "the Android kit's lifted code is compiled on the device with -ffp-contract=off -fno-fast-math "
                        "-frounding-math, not ${QILIN_KIT_CXXFLAGS}: configure it with -DQILIN_BRINGUP=OFF, or change "
                        "tools/player-kit/android with it")
endif()

if(QILIN_HOST)
    find_package(Threads REQUIRED)
    # An object library: the programs that link it get its objects, so the
    # layers it calls and that call back into it (dreamcast_hw's calls into
    # game.cpp) link in any order. msr_game_archive is the same objects as an
    # archive, for the player kit's.
    add_library(msr_game OBJECT msr/src/main.cpp msr/src/game.cpp shinobi/src/sound_cpu.cpp msr/src/movie.cpp
        recomp/runtime/dispatch.cpp recomp/runtime/system.cpp recomp/runtime/bus.cpp)
    target_link_libraries(msr_game PUBLIC msr_port dreamcast_hw qilin_pl_mpeg qilin_disc qilin_runtime qilin_platform
                                          SDL3::SDL3-static Threads::Threads PRIVATE qilin_warnings)
    if(QILIN_BRINGUP)
        target_compile_definitions(msr_game PUBLIC QILIN_BRINGUP)
    endif()
    if(MSVC)
        target_link_options(msr_game INTERFACE /STACK:8388608)  # guest recursion runs on the host stack
    elseif(WIN32)
        target_link_options(msr_game INTERFACE -Wl,--stack,8388608)
    endif()
    add_library(msr_game_archive STATIC $<TARGET_OBJECTS:msr_game>)
    if(TARGET msr_rcheevos)
        target_sources(msr_game PRIVATE msr/src/retro_achievements.cpp)
        target_link_libraries(msr_game PUBLIC msr_rcheevos qilin_imgui)
        target_compile_definitions(msr_game PRIVATE MSR_RETRO_ACHIEVEMENTS QILIN_VERSION="${PROJECT_VERSION}")
        list(APPEND QILIN_KIT_LIBRARIES msr_rcheevos)
        install(FILES "${rcheevos_SOURCE_DIR}/LICENSE" DESTINATION LICENSES RENAME rcheevos.txt COMPONENT msr)
        file(READ "${rcheevos_src}/rhash/md5.c" rcheevos_md5_source)
        string(REGEX MATCH "^/[*][^*]*[*]/" rcheevos_md5_notice "${rcheevos_md5_source}")
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/rcheevos-md5.txt" "${rcheevos_md5_notice}\n")
        install(FILES "${CMAKE_CURRENT_BINARY_DIR}/rcheevos-md5.txt" DESTINATION LICENSES COMPONENT msr)
    endif()
    # (iOS: an app, linked by the iOS kit's Xcode project, tools/player-kit/check-ios-kit.sh.)
    if(NOT QILIN_IOS AND NOT ANDROID)
        add_executable(msr_link_check tools/player-kit/link_check.cpp)
        target_link_libraries(msr_link_check PRIVATE msr_game)
    endif()
    if(QILIN_PLAYER_KIT)
        if(QILIN_WATCH)
            message(FATAL_ERROR "the player kit is a release build: configure it with -DQILIN_WATCH=OFF")
        endif()
        if(QILIN_SANITIZE)
            message(FATAL_ERROR "the player kit is a release build: configure it without QILIN_SANITIZE")
        endif()
        qilin_player_kit(msr LIBRARIES ${QILIN_KIT_LIBRARIES} CXXFLAGS ${QILIN_KIT_CXXFLAGS} STACK 8388608)
    endif()
elseif(QILIN_PLAYER_KIT)
    message(FATAL_ERROR "the player kit needs the host layer (QILIN_HOST)")
endif()

# ---- Lifted code (optional): the output of `qilin lift`, which is derived
# from the game and so lives outside the repository ----
#   qilin lift disc/MSR.BIN --out gen && cmake -B build -DQILIN_GEN_DIR=$PWD/gen
# qilin_difftest runs it against the original code (tools/difftest), with
# memory accesses checked.
set(QILIN_GEN_DIR "" CACHE PATH "qilin lift output directory")
if(QILIN_GEN_DIR)
    # The game's lift first: without it the build would only fail at the link, on every function.
    if(NOT EXISTS "${QILIN_GEN_DIR}/table.cpp")
        message(FATAL_ERROR "${QILIN_GEN_DIR} has no lifted game: run qilin lift <disc>/MSR.BIN --out ${QILIN_GEN_DIR}")
    endif()
    file(GLOB QILIN_GEN_SOURCES CONFIGURE_DEPENDS "${QILIN_GEN_DIR}/*.cpp")
    add_library(qilin_gen_checked STATIC ${QILIN_GEN_SOURCES} recomp/runtime/dispatch.cpp recomp/runtime/system.cpp)
    target_include_directories(qilin_gen_checked PUBLIC "${QILIN_GEN_DIR}")
    # Checked memory; and QEMU's two differences from the hardware, so the rest
    # can be compared with it (recomp/runtime/guest.hpp). Never in a game build.
    target_compile_definitions(qilin_gen_checked PUBLIC QILIN_CHECKED_MEMORY QILIN_REFERENCE_QEMU)
    target_link_libraries(qilin_gen_checked PUBLIC qilin_runtime qilin_platform PRIVATE qilin_warnings)
    add_executable(qilin_difftest tools/difftest/harness.cpp)
    target_link_libraries(qilin_difftest PRIVATE qilin_gen_checked qilin_disc qilin_warnings)
    qilin_tool(qilin_difftest)
    if(MSVC)
        # The checked runtime stops guest recursion at 4 MiB of host stack; Windows gives 1 MiB by default.
        target_link_options(qilin_difftest PRIVATE /STACK:16777216)
    endif()

    # Development: QILIN_WATCH=<from>-<to> logs the instructions storing into that range (guest.hpp).
    option(QILIN_WATCH "Let QILIN_WATCH log stores into a range of guest memory (slower; development only)" OFF)
    if(QILIN_WATCH)
        if(NOT QILIN_BRINGUP)
            message(FATAL_ERROR "QILIN_WATCH needs QILIN_BRINGUP (the instruction of each access)")
        endif()
        target_compile_definitions(qilin_runtime INTERFACE QILIN_WATCH QILIN_BRINGUP)
    endif()
    if(NOT QILIN_HOST)
        message(FATAL_ERROR "msr needs the host layer (QILIN_HOST)")
    endif()
    if(QILIN_IOS)
        message(FATAL_ERROR "iOS builds make the iOS kit only: the game is linked by its Xcode project (tools/player-kit/ios)")
    endif()
    # The sound CPU's driver, lifted too (qilin armlift: docs/sound.md).
    if(NOT EXISTS "${QILIN_GEN_DIR}/arm_table.cpp")
        message(FATAL_ERROR "${QILIN_GEN_DIR} has no lifted sound driver: run qilin armlift <disc>/SOUND/MANATEE.DRV --out ${QILIN_GEN_DIR}")
    endif()
    # The game: the lifted code built for speed (RAM as the fast path, the rest
    # through the bus), linked with the program players run (msr_game).
    add_executable(msr ${QILIN_GEN_SOURCES})
    target_include_directories(msr PRIVATE "${QILIN_GEN_DIR}")
    target_link_libraries(msr PRIVATE msr_game qilin_warnings)
    if(MSVC)
        # C4702 (unreachable code): lifted code calls guest functions that never return (they
        # stop, or loop for ever), and the code after such a call is still emitted.
        target_compile_options(msr PRIVATE /wd4702)
    endif()
elseif(QILIN_WATCH)
    # (Otherwise the option would be accepted and do nothing: it watches the lifted game.)
    message(FATAL_ERROR "QILIN_WATCH watches the lifted game's stores: configure it with QILIN_GEN_DIR")
endif()

# ---- Tests (no game files needed) ----
add_executable(qilin_tests recomp/tests/tests.cpp dreamcast/src/clock.cpp recomp/runtime/dispatch.cpp recomp/runtime/system.cpp
    recomp/runtime/bus.cpp)
target_link_libraries(qilin_tests PRIVATE qilin_core qilin_runtime qilin_platform msr_port qilin_warnings)
target_include_directories(qilin_tests PRIVATE dreamcast/src)
target_compile_definitions(qilin_tests PRIVATE QILIN_TEST_FRAME_RATE)
if(QILIN_HOST)  # the widescreen (msr/src/game.cpp) reads the graphics chip's registers: the Dreamcast layer's
    target_sources(qilin_tests PRIVATE msr/src/game.cpp)
    target_compile_definitions(qilin_tests PRIVATE QILIN_TEST_WIDESCREEN)
endif()
qilin_tool(qilin_tests)
add_test(NAME qilin_tests COMMAND qilin_tests)
# The console's own hardware, alone (shinobi/tests/port_test.cpp): the real-time clock's and
# the on-chip registers.
add_executable(shinobi_port_test shinobi/tests/port_test.cpp recomp/runtime/dispatch.cpp recomp/runtime/system.cpp recomp/runtime/bus.cpp)
target_link_libraries(shinobi_port_test PRIVATE qilin_runtime qilin_platform shinobi_hw qilin_warnings)
add_test(NAME shinobi_port_test COMMAND shinobi_port_test)

# The native routines for the race's scenery (msr/src/scene.cpp): their vectors against the same
# file without them, on random points and strips; and the file reader's (msr/src/loading.cpp): files
# packed by the test, and its waits.
add_library(msr_scene_scalar OBJECT msr/src/scene.cpp)
target_compile_definitions(msr_scene_scalar PRIVATE QILIN_VECTORS_SCALAR)
target_include_directories(msr_scene_scalar PRIVATE msr/recomp)
target_link_libraries(msr_scene_scalar PRIVATE qilin_runtime qilin_warnings)
add_executable(msr_scene_test msr/tests/scene_test.cpp msr/src/scene.cpp $<TARGET_OBJECTS:msr_scene_scalar>)
add_executable(msr_loading_test msr/tests/loading_test.cpp msr/src/loading.cpp)
foreach(test msr_scene_test msr_loading_test)
    target_include_directories(${test} PRIVATE msr/recomp)
    target_link_libraries(${test} PRIVATE qilin_runtime qilin_warnings)
    add_test(NAME ${test} COMMAND ${test})
endforeach()

# Lifted code, run, with no game files: small SH-4 and ARM programs written for the purpose
# (recomp/tests/lift_programs.hpp) are lifted by this build's qilin at build time, compiled as
# the game's lifted code is (the runtime's flags, and our warnings), and called by
# qilin_lifted_test, which checks what they compute. After Toy Commander's qilin_lift_tests and
# ApbArcade's lifter checks. Not when cross-compiling: the build runs qilin.
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(qilin_lift_fixture recomp/tests/lift_fixture.cpp)
    target_link_libraries(qilin_lift_fixture PRIVATE qilin_warnings)
    qilin_tool(qilin_lift_fixture)
    set(QILIN_LIFT_TEST_DIR ${CMAKE_BINARY_DIR}/lift_test)
    # What the two lifters write for programs this small: one file of functions each.
    set(QILIN_LIFT_TEST_SOURCES ${QILIN_LIFT_TEST_DIR}/lifted_000.cpp ${QILIN_LIFT_TEST_DIR}/table.cpp ${QILIN_LIFT_TEST_DIR}/stubs.cpp
        ${QILIN_LIFT_TEST_DIR}/literals.cpp ${QILIN_LIFT_TEST_DIR}/arm_lifted_00.cpp ${QILIN_LIFT_TEST_DIR}/arm_table.cpp)
    add_custom_command(
        OUTPUT ${QILIN_LIFT_TEST_SOURCES} ${QILIN_LIFT_TEST_DIR}/functions.hpp ${QILIN_LIFT_TEST_DIR}/arm_functions.hpp
        COMMAND ${CMAKE_COMMAND} -E make_directory ${QILIN_LIFT_TEST_DIR}
        COMMAND qilin_lift_fixture ${QILIN_LIFT_TEST_DIR}
        COMMAND qilin lift ${QILIN_LIFT_TEST_DIR}/program_sh4.bin --out ${QILIN_LIFT_TEST_DIR} --test-program
        COMMAND qilin armlift ${QILIN_LIFT_TEST_DIR}/program_arm.bin --out ${QILIN_LIFT_TEST_DIR}
        DEPENDS qilin qilin_lift_fixture
        COMMENT "Lifting the lifters' test programs" VERBATIM)
    add_executable(qilin_lifted_test recomp/tests/lifted_test.cpp ${QILIN_LIFT_TEST_SOURCES}
        recomp/runtime/dispatch.cpp recomp/runtime/system.cpp recomp/runtime/bus.cpp)
    target_include_directories(qilin_lifted_test PRIVATE ${QILIN_LIFT_TEST_DIR} recomp/tests)
    target_link_libraries(qilin_lifted_test PRIVATE qilin_runtime qilin_platform qilin_warnings Threads::Threads)
    qilin_tool(qilin_lifted_test)
    if(MSVC)
        target_compile_options(qilin_lifted_test PRIVATE /wd4702)  # unreachable code after a call that never returns, as the game's
    endif()
    add_test(NAME qilin_lifted_test COMMAND qilin_lifted_test)
endif()

# Executable loading must reject oversized files before allocating their contents.
add_executable(qilin_boot_load_test recomp/tests/boot_load_test.cpp)
target_link_libraries(qilin_boot_load_test PRIVATE qilin_disc qilin_warnings)
qilin_tool(qilin_boot_load_test)
add_test(NAME qilin_boot_load_test COMMAND qilin_boot_load_test "${CMAKE_CURRENT_BINARY_DIR}/boot-load-check-$<CONFIG>")

add_executable(qilin_audio_range_test recomp/tests/audio_range_test.cpp)
target_link_libraries(qilin_audio_range_test PRIVATE qilin_disc qilin_warnings)
qilin_tool(qilin_audio_range_test)
add_test(NAME qilin_audio_range_test COMMAND qilin_audio_range_test "${CMAKE_CURRENT_BINARY_DIR}/audio-range-check-$<CONFIG>")

add_executable(qilin_disc_text_test recomp/tests/disc_text_test.cpp)
target_link_libraries(qilin_disc_text_test PRIVATE qilin_disc qilin_warnings)
qilin_tool(qilin_disc_text_test)
add_test(NAME qilin_disc_text_test COMMAND qilin_disc_text_test "${CMAKE_CURRENT_BINARY_DIR}/disc-text-check-$<CONFIG>")
