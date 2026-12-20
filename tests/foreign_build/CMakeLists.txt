# The library as another build system builds it: a plain list of the source
# files, the include folders and a user config file, with none of the CMake
# files or options of the library (docs/c-api-rules.md, section 10). The tests
# rakit_audio_foreign_build, rakit_audio_user_config_read,
# rakit_audio_build_option_conflict and rakit_audio_build_option_bad_value
# build this project with `ctest --build-and-test` (tests/CMakeLists.txt).
#
# Cache variables:
#   RAKIT_SOURCE_DIR              the source folder of the library
#   RAKIT_USER_CONFIG             the user config file (RKAU_USER_CONFIG)
#   RAKIT_EXPECTED_BUILD_OPTIONS  the bits that rkau_get_build_options() must
#                                 give for the options of that file
#   RAKIT_CHECK_ONLY              ON: compile only the file of the build
#                                 options, with RAKIT_EXTRA_DEFINES
#   RAKIT_EXTRA_DEFINES           more definitions for that file
cmake_minimum_required(VERSION 3.28)
project(rakit_audio_foreign_build LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# The library does not use C++ modules, so skip the module dependency scan.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

set(RAKIT_SOURCE_DIR "" CACHE PATH "The source folder of the library")
set(RAKIT_USER_CONFIG "" CACHE FILEPATH "The user config file")
set(RAKIT_EXPECTED_BUILD_OPTIONS "0U" CACHE STRING
    "The bits that rkau_get_build_options() must give")
option(RAKIT_CHECK_ONLY "Compile only the file of the build options" OFF)
set(RAKIT_EXTRA_DEFINES "" CACHE STRING "More definitions for the file of the build options")

set(_source "${RAKIT_SOURCE_DIR}")
set(_user_config "RKAU_USER_CONFIG=\"${RAKIT_USER_CONFIG}\"")

if(RAKIT_CHECK_ONLY)
    add_library(foreign_check OBJECT "${_source}/src/capi/build_options.cpp")
    target_include_directories(foreign_check PRIVATE "${_source}/include" "${_source}/src")
    target_compile_definitions(foreign_check PRIVATE "${_user_config}" ${RAKIT_EXTRA_DEFINES})
    return()
endif()

# All source files of the main library. The code of an option that is off
# compiles to nothing, so a build can take all of them. src/desktop and
# src/sdl3 are the optional libraries.
file(GLOB _library_sources CONFIGURE_DEPENDS
    "${_source}/src/capi/*.cpp"
    "${_source}/src/codec/*.c"
    "${_source}/src/codec/*.cpp"
    "${_source}/src/core/*.cpp"
    "${_source}/src/data/*.cpp")
add_library(foreign_rakit_audio STATIC ${_library_sources})
target_include_directories(foreign_rakit_audio
    PUBLIC "${_source}/include"
    PRIVATE "${_source}/src")
target_compile_definitions(foreign_rakit_audio PRIVATE "${_user_config}")

add_executable(foreign_host foreign_host.c)
target_link_libraries(foreign_host PRIVATE foreign_rakit_audio)
target_compile_definitions(foreign_host PRIVATE
    "RAKIT_EXPECTED_BUILD_OPTIONS=${RAKIT_EXPECTED_BUILD_OPTIONS}")
# The static library needs the C++ standard library.
set_target_properties(foreign_host PROPERTIES LINKER_LANGUAGE CXX)

enable_testing()
add_test(NAME foreign_host COMMAND foreign_host)
