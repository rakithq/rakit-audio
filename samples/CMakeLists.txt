# Sample programs. Each one runs with its files next to its program file.

if(RAKIT_AUDIO_BUILD_SAMPLES)
    # The tiny sample: plays sound events on key presses through the SDL3
    # backend adapter. samples/tiny/make_sounds.py makes its sounds.
    add_executable(tiny tiny/main.c)
    target_link_libraries(tiny PRIVATE
        rakit::audio rakit::audio_desktop rakit::audio_sdl3 SDL3::SDL3)
    # The static Rakit Audio libraries need the C++ standard library.
    set_target_properties(tiny PROPERTIES LINKER_LANGUAGE CXX)
    set(_tiny_sounds hum.wav beep.wav chord_major.wav chord_minor.wav)
    list(TRANSFORM _tiny_sounds PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/tiny/sounds/")
    add_custom_command(TARGET tiny POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/tiny/tiny.toml" "$<TARGET_FILE_DIR:tiny>"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:tiny>/sounds"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_tiny_sounds}
            "$<TARGET_FILE_DIR:tiny>/sounds"
        VERBATIM)
    rakit_audio_copy_sdl3_library(tiny)

    # The --auto script with the dummy drivers of SDL3: it needs no audio device
    # and no display. It fails on an error in a file, a file that it cannot read,
    # a warning about a sound file or a failed call.
    if(RAKIT_AUDIO_BUILD_TESTS)
        add_test(NAME tiny_auto COMMAND tiny --auto)
        set_tests_properties(tiny_auto PROPERTIES
            ENVIRONMENT "SDL_AUDIO_DRIVER=dummy;SDL_VIDEO_DRIVER=dummy"
            TIMEOUT 60)

        # A copy of the sample in broken_sound/, whose hum.wav is not a WAV file
        # (the copy of the sounds is written over it): its script must exit with
        # 1 and tell why.
        set(_broken "$<TARGET_FILE_DIR:tiny>/broken_sound")
        add_custom_command(TARGET tiny POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_broken}/sounds"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:tiny>"
                "${CMAKE_CURRENT_SOURCE_DIR}/tiny/tiny.toml" "${_broken}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_tiny_sounds} "${_broken}/sounds"
            COMMAND "${CMAKE_COMMAND}" -E copy
                "${CMAKE_CURRENT_SOURCE_DIR}/tiny/tiny.toml" "${_broken}/sounds/hum.wav"
            VERBATIM)
        rakit_audio_copy_sdl3_library(tiny DESTINATION "${_broken}")
        add_test(NAME tiny_auto_fails_on_a_broken_sound
            COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${_broken}/$<TARGET_FILE_NAME:tiny>"
                "-DEXPECTED=--auto failed: script finished, 1 errors or sound file warnings"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/check_auto_fails.cmake")
        set_tests_properties(tiny_auto_fails_on_a_broken_sound PROPERTIES
            ENVIRONMENT "SDL_AUDIO_DRIVER=dummy;SDL_VIDEO_DRIVER=dummy"
            TIMEOUT 60)
    endif()
endif()

# The sound test room (samples/room/README.md).
if(RAKIT_AUDIO_BUILD_ROOM)
    add_subdirectory(room)
endif()
