/*
 * Rakit Audio: public C API.
 *
 * This header is the stable contract of the library. It follows the rules in
 * docs/c-api-rules.md. It must compile as C11 and as C++.
 */
#ifndef RAKIT_AUDIO_H
#define RAKIT_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#if defined(RKAU_SHARED)
#if defined(_WIN32)
#if defined(RKAU_BUILD)
#define RKAU_API __declspec(dllexport)
#else
#define RKAU_API __declspec(dllimport)
#endif
#else
#define RKAU_API __attribute__((visibility("default")))
#endif
#else
#define RKAU_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------
 * Version
 * ------------------------------------------------------------------------ */

/** @brief The major version of this header. */
#define RKAU_VERSION_MAJOR 0
/** @brief The minor version of this header. */
#define RKAU_VERSION_MINOR 1
/** @brief The patch version of this header. */
#define RKAU_VERSION_PATCH 0

/** @brief Casts a value to uint32_t, with a C++ cast in C++ and a C cast in C. */
#ifdef __cplusplus
#define RKAU_U32(value) static_cast<uint32_t>(value)
#else
#define RKAU_U32(value) ((uint32_t)(value))
#endif

/**
 * @brief Packs a version into 32 bits: 10 bits major, 10 bits minor, 12 bits
 * patch.
 */
#define RKAU_MAKE_VERSION(major, minor, patch)                                                     \
    ((RKAU_U32(major) << 22u) | (RKAU_U32(minor) << 12u) | RKAU_U32(patch))
/** @brief Gives the major version from a packed version. */
#define RKAU_VERSION_GET_MAJOR(version) (RKAU_U32(version) >> 22u)
/** @brief Gives the minor version from a packed version. */
#define RKAU_VERSION_GET_MINOR(version) ((RKAU_U32(version) >> 12u) & 0x3FFu)
/** @brief Gives the patch version from a packed version. */
#define RKAU_VERSION_GET_PATCH(version) (RKAU_U32(version) & 0xFFFu)

/** @brief The packed version of this header. */
#define RKAU_VERSION RKAU_MAKE_VERSION(RKAU_VERSION_MAJOR, RKAU_VERSION_MINOR, RKAU_VERSION_PATCH)

/**
 * @brief Gives the version of the compiled library.
 *
 * This is the only function that does not return a result code, because it
 * cannot fail. A host can compare the result with RKAU_VERSION.
 *
 * @return The version of the library, packed with RKAU_MAKE_VERSION.
 */
RKAU_API uint32_t rkau_get_version(void);

#ifdef __cplusplus
}
#endif

#endif /* RAKIT_AUDIO_H */
