# The Dreamcast layer's build (dreamcast/): the same file in every Dreamcast
# port (docs/shared-code.md; tools/shared/sync.py keeps the copies identical).
# Included by the top CMakeLists.txt after host/host.cmake. It defines:
#   QILIN_DREAMCAST_SOURCES          the hardware the port provides, the renderer and the
#                                    program's own parts (program.cpp): compiled by each game's
#                                    library with its runtime's settings (QILIN_CHECKED_MEMORY
#                                    and the like), as the project builds its game;
#   qilin_dreamcast_menu(<game> <version>)
#                                    dreamcast_menu_<game>: the settings file and menu and the
#                                    saves' history, with qilin_host_<game> (QILIN_HOST only);
#   qilin_dreamcast_tests(<game> <title>)
#                                    the layer's tests, the graphical ones with qilin_host_<game>.
# What the game's library defines for these sources: QILIN_VERSION, and
# QILIN_ASPECT_NOTE (the menu's line under the aspect ratio: what the game draws wider), QILIN_MENU_PAGES
# (sources of menu pages only this game has, whose texts the menu's text test reads too).

find_package(Threads REQUIRED)

set(QILIN_DREAMCAST_SOURCES
    dreamcast/src/pvr.cpp dreamcast/src/texture.cpp dreamcast/src/renderer.cpp dreamcast/src/video.cpp dreamcast/src/frame_tools.cpp
    dreamcast/src/hud.cpp dreamcast/src/maple.cpp dreamcast/src/sh4.cpp dreamcast/src/clock.cpp dreamcast/src/ta.cpp
    dreamcast/src/interrupts.cpp dreamcast/src/interrupt_clock.cpp dreamcast/src/fine_condition.cpp dreamcast/src/aica.cpp dreamcast/src/sound.cpp dreamcast/src/flash.cpp
    dreamcast/src/program.cpp)

# Vulkan structures are written {sType} with the rest zeroed: that's the idiom, not a mistake.
if(NOT MSVC)
    set_source_files_properties(dreamcast/src/renderer.cpp dreamcast/src/menu.cpp dreamcast/src/video.cpp dreamcast/tests/render_test.cpp
                                dreamcast/tests/menu_layout_test.cpp PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)
endif()

function(qilin_dreamcast_menu game version)
    add_library(dreamcast_menu_${game} STATIC dreamcast/src/settings.cpp dreamcast/src/menu.cpp dreamcast/src/save_history.cpp)
    target_include_directories(dreamcast_menu_${game} PUBLIC dreamcast/src recomp/runtime)
    target_link_libraries(dreamcast_menu_${game} PUBLIC qilin_host_${game} qilin_imgui PRIVATE SDL3::SDL3-static qilin_warnings qilin_file_store)
    target_compile_definitions(dreamcast_menu_${game} PRIVATE QILIN_VERSION="${version}")
endfunction()

