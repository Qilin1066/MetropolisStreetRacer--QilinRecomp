# The host layer's build (host/): the same file in every Dreamcast port
# (docs/shared-code.md; tools/shared/sync.py keeps the copies identical).
# Included by the top CMakeLists.txt after qilin_warnings, qilin_tool and
# QILIN_IOS exist. It defines:
#   qilin_file_store                 checked file storage (no SDL or Vulkan), and its test;
#   option QILIN_HOST                and with it: SDL3, the Vulkan headers, volk (qilin_volk),
#                                    Dear ImGui (qilin_imgui), FSR 1 and SMAA's files
#                                    (QILIN_THIRD_PARTY), fetched and pinned;
#   qilin_host_library(<game> <title> [DATA_BESIDE])
#                                    qilin_host_<game>: the window, Vulkan, sound and pads, with
#                                    the game's short name (QILIN_APP: messages, the data folder)
#                                    and title (QILIN_APP_TITLE). DATA_BESIDE: a build of the game
#                                    outside a launcher's kit keeps its data in data/ beside it
#                                    on Windows (paths.cpp);
#   qilin_host_tests(<game> [DATA_BESIDE])
#                                    the host layer's tests, built with qilin_host_<game>.

# ---- Checked file storage: whole files through a temporary, read with their size checked ----
# Independent of SDL and Vulkan: the settings, the saves' history, flash memory.
add_library(qilin_file_store STATIC host/src/file_store.cpp)
target_include_directories(qilin_file_store PUBLIC host/include)
target_link_libraries(qilin_file_store PRIVATE qilin_warnings)
add_executable(qilin_file_store_test host/tests/file_store_test.cpp)
target_include_directories(qilin_file_store_test PRIVATE recomp/runtime)
target_link_libraries(qilin_file_store_test PRIVATE qilin_file_store qilin_warnings)
add_test(NAME qilin_file_store_test COMMAND qilin_file_store_test)

# ---- The host platform: window, input and audio (SDL3), Vulkan ----
# The sister projects' host layer (PunchOutWii--QilinRecomp's host/). Fetched at
# configure time, pinned, built statically: SDL3, the Vulkan headers and volk
# (which loads Vulkan at run time, so no SDK is needed to build or run).
option(QILIN_HOST "Build the host platform layer (window, Vulkan, input, audio)" ON)
if(NOT QILIN_HOST)
    return()
endif()
include(FetchContent)
set(FETCHCONTENT_QUIET ON)
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
set(SDL_X11_XTEST OFF CACHE BOOL "" FORCE)  # synthetic input: not needed
if(QILIN_IOS)
    # Not used on iPadOS: OpenGL ES (no OpenGL anywhere), the camera, and
    # HIDAPI, whose Bluetooth controllers would need a Bluetooth
    # permission; controllers come through Apple's GameController.
    set(SDL_OPENGLES OFF CACHE BOOL "" FORCE)
    set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
    set(SDL_HIDAPI OFF CACHE BOOL "" FORCE)
endif()
FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL GIT_TAG release-3.4.20 GIT_SHALLOW ON)
FetchContent_Declare(VulkanHeaders GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers
                     GIT_TAG vulkan-sdk-1.4.363.0 GIT_SHALLOW ON)
# volk is one C file: fetched without its own CMake project (SOURCE_SUBDIR points nowhere).
FetchContent_Declare(volk GIT_REPOSITORY https://github.com/zeux/volk GIT_TAG vulkan-sdk-1.4.363.0 GIT_SHALLOW ON
                     SOURCE_SUBDIR no-cmake)
FetchContent_MakeAvailable(SDL3 VulkanHeaders volk)
# SDL's Wayland protocol headers, made from its own XML, before the
# system's: SDL adds them as a system folder, and zig's compiler (the
# Linux download's) searches the system's /usr/include first, whose
# older wayland-client-protocol.h lacks what SDL uses
# (WL_KEYBOARD_KEY_STATE_REPEATED). SDL includes them in quotes, and
# -iquote folders come before every -I and -isystem one. (An option, not
# an include folder: CMake would merge that into SDL's system one.)
if(TARGET SDL3-static AND EXISTS "${sdl3_BINARY_DIR}/wayland-generated-protocols" AND NOT MSVC)
    target_compile_options(SDL3-static BEFORE PRIVATE "-iquote${sdl3_BINARY_DIR}/wayland-generated-protocols")
endif()
add_library(qilin_volk STATIC ${volk_SOURCE_DIR}/volk.c)
target_include_directories(qilin_volk PUBLIC ${volk_SOURCE_DIR})
target_link_libraries(qilin_volk PUBLIC Vulkan::Headers ${CMAKE_DL_LIBS})
target_compile_definitions(qilin_volk PUBLIC VK_NO_PROTOTYPES)
if(QILIN_IOS)
    # MoltenVK is linked in statically (iOS has no dlopen for it), and
    # its library defines every Vulkan function under its own name: volk's
    # pointers of the same names go into namespace volk (VOLK_NAMESPACE,
    # which compiles volk.c as C++), and volk is given MoltenVK's
    # vkGetInstanceProcAddr (host/src/moltenvk.cpp). The window's
    # surface is a Metal layer's (VK_EXT_metal_surface).
    set_source_files_properties(${volk_SOURCE_DIR}/volk.c PROPERTIES LANGUAGE CXX)
    target_compile_definitions(qilin_volk PUBLIC VOLK_NAMESPACE VK_USE_PLATFORM_METAL_EXT)
