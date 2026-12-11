# Sample programs. Each one runs with its files next to its program file.

# The tiny sample: plays sound events on key presses through the SDL3 backend
# adapter. samples/tiny/make_sounds.py makes its sounds.
add_executable(tiny tiny/main.c)
target_link_libraries(tiny PRIVATE rakit::audio rakit::audio_desktop rakit::audio_sdl3 SDL3::SDL3)
# The static Rakit Audio libraries need the C++ standard library.
set_target_properties(tiny PROPERTIES LINKER_LANGUAGE CXX)
add_custom_command(TARGET tiny POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/tiny/tiny.toml" "$<TARGET_FILE_DIR:tiny>"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:tiny>/sounds"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/tiny/sounds/hum.wav"
        "${CMAKE_CURRENT_SOURCE_DIR}/tiny/sounds/beep.wav"
        "${CMAKE_CURRENT_SOURCE_DIR}/tiny/sounds/chord_major.wav"
        "${CMAKE_CURRENT_SOURCE_DIR}/tiny/sounds/chord_minor.wav"
        "$<TARGET_FILE_DIR:tiny>/sounds"
    VERBATIM)
rakit_audio_copy_sdl3_library(tiny)

# The --auto script with the dummy drivers of SDL3: it needs no audio device
# and no display. It fails on an error in a file, a file that it cannot read,
# a warning about a sound file or a failed call.
if(RAKIT_AUDIO_BUILD_TESTS)
    # A copy of the sample in broken_sound/, whose hum.wav is not a WAV file:
    # its script must fail and tell why.
    set(_broken "$<TARGET_FILE_DIR:tiny>/broken_sound")
    add_custom_command(TARGET tiny POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_broken}/sounds"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:tiny>"
            "${CMAKE_CURRENT_SOURCE_DIR}/tiny/tiny.toml" "${_broken}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/tiny/sounds/beep.wav"
            "${CMAKE_CURRENT_SOURCE_DIR}/tiny/sounds/chord_major.wav"
            "${CMAKE_CURRENT_SOURCE_DIR}/tiny/sounds/chord_minor.wav" "${_broken}/sounds"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/tiny/tiny.toml" "${_broken}/sounds/hum.wav"
        VERBATIM)
    if(WIN32 AND TARGET SDL3::SDL3-shared)
        add_custom_command(TARGET tiny POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:SDL3::SDL3-shared>" "${_broken}"
            VERBATIM)
    endif()
    add_test(NAME tiny_auto_fails_on_a_broken_sound
        COMMAND "${_broken}/$<TARGET_FILE_NAME:tiny>" --auto)
    set_tests_properties(tiny_auto_fails_on_a_broken_sound PROPERTIES
        ENVIRONMENT "SDL_AUDIO_DRIVER=dummy;SDL_VIDEO_DRIVER=dummy"
        PASS_REGULAR_EXPRESSION "--auto failed: script finished, 1 errors or sound file warnings"
        TIMEOUT 60)

    add_test(NAME tiny_auto COMMAND tiny --auto)
    set_tests_properties(tiny_auto PROPERTIES
        ENVIRONMENT "SDL_AUDIO_DRIVER=dummy;SDL_VIDEO_DRIVER=dummy"
        TIMEOUT 60)
endif()
