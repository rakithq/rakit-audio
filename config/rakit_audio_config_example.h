/*
 * An example user config file for Rakit Audio.
 *
 * A build that does not use the CMake files of the library can set the build
 * options in one file of its own:
 *
 * 1. Copy this file into your project, for example as
 *    my_rakit_audio_config.h.
 * 2. Remove the comment marks of the options that you want to change, and
 *    set their values.
 * 3. Compile all source files of the library with
 *    RKAU_USER_CONFIG="my_rakit_audio_config.h" (for example
 *    -DRKAU_USER_CONFIG='"my_rakit_audio_config.h"'), and put the folder of
 *    the file on the include path.
 *
 * With the CMake files of the library, use the CMake options instead. An
 * option that the user config file and a CMake option both set stops the
 * build. The options never change the public headers or the ABI, so a host
 * needs none of them. rkau_get_build_options() tells the options of a
 * compiled library.
 *
 * tests/foreign_build/CMakeLists.txt shows a build with a user config file.
 */

/*
 * RKAU_VORBIS: the Ogg Vorbis decoder (stb_vorbis).
 *   1  builds the decoder (default).
 *   0  leaves it out. An Ogg Vorbis file is then a file of no known format:
 *      its load gives the same warning as such a file, and its stream plays
 *      nothing. A decoder plug-in can still decode it. The context still
 *      makes the decoder pools (max_decoders and decoder_memory_size), which
 *      decoder plug-ins also use: a game with no plug-ins can make them
 *      small.
 * CMake option: RAKIT_AUDIO_VORBIS (ON or OFF).
 */
/* #define RKAU_VORBIS 0 */

/*
 * RKAU_MP3: the MP3 decoder (minimp3).
 *   1  builds the decoder (default).
 *   0  leaves it out. An MP3 file is then a file of no known format: its load
 *      gives the same warning as such a file. A decoder plug-in can still
 *      decode it.
 * CMake option: RAKIT_AUDIO_MP3 (ON or OFF).
 */
/* #define RKAU_MP3 0 */

/*
 * RKAU_SIMD: the hot loops of the mixer, the Vorbis decoder and the MP3
 * decoder with SIMD instructions.
 *   1  builds them for SSE2 and AVX2 on x64 and for NEON on ARM64, and the
 *      plain versions too (default). The library takes the fastest ones that
 *      the processor has, so one build runs on each processor. The MP3
 *      decoder uses only SSE2 and NEON.
 *   0  builds only the plain versions. They are slower. The sound is the same
 *      but for the last bits of a sample.
 * With MSVC, compile the files src/codec/mdct_avx2.cpp and
 * src/core/mix_loops_avx2.cpp, and no other ones, with the option /arch:AVX2:
 * their loops are then faster. The CMake files of the library do this.
 * CMake option: RAKIT_AUDIO_SIMD (ON or OFF).
 */
/* #define RKAU_SIMD 0 */
