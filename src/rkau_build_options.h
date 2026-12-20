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
