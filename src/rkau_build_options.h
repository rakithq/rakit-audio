/*
 * The build options of Rakit Audio: choices that change the compiled library
 * (docs/c-api-rules.md, section 10).
 *
 * Each source file that reads an option includes this file first. The public
 * headers never read an option, so an option never changes the C API or the
 * ABI. This file is C and C++.
 *
 * The order:
 * 1. The user config file: the file that RKAU_USER_CONFIG names, if it is
 *    set. A build that does not use the CMake files of the library sets the
 *    options there. config/rakit_audio_config_example.h lists all options.
 * 2. The CMake options: the CMake files of the library give each option as
 *    RKAU_CMAKE_<NAME>. An option that the user config file also sets stops
 *    the build, so that two values never meet silently.
 * 3. The default of each option that is still not set.
 * 4. A check of each value: an unknown value stops the build.
 */
#pragma once

#ifdef RKAU_USER_CONFIG
#include RKAU_USER_CONFIG
#endif

/*
 * RKAU_VORBIS: 1 builds the Ogg Vorbis decoder (stb_vorbis,
 * docs/adr/0008-stb-vorbis-for-ogg-vorbis.md), 0 leaves it out. Without it,
 * an Ogg Vorbis file is a file of no known format: its load gives the same
 * warning as such a file, and its stream plays nothing. A decoder plug-in
 * can still decode it. Default: 1. CMake option: RAKIT_AUDIO_VORBIS (ON or
 * OFF).
 */
#ifdef RKAU_CMAKE_VORBIS
#ifdef RKAU_VORBIS
#error "RKAU_VORBIS: set the CMake option RAKIT_AUDIO_VORBIS, not RKAU_USER_CONFIG"
#endif
#define RKAU_VORBIS RKAU_CMAKE_VORBIS
#endif
#ifndef RKAU_VORBIS
#define RKAU_VORBIS 1
#endif
#if RKAU_VORBIS != 0 && RKAU_VORBIS != 1
#error "RKAU_VORBIS must be 0 or 1"
#endif

/*
 * RKAU_MP3: 1 builds the MP3 decoder (minimp3,
 * docs/adr/0028-minimp3-for-mp3.md), 0 leaves it out. Without it, an MP3 file
 * is a file of no known format: its load gives the same warning as such a
 * file. A decoder plug-in can still decode it. Default: 1. CMake option:
 * RAKIT_AUDIO_MP3 (ON or OFF).
 */
#ifdef RKAU_CMAKE_MP3
#ifdef RKAU_MP3
#error "RKAU_MP3: set the CMake option RAKIT_AUDIO_MP3, not RKAU_USER_CONFIG"
#endif
#define RKAU_MP3 RKAU_CMAKE_MP3
#endif
#ifndef RKAU_MP3
#define RKAU_MP3 1
#endif
#if RKAU_MP3 != 0 && RKAU_MP3 != 1
#error "RKAU_MP3 must be 0 or 1"
#endif

/*
 * RKAU_SIMD: 1 builds the hot loops of the mixer and the inverse MDCT of the
 * Vorbis decoder also with the SIMD instructions of the processor
 * (docs/adr/0026-own-simd-layer.md): SSE2 and AVX2 on x64, NEON on ARM64. The
 * library takes the fastest ones that the processor has. The MP3 decoder then
 * uses SSE2 or NEON. 0 builds only the plain versions, which are slower. The
 * sound of the two is the same but for the last bits of a sample. Default: 1.
 * CMake option: RAKIT_AUDIO_SIMD (ON or OFF).
 */
#ifdef RKAU_CMAKE_SIMD
#ifdef RKAU_SIMD
#error "RKAU_SIMD: set the CMake option RAKIT_AUDIO_SIMD, not RKAU_USER_CONFIG"
#endif
#define RKAU_SIMD RKAU_CMAKE_SIMD
#endif
#ifndef RKAU_SIMD
#define RKAU_SIMD 1
#endif
#if RKAU_SIMD != 0 && RKAU_SIMD != 1
#error "RKAU_SIMD must be 0 or 1"
#endif
