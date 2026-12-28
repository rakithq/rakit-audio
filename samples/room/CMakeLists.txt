# The sound test room: a tour of Rakit Audio with on-screen controls from
# Rakit UI 0.2.0. Only this sample uses Rakit UI; the library does not.
# README.md tells what the room shows and which control does what.

# Rakit UI and what it needs to build: HarfBuzz, FreeType, Wuffs and slangc.
# Rakit UI 0.2.0 builds its SDL3 GPU backend only with its samples option,
# and EXCLUDE_FROM_ALL builds only the targets that the room links, so its
# samples are not built.
include(FetchContent)
set(RAKIT_UI_BUILD_TESTS OFF)
set(RAKIT_UI_BUILD_SAMPLES ON)
FetchContent_Declare(rakit_ui
    URL https://github.com/rakithq/rakit-ui/archive/refs/tags/v0.2.0.tar.gz
    URL_HASH SHA256=b510c82952c8b2ba6ef5cf59d05e89f1b6c77f224bdd4d16587b0c9c993d95fc
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(rakit_ui)

add_executable(room main.c room.c music_tab.c files_tab.c)
target_link_libraries(room PRIVATE
    rakit::audio rakit::audio_desktop rakit::audio_sdl3
    rakit::ui rakit::ui_desktop rakit::ui_sdl3_gpu SDL3::SDL3)
# The static Rakit libraries need the C++ standard library.
set_target_properties(room PROPERTIES LINKER_LANGUAGE CXX)

# The files of the room go next to its program: the UI, the sound data, the
# sounds and their credits, and the fonts of Rakit UI (Noto Sans, SIL Open
# Font License 1.1).
set(_room_files room.html room.css events.toml mix.toml)
list(TRANSFORM _room_files PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(_room_sounds
    music.ogg
    stone_1.ogg stone_2.ogg stone_3.ogg stone_4.ogg stone_5.ogg stone_6.ogg
    grass_1.ogg grass_2.ogg grass_3.ogg grass_4.ogg grass_5.ogg grass_6.ogg
    drone.ogg
    dialog.wav
    ui_hover.ogg ui_move.ogg ui_press.ogg ui_tick.ogg ui_toggle.ogg
    calm_pads.ogg calm_melody.ogg
    battle_drums.ogg battle_bass.ogg battle_strings.ogg battle_lead.ogg
    victory.ogg metronome.ogg
    card_play.ogg card_good.ogg card_perfect.ogg card_miss.ogg
    CREDITS.txt)
list(TRANSFORM _room_sounds PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/sounds/")
set(_room_fonts NotoSans-Regular.ttf NotoSans-Bold.ttf OFL.txt)
list(TRANSFORM _room_fonts PREPEND "${rakit_ui_SOURCE_DIR}/tests/browser/fonts/")

# Copies the files of the room into the folder `destination`, at each build
# (also when the program does not change), with the target `name`. More
# commands can follow the copy.
function(room_copy_files name destination)
    add_custom_target(${name} ALL
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${destination}/sounds" "${destination}/fonts"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_room_files} "${destination}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_room_sounds} "${destination}/sounds"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_room_fonts} "${destination}/fonts"
        ${ARGN}
        VERBATIM)
    add_dependencies(room ${name})
endfunction()
room_copy_files(room_files "$<TARGET_FILE_DIR:room>")
rakit_audio_copy_sdl3_library(room)

# The tour of --auto with the dummy audio driver of SDL3: it needs no audio
# device, no display and no GPU. README.md has the list of what it checks.
if(RAKIT_AUDIO_BUILD_TESTS)
    add_test(NAME room_auto COMMAND room --auto)
    set_tests_properties(room_auto PROPERTIES
        ENVIRONMENT "SDL_AUDIO_DRIVER=dummy;SDL_VIDEO_DRIVER=dummy"
        TIMEOUT 60)

    # A copy of the room in broken_sound/, whose drone.ogg is not an Ogg file
    # (mix.toml is written over it): its tour must exit with 1 and tell why.
    set(_broken "$<TARGET_FILE_DIR:room>/broken_sound")
    room_copy_files(room_broken_files "${_broken}"
        COMMAND "${CMAKE_COMMAND}" -E copy
            "${CMAKE_CURRENT_SOURCE_DIR}/mix.toml" "${_broken}/sounds/drone.ogg")
    add_custom_command(TARGET room POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:room>" "${_broken}"
        VERBATIM)
    rakit_audio_copy_sdl3_library(room DESTINATION "${_broken}")
    add_test(NAME room_auto_fails_on_a_broken_sound
        COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${_broken}/$<TARGET_FILE_NAME:room>"
            "-DEXPECTED=--auto failed: 1 errors or warnings in files"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/../check_auto_fails.cmake")
    set_tests_properties(room_auto_fails_on_a_broken_sound PROPERTIES
        ENVIRONMENT "SDL_AUDIO_DRIVER=dummy;SDL_VIDEO_DRIVER=dummy"
        TIMEOUT 60)

    # The problems of the hot reload panel, with no audio device and no
    # window: room.c has no SDL code.
    add_executable(room_problems_test problems_test.c room.c music_tab.c files_tab.c)
    target_link_libraries(room_problems_test PRIVATE rakit::audio rakit::ui)
    set_target_properties(room_problems_test PROPERTIES LINKER_LANGUAGE CXX)
    add_test(NAME room_problems COMMAND room_problems_test)

    # The link from the UI sounds to the sound events, also with no audio
    # device and no window.
    add_executable(room_ui_sounds_test ui_sounds_test.c room.c music_tab.c files_tab.c)
    target_include_directories(room_ui_sounds_test PRIVATE "${PROJECT_SOURCE_DIR}/tests/support")
    target_link_libraries(room_ui_sounds_test PRIVATE rakit::audio rakit::ui)
    set_target_properties(room_ui_sounds_test PROPERTIES LINKER_LANGUAGE CXX)
    add_test(NAME room_ui_sounds COMMAND room_ui_sounds_test)

    # The Music tab with the real event and sound files of the room, also with no audio device
    # and no window: the test renders the sound and moves the clock itself.
    add_executable(room_music_tab_test music_tab_test.c room.c music_tab.c files_tab.c)
    target_include_directories(room_music_tab_test PRIVATE "${PROJECT_SOURCE_DIR}/tests/support")
    target_link_libraries(room_music_tab_test PRIVATE
        rakit::audio rakit::audio_desktop rakit::ui)
    # fopen is standard C; MSVC wants fopen_s, which is not.
    target_compile_definitions(room_music_tab_test PRIVATE
        $<$<C_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>)
    set_target_properties(room_music_tab_test PROPERTIES LINKER_LANGUAGE CXX)
    add_test(NAME room_music_tab COMMAND room_music_tab_test "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