function(qilin_dreamcast_tests game title)
    add_executable(dreamcast_interrupt_fairness_test dreamcast/tests/interrupt_fairness_test.cpp dreamcast/src/interrupts.cpp)
    target_include_directories(dreamcast_interrupt_fairness_test PRIVATE dreamcast/src recomp/runtime)
    target_link_libraries(dreamcast_interrupt_fairness_test PRIVATE qilin_warnings Threads::Threads)
    add_test(NAME dreamcast_interrupt_fairness_test COMMAND dreamcast_interrupt_fairness_test)

    add_executable(dreamcast_volume_tree_test dreamcast/tests/volume_tree_test.cpp)
    target_include_directories(dreamcast_volume_tree_test PRIVATE dreamcast/src)
    target_link_libraries(dreamcast_volume_tree_test PRIVATE qilin_warnings)
    add_test(NAME dreamcast_volume_tree_test COMMAND dreamcast_volume_tree_test)

    # What holds the frame rate back, for the frame times (held_back.hpp).
    add_executable(dreamcast_held_back_test dreamcast/tests/held_back_test.cpp)
    target_include_directories(dreamcast_held_back_test PRIVATE dreamcast/src)
    target_link_libraries(dreamcast_held_back_test PRIVATE qilin_warnings)
    add_test(NAME dreamcast_held_back_test COMMAND dreamcast_held_back_test)
    # Saves from elsewhere put onto the memory card (card_import.hpp).
    add_executable(dreamcast_card_import_test dreamcast/tests/card_import_test.cpp)
    target_include_directories(dreamcast_card_import_test PRIVATE dreamcast/src)
    target_link_libraries(dreamcast_card_import_test PRIVATE qilin_warnings)
    add_test(NAME dreamcast_card_import_test COMMAND dreamcast_card_import_test)
    # Stutter by its cause, for the log (late_pictures.hpp).
    add_executable(dreamcast_late_pictures_test dreamcast/tests/late_pictures_test.cpp)
    target_include_directories(dreamcast_late_pictures_test PRIVATE dreamcast/src)
    target_link_libraries(dreamcast_late_pictures_test PRIVATE qilin_warnings)
    add_test(NAME dreamcast_late_pictures_test COMMAND dreamcast_late_pictures_test)
    # Which picture each blank shows (shown_picture.hpp): no Vulkan, no game.
    add_executable(dreamcast_shown_picture_test dreamcast/tests/shown_picture_test.cpp)
    target_include_directories(dreamcast_shown_picture_test PRIVATE dreamcast/src)
    target_link_libraries(dreamcast_shown_picture_test PRIVATE qilin_warnings)
    add_test(NAME dreamcast_shown_picture_test COMMAND dreamcast_shown_picture_test)

    # HUD placement on wide screens (hud.cpp): no Vulkan, no game.
    add_executable(dreamcast_hud_test dreamcast/tests/hud_test.cpp dreamcast/src/hud.cpp)
    target_include_directories(dreamcast_hud_test PRIVATE dreamcast/src)
    target_link_libraries(dreamcast_hud_test PRIVATE qilin_warnings)
    add_test(NAME dreamcast_hud_test COMMAND dreamcast_hud_test)

    # Guest time: pauses racing readers, and the sound's sample count after days
    # of play (from Metropolis Street Racer's).
    add_executable(dreamcast_clock_test dreamcast/tests/clock_test.cpp dreamcast/src/clock.cpp dreamcast/src/interrupt_clock.cpp
                   dreamcast/src/fine_condition.cpp dreamcast/src/sh4.cpp)
    target_include_directories(dreamcast_clock_test PRIVATE dreamcast/src recomp/runtime host/include)
    target_link_libraries(dreamcast_clock_test PRIVATE qilin_warnings qilin_file_store Threads::Threads)
    add_test(NAME dreamcast_clock_test COMMAND dreamcast_clock_test)
    set_tests_properties(dreamcast_clock_test PROPERTIES TIMEOUT 60)
    add_test(NAME dreamcast_exact_clock_test COMMAND dreamcast_clock_test exact)
    set_tests_properties(dreamcast_exact_clock_test PROPERTIES TIMEOUT 60 ENVIRONMENT "QILIN_EXACT=1")

    # A condition variable whose timed waits sleep on Windows too (fine_condition.hpp).
    add_executable(dreamcast_fine_condition_test dreamcast/tests/fine_condition_test.cpp dreamcast/src/fine_condition.cpp)
    target_include_directories(dreamcast_fine_condition_test PRIVATE dreamcast/src)
    target_link_libraries(dreamcast_fine_condition_test PRIVATE qilin_warnings Threads::Threads)
    add_test(NAME dreamcast_fine_condition_test COMMAND dreamcast_fine_condition_test)
    set_tests_properties(dreamcast_fine_condition_test PROPERTIES TIMEOUT 60)

    # The disc's reads on a thread of their own, one that hangs told from one that is over (disc_hand.hpp).
    add_executable(dreamcast_disc_hand_test dreamcast/tests/disc_hand_test.cpp host/src/short_memory.cpp)
    target_include_directories(dreamcast_disc_hand_test PRIVATE dreamcast/src host/include)
    target_link_libraries(dreamcast_disc_hand_test PRIVATE Threads::Threads qilin_warnings)
    add_test(NAME dreamcast_disc_hand_test COMMAND dreamcast_disc_hand_test)
    # The GD-ROM requests a game can ask after (gd_requests.hpp).
    add_executable(dreamcast_gd_requests_test dreamcast/tests/gd_requests_test.cpp)
    target_include_directories(dreamcast_gd_requests_test PRIVATE dreamcast/src)
    target_link_libraries(dreamcast_gd_requests_test PRIVATE qilin_warnings)
    add_test(NAME dreamcast_gd_requests_test COMMAND dreamcast_gd_requests_test)

    add_executable(dreamcast_aica_reset_test dreamcast/tests/aica_reset_test.cpp dreamcast/src/aica.cpp dreamcast/src/clock.cpp)
    target_include_directories(dreamcast_aica_reset_test PRIVATE dreamcast/src recomp/runtime)
    target_link_libraries(dreamcast_aica_reset_test PRIVATE qilin_warnings Threads::Threads)
    add_test(NAME dreamcast_aica_reset_test COMMAND dreamcast_aica_reset_test)

    # The sound chip's channels as the mixer plays them, by a guest clock of the test's own.
    add_executable(dreamcast_sound_test dreamcast/tests/sound_test.cpp dreamcast/src/sound.cpp host/src/short_memory.cpp)
    target_include_directories(dreamcast_sound_test PRIVATE dreamcast/src recomp/runtime host/include)
    target_link_libraries(dreamcast_sound_test PRIVATE qilin_warnings Threads::Threads)
    add_test(NAME dreamcast_sound_test COMMAND dreamcast_sound_test)
    set_tests_properties(dreamcast_sound_test PROPERTIES ENVIRONMENT "QILIN_HEADLESS=1")

    if(NOT QILIN_HOST)
        return()
    endif()
    # (The rest with the host layer's headers and libraries.)
    # Picture tools (frame_tools.cpp).
    add_executable(dreamcast_frame_tools_test dreamcast/tests/frame_tools_test.cpp dreamcast/src/frame_tools.cpp)
    target_include_directories(dreamcast_frame_tools_test PRIVATE dreamcast/src)
    target_link_libraries(dreamcast_frame_tools_test PRIVATE qilin_warnings)
    add_test(NAME dreamcast_frame_tools_test COMMAND dreamcast_frame_tools_test)

    # The settings file's reader and writer (from Punch-Out's).
    add_executable(dreamcast_settings_test dreamcast/tests/settings_test.cpp dreamcast/src/settings.cpp)
    target_include_directories(dreamcast_settings_test PRIVATE dreamcast/src recomp/runtime host/include)
    target_link_libraries(dreamcast_settings_test PRIVATE qilin_warnings qilin_file_store)
    target_compile_definitions(dreamcast_settings_test PRIVATE QILIN_APP="${game}" QILIN_APP_TITLE="${title}")
    add_test(NAME dreamcast_settings_test COMMAND dreamcast_settings_test)

    # The settings menu's words in its five languages.
    add_executable(dreamcast_menu_text_test dreamcast/tests/menu_text_test.cpp)
    target_include_directories(dreamcast_menu_text_test PRIVATE dreamcast/src)
    target_link_libraries(dreamcast_menu_text_test PRIVATE qilin_imgui qilin_warnings)
    add_test(NAME dreamcast_menu_text_test COMMAND dreamcast_menu_text_test ${CMAKE_CURRENT_SOURCE_DIR}/dreamcast/src ${QILIN_MENU_PAGES})
    set_tests_properties(dreamcast_menu_text_test PROPERTIES TIMEOUT 60)

    # Its pages drawn in each language, as on a computer and as on a phone: no row wider than the window.
    if(NOT QILIN_IOS AND NOT ANDROID)
        foreach(kind "" _phone)
            set(test dreamcast_menu_layout${kind}_test)
            add_executable(${test} dreamcast/tests/menu_layout_test.cpp)
            target_link_libraries(${test} PRIVATE dreamcast_menu_${game} SDL3::SDL3-static qilin_warnings qilin_file_store)
            target_compile_definitions(${test} PRIVATE QILIN_VERSION="0.0.0")
            add_test(NAME ${test} COMMAND ${test})
            set_tests_properties(${test} PROPERTIES TIMEOUT 120)
        endforeach()
        target_compile_definitions(dreamcast_menu_layout_phone_test PRIVATE QILIN_MENU_HANDHELD=1)
    endif()

    # The controls drawn on the screen, and the menu under a finger.
    add_executable(dreamcast_touch_test dreamcast/tests/touch_test.cpp)
    target_include_directories(dreamcast_touch_test PRIVATE dreamcast/src recomp/runtime host/include)
    target_link_libraries(dreamcast_touch_test PRIVATE qilin_warnings)
    add_test(NAME dreamcast_touch_test COMMAND dreamcast_touch_test)

    # The saves' history (from Punch-Out's).
    add_executable(dreamcast_save_history_test dreamcast/tests/save_history_test.cpp dreamcast/src/save_history.cpp)
    target_include_directories(dreamcast_save_history_test PRIVATE dreamcast/src recomp/runtime)
    target_link_libraries(dreamcast_save_history_test PRIVATE qilin_warnings qilin_file_store Threads::Threads)
    add_test(NAME dreamcast_save_history_test COMMAND dreamcast_save_history_test)

    if(NOT QILIN_IOS)
        # Maple devices and their replies on the guest DMA bus.
        add_executable(dreamcast_maple_test dreamcast/tests/maple_test.cpp dreamcast/src/maple.cpp dreamcast/src/save_history.cpp
                       dreamcast/src/clock.cpp recomp/runtime/memory.cpp)
        target_include_directories(dreamcast_maple_test PRIVATE dreamcast/src recomp/runtime)
        target_link_libraries(dreamcast_maple_test PRIVATE qilin_warnings qilin_file_store Threads::Threads)
        add_test(NAME dreamcast_maple_test COMMAND dreamcast_maple_test)

        # The console's flash memory: its partitions, programming, erasing and its file.
        add_executable(dreamcast_flash_test dreamcast/tests/flash_test.cpp dreamcast/src/flash.cpp dreamcast/src/save_history.cpp
                       recomp/runtime/memory.cpp)
        target_include_directories(dreamcast_flash_test PRIVATE dreamcast/src recomp/runtime)
        target_link_libraries(dreamcast_flash_test PRIVATE qilin_warnings qilin_file_store Threads::Threads)
        add_test(NAME dreamcast_flash_test COMMAND dreamcast_flash_test)
    endif()

    # The tile accelerator, the PowerVR2's DMA, the texture decoder and the
    # renderer, without the game (the renderer's part skips where there's no
    # Vulkan 1.3 device; the test then exits 77).
    add_executable(dreamcast_render_test dreamcast/tests/render_test.cpp dreamcast/src/ta.cpp dreamcast/src/pvr.cpp dreamcast/src/texture.cpp
                   dreamcast/src/renderer.cpp dreamcast/src/hud.cpp recomp/runtime/memory.cpp)
    target_include_directories(dreamcast_render_test PRIVATE dreamcast/src recomp/runtime)
    target_link_libraries(dreamcast_render_test PRIVATE qilin_host_${game} qilin_file_store qilin_warnings)
    add_test(NAME dreamcast_render_test COMMAND dreamcast_render_test)
    set_tests_properties(dreamcast_render_test PROPERTIES SKIP_RETURN_CODE 77)
endfunction()
