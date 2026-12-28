add_library(rakit_test_runner STATIC support/rakit_test_main.cpp)
target_include_directories(rakit_test_runner PUBLIC support)

# Self-test of the test runner.
add_executable(rakit_test_runner_cases runner/runner_cases.cpp)
target_link_libraries(rakit_test_runner_cases PRIVATE rakit_test_runner)
add_executable(rakit_test_runner_no_cases runner/no_cases.cpp)
target_link_libraries(rakit_test_runner_no_cases PRIVATE rakit_test_runner)
add_test(NAME rakit_test_runner_self_test
    COMMAND ${CMAKE_COMMAND}
        -DCASES=$<TARGET_FILE:rakit_test_runner_cases>
        -DNO_CASES=$<TARGET_FILE:rakit_test_runner_no_cases>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/runner/check_runner.cmake)

# Shared test code (docs/adr/0004-family-files-copied-into-each-library.md):
# the golden file compare and the counter of the global operator new. A test
# program that links the counter counts all its calls to operator new.
add_library(rakit_test_golden STATIC support/golden.cpp)
target_include_directories(rakit_test_golden PUBLIC support)
# The golden compare uses the standard C file functions, which MSVC marks as
# deprecated.
target_compile_definitions(rakit_test_golden PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>)
add_library(rakit_test_new_counter STATIC support/global_new_counter.cpp)
target_include_directories(rakit_test_new_counter PUBLIC support)

# Self-test of the shared test code.
rakit_add_test(rakit_test_support_self_test
    SOURCES runner/support_cases.cpp
    LIBRARIES rakit_test_golden rakit_test_new_counter)
target_compile_definitions(rakit_test_support_self_test PRIVATE
    RAKIT_TEST_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/runner/golden"
    $<$<CXX_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>)

