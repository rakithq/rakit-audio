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
    add_test(NAME rakit_check_family_files_test
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_family_files.sh ${PROJECT_SOURCE_DIR})
    # The code of docs/plugins.md is the code of the example plug-ins that
    # the C API tests compile.
    add_test(NAME rakit_docs_examples_test
        COMMAND sh ${PROJECT_SOURCE_DIR}/scripts/check-doc-examples.sh docs/plugins.md
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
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
rakit_add_test(rakit_audio_capi_tests
    SOURCES
        capi/adpcm_tests.cpp
        capi/context_tests.cpp
        capi/decoder_plugin_tests.cpp
        capi/effect_plugin_tests.cpp
        capi/plugin_golden_tests.cpp
        plugins/bit_crusher.c
        plugins/raw_pcm.c
        capi/event_tests.cpp
        capi/instance_tests.cpp
        capi/load_mode_tests.cpp
        capi/marker_tests.cpp
        capi/mix_effects_tests.cpp
        capi/mix_source_tests.cpp
        capi/mix_tests.cpp
        capi/param_tests.cpp
        capi/spatial_tests.cpp
        capi/reload_event_tests.cpp
        capi/reload_mix_tests.cpp
        capi/reload_sound_tests.cpp
        capi/render_tests.cpp
        capi/snapshot_tests.cpp
        capi/source_rules_tests.cpp
        capi/stream_tests.cpp
        capi/variant_tests.cpp
        capi/version_tests.cpp
        capi/virtual_voice_tests.cpp
    LIBRARIES rakit::audio rakit_audio_test_host rakit_audio_golden_wav rakit_test_new_counter
    SHARDS 8)
target_compile_definitions(rakit_audio_capi_tests PRIVATE
    RAKIT_AUDIO_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden")
# There is no debug interface yet: the stream tests read the underrun count
# of the core through src/capi/capi.hpp.
target_include_directories(rakit_audio_capi_tests PRIVATE ${PROJECT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/plugins)

# The stress test of the two thread roles. CI runs it with ThreadSanitizer
# too (the ci-tsan preset builds and runs only this test).
rakit_add_test(rakit_audio_thread_tests
    SOURCES capi/thread_tests.cpp
    LIBRARIES rakit::audio rakit_audio_test_host rakit_audio_golden_wav Threads::Threads)
# The stress test needs the processor for its threads, so no other test runs
# with it.
set_tests_properties(rakit_audio_thread_tests PROPERTIES RUN_SERIAL ON)
target_compile_definitions(rakit_audio_thread_tests PRIVATE
    RAKIT_AUDIO_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden")
target_include_directories(rakit_audio_thread_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)

# The desktop helpers, with real files.
rakit_add_test(rakit_audio_desktop_tests
    SOURCES
        desktop/files_tests.cpp
        desktop/watch_tests.cpp
        desktop/wav_writer_tests.cpp
    LIBRARIES rakit::audio_desktop rakit_audio_test_host rakit_audio_golden_wav)
target_compile_definitions(rakit_audio_desktop_tests PRIVATE
    RAKIT_AUDIO_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden")

# A C program that uses the C API. It checks that the headers are valid C11
# and that a C host can link the libraries.
add_executable(rakit_audio_c_host capi/c_host.c)
target_link_libraries(rakit_audio_c_host PRIVATE rakit::audio rakit::audio_desktop)
target_include_directories(rakit_audio_c_host PRIVATE support)
set_target_properties(rakit_audio_c_host PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME rakit_audio_c_host COMMAND rakit_audio_c_host)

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
endif()

# Module seams: the TOML parser, the event reader, the decoders and the
# resampler.
rakit_add_test(rakit_audio_module_tests
    SOURCES
        codec/adpcm_tests.cpp
        codec/vorbis_tests.cpp
        codec/wav_marker_tests.cpp
        codec/wav_tests.cpp
        core/effects_tests.cpp
        core/panner_tests.cpp
        core/resampler_tests.cpp
        core/reverb_tests.cpp
        data/event_reader_tests.cpp
        data/mix_reader_tests.cpp
        data/toml_tests.cpp
    LIBRARIES rakit_audio_core rakit_audio_test_host rakit_audio_golden_wav
    SHARDS 8)
# Sanitizers and debug builds make stack frames much larger, so a test of
# stack use needs to know.
target_compile_definitions(rakit_audio_module_tests PRIVATE
    RAKIT_AUDIO_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
    RAKIT_TEST_SANITIZED=$<IF:$<OR:$<BOOL:${RAKIT_SANITIZE}>,$<CONFIG:Debug>>,1,0>)

# The fuzz test of the decoders: broken files from the fixtures, with a fixed
# seed (docs/adr/0008-stb-vorbis-for-ogg-vorbis.md).
add_library(rakit_audio_sound_fuzz STATIC fuzz/sound_fuzz.cpp)
target_include_directories(rakit_audio_sound_fuzz PUBLIC fuzz)
target_link_libraries(rakit_audio_sound_fuzz PUBLIC rakit_audio_core rakit_audio_test_host)
rakit_add_test(rakit_audio_fuzz_tests
    SOURCES fuzz/fuzz_tests.cpp
    LIBRARIES rakit_audio_sound_fuzz rakit_audio_golden_wav)
target_compile_definitions(rakit_audio_fuzz_tests PRIVATE
    RAKIT_AUDIO_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
    RAKIT_TEST_SANITIZED=$<IF:$<OR:$<BOOL:${RAKIT_SANITIZE}>,$<CONFIG:Debug>>,1,0>)

# The libFuzzer program of the same check (RAKIT_AUDIO_BUILD_FUZZER).
if(RAKIT_AUDIO_BUILD_FUZZER)
    add_executable(rakit_audio_fuzzer fuzz/libfuzzer_main.cpp)
    target_link_libraries(rakit_audio_fuzzer PRIVATE rakit_audio_sound_fuzz)
    target_compile_options(rakit_audio_fuzzer PRIVATE -fsanitize=fuzzer)
    target_link_options(rakit_audio_fuzzer PRIVATE -fsanitize=fuzzer)
endif()
