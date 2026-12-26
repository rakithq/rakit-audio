cmake_minimum_required(VERSION 3.28)

# The public header holds the version number.
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/include/rakit_audio.h" _version_lines
    REGEX "^#define RKAU_VERSION_(MAJOR|MINOR|PATCH) +[0-9]+")
foreach(_line IN LISTS _version_lines)
    if(_line MATCHES "^#define RKAU_VERSION_(MAJOR|MINOR|PATCH) +([0-9]+)")
        set(_version_${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
    endif()
endforeach()

project(rakit_audio
    VERSION ${_version_MAJOR}.${_version_MINOR}.${_version_PATCH}
    DESCRIPTION "Rakit Audio"
    LANGUAGES C CXX)

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(RakitBuild)

option(RAKIT_AUDIO_BUILD_TESTS "Build the tests of Rakit Audio" ${PROJECT_IS_TOP_LEVEL})
option(RAKIT_AUDIO_BUILD_BENCHMARKS "Build the benchmarks of the C API (for development only)" OFF)
option(RAKIT_AUDIO_BUILD_SDL3 "Build the SDL3 backend adapter (needs SDL3 3.2 or later)" OFF)
option(RAKIT_AUDIO_BUILD_SAMPLES
    "Build the sample programs (needs SDL3 3.2 or later; builds the SDL3 backend adapter too)" OFF)
option(RAKIT_AUDIO_BUILD_ROOM
    "Build the sound test room sample (needs SDL3 3.2 or later; downloads Rakit UI 0.2.0, HarfBuzz, FreeType, Wuffs and slangc)"
    OFF)
option(RAKIT_AUDIO_BUILD_FUZZER "Build the libFuzzer program of the decoders (Clang only)" OFF)
# The build options of the library (src/rkau_build_options.h). CMake gives each
# one to the compiler as RKAU_CMAKE_<NAME>.
option(RAKIT_AUDIO_VORBIS "Build the Ogg Vorbis decoder (stb_vorbis)" ON)
option(RAKIT_AUDIO_MP3 "Build the MP3 decoder (minimp3)" ON)
option(RAKIT_AUDIO_SIMD "Build the mixer loops with SIMD instructions too" ON)
set(RAKIT_AUDIO_BUILD_OPTIONS
    RKAU_CMAKE_VORBIS=$<BOOL:${RAKIT_AUDIO_VORBIS}>
    RKAU_CMAKE_MP3=$<BOOL:${RAKIT_AUDIO_MP3}>
    RKAU_CMAKE_SIMD=$<BOOL:${RAKIT_AUDIO_SIMD}>)
# The sound test room plays Ogg Vorbis files, and the fuzzer starts from Ogg
# Vorbis and MP3 files.
if(NOT RAKIT_AUDIO_VORBIS AND (RAKIT_AUDIO_BUILD_ROOM OR RAKIT_AUDIO_BUILD_FUZZER))
    message(FATAL_ERROR "RAKIT_AUDIO_BUILD_ROOM and RAKIT_AUDIO_BUILD_FUZZER need the Ogg Vorbis "
        "decoder: set RAKIT_AUDIO_VORBIS to ON")
endif()
if(NOT RAKIT_AUDIO_MP3 AND RAKIT_AUDIO_BUILD_FUZZER)
    message(FATAL_ERROR
        "RAKIT_AUDIO_BUILD_FUZZER needs the MP3 decoder: set RAKIT_AUDIO_MP3 to ON")
endif()
if(RAKIT_AUDIO_BUILD_FUZZER)
    # Coverage marks in all code, so that libFuzzer sees which paths a file
    # takes. The program itself links the libFuzzer main (tests/CMakeLists.txt).
    add_compile_options(-fsanitize=fuzzer-no-link)
endif()

# The core: all behavior, in C++, with the data module and the decoders.
# Internal; tests at module seams use it.
add_library(rakit_audio_core OBJECT
    src/codec/file_loop.cpp
    src/codec/ima_adpcm.cpp
    src/codec/mp3_dec.c
    src/codec/mp3_file.cpp
    src/codec/mp3_frames.cpp
    src/codec/mp3_stream.cpp
    src/codec/vorbis.cpp
    src/codec/vorbis_file.cpp
    src/codec/vorbis_stb.c
    src/codec/mdct.cpp
    src/codec/mdct_avx2.cpp
    src/codec/mdct_neon.cpp
    src/codec/mdct_sse2.cpp
    src/codec/wav.cpp
    src/codec/wav_markers.cpp
    src/core/beat_clock.cpp
    src/core/bus_graph.cpp
    src/core/context.cpp
    src/core/decimal.cpp
    src/core/memory_meter.cpp
    src/core/ducking.cpp
    src/core/effects.cpp
    src/core/event_store.cpp
    src/core/mp3_opening.cpp
    src/core/mp3_search.cpp
    src/core/music_player.cpp
    src/core/music_store.cpp
    src/core/music_timeline.cpp
    src/core/mono_mix.cpp
    src/core/panner.cpp
    src/core/param_names.cpp
    src/core/plugins.cpp
    src/core/instance_pool.cpp
    src/core/mix.cpp
    src/core/mix_data.cpp
    src/core/mix_loops.cpp
    src/core/mix_loops_avx2.cpp
    src/core/mix_loops_neon.cpp
    src/core/mix_loops_sse2.cpp
    src/core/mix_names.cpp
    src/core/mixer.cpp
    src/core/reverb.cpp
    src/core/ring_cursor.cpp
    src/core/snapshots.cpp
    src/core/source_pool.cpp
    src/core/stream_window.cpp
    src/core/voice_source.cpp
    src/core/vorbis_search.cpp
    src/data/event_reader.cpp
    src/data/mix_reader.cpp
    src/data/music_reader.cpp
    src/data/param_reader.cpp
    src/data/sound_keys.cpp
    src/data/toml.cpp)
target_include_directories(rakit_audio_core PUBLIC include src)
target_compile_definitions(rakit_audio_core PRIVATE
    $<$<BOOL:${BUILD_SHARED_LIBS}>:RKAU_SHARED RKAU_BUILD>)
# Tests at module seams compile files of the core, so they get the same
# options.
target_compile_definitions(rakit_audio_core PUBLIC ${RAKIT_AUDIO_BUILD_OPTIONS})
# MSVC accepts the AVX2 intrinsics in each file, but only with this option are
# the other instructions around them AVX instructions too: a mix of the two
# kinds is slow on some processors. The code says for itself what the other
# compilers must do (src/simd/target.hpp).
if(MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    set_source_files_properties(src/codec/mdct_avx2.cpp src/core/mix_loops_avx2.cpp PROPERTIES
        COMPILE_OPTIONS /arch:AVX2)
endif()
# The build of the third-party Vorbis decoder (third_party/stb_vorbis). Its
# code does not follow the warning rules of the project, so it gets no
# warnings. The sanitizers still check it, except for the left shift of a
# byte into the sign bit of an int (in its page search), which upstream
# code does on purpose and all target compilers make the expected value.
set(_vorbis_stb_options "$<IF:$<C_COMPILER_ID:MSVC>,/W0,-w>")
if("undefined" IN_LIST RAKIT_SANITIZE)
    list(APPEND _vorbis_stb_options -fno-sanitize=shift-base)
endif()
set_source_files_properties(src/codec/vorbis_stb.c PROPERTIES
    COMPILE_OPTIONS "${_vorbis_stb_options}")
# The build of the third-party MP3 decoder (third_party/minimp3) gets no
# warnings too, and all checks of the sanitizers.
set_source_files_properties(src/codec/mp3_dec.c PROPERTIES
    COMPILE_OPTIONS "$<IF:$<C_COMPILER_ID:MSVC>,/W0,-w>")

# The public library: the stable C API over the core.
add_library(rakit_audio
    src/capi/build_options.cpp
    src/capi/context.cpp
    src/capi/debug.cpp
    src/capi/event.cpp
    src/capi/file.cpp
    src/capi/music.cpp
    src/capi/param.cpp
    src/capi/plugin.cpp
    src/capi/spatial.cpp
    src/capi/mix.cpp
    src/capi/reload.cpp
    src/capi/version.cpp
    $<TARGET_OBJECTS:rakit_audio_core>)
add_library(rakit::audio ALIAS rakit_audio)
target_include_directories(rakit_audio PRIVATE src)
target_compile_definitions(rakit_audio PRIVATE ${RAKIT_AUDIO_BUILD_OPTIONS})
rakit_configure_library(rakit_audio PREFIX RKAU VERSION ${PROJECT_VERSION})

# Desktop helpers: files, streams, the file watch, the clock and the WAV writer
# for offline renders. The only module that calls the operating system, so it is
# a library of its own. The generic file code comes from the desktop family files
# (docs/adr/0021-desktop-helpers-as-family-files.md).
add_library(rakit_audio_desktop
    src/desktop/clock.cpp
    src/desktop/file_system.cpp
    src/desktop/files.cpp
    src/desktop/native_path.cpp
    src/desktop/read_thread.cpp
    src/desktop/stream_file.cpp
    src/desktop/streams.cpp
    src/desktop/thread.cpp
    src/desktop/watch.cpp
    src/desktop/watch_list.cpp
    src/desktop/wav_writer.cpp)
add_library(rakit::audio_desktop ALIAS rakit_audio_desktop)
target_include_directories(rakit_audio_desktop PRIVATE src)
rakit_configure_library(rakit_audio_desktop PREFIX RKAU_DESKTOP VERSION ${PROJECT_VERSION})
# The desktop streams have a read thread.
find_package(Threads REQUIRED)
target_link_libraries(rakit_audio_desktop PUBLIC rakit_audio PRIVATE Threads::Threads)

# SDL3 backend adapter: plays the output of a context on the default audio
# device of SDL3. A library of its own, so that the core does not depend on
# SDL3.
if(RAKIT_AUDIO_BUILD_SDL3 OR RAKIT_AUDIO_BUILD_SAMPLES OR RAKIT_AUDIO_BUILD_ROOM)
    # A parent project can give its own SDL3 target, for example from
    # FetchContent.
    if(NOT TARGET SDL3::SDL3)
        find_package(SDL3 3.2 CONFIG COMPONENTS SDL3)
    endif()
    if(NOT TARGET SDL3::SDL3)
        message(FATAL_ERROR "RAKIT_AUDIO_BUILD_SDL3, RAKIT_AUDIO_BUILD_SAMPLES or "
            "RAKIT_AUDIO_BUILD_ROOM is ON, but SDL3 3.2 or later was not found. Set SDL3_DIR or "
            "SDL3_ROOT, or turn the options off.")
    endif()
    add_library(rakit_audio_sdl3
        src/sdl3/device.c
        src/sdl3/format.c)
    add_library(rakit::audio_sdl3 ALIAS rakit_audio_sdl3)
    target_include_directories(rakit_audio_sdl3 PRIVATE src)
    rakit_configure_library(rakit_audio_sdl3 PREFIX RKAU_SDL3 VERSION ${PROJECT_VERSION})
    target_link_libraries(rakit_audio_sdl3 PUBLIC rakit_audio PRIVATE SDL3::SDL3)

    # On Windows, a program finds a shared SDL3 next to itself: copy it there,
    # or into another folder of a copy of the program.
    #   rakit_audio_copy_sdl3_library(<target> [DESTINATION <folder>])
    function(rakit_audio_copy_sdl3_library target)
        cmake_parse_arguments(PARSE_ARGV 1 arg "" "DESTINATION" "")
        if(NOT arg_DESTINATION)
            set(arg_DESTINATION "$<TARGET_FILE_DIR:${target}>")
        endif()
        if(WIN32 AND TARGET SDL3::SDL3-shared)
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "$<TARGET_FILE:SDL3::SDL3-shared>" "${arg_DESTINATION}"
                VERBATIM)
        endif()
    endfunction()
endif()

if(RAKIT_AUDIO_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(RAKIT_AUDIO_BUILD_SAMPLES OR RAKIT_AUDIO_BUILD_ROOM)
    add_subdirectory(samples)
endif()

if(RAKIT_AUDIO_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()
