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
 * @brief A desktop file interface: it reads the event and sound files of a
 * context from the file system of the operating system.
 *
 * A load reads all bytes of a file into memory from the C heap, and the
 * release of the file frees that memory. A path is UTF-8. A relative path
 * starts at the root folder of the files, or at the working directory of the
 * program when there is no root folder. An absolute path does not use the
 * root folder. On Windows, `/` and `\` separate folders; elsewhere, only
 * `/` does. The root folder is not a limit: a path with ".." can name a file
 * outside it. A load reads to the end of the file, so give it only regular
 * files: a device or a pipe can stop the game thread. More than one context
 * can use the file interface, also from game threads that run at the same
 * time.
 */
typedef struct rkau_desktop_files rkau_desktop_files;

/**
 * @brief Makes a desktop file interface. It gets its memory from the C heap.
 *
 * @param root The root folder (UTF-8, `root_length` bytes, with no
 * terminating zero), absolute or relative to the working directory. Can be
 * null when `root_length` is 0: then there is no root folder. The function
 * does not check that the folder exists.
 * @param root_length The length of `root` in bytes.
 * @param out_files Gets the new file interface on success, and null on
 * failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for a root with a
 * zero byte) or RKAU_ERROR_OUT_OF_MEMORY.
 */
RKAU_DESKTOP_API rkau_result rkau_desktop_files_create(const char* root, size_t root_length,
                                                       rkau_desktop_files** out_files);

/**
 * @brief Destroys a desktop file interface. Destroy the contexts that use it
 * first.
 *
 * @param files The file interface, or null. A null file interface does
 * nothing.
 * @return RKAU_OK.
 */
RKAU_DESKTOP_API rkau_result rkau_desktop_files_destroy(rkau_desktop_files* files);

/**
 * @brief Gives the callbacks of a desktop file interface, for
 * rkau_context_desc.files.
 *
 * A load gives RKAU_ERROR_FILE_READ when the operating system cannot open or
 * read the file, or when the path is empty or has a zero byte, and
 * RKAU_ERROR_OUT_OF_MEMORY when the C heap has no memory for the file.
 *
 * @param files The file interface.
 * @param out_interface Gets the callbacks. On failure, it gets all zero.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT.
 */
RKAU_DESKTOP_API rkau_result rkau_desktop_files_get_interface(rkau_desktop_files* files,
                                                              rkau_file_interface* out_interface);

/**
 * @brief A WAV file that gets frames block by block, for example from an
 * offline render with rkau_context_render.
 *
 * The file has 32-bit float samples in the WAVE_FORMAT_EXTENSIBLE format,
 * with the channel mask of the channel order of rkau_context_desc. The file
 * has its full sizes only after rkau_desktop_wav_writer_close succeeds. When
 * rkau_desktop_wav_writer_write or rkau_desktop_wav_writer_close gives
 * RKAU_ERROR_FILE_WRITE, the file is not complete: delete it. Some readers
 * (for example ffmpeg) can still read a part of such a file. The writer never
 * removes a file itself. The writer gets
 * its memory from the C heap. One thread uses a writer at a time. Two
 * writers on the same path write over each other's data: use one writer for
 * each file.
 */
typedef struct rkau_desktop_wav_writer rkau_desktop_wav_writer;

/**
 * @brief Makes a new WAV file at `path`, in place of an earlier file with
 * that name, and gives a writer for it. The file gets its header at once.
 * After RKAU_ERROR_FILE_WRITE, the path has the earlier file, when the
 * function could not open it, or a file with no complete header.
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
 * @brief Writes the sizes into the header of the file, closes the file and
 * destroys the writer. The writer is destroyed also on failure.
 *
 * @param writer The writer, or null. A null writer does nothing.
 * @return RKAU_OK, or RKAU_ERROR_FILE_WRITE when a write of the writer
 * failed, so that the file is not complete.
 */
RKAU_DESKTOP_API rkau_result rkau_desktop_wav_writer_close(rkau_desktop_wav_writer* writer);

#ifdef __cplusplus
}
#endif

#endif /* RAKIT_AUDIO_DESKTOP_H */