endif()

# Dear ImGui (MIT) for the settings menu, as the other Qilin recomps draw
# theirs: the same commit (v1.93.0), its core and its SDL3 and Vulkan
# backends, fetched and pinned. Its Vulkan backend loads its functions
# through volk (no prototypes). Where a proxy refuses the archive, clone it
# at that commit and configure with -DFETCHCONTENT_SOURCE_DIR_IMGUI=<clone>.
FetchContent_Declare(imgui
    URL https://github.com/ocornut/imgui/archive/c1aaac65e896a45f81f47a4d68f9959e0f86c859.tar.gz
    URL_HASH SHA256=b3d8f99838bb3ff05e14185562345f85e00c032da4d8fc277608d7898d847114)
FetchContent_MakeAvailable(imgui)
add_library(qilin_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
target_include_directories(qilin_imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_compile_definitions(qilin_imgui PUBLIC IMGUI_IMPL_VULKAN_NO_PROTOTYPES VK_NO_PROTOTYPES IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_link_libraries(qilin_imgui PUBLIC SDL3::SDL3-static Vulkan::Headers)
if(MSVC)
    target_compile_options(qilin_imgui PRIVATE /W0)  # third-party code: its warnings aren't ours
else()
    target_compile_options(qilin_imgui PRIVATE -w)
endif()

# SMAA 1x and AMD FidelityFX FSR 1 for the picture (host/src/smaa, host/src/fsr): the upstream
# files the port builds with, downloaded once at their pinned commits and checked by hash (both
# MIT). Their shaders are compiled once to SPIR-V and committed (tools/fsr_spirv.sh,
# tools/smaa_spirv.sh).
set(QILIN_THIRD_PARTY ${CMAKE_BINARY_DIR}/third_party)
function(qilin_fetch_file url file sha256)
    if(NOT EXISTS ${QILIN_THIRD_PARTY}/${file})
        file(DOWNLOAD ${url} ${QILIN_THIRD_PARTY}/${file} EXPECTED_HASH SHA256=${sha256} TLS_VERIFY ON STATUS status)
        list(GET status 0 code)
        if(NOT code EQUAL 0)
            message(FATAL_ERROR "can't download ${url}: ${status}")
        endif()
    endif()
    file(SHA256 ${QILIN_THIRD_PARTY}/${file} got)
    if(NOT got STREQUAL sha256)
        message(FATAL_ERROR "${QILIN_THIRD_PARTY}/${file} isn't the pinned file (SHA-256 ${got}); delete it to download it again")
    endif()
endfunction()
set(fsr https://raw.githubusercontent.com/GPUOpen-Effects/FidelityFX-FSR/a21ffb8f6c13233ba336352bdff293894c706575)
set(smaa https://raw.githubusercontent.com/iryoku/smaa/71c806a838bdd7d517df19192a20f0c61b3ca29d)
qilin_fetch_file(${fsr}/ffx-fsr/ffx_a.h fsr1/ffx_a.h f60e2722fcd13989523b9164d776ab382b3692791767f3bf8bb19967f763f3fb)
qilin_fetch_file(${fsr}/ffx-fsr/ffx_fsr1.h fsr1/ffx_fsr1.h 93c3922362ea7fc99cbcc698ca30c98de4f8c246d1fbb0b09e015ddef38ce3a5)
qilin_fetch_file(${fsr}/license.txt fsr1/LICENSE.txt db089274ce766da70f5b7d791029c3486f9f9e27c8c79c652689603d3192e802)
qilin_fetch_file(${smaa}/Textures/AreaTex.h smaa/AreaTex.h 1933bf43ce86ba71f7ed5f0fa94b148610c634dc3395b9bc67a817d51ee73af2)
qilin_fetch_file(${smaa}/Textures/SearchTex.h smaa/SearchTex.h 1fac315ab5f87b60083c9b8387af17f056204d3d1bf21500f2acc5b3e8c1a37a)
qilin_fetch_file(${smaa}/SMAA.hlsl smaa/SMAA.hlsl 4db53d92ef0b45661f8450303589ffabce93c352cae4282a6f32dd2b80efbeb9)
qilin_fetch_file(${smaa}/LICENSE.txt smaa/LICENSE.txt 2b848b67ba50ac40b53e11cf1ccdaee2a190ca83b4652cba695a5f1ce81f52ae)

# Vulkan structures are written {sType} with the rest zeroed: that's the idiom, not a mistake.
# (On the sources, so it comes after -Wextra on the command line.)
if(NOT MSVC)
    set_source_files_properties(host/src/vulkan.cpp host/src/display.cpp host/src/audio.cpp host/src/paths.cpp host/src/ios.cpp host/tests/vktest.cpp
                                PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)
endif()

function(qilin_host_library game title)
    cmake_parse_arguments(PARSE_ARGV 2 arg "DATA_BESIDE" "" "")
    add_library(qilin_host_${game} STATIC host/src/vulkan.cpp host/src/display.cpp host/src/audio.cpp host/src/paths.cpp host/src/image.cpp
        host/src/capture.cpp host/src/fsr/fsr_constants.cpp)
    target_include_directories(qilin_host_${game} PUBLIC host/include PRIVATE host/src ${QILIN_THIRD_PARTY}/fsr1 ${QILIN_THIRD_PARTY}/smaa)
    target_compile_definitions(qilin_host_${game} PUBLIC QILIN_APP="${game}" QILIN_APP_TITLE="${title}")
    if(arg_DATA_BESIDE)
        target_compile_definitions(qilin_host_${game} PRIVATE QILIN_DATA_BESIDE)
    endif()
    target_link_libraries(qilin_host_${game} PUBLIC qilin_volk PRIVATE SDL3::SDL3-static qilin_warnings)
    if(QILIN_IOS)
        target_sources(qilin_host_${game} PRIVATE host/src/ios.cpp host/src/moltenvk.cpp)
    endif()
endfunction()

function(qilin_host_tests game)
    cmake_parse_arguments(PARSE_ARGV 1 arg "DATA_BESIDE" "" "")
    # The Vulkan layer's own test: a device, an offscreen frame, read back. Skips
    # (exit 77) where there's no Vulkan 1.3 device; Linux CI runs it under Xvfb and
    # Mesa with QILIN_REQUIRE_GRAPHICS=1, which makes a skip a failure.
    add_executable(qilin_vktest host/tests/vktest.cpp)
    target_link_libraries(qilin_vktest PRIVATE qilin_host_${game} qilin_warnings)
    add_test(NAME qilin_vktest COMMAND qilin_vktest)
    set_tests_properties(qilin_vktest PROPERTIES SKIP_RETURN_CODE 77)
    # Controllers reach the game (SDL's virtual joysticks): opened at start-up
    # and later, each taking its port by its first press.
    add_executable(qilin_padtest host/tests/padtest.cpp)
    target_link_libraries(qilin_padtest PRIVATE qilin_host_${game} SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_padtest COMMAND qilin_padtest)
    set_tests_properties(qilin_padtest PROPERTIES SKIP_RETURN_CODE 77)
    # The data folder under a name outside the ANSI code page (QILIN_SAVE_DIR
    # read as Unicode on Windows), with a save and a settings file in it.
    add_executable(qilin_paths_test host/tests/paths_test.cpp)
    target_include_directories(qilin_paths_test PRIVATE recomp/runtime)
    target_link_libraries(qilin_paths_test PRIVATE qilin_host_${game} qilin_file_store qilin_warnings)
    add_test(NAME qilin_paths_test COMMAND qilin_paths_test)
    if(WIN32)
        # The data folder without QILIN_SAVE_DIR, from each layout of a download or a build.
        if(arg_DATA_BESIDE)
            set(beside ON)
        else()
            set(beside OFF)
        endif()
        add_test(NAME qilin_portable_paths_test COMMAND ${CMAKE_COMMAND}
                 "-DPROGRAM=$<TARGET_FILE:qilin_paths_test>" "-DGAME=${game}" -DBESIDE=${beside}
                 "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/portable-paths-check/$<CONFIG>"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/host/tests/portable_paths_test.cmake")
    endif()

    # A capture's files, the PNG and tar writers (capture.cpp), read back by an
    # independent reading of each format (from Ridge Racer 7's and Mario Kart: Double Dash!!'s).
    add_executable(qilin_capture_test host/tests/capture_test.cpp host/src/capture.cpp)
    target_include_directories(qilin_capture_test PRIVATE host/include)
    target_link_libraries(qilin_capture_test PRIVATE qilin_warnings)
    add_test(NAME qilin_capture_test COMMAND qilin_capture_test)

    add_executable(qilin_frame_times_test host/tests/frame_times_test.cpp)
    target_include_directories(qilin_frame_times_test PRIVATE host/include)
    target_link_libraries(qilin_frame_times_test PRIVATE qilin_warnings)
    add_test(NAME qilin_frame_times_test COMMAND qilin_frame_times_test)

    # The sound queue under SDL's real callbacks (its dummy device), with
    # pushes, rate changes and volume from other threads (from Punch-Out's).
    add_executable(qilin_audio_callback_test host/tests/audio_callback_test.cpp)
    target_link_libraries(qilin_audio_callback_test PRIVATE qilin_host_${game} SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_audio_callback_test COMMAND qilin_audio_callback_test)
    set_tests_properties(qilin_audio_callback_test PROPERTIES ENVIRONMENT "SDL_AUDIODRIVER=dummy;SDL_AUDIO_DEVICE_SAMPLE_FRAMES=128" TIMEOUT 40)
endfunction()
