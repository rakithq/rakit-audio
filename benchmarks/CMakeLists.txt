# The commit of the benchmark build, for the results: a header that
# write_commit.cmake writes again at each build. The script gets the git that
# the configure found: in script mode, CMake does not search the places of a
# Git for Windows install, only PATH.
find_package(Git QUIET)
set(RAKIT_BENCH_COMMIT_DIR "${CMAKE_CURRENT_BINARY_DIR}/commit")
add_custom_target(rakit_bench_commit
    COMMAND "${CMAKE_COMMAND}" -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
        -DGIT_EXECUTABLE=${GIT_EXECUTABLE}
        -DOUTPUT=${RAKIT_BENCH_COMMIT_DIR}/bench_commit.hpp
        -P "${CMAKE_CURRENT_SOURCE_DIR}/write_commit.cmake"
    BYPRODUCTS "${RAKIT_BENCH_COMMIT_DIR}/bench_commit.hpp"
    VERBATIM)

add_executable(rakit_audio_benchmarks capi/capi_benchmarks.cpp)
target_link_libraries(rakit_audio_benchmarks PRIVATE rakit::audio)
# The WAV file of the render benchmark comes from the WAV maker of the tests.
target_include_directories(rakit_audio_benchmarks PRIVATE "${RAKIT_BENCH_COMMIT_DIR}"
    "${PROJECT_SOURCE_DIR}/tests/support")
# The Vorbis file of the full scene and the MP3 file are fixtures of the tests.
target_compile_definitions(rakit_audio_benchmarks PRIVATE
    RAKIT_BENCH_SOUND="${PROJECT_SOURCE_DIR}/tests/golden/input_vorbis_machine_mono.ogg"
    RAKIT_BENCH_MP3="${PROJECT_SOURCE_DIR}/tests/golden/input_mp3_intro_loop_cbr.mp3")
add_dependencies(rakit_audio_benchmarks rakit_bench_commit)

# The benchmark that chose the resampler. It reads the resampler header of
# the core and compares it with two other ways; CI does not run it.
add_executable(rakit_audio_resampler_choice resampler/resampler_choice.cpp)
target_include_directories(rakit_audio_resampler_choice PRIVATE "${PROJECT_SOURCE_DIR}/src")
