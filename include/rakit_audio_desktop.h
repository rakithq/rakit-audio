/*
 * Rakit Audio desktop helpers: public C API.
 *
 * Optional helpers for desktop hosts (Windows, Linux, macOS). This is the only
 * module of Rakit Audio that calls the operating system. It follows the rules
 * in docs/c-api-rules.md. It must compile as C11 and as C++.
 */
#ifndef RAKIT_AUDIO_DESKTOP_H
#define RAKIT_AUDIO_DESKTOP_H

#include "rakit_audio.h"

#if defined(RKAU_DESKTOP_SHARED)
#if defined(_WIN32)
#if defined(RKAU_DESKTOP_BUILD)
#define RKAU_DESKTOP_API __declspec(dllexport)
#else
#define RKAU_DESKTOP_API __declspec(dllimport)
#endif
#else
#define RKAU_DESKTOP_API __attribute__((visibility("default")))
#endif
#else
#define RKAU_DESKTOP_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief A WAV file that gets frames block by block, for example from an
 * offline render with rkau_context_render.
 *
 * The file has 32-bit float samples in the WAVE_FORMAT_EXTENSIBLE format,
 * with the channel mask of the channel order of rkau_context_desc. The writer
 * writes to a partial file, which has the path with ".partial" at its end,
 * and gives it the name of the path only when rkau_desktop_wav_writer_close
 * succeeds. Until then, an earlier file at the path stays as it is, and a
 * render that fails never replaces it. The writer gets its memory from the C
 * heap. One thread uses a writer at a time.
 */
typedef struct rkau_desktop_wav_writer rkau_desktop_wav_writer;

/**
 * @brief Makes a writer for a new WAV file at `path`. The partial file gets
 * the header now; the file at `path` changes only at a successful close.
 *
 * @param path The path of the file (UTF-8, `path_length` bytes, with no
 * terminating zero), absolute or relative to the working directory.
 * @param path_length The length of `path` in bytes.
 * @param sample_rate The frames per second, from RKAU_MIN_SAMPLE_RATE to
 * RKAU_MAX_SAMPLE_RATE.
 * @param channel_count The channels of each frame: 2, 6 or 8.
 * @param out_writer Gets the new writer on success, and null on failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT,
 * RKAU_ERROR_OUT_OF_MEMORY or RKAU_ERROR_FILE_WRITE.
 */
RKAU_DESKTOP_API rkau_result rkau_desktop_wav_writer_create(const char* path, size_t path_length,
                                                            uint32_t sample_rate,
                                                            uint32_t channel_count,
                                                            rkau_desktop_wav_writer** out_writer);

/**
 * @brief Adds frames to the end of the file.
 *
 * After a write fails, the writer writes no more frames, and each later call
 * gives RKAU_ERROR_FILE_WRITE.
 *
 * @param writer The writer.
 * @param frames `frame_count` frames of interleaved float samples, with the
 * channel count of the writer. Can be null when `frame_count` is 0.
 * @param frame_count The frames to add.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT or RKAU_ERROR_FILE_WRITE
 * (also when the file would be larger than 4 GiB, the limit of the WAV
 * format).
 */
RKAU_DESKTOP_API rkau_result rkau_desktop_wav_writer_write(rkau_desktop_wav_writer* writer,
                                                           const float* frames,
                                                           uint32_t frame_count);

/**
 * @brief Writes the sizes into the header of the file, closes the file,
 * gives it the name of the path (in place of an earlier file with that name)
 * and destroys the writer. The writer is destroyed also on failure.
 *
 * @param writer The writer, or null. A null writer does nothing.
 * @return RKAU_OK, or RKAU_ERROR_FILE_WRITE when a write of the writer
 * failed or the file cannot get the name of the path. Then the partial file
 * is removed, and an earlier file at the path stays as it is.
 */
RKAU_DESKTOP_API rkau_result rkau_desktop_wav_writer_close(rkau_desktop_wav_writer* writer);

#ifdef __cplusplus
}
#endif

#endif /* RAKIT_AUDIO_DESKTOP_H */
