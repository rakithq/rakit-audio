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
# On Windows, the program finds a shared SDL3 next to itself.
if(WIN32 AND TARGET SDL3::SDL3-shared)
    add_custom_command(TARGET tiny POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
            "$<TARGET_FILE_DIR:tiny>"
        VERBATIM)
endif()

# The --auto script with the dummy drivers of SDL3: it needs no audio device
# and no display. It fails on an error in a file or a failed call, and the
# test also fails on a warning about a sound file (a missing or broken WAV).
if(RAKIT_AUDIO_BUILD_TESTS)
    add_test(NAME tiny_auto COMMAND tiny --auto)
    set_tests_properties(tiny_auto PROPERTIES
        ENVIRONMENT "SDL_AUDIO_DRIVER=dummy;SDL_VIDEO_DRIVER=dummy"
        FAIL_REGULAR_EXPRESSION "sound file"
        TIMEOUT 60)
endif()
