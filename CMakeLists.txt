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
option(RAKIT_AUDIO_BUILD_FUZZER "Build the libFuzzer program of the decoders (Clang only)" OFF)
if(RAKIT_AUDIO_BUILD_FUZZER)
    # Coverage marks in all code, so that libFuzzer sees which paths a file
    # takes. The program itself links the libFuzzer main (tests/CMakeLists.txt).
    add_compile_options(-fsanitize=fuzzer-no-link)
endif()

# The core: all behavior, in C++, with the data module and the decoders.
# Internal; tests at module seams use it.
add_library(rakit_audio_core OBJECT
    src/codec/vorbis.cpp
    src/codec/vorbis_stb.c
    src/codec/wav.cpp
    src/core/context.cpp
    src/core/decimal.cpp
    src/core/event_store.cpp
    src/core/instance_pool.cpp
    src/core/mixer.cpp
    src/core/source_pool.cpp
    src/core/voice_source.cpp
    src/data/event_reader.cpp
    src/data/toml.cpp)
target_include_directories(rakit_audio_core PUBLIC include src)
target_compile_definitions(rakit_audio_core PRIVATE
    $<$<BOOL:${BUILD_SHARED_LIBS}>:RKAU_SHARED RKAU_BUILD>)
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

# The public library: the stable C API over the core.
add_library(rakit_audio
    src/capi/context.cpp
    src/capi/event.cpp
    src/capi/version.cpp
    $<TARGET_OBJECTS:rakit_audio_core>)
add_library(rakit::audio ALIAS rakit_audio)
target_include_directories(rakit_audio PRIVATE src)
rakit_configure_library(rakit_audio PREFIX RKAU VERSION ${PROJECT_VERSION})

# Desktop helpers: the WAV writer for offline renders. The only module that
# calls the operating system, so it is a library of its own.
add_library(rakit_audio_desktop
    src/desktop/wav_writer.cpp)
add_library(rakit::audio_desktop ALIAS rakit_audio_desktop)
target_include_directories(rakit_audio_desktop PRIVATE src)
rakit_configure_library(rakit_audio_desktop PREFIX RKAU_DESKTOP VERSION ${PROJECT_VERSION})
target_link_libraries(rakit_audio_desktop PUBLIC rakit_audio)

if(RAKIT_AUDIO_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(RAKIT_AUDIO_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()