# Tests of the check scripts, with fake tools. They need a POSIX shell.
if(NOT WIN32)
    add_test(NAME rakit_check_scripts_test
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_scripts.sh ${PROJECT_SOURCE_DIR})
    add_test(NAME rakit_check_install_packages_test
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_install_packages.sh
            ${PROJECT_SOURCE_DIR})
    add_test(NAME rakit_check_family_files_test
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_family_files.sh ${PROJECT_SOURCE_DIR})
    add_test(NAME rakit_check_build_options_test
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_build_options.sh ${PROJECT_SOURCE_DIR})
    add_test(NAME rakit_check_desktop_includes_test
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_desktop_includes.sh
            ${PROJECT_SOURCE_DIR})
    # No core file of this library includes a desktop header
    # (docs/adr/0021-desktop-helpers-as-family-files.md).
    add_test(NAME rakit_check_desktop_includes
        COMMAND sh ${PROJECT_SOURCE_DIR}/scripts/check-desktop-includes.sh
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
    # The build options of this library are in all the places that they must
    # be in, and no public header reads them (docs/c-api-rules.md, section 10).
    add_test(NAME rakit_check_build_options
        COMMAND sh ${PROJECT_SOURCE_DIR}/scripts/check-build-options.sh
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
    # The --options mode of the ABI check, with fake tools. It needs git.
    find_package(Git)
    if(Git_FOUND)
        add_test(NAME rakit_check_abi_check_test
            COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_abi_check.sh ${PROJECT_SOURCE_DIR})
    endif()
    # The code of the docs pages is the code of the example programs, the
    # example plug-ins and the example files that the tests compile, run and
    # load, and the pages name each C function and each key of the files.
    file(GLOB _doc_pages RELATIVE ${PROJECT_SOURCE_DIR} CONFIGURE_DEPENDS
        ${PROJECT_SOURCE_DIR}/docs/*.md)
    add_test(NAME rakit_docs_examples_test
        COMMAND sh ${PROJECT_SOURCE_DIR}/scripts/check-doc-examples.sh ${_doc_pages}
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
    add_test(NAME rakit_docs_coverage_test
        COMMAND sh ${PROJECT_SOURCE_DIR}/scripts/check-doc-coverage.sh
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
    add_test(NAME rakit_check_doc_scripts_test
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_doc_scripts.sh ${PROJECT_SOURCE_DIR})
endif()

# Test of the changelog script, in a new git repository. It needs a POSIX
# shell and git.
find_package(Git)
if(Git_FOUND AND NOT WIN32)
    add_test(NAME rakit_check_changelog_test
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_changelog.sh ${PROJECT_SOURCE_DIR})
endif()

# Tests of the ABI struct check, with small ABI files. They need Python 3.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND AND NOT WIN32)
    add_test(NAME rakit_check_abi_structs_test
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_abi_structs.sh ${PROJECT_SOURCE_DIR})
endif()

# Test of the benchmark comparison, with fake benchmark programs. It needs
# Python 3.
if(Python3_FOUND AND NOT WIN32)
    add_test(NAME rakit_check_compare_benchmarks_test
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_compare_benchmarks.sh
            ${PROJECT_SOURCE_DIR})
endif()

# The library gets no memory from the heap (docs/c-api-rules.md, rule 7.2),
# and a self-test shows that the check finds heap calls.
rakit_add_heap_check(rakit_audio_heap_check TARGETS rakit_audio rakit_audio_core)
add_library(rakit_heap_check_fixture OBJECT support/heap_check_fixture.cpp)
rakit_add_heap_check(rakit_heap_check_self_test TARGETS rakit_heap_check_fixture
    EXPECT_HEAP_CALLS)

# A build without the MP3 decoder has no code of it. In the other builds, the
# same check must find the code.
if(RAKIT_AUDIO_MP3)
    set(_mp3_symbols EXPECT_SYMBOLS)
else()
    set(_mp3_symbols "")
endif()
rakit_add_symbol_check(rakit_audio_mp3_symbol_check
    TARGETS rakit_audio rakit_audio_core
    REGEX "mp3dec_|L3_|audio_mp3_"
    ${_mp3_symbols})

# Headless test host: the host side of the C API (counting allocator, files
# from memory, diagnostics recorder).
find_package(Threads REQUIRED)
add_library(rakit_audio_test_host STATIC support/test_host.cpp)
target_include_directories(rakit_audio_test_host PUBLIC support)
target_link_libraries(rakit_audio_test_host PUBLIC rakit::audio Threads::Threads)

# The golden WAV compare: test support of this library only, with its own
# tests.
add_library(rakit_audio_golden_wav STATIC support/golden_wav.cpp)
target_include_directories(rakit_audio_golden_wav PUBLIC support)
rakit_add_test(rakit_audio_support_tests
    SOURCES support_tests/golden_wav_tests.cpp
    LIBRARIES rakit_audio_golden_wav)
target_compile_definitions(rakit_audio_support_tests PRIVATE
    RAKIT_AUDIO_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden")

# Main seam: the public C API, used the way a host uses it.
# A build with RAKIT_AUDIO_VORBIS=OFF has no Ogg Vorbis decoder, so it
# leaves out the test files with Ogg Vorbis cases, and tests the build
# without the decoder (capi/no_vorbis_tests.cpp).
set(_capi_vorbis_sources capi/no_vorbis_tests.cpp)
if(RAKIT_AUDIO_VORBIS)
    set(_capi_vorbis_sources
        capi/adpcm_tests.cpp
        capi/debug_tests.cpp
        capi/file_play_vorbis_tests.cpp
        capi/load_mode_tests.cpp
        capi/mix_source_tests.cpp
        capi/music_vorbis_tests.cpp
        capi/reload_sound_tests.cpp
        capi/source_rules_tests.cpp
        capi/stream_tests.cpp
        capi/virtual_voice_tests.cpp
        capi/vorbis_range_tests.cpp)
endif()
# The same for a build with RAKIT_AUDIO_MP3=OFF.
set(_capi_mp3_sources capi/no_mp3_tests.cpp)
if(RAKIT_AUDIO_MP3)
    set(_capi_mp3_sources
        capi/file_play_mp3_tests.cpp
        capi/mp3_damage_tests.cpp
        capi/mp3_stream_tests.cpp
        capi/mp3_tests.cpp)
endif()
rakit_add_test(rakit_audio_capi_tests
    SOURCES
        capi/build_options_tests.cpp
        capi/context_tests.cpp
        capi/decoder_plugin_tests.cpp
        capi/effect_plugin_tests.cpp
        capi/plugin_golden_tests.cpp
        plugins/bit_crusher.c
        plugins/raw_pcm.c
        capi/event_tests.cpp
        capi/file_play_tests.cpp
        capi/instance_tests.cpp
        capi/length_tests.cpp
        capi/loop_ending_tests.cpp
        capi/stream_ending_tests.cpp
        capi/loop_point_tests.cpp
        capi/marker_range_tests.cpp
        capi/marker_tests.cpp
        capi/mix_effects_tests.cpp
        capi/mix_tests.cpp
        capi/mono_tests.cpp
        capi/music_accent_tests.cpp
        capi/music_beat_tests.cpp
        capi/music_change_tests.cpp
        capi/music_next_tests.cpp
        capi/music_param_tests.cpp
        capi/music_play_tests.cpp
        capi/music_reload_tests.cpp
        capi/music_share_tests.cpp
        capi/music_tests.cpp
        capi/music_wish_tests.cpp
        capi/param_tests.cpp
        capi/playback_control_tests.cpp
        capi/spatial_tests.cpp
        capi/reload_event_tests.cpp
        capi/reload_mix_tests.cpp
        capi/render_tests.cpp
        capi/snapshot_tests.cpp
        capi/start_position_tests.cpp
        capi/stream_range_tests.cpp
        capi/variant_tests.cpp
        capi/version_tests.cpp
        ${_capi_vorbis_sources}
        ${_capi_mp3_sources}
    LIBRARIES rakit::audio rakit_audio_test_host rakit_audio_golden_wav rakit_test_new_counter
    SHARDS 8)
# The bits that rkau_get_build_options() must give for the CMake options of
# this build.
set(_build_options 0U)
if(RAKIT_AUDIO_VORBIS)
    string(APPEND _build_options "|RKAU_BUILD_OPTION_VORBIS")
endif()
if(RAKIT_AUDIO_MP3)
    string(APPEND _build_options "|RKAU_BUILD_OPTION_MP3")
endif()
target_compile_definitions(rakit_audio_capi_tests PRIVATE
    RAKIT_AUDIO_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
    "RAKIT_TEST_BUILD_OPTIONS=(${_build_options})")
target_include_directories(rakit_audio_capi_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/plugins)

# The stress test of the two thread roles, and of the read thread of the
# desktop streams. CI runs it with ThreadSanitizer too (the ci-tsan preset
# builds and runs only this test). It plays Ogg Vorbis sounds, so a build
# without the decoder leaves it out.
if(RAKIT_AUDIO_VORBIS)
    rakit_add_test(rakit_audio_thread_tests
        SOURCES capi/thread_tests.cpp desktop/streams_stress_tests.cpp
        LIBRARIES rakit::audio rakit::audio_desktop rakit_audio_test_host rakit_audio_golden_wav
            Threads::Threads)
    # The stress test needs the processor for its threads, so no other test
    # runs with it.
    set_tests_properties(rakit_audio_thread_tests PROPERTIES RUN_SERIAL ON)
    target_compile_definitions(rakit_audio_thread_tests PRIVATE
        RAKIT_AUDIO_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden")
endif()

# The desktop helpers, with real files.
rakit_add_test(rakit_audio_desktop_tests
    SOURCES
        desktop/clock_tests.cpp
        desktop/file_system_tests.cpp
        desktop/files_tests.cpp
        desktop/read_thread_tests.cpp
        desktop/streams_tests.cpp
        desktop/watch_list_tests.cpp
        desktop/watch_tests.cpp
        desktop/wav_writer_tests.cpp
    LIBRARIES rakit::audio_desktop rakit_audio_test_host rakit_audio_golden_wav)
target_compile_definitions(rakit_audio_desktop_tests PRIVATE
    RAKIT_AUDIO_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden")
# The tests of the desktop family files use the code in src/desktop/.
target_include_directories(rakit_audio_desktop_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)

# A C program that uses the C API. It checks that the headers are valid C11
# and that a C host can link the libraries.
add_executable(rakit_audio_c_host capi/c_host.c)
target_link_libraries(rakit_audio_c_host PRIVATE rakit::audio rakit::audio_desktop)
target_include_directories(rakit_audio_c_host PRIVATE support)
set_target_properties(rakit_audio_c_host PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME rakit_audio_c_host COMMAND rakit_audio_c_host)

# The example programs of the user docs, with the files of docs/data
# (docs/data/make_sounds.py makes the sounds). Each one must exit with 0:
# a failed call or a warning about a file fails it.
foreach(_example guide streamed_music voice_languages)
    add_executable(rakit_audio_docs_${_example} docs/${_example}.c)
    target_link_libraries(rakit_audio_docs_${_example} PRIVATE rakit::audio rakit::audio_desktop)
    set_target_properties(rakit_audio_docs_${_example} PROPERTIES LINKER_LANGUAGE CXX)
    # The examples use the standard C file functions, which MSVC marks as
    # deprecated.
    target_compile_definitions(rakit_audio_docs_${_example} PRIVATE
        $<$<C_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>)
endforeach()
add_test(NAME rakit_audio_docs_guide
    COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:rakit_audio_docs_guide>
        "-DARGUMENTS=${CMAKE_CURRENT_SOURCE_DIR}/docs/data;guide.wav"
        "-DEXPECTED=subtitle: hello;subtitle: there;the car is stopping"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/docs/check_output.cmake
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
add_test(NAME rakit_audio_docs_streamed_music
    COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:rakit_audio_docs_streamed_music>
        "-DARGUMENTS=${CMAKE_CURRENT_SOURCE_DIR}/docs/data"
        "-DEXPECTED=the music plays"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/docs/check_output.cmake)
add_test(NAME rakit_audio_docs_voice_languages
    COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:rakit_audio_docs_voice_languages>
        "-DARGUMENTS=${CMAKE_CURRENT_SOURCE_DIR}/docs/data"
        "-DEXPECTED=load voice/en/hello.wav;load voice/en/bye.wav;load voice/de/hello.wav;load voice/de/bye.wav;no file voice/fr/hello.wav;load voice/fr/bye.wav;hello keeps the old language"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/docs/check_output.cmake)

# The SDL3 backend adapter, with the dummy audio driver of SDL3, so that no
# audio device is needed. A C program, as the adapter is a host of the C API.
if(TARGET rakit_audio_sdl3)
    # The test compiles the format choice of the adapter too, to test it with
    # device formats that the dummy driver does not have.
    add_executable(rakit_audio_sdl3_tests sdl3/device_tests.c ${PROJECT_SOURCE_DIR}/src/sdl3/format.c)
    target_include_directories(rakit_audio_sdl3_tests PRIVATE support ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(rakit_audio_sdl3_tests PRIVATE rakit::audio_sdl3 SDL3::SDL3)
    set_target_properties(rakit_audio_sdl3_tests PROPERTIES LINKER_LANGUAGE CXX)
    rakit_audio_copy_sdl3_library(rakit_audio_sdl3_tests)
    add_test(NAME rakit_audio_sdl3_tests COMMAND rakit_audio_sdl3_tests)
    set_tests_properties(rakit_audio_sdl3_tests PROPERTIES TIMEOUT 120)

    # The program of docs/getting-started.md, with the dummy audio driver.
    add_executable(rakit_audio_docs_first_sound docs/first_sound.c)
    target_link_libraries(rakit_audio_docs_first_sound PRIVATE
        rakit::audio rakit::audio_desktop rakit::audio_sdl3 SDL3::SDL3)
    set_target_properties(rakit_audio_docs_first_sound PROPERTIES LINKER_LANGUAGE CXX)
    rakit_audio_copy_sdl3_library(rakit_audio_docs_first_sound)
    add_test(NAME rakit_audio_docs_first_sound
        COMMAND rakit_audio_docs_first_sound ${CMAKE_CURRENT_SOURCE_DIR}/docs/data)
    set_tests_properties(rakit_audio_docs_first_sound PROPERTIES
        ENVIRONMENT "SDL_AUDIO_DRIVER=dummy" TIMEOUT 60)
endif()

# Module seams: the TOML parser, the event reader, the decoders and the
# resampler, the debug data.
set(_module_vorbis_sources)
if(RAKIT_AUDIO_VORBIS)
    set(_module_vorbis_sources codec/mdct_tests.cpp codec/vorbis_tests.cpp)
endif()
rakit_add_test(rakit_audio_module_tests
    SOURCES
        codec/adpcm_tests.cpp
        ${_module_vorbis_sources}
        codec/file_loop_tests.cpp
        codec/wav_marker_tests.cpp
        codec/wav_tests.cpp
        core/beat_clock_tests.cpp
        core/debug_data_tests.cpp
        core/effects_tests.cpp
        core/mix_loops_tests.cpp
        core/music_timeline_tests.cpp
        core/panner_tests.cpp
        core/loop_points_tests.cpp
        core/resampler_tests.cpp
        core/reverb_tests.cpp
        data/event_reader_tests.cpp
        data/mix_reader_tests.cpp
        data/music_reader_tests.cpp
        data/toml_tests.cpp
    LIBRARIES rakit_audio_core rakit_audio_test_host rakit_audio_golden_wav
    SHARDS 8)
# Sanitizers and debug builds make stack frames much larger, so a test of
# stack use needs to know.
target_compile_definitions(rakit_audio_module_tests PRIVATE
    RAKIT_AUDIO_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
    RAKIT_TEST_SANITIZED=$<IF:$<OR:$<BOOL:${RAKIT_SANITIZE}>,$<CONFIG:Debug>>,1,0>)

# The fuzz test of the decoders: broken files from the fixtures, with a fixed
# seed (docs/adr/0008-stb-vorbis-for-ogg-vorbis.md). Its fixtures are Ogg
# Vorbis and MP3 files too, so a build without one of the decoders leaves it
# out.
if(RAKIT_AUDIO_VORBIS AND RAKIT_AUDIO_MP3)
    add_library(rakit_audio_sound_fuzz STATIC fuzz/sound_fuzz.cpp)
    target_include_directories(rakit_audio_sound_fuzz PUBLIC fuzz)
    target_link_libraries(rakit_audio_sound_fuzz PUBLIC rakit_audio_core rakit_audio_test_host)
    rakit_add_test(rakit_audio_fuzz_tests
        SOURCES fuzz/fuzz_tests.cpp
        LIBRARIES rakit_audio_sound_fuzz rakit_audio_golden_wav
        SHARDS 8)
    target_compile_definitions(rakit_audio_fuzz_tests PRIVATE
        RAKIT_AUDIO_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
        RAKIT_TEST_SANITIZED=$<IF:$<OR:$<BOOL:${RAKIT_SANITIZE}>,$<CONFIG:Debug>>,1,0>)
endif()

# The libFuzzer program of the same check (RAKIT_AUDIO_BUILD_FUZZER).
if(RAKIT_AUDIO_BUILD_FUZZER)
    add_executable(rakit_audio_fuzzer fuzz/libfuzzer_main.cpp)
    target_link_libraries(rakit_audio_fuzzer PRIVATE rakit_audio_sound_fuzz)
    target_compile_options(rakit_audio_fuzzer PRIVATE -fsanitize=fuzzer)
    target_link_options(rakit_audio_fuzzer PRIVATE -fsanitize=fuzzer)
endif()

# The library built as another build system builds it, with a user config
# file and none of the CMake files of the library (docs/c-api-rules.md,
# section 10).
#   rakit_audio_foreign_build        builds the library without Ogg Vorbis,
#                                    MP3 and SIMD from
#                                    tests/foreign_build/user_config.h,
#                                    and checks rkau_get_build_options()
#   rakit_audio_user_config_read     a user config file with #error stops the
#                                    build: the library reads the file
# and for each option:
#   rakit_audio_*_option_conflict    a value from CMake and from the user
#                                    config file stops the build
#   rakit_audio_*_option_bad_value   an unknown value stops the build
set(_foreign_source "${CMAKE_CURRENT_SOURCE_DIR}/foreign_build")
set(_foreign_options
    -DCMAKE_BUILD_TYPE=Debug
    "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
    "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
    "-DCMAKE_C_COMPILER_LAUNCHER=${CMAKE_C_COMPILER_LAUNCHER}"
    "-DCMAKE_CXX_COMPILER_LAUNCHER=${CMAKE_CXX_COMPILER_LAUNCHER}"
    "-DRAKIT_SOURCE_DIR=${PROJECT_SOURCE_DIR}")
add_test(NAME rakit_audio_foreign_build
    COMMAND ${CMAKE_CTEST_COMMAND}
        --build-and-test "${_foreign_source}" "${CMAKE_CURRENT_BINARY_DIR}/foreign_build"
        --build-generator "${CMAKE_GENERATOR}"
        --build-options ${_foreign_options}
            "-DRAKIT_USER_CONFIG=${_foreign_source}/user_config.h"
            -DRAKIT_EXPECTED_BUILD_OPTIONS=0U
        --test-command ${CMAKE_CTEST_COMMAND} --output-on-failure)
# The other tests compile only the file of the build options.
function(_rakit_audio_build_option_test name config message)
    add_test(NAME ${name}
        COMMAND ${CMAKE_CTEST_COMMAND}
            --build-and-test "${_foreign_source}" "${CMAKE_CURRENT_BINARY_DIR}/${name}"
            --build-generator "${CMAKE_GENERATOR}"
            --build-options ${_foreign_options} -DRAKIT_CHECK_ONLY=ON
                "-DRAKIT_USER_CONFIG=${_foreign_source}/${config}" ${ARGN})
    set_tests_properties(${name} PROPERTIES PASS_REGULAR_EXPRESSION "${message}")
endfunction()
_rakit_audio_build_option_test(rakit_audio_user_config_read user_config_error.h
    "rakit test: the library reads the user config file")
_rakit_audio_build_option_test(rakit_audio_vorbis_option_conflict user_config.h
    "RKAU_VORBIS: set the CMake option RAKIT_AUDIO_VORBIS"
    "-DRAKIT_EXTRA_DEFINES=RKAU_CMAKE_VORBIS=1")
_rakit_audio_build_option_test(rakit_audio_vorbis_option_bad_value user_config_bad_vorbis.h
    "RKAU_VORBIS must be 0 or 1")
_rakit_audio_build_option_test(rakit_audio_mp3_option_conflict user_config.h
    "RKAU_MP3: set the CMake option RAKIT_AUDIO_MP3"
    "-DRAKIT_EXTRA_DEFINES=RKAU_CMAKE_MP3=1")
_rakit_audio_build_option_test(rakit_audio_mp3_option_bad_value user_config_bad_mp3.h
    "RKAU_MP3 must be 0 or 1")
_rakit_audio_build_option_test(rakit_audio_simd_option_conflict user_config.h
    "RKAU_SIMD: set the CMake option RAKIT_AUDIO_SIMD"
    "-DRAKIT_EXTRA_DEFINES=RKAU_CMAKE_SIMD=1")
_rakit_audio_build_option_test(rakit_audio_simd_option_bad_value user_config_bad_simd.h
    "RKAU_SIMD must be 0 or 1")
