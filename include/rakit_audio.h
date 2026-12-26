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
#define RKAU_VERSION_MINOR 4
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
 * It does not return a result code, because it cannot fail
 * (docs/c-api-rules.md, rule 5.5). A host can compare the result with
 * RKAU_VERSION.
 *
 * @return The version of the library, packed with RKAU_MAKE_VERSION.
 */
RKAU_API uint32_t rkau_get_version(void);

/* ------------------------------------------------------------------------
 * Build options
 * ------------------------------------------------------------------------ */

/**
 * @brief The library has the Ogg Vorbis decoder (the build option
 * RKAU_VORBIS, on by default). Without it, an Ogg Vorbis file is a file of
 * no known format: its load gives the same warning as such a file, and its
 * stream plays nothing. A decoder plug-in can still decode it.
 */
#define RKAU_BUILD_OPTION_VORBIS RKAU_U32(0x1u)

/**
 * @brief The library has the MP3 decoder (the build option RKAU_MP3, on by
 * default). Without it, an MP3 file is a file of no known format: its load
 * gives the same warning as such a file. A decoder plug-in can still decode
 * it.
 */
#define RKAU_BUILD_OPTION_MP3 RKAU_U32(0x2u)

/**
 * @brief Gives the build options of the compiled library.
 *
 * Build options are choices that change the compiled library, for example a
 * decoder that a build leaves out. They never change this header or the ABI
 * (docs/c-api-rules.md, section 10). A host or a language binding can use
 * this function to check what a prebuilt library can do. It does not return
 * a result code, because it cannot fail.
 *
 * @return A set of RKAU_BUILD_OPTION_* bits. A build with the default
 * options gives RKAU_BUILD_OPTION_VORBIS and RKAU_BUILD_OPTION_MP3.
 */
RKAU_API uint32_t rkau_get_build_options(void);

/* ------------------------------------------------------------------------
 * Results
 * ------------------------------------------------------------------------ */

/** @brief The result of a function that can fail. RKAU_OK is zero. */
typedef int32_t rkau_result;
enum {
    /** @brief The function did its work. */
    RKAU_OK = 0,
    /** @brief An argument is null or has a value that the function cannot use. */
    RKAU_ERROR_INVALID_ARGUMENT = 1,
    /**
     * @brief The struct_size field of a struct is outside the range that the
     * library knows.
     */
    RKAU_ERROR_INVALID_STRUCT_SIZE = 2,
    /** @brief The version in a description cannot work with this library. */
    RKAU_ERROR_VERSION_MISMATCH = 3,
    /** @brief The host allocator returned null. */
    RKAU_ERROR_OUT_OF_MEMORY = 4,
    /** @brief The operating system could not write a file. */
    RKAU_ERROR_FILE_WRITE = 5,
    /** @brief The host file interface could not give a file. */
    RKAU_ERROR_FILE_READ = 6,
    /**
     * @brief A file has an error, for example a TOML syntax error. The
     * diagnostics callback gets the place and the cause.
     */
    RKAU_ERROR_INVALID_FILE = 7,
    /** @brief No item has the name that the function looked for. */
    RKAU_ERROR_NOT_FOUND = 8,
    /**
     * @brief A pool with a fixed size from rkau_context_desc is full, for
     * example the pool of event instances.
     */
    RKAU_ERROR_POOL_FULL = 9,
    /**
     * @brief A handle names an event instance that ended. The function
     * changes nothing.
     */
    RKAU_ERROR_STALE_HANDLE = 10,
    /**
     * @brief The event has its max_instances playing instances, and its
     * at_limit is "skip": the new instance does not start.
     */
    RKAU_ERROR_INSTANCE_LIMIT = 11
};

/* ------------------------------------------------------------------------
 * Memory
 * ------------------------------------------------------------------------ */

/** @brief Tells the host what an allocation is for. */
typedef uint32_t rkau_memory_tag;
enum {
    /**
     * @brief The context object, and the memory of the bus levels of the
     * debug tools (rakit_audio_debug.h).
     */
    RKAU_MEMORY_TAG_CONTEXT = 0,
    /**
     * @brief The fixed-size pools of the context: voices, event instances,
     * commands and decoders. Their sizes come from rkau_context_desc.
     */
    RKAU_MEMORY_TAG_POOL = 1,
    /**
     * @brief The events of loaded event files, with their names, settings,
     * variants and paths.
     */
    RKAU_MEMORY_TAG_EVENT = 2,
    /** @brief The decoded samples of sound files, and their sound data. */
    RKAU_MEMORY_TAG_SOUND = 3,
    /**
     * @brief Work memory of one call, for example of a file load. The library
     * releases it before the call returns.
     */
    RKAU_MEMORY_TAG_TEMPORARY = 4,
    /**
     * @brief The blocks of the streams, which the host fills with stream
     * reads, and the marker memory of the streams. Their size comes from
     * rkau_context_desc.
     */
    RKAU_MEMORY_TAG_STREAM = 5,
    /**
     * @brief The buses of the mix file, with their names, filters, reverbs,
     * sends, limiter and work memory, and the ducking rules.
     */
    RKAU_MEMORY_TAG_MIX = 6,
    /**
     * @brief The registered plug-ins, and the memory that plug-ins get
     * through rkau_plugin_memory.
     */
    RKAU_MEMORY_TAG_PLUGIN = 7
};

/**
 * @brief The host allocator. The library gets all of its memory from it.
 *
 * This struct is frozen: it never changes, so it has no struct_size.
 */
typedef struct rkau_allocator {
    /** @brief A value that the library gives back to each callback. */
    void* user_data;
    /**
     * @brief Gives a block of at least `size` bytes, aligned to `alignment`
     * (a power of two), or null when there is no memory. A block without that
     * alignment gives RKAU_ERROR_INVALID_ARGUMENT from the call that needed
     * it.
     */
    void* (*allocate)(void* user_data, size_t size, size_t alignment, rkau_memory_tag tag);
    /**
     * @brief Releases a block from `allocate`. The library gives the same
     * size, alignment and tag as for `allocate`.
     */
    void (*deallocate)(void* user_data, void* memory, size_t size, size_t alignment,
                       rkau_memory_tag tag);
} rkau_allocator;

/* ------------------------------------------------------------------------
 * Files
 * ------------------------------------------------------------------------ */

/**
 * @brief The host file interface. The library reads all files through it, so
 * that the files can come from the package system of the host.
 *
 * The library calls these functions only on the game thread.
 *
 * This struct is frozen: it never changes, so it has no struct_size.
 */
typedef struct rkau_file_interface {
    /** @brief A value that the library gives back to each callback. */
    void* user_data;
    /**
     * @brief Gives all bytes of the file at `path` (UTF-8, `path_length`
     * bytes, with no terminating zero). The host owns the bytes. They must
     * stay valid until the library calls `release` for them.
     *
     * Returns RKAU_OK, or another result when the host cannot give the file.
     */
    rkau_result (*load)(void* user_data, const char* path, size_t path_length,
                        const void** out_data, size_t* out_size);
    /**
     * @brief Tells the host that the library does not use the bytes from a
     * successful `load` any more. The library gives the same data and size.
     */
    void (*release)(void* user_data, const void* data, size_t size);
} rkau_file_interface;

/* ------------------------------------------------------------------------
 * Streams
 * ------------------------------------------------------------------------ */

/**
 * @brief One read of a stream that the host must complete with
 * rkau_stream_read_complete. The library owns it.
 */
typedef struct rkau_stream_request rkau_stream_request;

/**
 * @brief The host stream interface: the library reads the sound files with the
 * load mode "stream" through it, a block at a time, while they play.
 *
 * The library calls these functions only on the game thread, during
 * rkau_event_file_load, rkau_file_play, rkau_file_changed, rkau_context_update
 * and rkau_context_destroy. They can call the game thread functions of the
 * context that only read, such as rkau_event_find and rkau_instance_get_state,
 * and rkau_bus_set_paused, rkau_bus_set_volume, rkau_snapshot_set_active and
 * rkau_context_set_mono (the change goes to the audio thread at the next
 * rkau_context_update), and rkau_context_set_output_delay.
 * rkau_context_destroy, rkau_context_update, rkau_event_file_load,
 * rkau_mix_load, rkau_file_changed, rkau_event_play, rkau_event_play_at,
 * rkau_file_play, rkau_instance_stop, rkau_instance_end_loop,
 * rkau_instance_set_paused, rkau_bus_stop_all, rkau_music_play and
 * rkau_music_stop give RKAU_ERROR_INVALID_ARGUMENT and do nothing: the library
 * is in the middle of a change of the instances and their streams.
 * The host does each read on any thread it chooses, and then calls
 * rkau_stream_read_complete, also from any thread. It can also complete a
 * read inside `read`.
 *
 * This struct is frozen: it never changes, so it has no struct_size.
 */
typedef struct rkau_stream_interface {
    /** @brief A value that the library gives back to each callback. */
    void* user_data;
    /**
     * @brief Opens the file at `path` (UTF-8, `path_length` bytes, with no
     * terminating zero) for reads, and gives a value of the host for the open
     * file and the size of the file in bytes.
     *
     * Returns RKAU_OK, or another result when the host cannot open the file.
     */
    rkau_result (*open)(void* user_data, const char* path, size_t path_length, void** out_stream,
                        uint64_t* out_size);
    /**
     * @brief Starts a read of `size` bytes at `offset` of an open file into
     * `buffer`. The buffer stays valid until the host completes the read.
     *
     * Returns RKAU_OK when the host takes the read: it must then call
     * rkau_stream_read_complete with `request` once, also when the read
     * fails. Another result tells the library that the host does not take
     * the read now, with no completion; the library asks again at a later
     * rkau_context_update.
     */
    rkau_result (*read)(void* user_data, void* stream, uint64_t offset, void* buffer, size_t size,
                        rkau_stream_request* request);
    /**
     * @brief Closes a file from `open`. The library calls it only when all
     * reads of the file are complete.
     */
    void (*close)(void* user_data, void* stream);
} rkau_stream_interface;

/**
 * @brief Tells the library that a stream read is complete. Any thread can
 * call it, also at the same time as other functions of the context. It
 * only sets one atomic value. The host calls it once for each read: after
 * it, the library can use the same request for a new read.
 *
 * @param request The request from the read.
 * @param result RKAU_OK when the host read all bytes of the request, or
 * another result when the read failed. A failed read stops the sound of the
 * stream.
 * @param size The bytes that the host read. A size that is not the size of
 * the request is a failed read too.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT for a null request or a
 * request that is complete and not used for a new read yet.
 */
RKAU_API rkau_result rkau_stream_read_complete(rkau_stream_request* request, rkau_result result,
                                               size_t size);

/* ------------------------------------------------------------------------
 * Diagnostics
 * ------------------------------------------------------------------------ */

/** @brief How serious a diagnostic is. */
typedef uint32_t rkau_severity;
enum {
    /**
     * @brief The library continues, but the result can be different from
     * what the author wants. For example, an unknown key.
     */
    RKAU_SEVERITY_WARNING = 0,
    /** @brief The library cannot use the file. For example, a syntax error. */
    RKAU_SEVERITY_ERROR = 1
};

/**
 * @brief A warning or an error about a file, for the author of the file.
 *
 * The library makes this struct and sets struct_size. A host reads only the
 * fields that struct_size covers. The text is valid only during the call to
 * the callback.
 */
typedef struct rkau_diagnostic {
    /** @brief The size of this struct in the library. */
    uint32_t struct_size;
    /** @brief RKAU_SEVERITY_WARNING or RKAU_SEVERITY_ERROR. */
    rkau_severity severity;
    /** @brief The path of the file as the host gave it (UTF-8, no zero). */
    const char* file;
    /** @brief The length of `file` in bytes. */
    size_t file_length;
    /**
     * @brief The line in the file, from 1, or 0 when the diagnostic is about
     * the full file.
     */
    uint32_t line;
    /**
     * @brief The column in the line, from 1, in Unicode code points, or 0
     * when the diagnostic is about the full file.
     */
    uint32_t column;
    /** @brief The message (UTF-8, no zero), in English. */
    const char* message;
    /** @brief The length of `message` in bytes. */
    size_t message_length;
} rkau_diagnostic;

/**
 * @brief The host callback for warnings and errors in files. The library
 * calls it only on the game thread, during rkau_event_file_load,
 * rkau_mix_load, rkau_file_play and rkau_file_changed, and during
 * rkau_context_update for a stream: for its markers
 * (rkau_context_desc.max_stream_markers), its loop points, and a file that the
 * host cannot read or that has no known audio. A diagnostic of
 * rkau_context_update or rkau_file_play names the sound file, with line and
 * column 0.
 *
 * The callback can call the game thread functions of the context, except
 * rkau_event_file_load, rkau_mix_load, rkau_file_changed and
 * rkau_context_destroy (and rkau_file_play during a load, and
 * rkau_context_update during an update): these give
 * RKAU_ERROR_INVALID_ARGUMENT and do nothing.
 *
 * This struct is frozen: it never changes, so it has no struct_size.
 */
typedef struct rkau_diagnostic_callback {
    /** @brief A value that the library gives back to the callback. */
    void* user_data;
    /** @brief Gets one diagnostic. Null: the library gives no diagnostics. */
    void (*report)(void* user_data, const rkau_diagnostic* diagnostic);
} rkau_diagnostic_callback;

/* ------------------------------------------------------------------------
 * Ids, handles and notifications
 * ------------------------------------------------------------------------ */

/**
 * @brief Names a sound event of a context. 0 is never an event id.
 */
typedef uint32_t rkau_event_id;

/**
 * @brief Names one event instance. 0 is never a handle. A handle of an
 * instance that ended is stale: functions give RKAU_ERROR_STALE_HANDLE for it
 * and change nothing, except rkau_instance_get_state.
 */
typedef uint64_t rkau_instance;

/** @brief What a notification tells. */
typedef uint32_t rkau_notification_type;
enum {
    /**
     * @brief An event instance ended: its sound finished, or it stopped, or
     * it never started. Each instance gives this notification once.
     */
    RKAU_NOTIFICATION_ENDED = 0,
    /**
     * @brief The play position of an instance reached a marker of its sound
     * file (a cue point of a WAV file), or the start of a region. The marker
     * fields tell which one. The position counts frames of the file, so a
     * pitch change does not move it, and each pass of a loop gives the
     * markers again. A marker at the frame count of the file fires at the
     * end of the sound.
     */
    RKAU_NOTIFICATION_MARKER = 1,
    /**
     * @brief The play position of an instance reached the end of a region
     * of its sound file, or the jump of a loop left the region. The marker
     * fields tell which region, with marker_position at the end of the
     * region.
     */
    RKAU_NOTIFICATION_MARKER_END = 2
};

/**
 * @brief A message from the library to the game, for example "this instance
 * ended" or "this instance reached a marker".
 *
 * The library makes this struct and sets struct_size. A host reads only the
 * fields that struct_size covers. The struct is valid only during the call to
 * the callback.
 */
typedef struct rkau_notification {
    /** @brief The size of this struct in the library. */
    uint32_t struct_size;
    /** @brief What the notification tells, for example RKAU_NOTIFICATION_ENDED. */
    rkau_notification_type type;
    /**
     * @brief The handle of the instance. For RKAU_NOTIFICATION_ENDED it is
     * stale at the time of the call; for a marker it can be stale too, when
     * the instance ended after the marker.
     */
    rkau_instance instance;
    /** @brief The event of the instance, or 0 for one of rkau_file_play. */
    rkau_event_id event;
    /** @brief For a marker: the cue point id from the file. Else 0. */
    uint32_t marker_id;
    /**
     * @brief For a marker: its first frame in the sound file, at the sample
     * rate of the file. Else 0.
     */
    uint32_t marker_position;
    /** @brief For a marker: the frames of its region, or 0 for a point. Else 0. */
    uint32_t marker_length;
    /**
     * @brief For a marker: its name in UTF-8, with a null character after
     * it. Empty when the file gives no name. Else empty. Not null.
     */
    const char* marker_name;
    /** @brief The bytes of marker_name, without the null character. */
    size_t marker_name_length;
} rkau_notification;

/**
 * @brief The host callback for notifications. The library calls it only on
 * the game thread, during rkau_context_update.
 *
 * The callback can call rkau_event_play, rkau_file_play, rkau_instance_stop,
 * rkau_instance_get_state and the other game thread functions of the
 * context, except rkau_context_update, rkau_event_file_load, rkau_mix_load,
 * rkau_file_changed and rkau_context_destroy: these give
 * RKAU_ERROR_INVALID_ARGUMENT and do nothing. A play in the callback starts
 * at the next rkau_context_update.
 *
 * This struct is frozen: it never changes, so it has no struct_size.
 */
typedef struct rkau_notification_callback {
    /** @brief A value that the library gives back to the callback. */
    void* user_data;
    /** @brief Gets one notification. Null: the library gives no notifications. */
    void (*notify)(void* user_data, const rkau_notification* notification);
} rkau_notification_callback;

/* ------------------------------------------------------------------------
 * Context
 * ------------------------------------------------------------------------ */

/**
 * @brief Holds all state of the library.
 *
 * There is no global state, so a host can make more than one context. A
 * context has two thread roles. The game thread calls all functions except
 * rkau_context_render and rkau_stream_read_complete, one call at a time.
 * The audio thread calls only rkau_context_render, one call at a time, and
 * it can do so while the game thread calls other functions. Any thread can
 * call rkau_stream_read_complete.
 */
typedef struct rkau_context rkau_context;

/** @brief The lowest sample rate of a context, in frames per second. */
#define RKAU_MIN_SAMPLE_RATE 8000u
/** @brief The highest sample rate of a context, in frames per second. */
#define RKAU_MAX_SAMPLE_RATE 192000u

/** @brief The largest size of each pool in rkau_context_desc. */
#define RKAU_MAX_POOL_SIZE 65536u
/** @brief The number of voices when rkau_context_desc.max_voices is 0. */
#define RKAU_DEFAULT_MAX_VOICES 64u
/** @brief The number of instances when rkau_context_desc.max_instances is 0. */
#define RKAU_DEFAULT_MAX_INSTANCES 256u
/** @brief The queue room when rkau_context_desc.max_commands is 0. */
#define RKAU_DEFAULT_MAX_COMMANDS 1024u
/** @brief The number of streams when rkau_context_desc.max_streams is 0. */
#define RKAU_DEFAULT_MAX_STREAMS 16u
/** @brief The block size when rkau_context_desc.stream_block_size is 0. */
#define RKAU_DEFAULT_STREAM_BLOCK_SIZE 32768u
/** @brief The smallest rkau_context_desc.stream_block_size. */
#define RKAU_MIN_STREAM_BLOCK_SIZE 4096u
/** @brief The largest rkau_context_desc.stream_block_size. */
#define RKAU_MAX_STREAM_BLOCK_SIZE 16777216u
/** @brief The blocks when rkau_context_desc.stream_blocks_ahead is 0. */
#define RKAU_DEFAULT_STREAM_BLOCKS_AHEAD 4u
/** @brief The smallest rkau_context_desc.stream_blocks_ahead. */
#define RKAU_MIN_STREAM_BLOCKS_AHEAD 2u
/** @brief The largest rkau_context_desc.stream_blocks_ahead. */
#define RKAU_MAX_STREAM_BLOCKS_AHEAD 64u
/** @brief The number of decoders when rkau_context_desc.max_decoders is 0. */
#define RKAU_DEFAULT_MAX_DECODERS 32u
/** @brief The queue room when rkau_context_desc.max_markers is 0. */
#define RKAU_DEFAULT_MAX_MARKERS 256u
/** @brief The markers of a stream when rkau_context_desc.max_stream_markers is 0. */
#define RKAU_DEFAULT_MAX_STREAM_MARKERS 64u
/** @brief The memory when rkau_context_desc.decoder_memory_size is 0. */
#define RKAU_DEFAULT_DECODER_MEMORY_SIZE 262144u
/** @brief The smallest rkau_context_desc.decoder_memory_size. */
#define RKAU_MIN_DECODER_MEMORY_SIZE 4096u
/** @brief The largest rkau_context_desc.decoder_memory_size. */
#define RKAU_MAX_DECODER_MEMORY_SIZE 67108864u
/** @brief The speed of sound that 0 in rkau_context_desc gives. */
#define RKAU_DEFAULT_SPEED_OF_SOUND 343.0f
/** @brief The longest time for rkau_context_set_output_delay, in seconds. */
#define RKAU_MAX_OUTPUT_DELAY 1.0f

/**
 * @brief A clock of the host. The debug tools of rakit_audio_debug.h use the
 * same struct with the name rkau_debug_clock.
 *
 * `now` and `user_data` must stay valid until rkau_context_destroy.
 *
 * This struct is frozen: it never changes, so it has no struct_size.
 */
typedef struct rkau_debug_clock {
    /** @brief A value that the library gives back to `now`. */
    void* user_data;
    /**
     * @brief Gives the time of now in nanoseconds, from any start, never
     * less than at the last call. The library calls it on the audio thread,
     * in rkau_context_render, so it must not wait or allocate.
     */
    uint64_t (*now)(void* user_data);
} rkau_clock;

/**
 * @brief The settings for a new context.
 *
 * Set all fields to zero first, then set struct_size to
 * sizeof(rkau_context_desc) and version to RKAU_VERSION.
 */
typedef struct rkau_context_desc {
    /** @brief The size of this struct in the header of the host. */
    uint32_t struct_size;
    /** @brief The header version of the host: RKAU_VERSION. */
    uint32_t version;
    /**
     * @brief The frames per second of the output, from RKAU_MIN_SAMPLE_RATE
     * to RKAU_MAX_SAMPLE_RATE.
     */
    uint32_t sample_rate;
    /**
     * @brief The channels of the output: 2 (stereo), 6 (5.1) or 8 (7.1).
     * The channels of a frame come in the order of WAV files and SDL3: front
     * left, front right, front center, low frequency, back left, back right,
     * side left, side right. Stereo has only the first two, and 5.1 the
     * first six.
     */
    uint32_t channel_count;
    /** @brief The allocator for all memory of the context. Required. */
    rkau_allocator allocator;
    /**
     * @brief The file interface for event, mix and sound files. All zero: the
     * context cannot load files.
     */
    rkau_file_interface files;
    /**
     * @brief The callback for warnings and errors in files. All zero: no
     * diagnostics.
     */
    rkau_diagnostic_callback diagnostics;
    /**
     * @brief The most voices that make sound at one time, from 1 to
     * RKAU_MAX_POOL_SIZE. 0 gives RKAU_DEFAULT_MAX_VOICES. A voice plays one
     * sound file. The other playing instances are virtual
     * (RKAU_INSTANCE_STATE_VIRTUAL): rkau_context_update chooses.
     */
    uint32_t max_voices;
    /**
     * @brief The most event instances that exist at one time, with a voice
     * or virtual, from 1 to RKAU_MAX_POOL_SIZE. 0 gives
     * RKAU_DEFAULT_MAX_INSTANCES.
     */
    uint32_t max_instances;
    /**
     * @brief The room of the queue of changes from the game thread to the
     * audio thread, from 1 to RKAU_MAX_POOL_SIZE. 0 gives
     * RKAU_DEFAULT_MAX_COMMANDS. The library rounds it up to a power of two.
     * Changes that do not fit wait for the next rkau_context_update.
     */
    uint32_t max_commands;
    /**
     * @brief The seed of the random values of the context: variant picks,
     * volumes and pitches. The same seed and the same calls give the same
     * sound. 0 gives a fixed default seed.
     */
    uint64_t random_seed;
    /**
     * @brief The callback for notifications, for example when an instance
     * ends. All zero: no notifications.
     */
    rkau_notification_callback notifications;
    /**
     * @brief The stream interface for sound files with the load mode
     * "stream". All zero: such files load with the mode "compressed", with
     * a warning.
     */
    rkau_stream_interface streams;
    /**
     * @brief The most streams that play at one time, from 1 to
     * RKAU_MAX_POOL_SIZE. 0 gives RKAU_DEFAULT_MAX_STREAMS. Each stream has
     * stream_blocks_ahead + 2 blocks of stream_block_size bytes, with the tag
     * RKAU_MEMORY_TAG_STREAM: the blocks ahead, the block that plays, and one
     * block to join packets across the end of the ring; and, with a
     * notification callback, the marker memory of max_stream_markers.
     */
    uint32_t max_streams;
    /**
     * @brief The bytes of one stream read, from RKAU_MIN_STREAM_BLOCK_SIZE to
     * RKAU_MAX_STREAM_BLOCK_SIZE. 0 gives RKAU_DEFAULT_STREAM_BLOCK_SIZE. A
     * packet of an Ogg Vorbis stream must be smaller than one block, and a
     * block of an IMA ADPCM stream (its block align) must be no larger than
     * one block: a stream with a larger block align plays no sound.
     */
    uint32_t stream_block_size;
    /**
     * @brief The blocks that each stream reads ahead of the block that
     * plays, from RKAU_MIN_STREAM_BLOCKS_AHEAD to
     * RKAU_MAX_STREAM_BLOCKS_AHEAD. 0 gives RKAU_DEFAULT_STREAM_BLOCKS_AHEAD.
     * The library asks for the next block only in rkau_context_update, so
     * the blocks ahead must hold the frames that the audio thread renders
     * until the next update and the host completes the read: a block should
     * hold more frames than that time. Each pass of a looped stream ends
     * with a shorter block, and a loop that is shorter than one block takes one
     * block for each pass. All headers of a stream file (the
     * chunks of a WAV file before its samples, the three Vorbis headers)
     * must fit in the blocks ahead and the block that plays; a stream with
     * larger headers plays no sound. When a read is not complete in time,
     * the stream plays silence until it is.
     */
    uint32_t stream_blocks_ahead;
    /**
     * @brief The most Ogg Vorbis and MP3 decoders that work at one time, from
     * 1 to RKAU_MAX_POOL_SIZE. 0 gives RKAU_DEFAULT_MAX_DECODERS. Each instance
     * of an Ogg Vorbis or MP3 file with the load mode "compressed" uses one
     * while it has a voice. When all work, the other instances of such files are
     * virtual. A stream does not use one: it has its own.
     */
    uint32_t max_decoders;
    /**
     * @brief The work memory of one decoder in bytes, from
     * RKAU_MIN_DECODER_MEMORY_SIZE to RKAU_MAX_DECODER_MEMORY_SIZE. 0 gives
     * RKAU_DEFAULT_DECODER_MEMORY_SIZE, which is enough for files from the
     * libvorbis encoder (they need 170 to 220 KiB). A file that needs more
     * does not play: the load gives a warning, except for a stream, which
     * the load cannot read.
     */
    uint32_t decoder_memory_size;
    /**
     * @brief The room of the queue of marker notifications from the audio
     * thread to the game thread, from 1 to RKAU_MAX_POOL_SIZE. 0 gives
     * RKAU_DEFAULT_MAX_MARKERS. The library rounds it up to a power of two.
     * The queue must hold the markers that the voices reach between two
     * calls of rkau_context_update: when it is full, the audio thread drops
     * the new marker. With no notification callback, the context makes no
     * queue and gives no marker notifications.
     */
    uint32_t max_markers;
    /**
     * @brief The most markers that one stream can have, from 1 to
     * RKAU_MAX_POOL_SIZE. 0 gives RKAU_DEFAULT_MAX_STREAM_MARKERS. A stream
     * of a WAV file reads its markers when it opens: one more read of the
     * chunks after its samples, which must fit in stream_block_size bytes.
     * The stream starts when that read is done. A stream with more markers
     * uses the first ones and gives a warning. The warnings about the markers
     * of a stream come at each open of the stream, during
     * rkau_context_update. Each stream has
     * 2 * stream_block_size + 256 * max_stream_markers bytes for its markers,
     * with the tag RKAU_MEMORY_TAG_STREAM. With no notification callback,
     * the context makes no such memory and reads no markers of streams.
     */
    uint32_t max_stream_markers;
    /**
     * @brief The speed of sound for the Doppler pitch of 3D events, in units
     * of the game per second, more than 0 and finite. 0 gives
     * RKAU_DEFAULT_SPEED_OF_SOUND (343, the speed in air in meters per
     * second).
     */
    float speed_of_sound;
    /**
     * @brief The clock for rkau_music_get_beat: the one that gives the times
     * of the input events of the game, for example the one from
     * rkau_sdl3_get_clock. The library reads it at the start and at the end
     * of each rkau_context_render. All zero: rkau_music_get_beat gives an error, and
     * all else works.
     */
    rkau_clock clock;
} rkau_context_desc;

/**
 * @brief Makes a context.
 *
 * @param desc The settings of the context.
 * @param out_context Gets the new context on success, and null on failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT,
 * RKAU_ERROR_INVALID_STRUCT_SIZE, RKAU_ERROR_VERSION_MISMATCH or
 * RKAU_ERROR_OUT_OF_MEMORY.
 */
RKAU_API rkau_result rkau_context_create(const rkau_context_desc* desc, rkau_context** out_context);

/**
 * @brief Destroys a context and releases all of its memory through the host
 * allocator.
 *
 * Call it on the game thread, after the audio thread stopped its calls of
 * rkau_context_render for this context, and after the host completed all
 * stream reads that it took. It closes the open streams.
 *
 * @param context The context, or null. A null context does nothing.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT when a callback of the
 * host calls it during a call of this context (the diagnostics callback of
 * a load, the notification callback of an update, or a stream callback: the
 * call still uses the context) or a stream read is not complete (the host
 * can still write into the memory of the context): then the function does
 * nothing.
 */
RKAU_API rkau_result rkau_context_destroy(rkau_context* context);

/**
 * @brief Renders the next frames of the output. Call it from the audio
 * thread, for example from the callback of the audio device, or from the
 * game thread for an offline render.
 *
 * The function never waits and never allocates memory.
 *
 * @param context The context.
 * @param out_frames Gets `frame_count` frames: interleaved float samples,
 * `channel_count` samples for each frame, in the channel order of
 * rkau_context_desc. Silence is 0. Can be null when `frame_count` is 0. With
 * a null context, the function does not know the size of the buffer, so it
 * does not write to it.
 * @param frame_count The frames to render. Any number.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT.
 */
RKAU_API rkau_result rkau_context_render(rkau_context* context, float* out_frames,
                                         uint32_t frame_count);

/**
 * @brief Moves the game logic of the context forward. Call it once for each
 * frame of the game, on the game thread.
 *
 * It sends the plays and stops since the last update to the audio thread,
 * ends the event instances whose sound stopped, and gives the
 * notifications. First it gives an RKAU_NOTIFICATION_MARKER or
 * RKAU_NOTIFICATION_MARKER_END notification for each marker that the voices
 * reached since the last update, in the order that the audio thread reached
 * them (see rkau_context_desc.max_markers). Then it gives an
 * RKAU_NOTIFICATION_ENDED notification for each instance that ended since
 * the last update; so all markers of an instance come before its "ended"
 * notification. The "ended" notifications come from the states of the
 * instances, not from a queue, so none is ever lost. It opens the streams of
 * new plays, starts the reads of the streams, and closes the streams that
 * ended. It allocates no memory.
 *
 * It also chooses the instances that get the voices of the context
 * (rkau_context_desc.max_voices). Each stream has one. The other voices go
 * to the instances with the highest priority, then to the loudest, then to
 * the oldest. The volume is what the player hears: the volume of the
 * instance with its random value, curves, distance, cone and fades, and the
 * volumes of its bus and the buses above it, with the snapshots and the
 * ducking. When a bus on this way also sends its sound to another bus, the
 * loudest way to the output counts. An instance below -80 dB (a fade in
 * counts at its full volume here) or on a paused bus gets no voice, also
 * when voices are free. An instance keeps its voice until another one of the
 * same priority is 3 dB louder. An instance that gets no voice becomes
 * virtual (RKAU_INSTANCE_STATE_VIRTUAL): its sound fades out over 5 ms, and
 * its play position moves on. When it gets a voice again, its sound fades in
 * over 5 ms at the position that it would have with a voice.
 *
 * @param context The context.
 * @param delta_seconds The game time since the last update, 0 or more. The
 * host controls the time, so that it can pause the game logic. Fades in
 * game time give the volume that "stop_quietest" and the choice of the
 * voices compare; an instance on a paused bus counts as silent. The ducking
 * rules and the fades of the snapshots of the mix (rkau_mix_load) move by
 * this time too, 100 ms at most in one update.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also when the
 * notification callback, or a stream callback of an update or a destroy,
 * calls it).
 */
RKAU_API rkau_result rkau_context_update(rkau_context* context, float delta_seconds);

/**
 * @brief Turns the mono output on or off at the next rkau_context_update,
 * for a player who hears with one ear. A game should give this choice in its
 * settings.
 *
 * With the mono output, front left and front right both play one signal:
 * half of the sum of all speakers, without the low frequency channel. So a
 * stereo output never gets a higher peak. A sound in the middle keeps its
 * level, and a sound that was on one speaker only plays 6 dB quieter there,
 * and as loud on the other one. The low frequency channel plays as before,
 * and the other speakers of 5.1 and 7.1 are silent. The limiter of the master
 * bus works on the mono signal. The change moves over 20 ms, so that it does
 * not click.
 *
 * It is off in a new context, and a mix file does not change it. The library
 * does not save it.
 *
 * @param context The context.
 * @param mono 1 for mono, 0 for the speakers of the context.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for `mono` other than
 * 0 and 1).
 */
RKAU_API rkau_result rkau_context_set_mono(rkau_context* context, uint32_t mono);

/**
 * @brief Sets the time from the rkau_context_render call that asks for a
 * frame to the moment when the player hears it. rkau_music_get_beat needs it,
 * and the sound does not change.
 *
 * It is the sum of the delay of the audio device, which the host knows, and a
 * correction that the player finds with a test in the settings of the game:
 * wireless headphones can add 0.2 seconds. docs/c-api.md has the steps of such
 * a test. It works at once. It is 0 in a new context, and the library does not
 * save it.
 *
 * @param context The context.
 * @param seconds The delay, from 0 to RKAU_MAX_OUTPUT_DELAY.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT.
 */
RKAU_API rkau_result rkau_context_set_output_delay(rkau_context* context, float seconds);

/* ------------------------------------------------------------------------
 * Events
 * ------------------------------------------------------------------------ */

/**
 * @brief Loads an event file (TOML) and the sound files of its events
 * through the file interface of the context.
 *
 * Each event is a table [events.NAME] with these keys, all optional:
 *
 * - `sounds`: a list of paths relative to the folder of the event file, the
 *   variants of the event.
 * - `pick`: how each new instance picks its variant: "random" (the
 *   default), "random_no_repeat" (never the last variant again) or
 *   "sequence" (file order, then again from the first).
 * - `volume_db`: a number, or a list [min, max] for a random value for each
 *   new instance, from -96 to 24. The default is 0.
 * - `pitch_semitones`: a number, or a list [min, max] for a random value
 *   for each new instance, from -24 to 24. The default is 0.
 * - `start_at`: "now" (the default), or "bar", "beat", "half_beat" or
 *   "quarter_beat": the sound waits for the next one of the music
 *   (rkau_music_play) and starts on its exact frame. With no music, it starts
 *   at once.
 * - `fade_in`, `fade_out`: seconds, 0 or more. `fade_out` applies to a
 *   stop with RKAU_FADE_EVENT and to a stop by the instance limit.
 * - `loop`: true plays the picked variant again with no gap until a stop or
 *   until rkau_instance_end_loop.
 * - `loop_start`, `loop_end`: the loop points, for music with an intro: the
 *   first frame of the loop, and the frame after its last one, in frames of
 *   the sound file. The first pass plays from the start of the sound to
 *   `loop_end`, and the next passes from `loop_start` to `loop_end`. The
 *   default is the loop in the sound file (the first forward loop of the
 *   "smpl" chunk of a WAV file, or the comments LOOPSTART with LOOPLENGTH or
 *   LOOPEND of an Ogg Vorbis file), or else the whole sound. A loop has at
 *   least 0.25 seconds in a stream, and 0.01 seconds in a sound in memory
 *   that decodes while it plays; a shorter one gives a warning, and the whole
 *   sound loops.
 * - `loop_exit`, `loop_exit_fade`: how the sound leaves its loop after
 *   rkau_instance_end_loop: "pass_end" (the default) at the end of the pass, or
 *   "now" with a crossfade of `loop_exit_fade` seconds, 0 to 1. The default is
 *   0.01.
 * - `priority`: 0 to 255, the default is 128. When there are more
 *   instances than voices, the ones with the highest priority play, and the
 *   others are virtual (rkau_context_update).
 * - `max_instances`: the most playing instances of the event, 0 (the
 *   default) for no limit. Instances that fade out after a stop do not
 *   count.
 * - `at_limit`: what a play at the limit does: "skip" (the default: the
 *   play gives RKAU_ERROR_INSTANCE_LIMIT), "stop_oldest" or
 *   "stop_quietest" (that instance fades out with `fade_out`). When another
 *   instance of the same or a higher priority needs its voice, the fade out
 *   is at most 5 ms. A virtual instance ends at once.
 * - `load`: the load mode of all sounds of the event: "compressed" (the
 *   default: the file stays in memory and decodes while it plays),
 *   "decoded" (the file decodes at load) or "stream" (the file comes in
 *   blocks through the stream interface while it plays). A PCM or float
 *   WAV file with the mode "compressed" decodes at load; an IMA ADPCM WAV
 *   file stays in memory and decodes while it plays, with no decoder of
 *   max_decoders. One file with two load modes loads twice.
 * - `bus`: the name of a bus of the mix file (rkau_mix_load). The default
 *   is "master". An event whose bus is not in the mix plays on the master
 *   bus, with a warning: at rkau_mix_load for an event that loaded before
 *   the mix, and at this load after it. Before a mix loads, the event plays
 *   on the master bus with no warning.
 * - `params`: the game parameters of the event, at most 8, each a table
 *   [events.NAME.params.PARAM]. A number parameter has `range` = [min, max]
 *   (min less than max, both at most 3.4e38 in size, the float limit),
 *   `default` (a number in the range; the default is min) and `smoothing`
 *   (the seconds that a change across the full range takes, 0 or more; the default 0 applies a
 * change at the next update). A named parameter has `values` = a list of 1 to 32 different names
 * and `default` (one of them; the default is the first). The game finds a parameter with
 * rkau_param_find and sets it with rkau_event_set_param and rkau_instance_set_param. One parameter
 * name has one kind in all event files: a parameter with a range whose name has values in an
 * earlier event (or the other way) is an error.
 * - `curves`: a list of at most 16 tables [[events.NAME.curves]], each with
 *   `param` (a number parameter of the event), `target` ("volume_db",
 *   "pitch_semitones", "low_pass_hz" or "high_pass_hz") and `points` (1 to
 *   64 pairs [x, y], x in the range and going up; y from -96 to 24 dB, from
 *   -24 to 24 semitones, or from 10 to 20000 Hz). Between two points the
 *   value moves in a straight line in dB, in semitones, or in octaves for
 *   Hz. Before the first point and after the last one, it stays at the
 *   value of that point. The dB and semitone values of all curves add to
 *   the random `volume_db` and `pitch_semitones` of the instance, and each
 *   sum stays inside the limits of its key. A voice of an event with a
 *   "low_pass_hz" or "high_pass_hz" curve has a 2-pole Butterworth filter
 *   (12 dB per octave), with the lowest low-pass cutoff and the highest
 *   high-pass cutoff of the curves, at most 0.45 times the sample rate of
 *   the context. A change of a voice value moves over 5 ms in the mixer,
 *   and a cutoff moves at most one octave in each 5 ms.
 * - `sound_sets`: a table with `param` (a named parameter of the event) and
 *   a list of paths for each value of the parameter that has its own
 *   variants, in the form of `sounds`. A play uses the sound set of the
 *   value of the parameter at the play, or the `sounds` of the event for a
 *   value with no set. Each set picks its variants on its own (`pick`).
 *   The other keys of the event apply to all sets. A value named "param"
 *   cannot have a set, because `param` is a key of the table.
 * - `spatial`: a table that makes the event a 3D event: it pans to the
 *   direction of its place (rkau_instance_set_position) from the listener
 *   (rkau_listener_set). An event with no such table is 2D and does not
 *   pan. A 3D event plays the mono mix of a stereo file, and no 3D sound
 *   goes to the center or low frequency channel. Its keys, all optional:
 *   `min_distance` and `max_distance` (more than 0, min less than max; the
 *   defaults are 1 and 100); `attenuation`: "inverse" (the default:
 *   min_distance / distance, at most 1, and the value of max_distance
 *   after it), "linear" (from 1 at min_distance to 0 at max_distance) or a
 *   list of 1 to 64 points [distance, dB] (distances 0 or more and going
 *   up, dB from -96 to 0, a straight line in dB between two points, the
 *   value of the first or last point outside them; min_distance and
 *   max_distance are then an error); `doppler`: the Doppler amount from 0
 *   (off) to 10, the default is 1 (see rkau_context_desc.speed_of_sound);
 *   the Doppler pitch stays from -12 to 12 semitones, and with the
 *   `pitch_semitones` and the curves, from -24 to 24; `cone_inner_degrees`
 *   and `cone_outer_degrees`: full angles around the forward direction of
 *   the instance from 0 to 360, inner at most outer, the default 360 (no
 *   cone); `cone_outer_volume_db`: the volume outside the outer angle, from
 *   -96 to 0, the default 0. Between the two angles the volume moves in a
 *   straight line in dB. The distance and cone volume counts for
 *   `stop_quietest` and for the choice of the voices.
 *
 * Each piece of music is a table [music.NAME], for rkau_music_play. Its keys:
 *
 * - `bpm`: the beats per minute, from 20 to 400. It must be there.
 * - `beats_per_bar`: a whole number from 1 to 16, the default is 4.
 * - `volume_db`: from -96 to 24, the default is 0.
 * - `load`: as for an event, but the default is "stream".
 * - `bus`: as for an event.
 * - `params`: at most 8 number parameters, as for an event, for
 *   rkau_music_set_param.
 * - `sections`: 1 to 32 tables [music.NAME.sections.SECTION]. The first one
 *   is the start section. Its keys: `bars` (a whole number from 1 to 1024,
 *   which must be there), `layers` (a list of 1 to 8 tables, each with
 *   `sound`, the path of its sound file, `volume_db` from -96 to 24, the
 *   default is 0, and `curves`, at most 16, as for an event but on the
 *   parameters of the piece and only with the target "volume_db"), and `bpm` and `beats_per_bar`,
 * whose defaults are the values of the piece. A section takes 0.25 seconds or more. These keys tell
 * how the music goes to a section and leaves it: `change_at` (when it can start: "bar", the
 * default, or "beat", at the next one of the section that plays, "end", at the end of that section,
 * or "now"), `fade_in` (seconds, the default is 0), `fade_out` (seconds, when the music leaves the
 * section before its end, the default is 0.4), `loop` (with false the section plays once and the
 * music ends, the default is true) and `next` (the name of the section of the piece that follows
 * after one pass; `loop` cannot be true then).
 *
 * A section repeats after `bars` * `beats_per_bar` * 60 / `bpm` seconds,
 * rounded down to a whole frame of its sound files. The part of a file after
 * it plays only when the music leaves the section at its end, and a file that
 * is shorter is silent up to the end of the section, with a warning. All
 * layers of a section must have one sample rate: the section plays without a
 * layer that has another one than the first, with a warning. The loop points
 * and the markers of the files have no effect.
 *
 * A sound file is a WAV file with 16-bit or 24-bit PCM, 32-bit float or
 * 4-bit IMA ADPCM samples, an Ogg Vorbis file or an MP3 file, with 1 or 2
 * channels and 1000 to 384000 frames per second. The comment header of a
 * Vorbis file must fit in one Ogg page (about 64 KB, so no large cover image).
 * A build without RKAU_BUILD_OPTION_VORBIS cannot decode Ogg Vorbis files.
 *
 * An MP3 file has Layer III audio of MPEG 1, 2 or 2.5 with a constant or a
 * variable bit rate, but not in free format. Tags of any size are left out,
 * and so is the silence that the encoder added, when the file tells it (the
 * header of LAME and FFmpeg). A damaged part is left out too: the sound goes
 * on with the next good MP3 frame. With the load mode "stream" and a variable
 * bit rate, a start position of a sound that does not loop is only near the
 * frame, and the first play of a looped sound or of a layer of music counts the
 * MP3 frames up to its loop end before it starts. With a constant bit rate, all
 * places are exact, and a file with the header of LAME or FFmpeg needs no
 * count. A decoder of an MP3 file uses about 17 KB of the stack of the thread
 * that calls rkau_context_render.
 * A build without RKAU_BUILD_OPTION_MP3 cannot decode MP3 files.
 *
 * The markers of a WAV file are the cue points of its "cue " chunk, with the
 * names ("labl") and region lengths ("ltxt") of its LIST "adtl" chunk
 * (RKAU_NOTIFICATION_MARKER). The diagnostics callback gets each warning
 * and error. A missing or broken sound file (also an IMA ADPCM block with a
 * step index above 88), or a Vorbis or MP3 file that needs more than
 * decoder_memory_size, is a warning: the event loads without that variant.
 * Markers after the last frame, regions past it, marker names that are not
 * UTF-8 and a "cue " chunk or LIST "adtl" chunk that the end of the file
 * cuts are warnings too: the marker is not used, the region ends at the
 * last frame, the name is empty, the markers, names and regions of the cut
 * chunk are not used. For a stream, the load only checks
 * that the host can open the file: a broken stream plays no sound, and a
 * stream plays a step index above 88 as 88. The mode
 * "stream" with no stream interface is a warning, and the file loads with
 * the mode "compressed". An event with no usable variant loads and plays no
 * sound. A known key with a wrong type or value is an error. On failure,
 * the context does not change.
 *
 * @param context The context.
 * @param path The path of the event file (UTF-8, `path_length` bytes, with
 * no terminating zero), as the file interface takes it.
 * @param path_length The length of `path` in bytes.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also when the context has
 * no file interface, the path is loaded already, or the diagnostics callback
 * of a load calls it), RKAU_ERROR_FILE_READ, RKAU_ERROR_INVALID_FILE or
 * RKAU_ERROR_OUT_OF_MEMORY.
 */
RKAU_API rkau_result rkau_event_file_load(rkau_context* context, const char* path,
                                          size_t path_length);

/**
 * @brief Finds a sound event by its name. Call it once, not for each frame.
 *
 * @param context The context.
 * @param name The name of the event (UTF-8, `name_length` bytes, with no
 * terminating zero).
 * @param name_length The length of `name` in bytes.
 * @param out_event Gets the id of the event, or 0 on failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT or RKAU_ERROR_NOT_FOUND.
 */
RKAU_API rkau_result rkau_event_find(rkau_context* context, const char* name, size_t name_length,
                                     rkau_event_id* out_event);

/**
 * @brief Plays a new instance of a sound event. The sound starts at the next
 * rkau_context_update, or at the next bar or beat of the music when the event
 * has the key `start_at`. A stream starts at the first update after its first
 * blocks are read. The first play of a looped MP3 stream with a variable bit
 * rate, or with no header of LAME or FFmpeg, starts later: it reads the file up
 * to the loop end first. The first play of an Ogg Vorbis stream reads the end of
 * the file for its length (rkau_instance_get_length), so it starts about one
 * update later. A WAV stream also reads the chunks after its samples first, for
 * its markers when the context has a notification callback
 * (rkau_context_desc.max_stream_markers), and for its loop points when the
 * event loops and has none.
 *
 * The play picks a variant and draws the random volume and pitch, in this
 * order, from the random values of the context (rkau_context_desc,
 * `random_seed`). At the instance limit of the event, it skips or stops an
 * instance as `at_limit` says. A play needs no free voice: when there is
 * none for the new instance, it starts virtual (rkau_context_update). When
 * the sound needs the decoder of another one, it starts at the first update
 * after the 5 ms fade out of that one. A play that fails changes nothing and
 * draws no random value.
 *
 * @param context The context.
 * @param event An id from rkau_event_find.
 * @param out_instance Gets the handle of the new instance, or 0 on failure.
 * Can be null when the host does not need the handle (fire and forget).
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also from a stream
 * callback), RKAU_ERROR_POOL_FULL (no free instance: an instance that ended
 * keeps its slot until the next rkau_context_update gives its notification;
 * or, for an event with a stream, no free stream, or streams on all voices)
 * or RKAU_ERROR_INSTANCE_LIMIT.
 */
RKAU_API rkau_result rkau_event_play(rkau_context* context, rkau_event_id event,
                                     rkau_instance* out_instance);

/**
 * @brief Plays a new instance of a sound event, as rkau_event_play does, but
 * starts in the middle of the sound. A game uses it to go on with music where
 * it stopped, with a value of rkau_instance_get_play_position.
 *
 * The sound starts at the frame of the sound file that is nearest to
 * `start_seconds`. For an exact frame, give `frame / sample_rate` as a double,
 * for example `529200 / 44100.0`. The start has a fade in of 5 ms, so that it
 * does not click, or the `fade_in` of the event when that is longer.
 *
 * After the end of the sound, the instance ends at the next
 * rkau_context_update, with its "ended" notification. A position after the
 * loop end plays the rest of the sound once, with no loop. When the loop ends
 * at the end of the sound, a position after it goes on inside the loop: at the
 * place where the sound would be after that time. A stream of a decoder
 * plug-in that gives no frame count does not know its end before the voice is
 * there: a position after it gives the loop start of a sound that loops, or
 * the end of one that does not.
 *
 * A marker region with the start position in it gives its start
 * (RKAU_NOTIFICATION_MARKER). The other markers before the start position give
 * nothing. A stream reads its first blocks again at the position, and for an
 * Ogg Vorbis or MP3 file a few more to find it, so it can start some updates
 * later than from position 0. An MP3 stream with a variable bit rate that does
 * not loop starts only near the position: the error can be more than one second
 * in a long file.
 *
 * @param context The context.
 * @param event An id from rkau_event_find.
 * @param start_seconds The start position in seconds of the sound file with no
 * pitch change, 0 or more.
 * @param out_instance Gets the handle of the new instance, or 0 on failure.
 * Can be null when the host does not need the handle.
 * @return The results of rkau_event_play. RKAU_ERROR_INVALID_ARGUMENT also for
 * a position below 0 and one that is not finite.
 */
RKAU_API rkau_result rkau_event_play_at(rkau_context* context, rkau_event_id event,
                                        double start_seconds, rkau_instance* out_instance);

/* ------------------------------------------------------------------------
 * Game parameters
 * ------------------------------------------------------------------------ */

/**
 * @brief Names a game parameter of the events and the music of a context. One
 * id is for all events and pieces of music that have a parameter with the same
 * name. 0 is never a parameter id.
 */
typedef uint32_t rkau_param_id;

/**
 * @brief Finds a game parameter by its name (`params` in
 * rkau_event_file_load). Call it once, not for each frame.
 *
 * @param context The context.
 * @param name The name of the parameter (UTF-8, `name_length` bytes, with
 * no terminating zero).
 * @param name_length The length of `name` in bytes.
 * @param out_param Gets the id of the parameter, or 0 on failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT or RKAU_ERROR_NOT_FOUND
 * (no loaded event or piece of music has a parameter with this name).
 */
RKAU_API rkau_result rkau_param_find(rkau_context* context, const char* name, size_t name_length,
                                     rkau_param_id* out_param);

/**
 * @brief Finds the number of a value name of a named parameter, for
 * rkau_event_set_param and rkau_instance_set_param. One number is for the
 * name in all events that have the parameter. Call it once, not for each
 * frame.
 *
 * @param context The context.
 * @param param An id from rkau_param_find.
 * @param name The value name (UTF-8, `name_length` bytes, with no
 * terminating zero).
 * @param name_length The length of `name` in bytes.
 * @param out_value Gets the number of the value, 1 or more, or 0 on failure:
 * 0 is never a value number.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for an id that
 * rkau_param_find never gave) or RKAU_ERROR_NOT_FOUND (no loaded event has
 * this value name for the parameter).
 */
RKAU_API rkau_result rkau_param_find_value(rkau_context* context, rkau_param_id param,
                                           const char* name, size_t name_length,
                                           uint32_t* out_value);

/**
 * @brief Sets the start value of a game parameter for the later plays of a
 * sound event. Each play copies the start values of its event; until the
 * game sets one, the start value is the `default` of the parameter. The
 * value of a named parameter is a number from rkau_param_find_value.
 *
 * @param context The context.
 * @param event An id from rkau_event_find.
 * @param param An id from rkau_param_find.
 * @param value A number in the range of the parameter (the float nearest to
 * an end of the range counts as that end), or a value number.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for an id that a
 * find never gave, a value outside the range, NaN, a value number that
 * the event does not have, and a call from a stream callback) or
 * RKAU_ERROR_NOT_FOUND (the event has no such parameter). On failure,
 * nothing changes.
 */
RKAU_API rkau_result rkau_event_set_param(rkau_context* context, rkau_event_id event,
                                          rkau_param_id param, float value);

/**
 * @brief Sets the value of a game parameter of an event instance. Before
 * the instance starts, the value applies at once. It starts at the next
 * rkau_context_update, or on a paused bus at the first one after the resume
 * (a stream does not wait for it). After the start, a number value moves to
 * the new value at the speed of the `smoothing` of the parameter, in each
 * rkau_context_update, and the curves of the event change the voice. A named value changes no sound
 * that plays: the sound set is picked at the play.
 *
 * @param context The context.
 * @param instance A handle from rkau_event_play or rkau_file_play.
 * @param param An id from rkau_param_find.
 * @param value A number in the range of the parameter, or a value number.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (as for
 * rkau_event_set_param, and for the handle 0 and a handle that
 * the library never gave), RKAU_ERROR_STALE_HANDLE or
 * RKAU_ERROR_NOT_FOUND (the event of the instance has no such parameter).
 * On failure, nothing changes.
 */
RKAU_API rkau_result rkau_instance_set_param(rkau_context* context, rkau_instance instance,
                                             rkau_param_id param, float value);

/* ------------------------------------------------------------------------
 * Event instances
 * ------------------------------------------------------------------------ */

/**
 * @brief A fade time for rkau_instance_stop and rkau_bus_stop_all: the
 * `fade_out` of the event of the instance. An instance of rkau_file_play has no
 * event, so it stops at once.
 */
#define RKAU_FADE_EVENT (-1.0f)

/**
 * @brief Stops an event instance with a fade out. The fade starts at the
 * next rkau_context_update. A second stop starts a new fade from the volume
 * at that time.
 *
 * @param context The context.
 * @param instance A handle from rkau_event_play or rkau_file_play.
 * @param fade_seconds The time of the fade, 0 or more, or RKAU_FADE_EVENT for
 * the `fade_out` of the event. The volume goes down in a straight line to
 * 0. 0 stops the instance at once. A virtual instance ends at once, and an
 * instance that loses its voice in the fade (rkau_context_update) ends after
 * 5 ms.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also from a stream
 * callback) or RKAU_ERROR_STALE_HANDLE.
 */
RKAU_API rkau_result rkau_instance_stop(rkau_context* context, rkau_instance instance,
                                        float fade_seconds);

/**
 * @brief Ends the loop of an event instance: it leaves its loop, plays the
 * part of its sound after the loop end once, and ends with its "ended"
 * notification. The change goes to the audio thread at the next
 * rkau_context_update.
 *
 * The key `loop_exit` of the event tells how the sound leaves the loop. With
 * `pass_end`, the default, the pass that plays goes on to the loop end. With
 * `now`, the sound crosses over to the part after the loop end at once, in the
 * time of the key `loop_exit_fade`. A loop with no part after it ends after
 * the pass that plays, or fades out in that time.
 *
 * A paused instance leaves its loop after the resume. Until it ends, the
 * instance is a playing one: it counts for `max_instances` of its event, and
 * rkau_instance_stop fades it out. The call changes nothing for a sound that
 * does not loop, for one that leaves its loop already and for an instance that
 * fades out after a stop.
 *
 * @param context The context.
 * @param instance A handle from rkau_event_play or rkau_file_play.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for the handle 0, for
 * a handle that the library never gave, and from a stream callback) or
 * RKAU_ERROR_STALE_HANDLE.
 */
RKAU_API rkau_result rkau_instance_end_loop(rkau_context* context, rkau_instance instance);

/**
 * @brief Pauses or resumes one event instance at the next
 * rkau_context_update, with a ramp of 5 ms so that it does not click. The
 * other sounds of its bus play on.
 *
 * A paused instance makes no sound and keeps its play position, and it plays
 * on from there after the resume. An instance that did not start waits at its
 * first frame. The pause of the instance and the pause of its bus
 * (rkau_bus_set_paused) are apart: it plays only when both are off.
 *
 * As on a paused bus, a paused instance is virtual
 * (RKAU_INSTANCE_STATE_VIRTUAL) and gives its voice to other sounds; only a
 * stream keeps its voice. It counts for `max_instances` of its event, and it
 * ducks no bus. A stop ends it at once with no fade, and a pause ends an
 * instance that fades out after a stop.
 *
 * @param context The context.
 * @param instance A handle from rkau_event_play or rkau_file_play.
 * @param paused 1 to pause, 0 to resume. A pause of a paused instance changes
 * nothing.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for the handle 0, for
 * a handle that the library never gave, for `paused` other than 0 and 1,
 * and from a stream callback) or RKAU_ERROR_STALE_HANDLE.
 */
RKAU_API rkau_result rkau_instance_set_paused(rkau_context* context, rkau_instance instance,
                                              uint32_t paused);

/** @brief The state of an event instance. */
typedef uint32_t rkau_instance_state;
enum {
    /**
     * @brief The instance ended: its sound finished, it stopped, or it never
     * started. Its handle is stale.
     */
    RKAU_INSTANCE_STATE_ENDED = 0,
    /**
     * @brief The instance plays with a voice, or starts at the next
     * rkau_context_update, or at a beat of the music (the key `start_at`).
     */
    RKAU_INSTANCE_STATE_PLAYING = 1,
    /**
     * @brief The instance plays with no real voice, so it makes no sound: there
     * are more instances than voices, or the player cannot hear it
     * (rkau_context_update). Its play position, loops and parameters move
     * on (for a paused instance and on a paused bus, the position waits for
     * the resume), it gives
     * its markers and its "ended" notification, and it counts for
     * `max_instances` of its event. It ducks no bus. It gets a voice again
     * with no call of the host. A stop ends it at once. An instance with
     * the load mode "stream" is never virtual.
     */
    RKAU_INSTANCE_STATE_VIRTUAL = 2,
    /** @brief The instance fades out after a stop, and then ends. */
    RKAU_INSTANCE_STATE_STOPPING = 3
};

/**
 * @brief Gives the state of an event instance, as the game thread knows it.
 * The function does no work with the audio thread: the state changes only at
 * a play, rkau_instance_stop, rkau_bus_stop_all and
 * rkau_context_update, and at rkau_instance_set_paused and
 * rkau_bus_set_paused for an instance that did not start.
 *
 * @param context The context.
 * @param instance A handle from rkau_event_play or rkau_file_play. A handle of
 * an instance that ended gives RKAU_INSTANCE_STATE_ENDED, not an error.
 * @param out_state Gets the state, or RKAU_INSTANCE_STATE_ENDED on failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for the handle 0 and
 * for a handle that the library never gave).
 */
RKAU_API rkau_result rkau_instance_get_state(rkau_context* context, rkau_instance instance,
                                             rkau_instance_state* out_state);

/**
 * @brief Gives the play position of an event instance: how far it is in its
 * sound file. rkau_event_play_at, or the start position of rkau_file_play, can
 * start the sound there again, also in a later run of the game: read the
 * position before the stop, as an instance that ended has none.
 *
 * The position is in seconds of the sound file, so a pitch change does not
 * change its unit, and in a loop it goes back at each pass. It is the position
 * after the last rkau_context_render: the player hears it later, by the delay
 * of the output device. It stands still in a pause and moves on for a virtual
 * instance. Before the start of the instance, it is the start position of the
 * play. A saved game must keep the full double: as text, it needs 17
 * significant digits.
 *
 * @param context The context.
 * @param instance A handle from rkau_event_play or rkau_file_play.
 * @param out_seconds Gets the position, or 0 on failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for the handle 0 and
 * for a handle that the library never gave) or RKAU_ERROR_STALE_HANDLE.
 */
RKAU_API rkau_result rkau_instance_get_play_position(rkau_context* context, rkau_instance instance,
                                                     double* out_seconds);

/** @brief How well the library knows the length of a sound. */
typedef uint32_t rkau_length_kind;
enum {
    /**
     * @brief The length is not known: the first blocks of the stream are not
     * there yet, or its file does not tell it.
     */
    RKAU_LENGTH_UNKNOWN = 0,
    /** @brief The length is right to the sample. */
    RKAU_LENGTH_EXACT = 1,
    /**
     * @brief The length can be wrong: the file does not tell it, and the
     * library calculated it from the size of the file. For a progress bar, and
     * not for the end of the sound.
     */
    RKAU_LENGTH_ESTIMATE = 2
};

/**
 * @brief Gives the length of the sound file of an event instance, for example
 * to show the time that is left.
 *
 * It is the length of the whole file in seconds, as
 * rkau_instance_get_play_position counts them: a pitch change, a loop and the
 * start position do not change it. The silence that an MP3 encoder adds does
 * not count, when the file tells it.
 *
 * A sound in memory has an exact length. A stream has the kind
 * RKAU_LENGTH_UNKNOWN until its first blocks are there, some updates after the
 * play. Then:
 *
 * - WAV: exact.
 * - Ogg Vorbis: exact. The first play of the file reads the end of the file for
 *   it. When that read fails, the length stays unknown, and a file that lost its
 *   end gives an estimate.
 * - MP3: exact when the header of the encoder has the count of the frames and
 *   fits the file, or when the first blocks have the whole file. Else it is an estimate from the
 *   size of the file and the bit rate of its first frames, which can be far off
 *   for a variable bit rate. It gets exact when a loop needs a count of all
 *   frames.
 * - A decoder plug-in: exact when it gives a frame count, else unknown.
 *
 * @param context The context.
 * @param instance A handle from rkau_event_play or rkau_file_play.
 * @param out_seconds Gets the length, or 0 on failure and for
 * RKAU_LENGTH_UNKNOWN.
 * @param out_kind Gets the kind of the length, or RKAU_LENGTH_UNKNOWN on
 * failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for the handle 0 and
 * for a handle that the library never gave) or RKAU_ERROR_STALE_HANDLE.
 */
RKAU_API rkau_result rkau_instance_get_length(rkau_context* context, rkau_instance instance,
                                              double* out_seconds, rkau_length_kind* out_kind);

/* ------------------------------------------------------------------------
 * 3D sound
 * ------------------------------------------------------------------------ */

/**
 * @brief A point or a direction in the 3D space of the game.
 *
 * The space is right-handed: when forward is -Z and up is +Y, right is +X.
 * Distances and speeds are in the units of the game.
 *
 * This struct is frozen: it never changes, so it has no struct_size.
 */
typedef struct rkau_vector3 {
    float x;
    float y;
    float z;
} rkau_vector3;

/**
 * @brief The listener: the point and the directions from which the player
 * hears the 3D events. A context has one listener. Until the first
 * rkau_listener_set, it is at 0,0,0, looks to -Z with +Y up, and does not
 * move.
 *
 * Set all fields to zero first, then set struct_size to
 * sizeof(rkau_listener).
 */
typedef struct rkau_listener {
    /** @brief sizeof(rkau_listener). */
    uint32_t struct_size;
    rkau_vector3 position;
    /**
     * @brief The direction in which the listener looks, of any length. Zero
     * here and in `up` gives the default directions.
     */
    rkau_vector3 forward;
    /**
     * @brief The up direction of the listener, of any length. It need not be
     * at 90 degrees to `forward`: the library turns it to 90 degrees.
     */
    rkau_vector3 up;
    /** @brief The speed and direction of the listener, for the Doppler pitch. */
    rkau_vector3 velocity;
} rkau_listener;

/**
 * @brief Sets the listener. The change applies at the next
 * rkau_context_update, to all 3D instances; the last call before an update
 * is the one that applies.
 *
 * @param context The context.
 * @param listener The new listener.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for a value that is
 * not finite, for a zero `forward` or `up` when the other is not zero, for
 * parallel or almost parallel `forward` and `up`, and for a call from a
 * stream callback) or
 * RKAU_ERROR_INVALID_STRUCT_SIZE. On failure, nothing changes.
 */
RKAU_API rkau_result rkau_listener_set(rkau_context* context, const rkau_listener* listener);

/**
 * @brief The place of a 3D event instance: where it is, how it moves and
 * where it points.
 *
 * Set all fields to zero first, then set struct_size to
 * sizeof(rkau_instance_position).
 */
typedef struct rkau_instance_position {
    /** @brief sizeof(rkau_instance_position). */
    uint32_t struct_size;
    rkau_vector3 position;
    /** @brief The speed and direction of the sound, for the Doppler pitch. */
    rkau_vector3 velocity;
    /**
     * @brief The direction of the sound cone of the event, of any length.
     * Zero means no direction: the cone does not change the volume.
     */
    rkau_vector3 forward;
} rkau_instance_position;

/**
 * @brief Sets the place of an event instance. Before the instance starts
 * (rkau_context_update), the place applies at once, so the sound starts
 * there. After it, the place applies at the next rkau_context_update. A new
 * instance is at 0,0,0, does not move, and has no direction. For an event
 * that is not 3D (no `spatial` table), the place changes no sound.
 *
 * @param context The context.
 * @param instance A handle from rkau_event_play or rkau_file_play.
 * @param position The new place.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for a value that is
 * not finite, the handle 0, a handle that the library never gave, and a
 * call from a stream callback), RKAU_ERROR_INVALID_STRUCT_SIZE or
 * RKAU_ERROR_STALE_HANDLE. On failure, nothing changes.
 */
RKAU_API rkau_result rkau_instance_set_position(rkau_context* context, rkau_instance instance,
                                                const rkau_instance_position* position);

/* ------------------------------------------------------------------------
 * Mix
 * ------------------------------------------------------------------------ */

/**
 * @brief Names a bus of a context. 0 is never a bus id.
 */
typedef uint32_t rkau_bus_id;

/**
 * @brief Names a snapshot of the mix of a context. 0 is never a snapshot id.
 */
typedef uint32_t rkau_snapshot_id;

/**
 * @brief Loads the mix file (TOML) of the context through its file
 * interface: the bus tree, the volume, filters, reverb and sends of each
 * bus, the limiter of the master bus, the ducking rules, and the snapshots. A context has one mix:
 * a second load gives RKAU_ERROR_INVALID_ARGUMENT. Without a mix, the context has only the master
 * bus, with no effects.
 *
 * Each bus is a table [bus.NAME] with these keys, all optional:
 *
 * - `parent`: the name of the parent bus. The default is "master". The
 *   master bus always exists and has no parent; a table [bus.master] can
 *   set its other keys.
 * - `volume_db`: from -96 to 24. The default is 0.
 * - `low_pass_hz`, `high_pass_hz`: the cutoff of a 12 dB per octave
 *   Butterworth filter, from 10 Hz to 0.45 times the sample rate. No key
 *   gives no filter.
 *
 * The master bus can have a limiter, a table [bus.master.limiter] with
 * `ceiling_db` (from -60 to 0, the default is -1) and `release_ms` (from 1
 * to 10000, the default is 100). The limiter keeps each sample of the
 * output at or under the ceiling, with the same gain for all channels. It
 * looks 1.5 ms ahead, so it delays the output by 1.5 ms.
 *
 * A bus other than the master bus can have a reverb, a table
 * [bus.NAME.reverb] with these keys, all optional. The bus then plays only
 * the echoes of its sound, on all channels except the center and the low
 * frequency channel. Each reverb needs about 215 KiB of memory at 48 kHz.
 *
 * - `decay_seconds`: the time in which the low frequencies of the echoes
 *   fall by 60 dB, from 0.1 to 20. The default is 1.5.
 * - `room_size`: the time between the echoes, from 0 (a small room) to 1 (a
 *   large hall). The default is 0.5.
 * - `damping`: how much faster the high frequencies fall, from 0 (not
 *   faster) to 1 (at 5 kHz in about a tenth of the time). The default is
 *   0.5.
 * - `pre_delay_ms`: the time before the first echo, on top of the one of
 *   the room size, from 0 to 200. The default is 10.
 *
 * A bus other than the master bus can have sends, a table [bus.NAME.sends]
 * with one key for each other bus that also gets its sound, for example
 * `hall = -12`: the level in dB, from -96 to 24. A send takes the sound
 * after the filters, the reverb and the volume of the bus.
 *
 * A ducking rule makes a bus quieter while another one plays. Each rule is a
 * table [[ducking]], at most 64 of them, with these keys:
 *
 * - `when`: the name of the bus that starts the rule. It plays while an
 *   instance plays on it or on a bus below it. Instances that are paused,
 *   or that fade out after a stop, do not count.
 * - `target`: the name of the bus that gets quieter. It is not the bus
 *   `when`, and none of the two is below the other.
 * - `amount_db`: how much quieter, from 0 to 96. `when`, `target` and this
 *   key must be there.
 * - `attack_ms`, `release_ms`: the time to the full amount, and the time
 *   back, from 0 to 10000. The defaults are 100 and 500. The time is the
 *   game time of rkau_context_update, and one update moves a rule by 100 ms
 *   at most. Of the rules with the same target, the one that makes it the
 *   quietest counts.
 *
 * A snapshot sets values of buses while the game has it active
 * (rkau_snapshot_set_active), for example for a pause menu. Each snapshot is
 * a table [snapshot.NAME], at most 64 of them, with these keys, all optional:
 *
 * - `fade_ms`: the time from no effect to the full one, and back, from 0 to
 *   60000. The default is 500. The time is the game time of
 *   rkau_context_update, and one update moves a fade by 100 ms at most.
 * - `priority`: a whole number from 0 to 255. The default is 128.
 *
 * A table [snapshot.NAME.bus.BUS] gives the values that the snapshot sets on
 * a bus: `volume_db`, `low_pass_hz` and `high_pass_hz`, and in a table
 * `reverb` the `decay_seconds` and `damping` of a bus with a reverb, each
 * with the limits of the key of the bus. Such a value takes the place of the
 * one of the bus and does not add to it; a value that the snapshot does not
 * give stays. The other keys of a bus cannot change, and are an error: to
 * change the room of a reverb, fade between two buses with a reverb.
 *
 * Active snapshots apply in the order of their priority, the highest last,
 * and in file order for the same priority: each one moves a value from the
 * result of the snapshots before it to its own value, as far as its fade is.
 * A volume moves in a straight line as a linear gain, a cutoff in octaves,
 * and a reverb value in a straight line. A filter that the bus does not have
 * starts fully open, and is off again after the fade back. The ducking rules
 * lower a volume that a snapshot sets too.
 *
 * A mix has at most 256 buses, the master bus included, and at most 16
 * levels. An unknown bus, a loop of parents or sends, a limiter on another
 * bus and a known key with a wrong type or value are errors: the diagnostics
 * callback gets each one with its file, line and column, and the context
 * does not change. An unknown key is a warning.
 *
 * Volume changes, pauses and resumes of a bus ramp over 5 ms, so that they
 * do not click. Instances that play when the mix loads stay on the master
 * bus; new instances play on the bus of their event. Load the mix before
 * the events play: the filters and the limiter of the master bus start with
 * no state, so a mix load while the output plays can click once (a limiter
 * starts with 1.5 ms of silence).
 *
 * @param context The context.
 * @param path The path of the mix file (UTF-8, `path_length` bytes, with no
 * terminating zero), as the file interface takes it.
 * @param path_length The length of `path` in bytes.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also when the context has
 * no file interface, a mix is loaded already, or a callback of a load, an
 * update, a destroy or a stream calls it), RKAU_ERROR_FILE_READ,
 * RKAU_ERROR_INVALID_FILE or RKAU_ERROR_OUT_OF_MEMORY.
 */
RKAU_API rkau_result rkau_mix_load(rkau_context* context, const char* path, size_t path_length);

/**
 * @brief Finds a bus by its name. Call it once, not for each frame. The
 * master bus has an id also when no mix is loaded, and keeps it after the
 * load.
 *
 * @param context The context.
 * @param name The name of the bus (UTF-8, `name_length` bytes, with no
 * terminating zero).
 * @param name_length The length of `name` in bytes.
 * @param out_bus Gets the id of the bus, or 0 on failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT or RKAU_ERROR_NOT_FOUND.
 */
RKAU_API rkau_result rkau_bus_find(rkau_context* context, const char* name, size_t name_length,
                                   rkau_bus_id* out_bus);

/**
 * @brief Pauses or resumes a bus and all buses below it. The change starts
 * at the next rkau_context_update.
 *
 * The voices of a paused bus fade out over 5 ms, then stop and keep their
 * play position; after a resume, they fade in over 5 ms and play on from
 * that position. New instances on a paused bus start paused, also while
 * the bus fades out: they wait at their first frame for the resume. The
 * instances on a paused bus are virtual (RKAU_INSTANCE_STATE_VIRTUAL), so
 * that their voices are free for other sounds, but they keep their play
 * position; only streams keep their voices. The filters of the buses
 * keep running, so that their sound dies away. A paused bus still plays the
 * sends that other buses give it, and the echoes of its reverb: to silence
 * those, pause the buses that send. A stop of an instance that
 * makes no sound because of a pause (also one that waits for the resume)
 * ends it at once, also when the bus resumes in an update before the next
 * render. An instance that fades out for a stop while its bus fades out for
 * a pause ends at the end of its stop fade or of the 5 ms fade out of the
 * bus, which comes first.
 *
 * @param context The context.
 * @param bus An id from rkau_bus_find.
 * @param paused 1 to pause, 0 to resume.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for a bus id that
 * rkau_bus_find never gave, and for `paused` other than 0 and 1).
 */
RKAU_API rkau_result rkau_bus_set_paused(rkau_context* context, rkau_bus_id bus, uint32_t paused);

/**
 * @brief Sets the player volume of a bus, for example for a volume slider of
 * a settings screen. The change starts at the next rkau_context_update and
 * moves in a straight line over 20 ms, so that it does not click.
 *
 * The bus plays at its volume of the mix file, times the player volume. So
 * the snapshots, the ducking and a reload of the mix file change the volume
 * of the bus as before, and the player volume stays. It works on the output
 * of the bus: on all sounds of the bus and of the buses below it, and on
 * what all these buses send to other buses. It starts at 1.
 *
 * With the player volume 0, the bus is silent: its instances are virtual
 * (RKAU_INSTANCE_STATE_VIRTUAL) and play on with no sound, and they duck no
 * other bus. Only streams keep their voices. The other instances fade out over
 * the 5 ms of a change to virtual, before the 20 ms end.
 *
 * A volume is a gain, so 0.5 is only 6 dB quieter. For a slider, give the
 * square of its position (0 to 1): its middle is then 12 dB quieter.
 *
 * Without a mix, the master bus has a player volume too, which stays when the
 * mix loads. The library does not save the volumes: the game does.
 *
 * @param context The context.
 * @param bus An id from rkau_bus_find.
 * @param volume The volume from 0 (silence) to 1 (the volume of the mix).
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for a bus id that
 * rkau_bus_find never gave, and for a volume outside 0 to 1).
 */
RKAU_API rkau_result rkau_bus_set_volume(rkau_context* context, rkau_bus_id bus, float volume);

/**
 * @brief Stops all event instances on a bus and on the buses below it with a
 * fade out, for example the sounds of a level at its end. The master bus
 * stops all sounds. The fades start at the next rkau_context_update.
 *
 * It stops the instances of now, as rkau_instance_stop does for each one. An
 * instance that plays after this call is not stopped, also when it plays
 * before the next update. An instance that fades out already never gets a
 * longer fade. A paused instance, and one on a paused bus, ends at once with
 * no fade.
 *
 * It stops no effect of a bus: the echoes of a reverb die away.
 *
 * @param context The context.
 * @param bus An id from rkau_bus_find. For a bus that a reload removed, it
 * does nothing: the instances of the bus play on another one now.
 * @param fade_seconds The time of the fade, 0 or more, or RKAU_FADE_EVENT for
 * the `fade_out` of the event of each instance. 0 stops at once.
 * @return RKAU_OK (also with no instance on the bus), or
 * RKAU_ERROR_INVALID_ARGUMENT (also for a bus id that rkau_bus_find never
 * gave, and from a stream callback).
 */
RKAU_API rkau_result rkau_bus_stop_all(rkau_context* context, rkau_bus_id bus, float fade_seconds);

/**
 * @brief Finds a snapshot of the mix (rkau_mix_load) by its name. Call it
 * once, not for each frame.
 *
 * @param context The context.
 * @param name The name of the snapshot (UTF-8, `name_length` bytes, with no
 * terminating zero).
 * @param name_length The length of `name` in bytes.
 * @param out_snapshot Gets the id of the snapshot, or 0 on failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT or RKAU_ERROR_NOT_FOUND
 * (also when no mix is loaded).
 */
RKAU_API rkau_result rkau_snapshot_find(rkau_context* context, const char* name, size_t name_length,
                                        rkau_snapshot_id* out_snapshot);

/**
 * @brief Turns a snapshot on or off. Its fade starts at the next
 * rkau_context_update, from where the fade is at that time: a snapshot that
 * goes off in the middle of its fade in needs only the same part of the time
 * back. A call that does not change the state does nothing.
 *
 * The fade moves by the time of rkau_context_update. A game that gives the
 * time 0 while it is paused holds the fade of its pause snapshot too: give
 * the real time then, and pause the game sounds with rkau_bus_set_paused. A
 * snapshot with a `fade_ms` of 0 changes in an update with the time 0 too,
 * with a short ramp that does not click.
 *
 * @param context The context.
 * @param snapshot An id from rkau_snapshot_find.
 * @param active 1 to turn the snapshot on, 0 to turn it off.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for a snapshot id
 * that rkau_snapshot_find never gave, and for `active` other than 0 and 1).
 */
RKAU_API rkau_result rkau_snapshot_set_active(rkau_context* context, rkau_snapshot_id snapshot,
                                              uint32_t active);

/* ------------------------------------------------------------------------
 * Files by path
 * ------------------------------------------------------------------------ */

/** @brief How a sound file is in memory while it plays. */
typedef uint32_t rkau_load_mode;
enum {
    /**
     * @brief The stream interface of the host gives the file a block at a time.
     * For music and other long files.
     */
    RKAU_LOAD_MODE_STREAM = 0,
    /**
     * @brief The whole file is in memory, and it decodes while it plays.
     */
    RKAU_LOAD_MODE_COMPRESSED = 1,
    /**
     * @brief The whole file is in memory with all of its samples decoded. For
     * short sounds.
     */
    RKAU_LOAD_MODE_DECODED = 2
};

/**
 * @brief How rkau_file_play plays a file. A description that is all zero,
 * except for struct_size and the path, streams the file on the master bus at
 * full volume, from its start and once.
 */
typedef struct rkau_file_play_desc {
    /** @brief sizeof(rkau_file_play_desc), set by the host. */
    uint32_t struct_size;
    /** @brief RKAU_LOAD_MODE_STREAM, _COMPRESSED or _DECODED. */
    rkau_load_mode load_mode;
    /**
     * @brief The path of the file (UTF-8, `path_length` bytes, with no
     * terminating zero), as the stream interface or the file interface of the
     * host gets it. The library keeps its own copy.
     */
    const char* path;
    /** @brief The length of `path` in bytes, 1 or more. */
    size_t path_length;
    /**
     * @brief An id from rkau_bus_find, or 0 for the master bus. A bus that a
     * reload of the mix removed gives the master bus too.
     */
    rkau_bus_id bus;
    /** @brief The volume in decibels, from -96 to 24. 0 is the volume of the file. */
    float volume_db;
    /**
     * @brief 1 to repeat the sound, or 0 to play it once. The loop points are
     * the ones of a WAV or an Ogg Vorbis file. Without them, and for another
     * file, the whole file repeats.
     */
    uint32_t loop;
    /** @brief The time in seconds of the fade in at the start, 0 or more. */
    float fade_in_seconds;
    /**
     * @brief The start position in seconds of the file, 0 or more, as for
     * rkau_event_play_at.
     */
    double start_seconds;
} rkau_file_play_desc;

/**
 * @brief Plays a sound file by its path, with no event file: for example a
 * music file that the player chose. It gives an instance as rkau_event_play
 * does, and the sound starts at the next rkau_context_update.
 *
 * The file can be a WAV file, an Ogg Vorbis file, an MP3 file or a file of a
 * decoder plug-in (rkau_decoder_register). In the load mode "stream", it comes
 * from the stream interface of the host, and in the other ones from the file
 * interface. A context with no stream interface plays a stream with the load
 * mode "compressed", and the diagnostics callback gets a warning.
 *
 * The call loads the file, so a large file in memory takes some time. Plays of
 * one path at the same time, with the same load mode, share the file. The
 * library gives it back to the host, and releases its memory, at the first
 * rkau_context_update after the last of them ended.
 *
 * The functions for event instances take the handle too, such as
 * rkau_instance_stop, rkau_instance_set_paused, rkau_instance_get_state,
 * rkau_instance_get_play_position and rkau_instance_get_length. The instance
 * has the priority 128, no instance limit, no parameters and no 3D position,
 * and RKAU_FADE_EVENT stops it with no fade. Its notifications have the event
 * 0. A notification callback can call this function, for example to play the
 * next file when one ended.
 *
 * A stream reads its file after this call. When the host cannot read it then,
 * or when it has no known audio, the instance ends with its "ended"
 * notification, and the diagnostics callback gets a warning with the path.
 *
 * @param context The context.
 * @param desc How to play the file.
 * @param out_instance Gets the handle of the new instance, or 0 on failure.
 * Can be null when the host does not need the handle.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for a path with no
 * bytes, a value outside its range, a bus id that rkau_bus_find never gave, a
 * context with no interface for the load mode, and a call from a stream
 * callback, from `release` of the file interface or from the diagnostics
 * callback of a load),
 * RKAU_ERROR_INVALID_STRUCT_SIZE, RKAU_ERROR_FILE_READ (the host cannot open
 * the file), RKAU_ERROR_INVALID_FILE (a file in memory with no known audio),
 * RKAU_ERROR_POOL_FULL (as for rkau_event_play) or RKAU_ERROR_OUT_OF_MEMORY.
 * The diagnostics callback gets the reason for a file that cannot play.
 */
RKAU_API rkau_result rkau_file_play(rkau_context* context, const rkau_file_play_desc* desc,
                                    rkau_instance* out_instance);

/* ------------------------------------------------------------------------
 * Music
 * ------------------------------------------------------------------------ */

/**
 * @brief Names a piece of music of a context. 0 is never a music id.
 */
typedef uint32_t rkau_music_id;

/**
 * @brief Names a section of the pieces of music of a context. One id is for
 * the sections with the same name in all pieces. 0 is never a section id.
 */
typedef uint32_t rkau_music_section_id;

/**
 * @brief Finds a piece of music by its name. Call it once, not for each frame.
 *
 * @param context The context.
 * @param name The name of the piece in its event file (rkau_event_file_load;
 * UTF-8, `name_length` bytes, with no terminating zero).
 * @param name_length The length of `name` in bytes.
 * @param out_music Gets the id of the piece, or 0 on failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT or RKAU_ERROR_NOT_FOUND.
 */
RKAU_API rkau_result rkau_music_find(rkau_context* context, const char* name, size_t name_length,
                                     rkau_music_id* out_music);

/**
 * @brief Finds a section of a piece of music by its name. Call it once, not
 * for each frame.
 *
 * @param context The context.
 * @param music An id from rkau_music_find.
 * @param name The name of the section (UTF-8, `name_length` bytes, with no
 * terminating zero).
 * @param name_length The length of `name` in bytes.
 * @param out_section Gets the id of the section, or 0 on failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for a music id that
 * rkau_music_find never gave) or RKAU_ERROR_NOT_FOUND.
 */
RKAU_API rkau_result rkau_music_find_section(rkau_context* context, rkau_music_id music,
                                             const char* name, size_t name_length,
                                             rkau_music_section_id* out_section);

/**
 * @brief Plays a section of a piece of music from its first bar, or changes
 * the music to it. The section repeats after its last bar, until the game
 * plays another one or stops the music. With the key `next` or `loop = false`
 * it plays once. It plays again when the section `next` cannot start yet.
 *
 * A context plays one section at a time. With no music, the section starts as
 * soon as the files of all its layers are ready. Else it starts on the exact
 * frame that its key `change_at` tells: at the next bar or beat of the section
 * that plays, at the end of that section, or at once. The old section plays
 * on until then, and fades out under the new one over its `fade_out`. When the
 * change is at its end, it plays the part of its files after its last bar in
 * place of the fade. When the files are not ready in time, the change comes at
 * the next bar, beat or end, but a section with `loop = false` ends the music
 * at its end. All layers of the section start on the same frame. A section of
 * another piece follows by the same rules. While the bus of the old section is
 * paused, a section on a bus that is not paused starts at once.
 *
 * The last call wins, so a game can call this in each frame: a call for the
 * section that plays does nothing, but it cancels a change that did not come
 * yet. The section keeps its `next`. When no file of the section can play, the
 * music that plays goes on. Do not ask in each frame for a section that plays
 * once: after its end, the call starts it again.
 *
 * The layers use instances, voices, streams and decoders of the pools of the
 * context, for as long as they play. They give no notification.
 *
 * @param context The context.
 * @param music An id from rkau_music_find.
 * @param section An id from rkau_music_find_section, or 0 for the start
 * section of the piece.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for an id that the
 * library never gave, and from a stream callback), RKAU_ERROR_NOT_FOUND (a
 * reload removed the piece, or the piece does not have the section) or
 * RKAU_ERROR_POOL_FULL (the pools do not have room for all layers of the
 * section: the music that plays goes on, and a section that waited does not
 * start). When only music that fades out or that the call cancels takes the
 * room, the call gives RKAU_OK, and the section waits for it. Another sound
 * that starts before can take the room first.
 */
RKAU_API rkau_result rkau_music_play(rkau_context* context, rkau_music_id music,
                                     rkau_music_section_id section);

/**
 * @brief Fades the music out, from the next rkau_context_update on. After it,
 * rkau_music_play starts the music again.
 *
 * Music that fades out already never gets a longer fade. Music on a paused bus
 * ends at once with no fade. rkau_bus_stop_all stops the music on its buses
 * too.
 *
 * @param context The context.
 * @param fade_seconds The time of the fade, 0 or more. 0 stops at once.
 * @return RKAU_OK (also when no music plays), or RKAU_ERROR_INVALID_ARGUMENT
 * (also for RKAU_FADE_EVENT, and from a stream callback).
 */
RKAU_API rkau_result rkau_music_stop(rkau_context* context, float fade_seconds);

/**
 * @brief Sets the value of a game parameter of a piece of music (`params` in
 * rkau_event_file_load), for example how large the danger is. The curves of
 * the layers change their volumes with it, so that a layer comes in and goes
 * out while all layers stay on the beat.
 *
 * The value belongs to the piece: it stays when the music goes to another
 * section, when it stops and when it starts again. While the player hears the
 * piece, the value moves to the new one at the speed of the `smoothing` of the
 * parameter, in each rkau_context_update. Else it is there at once. A game can
 * call this in each frame.
 *
 * @param context The context.
 * @param music An id from rkau_music_find.
 * @param param An id from rkau_param_find.
 * @param value A number in the range of the parameter (the float nearest to
 * an end of the range counts as that end).
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for an id that a find
 * never gave, a value outside the range, NaN, and a call from a stream
 * callback) or RKAU_ERROR_NOT_FOUND (the piece has no such parameter, or a
 * reload removed the piece). On failure, nothing changes.
 */
RKAU_API rkau_result rkau_music_set_param(rkau_context* context, rkau_music_id music,
                                          rkau_param_id param, float value);

/**
 * @brief The beat of the music that the player hears at one time
 * (rkau_music_get_beat).
 *
 * Set struct_size to sizeof(rkau_music_beat) before the call.
 */
typedef struct rkau_music_beat {
    /** @brief The size of this struct in the header of the host. */
    uint32_t struct_size;
    /**
     * @brief 1 while the player hears music, and 0 with no music, while its
     * bus is paused, and from the start of the fade of a stop on.
     */
    uint32_t is_playing;
    /**
     * @brief The section that the player hears, or 0 with no music: then all
     * fields after next_section are 0 too. In a pause, they keep the place
     * where the music waits.
     */
    rkau_music_section_id section;
    /**
     * @brief The section that waits for its start, or 0: the one of the last
     * rkau_music_play, or the `next` of the section, which waits from the next
     * rkau_context_update on when the pools have room for it. It is there until
     * the player hears its first beat.
     */
    rkau_music_section_id next_section;
    /** @brief The bar in the section, from 1. */
    uint32_t bar;
    /** @brief The beat in the bar, from 1. */
    uint32_t beat;
    /** @brief The beats of each bar of the section. */
    uint32_t beats_per_bar;
    /**
     * @brief The part of the beat that is over, from 0 to 1: for example for a
     * light that pulses with the music.
     */
    float beat_fraction;
    /**
     * @brief The time in seconds from the nearest beat: less than 0 before it,
     * and more than 0 after it.
     */
    double seconds_from_beat;
    /** @brief The beats per minute that the player hears now. */
    double bpm;
} rkau_music_beat;

/**
 * @brief Gives the beat of the music that the player hears at a time of the
 * clock of the context (rkau_context_desc.clock): for example, whether the
 * player pressed a button on the beat.
 *
 * Give it the time of the input event, and not the time of now: the game reads
 * the event some milliseconds after the press. The time can be up to one second
 * old. For a picture that moves with the beat, give the time of now. A later
 * time gives the beat as if nothing changes until then.
 *
 * The beat comes from the frames that the mixer made and from the times at
 * which the host asked for them, so it stays with the sound also when the game
 * runs slow. The library takes the average of these times: when calls of 10 ms
 * or more come up to 10 ms early or late, spread evenly, the beat is less than
 * 3 ms wrong, from about two seconds after the first call or a break of the
 * device on. The time to the ear of the player is the
 * one of rkau_context_set_output_delay.
 *
 * @param context The context.
 * @param time A time of the clock of the context, in nanoseconds.
 * @param out_beat Gets the beat. On failure, all fields after struct_size are
 * 0.
 * @return RKAU_OK (also with no music), or RKAU_ERROR_INVALID_ARGUMENT (also
 * for a context with no clock) or RKAU_ERROR_INVALID_STRUCT_SIZE.
 */
RKAU_API rkau_result rkau_music_get_beat(const rkau_context* context, uint64_t time,
                                         rkau_music_beat* out_beat);

/* ------------------------------------------------------------------------
 * Hot reload
 * ------------------------------------------------------------------------ */

/**
 * @brief Loads a file of the context again after it changed on the disk, so
 * that a sound designer hears a change while the game runs. The player hears
 * the new data from the next rkau_context_update on.
 *
 * Call it for each file that changed, for example with the paths that
 * rkau_desktop_watch_poll gives. A path that names no file of the context
 * does nothing. The library does not watch files itself.
 *
 * An event file (rkau_event_file_load): the instances that play get the new
 * `volume_db`, `pitch_semitones`, `params`, `curves`, `bus`, `priority`,
 * `fade_out` and the values of `spatial` at once. A random volume or pitch
 * keeps its place in its range. A parameter that the game set keeps its
 * value, inside the new range; another one moves to the new default. The
 * other keys apply from the next play: `sounds`, `sound_sets`, `pick`,
 * `load`, `loop`, `loop_start`, `loop_end`, `loop_exit`, `loop_exit_fade`,
 * `start_at`, `fade_in`, `max_instances`, `at_limit`, and whether the event is
 * a 3D event.
 *
 * The music (rkau_music_play): the section that plays gets the new
 * `volume_db` of its piece and its layers, `params`, `curves`, `fade_out`,
 * `loop` and `next` at once. A parameter that the game set keeps its value,
 * as for an event. A layer whose `sound` is another file plays its old file
 * on, with the new volume and curves. A layer that is gone plays on with its
 * old volume, and does not follow the parameters. The other keys apply when a section starts again:
 * `bpm`, `beats_per_bar`, `bars`, `sound`, new layers, `load`, `bus` and
 * `fade_in`. A section that waits for its start gets all new values, also
 * `change_at`.
 *
 * The mix file (rkau_mix_load): all of it can change, and it applies to all
 * sounds at once. Values ramp over 5 ms or more, and the pauses, the active
 * snapshots and the ducking go on. The echoes of a reverb play on, but a new
 * `room_size` or `pre_delay_ms` starts them again. When the way of the sound
 * through the buses changes (a bus or a send that is gone, another parent, a
 * reverb or the limiter that comes or goes, or a new room of a reverb), the
 * whole output fades out and in again over 5 ms each, so that it does not
 * click.
 *
 * A sound file: the instances that play keep the old file until they end,
 * and the next play uses the new one. Each play of a stream opens its file
 * again, so a stream needs a call for a new file only when it has a part after
 * its loop, whose start stays in memory. How a stream that plays
 * keeps its old file is up to the stream interface. A sound file that was
 * missing or broken at the load joins its events when it changes: their
 * event files load again, with their warnings when it is still broken. The next
 * rkau_file_play of the path loads the new file, also while the old one plays.
 *
 * Ids and handles stay valid. When the new file does not have a name any
 * more, its find function gives RKAU_ERROR_NOT_FOUND, and its id works again
 * when the name is back:
 *
 * - An event that is gone plays no new sound: an instance of it ends at the
 *   next update. Its instances that play go on.
 * - A piece of music or a section that is gone gives RKAU_ERROR_NOT_FOUND at
 *   a play. The music that plays goes on.
 * - The sounds of a bus that is gone play on the master bus, with a warning.
 *   A pause of the bus counts again when it is back.
 * - A snapshot that is gone has no effect. It is on again when it is back and
 *   the game did not turn it off.
 *
 * On failure, the old data stays: a broken file changes nothing. The
 * diagnostics callback gets each error with its file, line and column, and
 * for a sound file that cannot load, a warning with the line 0. The functions
 * that load a file the first time do not remember a file that failed, so the
 * game loads such a file again itself. An event name can be in only one event
 * file: to move an event to another file, change the file that loses it first.
 *
 * @param context The context.
 * @param path The path of the file (UTF-8, `path_length` bytes, with no
 * terminating zero), the same text that the file or stream interface gets
 * for it.
 * @param path_length The length of `path` in bytes.
 * @return RKAU_OK (also for a path that names no file of the context), or
 * RKAU_ERROR_INVALID_ARGUMENT (also when a callback of a load, an update, a
 * destroy or a stream calls it), RKAU_ERROR_FILE_READ,
 * RKAU_ERROR_INVALID_FILE or RKAU_ERROR_OUT_OF_MEMORY.
 */
RKAU_API rkau_result rkau_file_changed(rkau_context* context, const char* path, size_t path_length);

/* ------------------------------------------------------------------------
 * Plug-ins
 * ------------------------------------------------------------------------ */

/**
 * @brief The memory functions that the library gives to a plug-in. Each
 * block comes from the host allocator of the context with the tag
 * RKAU_MEMORY_TAG_PLUGIN.
 *
 * The functions work only during the plug-in call that gives them, on the
 * game thread. At another time, for example in a call on the audio thread,
 * `allocate` gives null and `deallocate` does nothing, and the next
 * rkau_context_update gives a warning that names the plug-in. So a plug-in
 * gets all memory that it needs while it starts, as the library does.
 *
 * This struct is frozen: it never changes, so it has no struct_size.
 */
typedef struct rkau_plugin_memory {
    /** @brief A value of the library for the two functions. */
    void* user_data;
    /**
     * @brief Gives a block of at least `size` bytes, aligned to `alignment`
     * (a power of two), or null when there is no memory.
     */
    void* (*allocate)(void* user_data, size_t size, size_t alignment);
    /**
     * @brief Releases a block from `allocate`, with the same size and
     * alignment.
     */
    void (*deallocate)(void* user_data, void* memory, size_t size, size_t alignment);
} rkau_plugin_memory;

/** @brief The most effect plug-ins of a context. */
#define RKAU_MAX_EFFECT_PLUGINS 32u
/** @brief The most settings of one effect plug-in. */
#define RKAU_MAX_EFFECT_SETTINGS 16u
/** @brief The most bytes of the name of a plug-in or of a setting. */
#define RKAU_MAX_PLUGIN_NAME_LENGTH 64u

/**
 * @brief A number setting of an effect plug-in: a key of its tables in the
 * mix file.
 *
 * This struct is frozen: it never changes, so it has no struct_size.
 */
typedef struct rkau_effect_setting {
    /**
     * @brief The key (UTF-8, `name_length` bytes, 1 to
     * RKAU_MAX_PLUGIN_NAME_LENGTH, not "type").
     */
    const char* name;
    size_t name_length;
    /** @brief The lowest and the highest value, finite. */
    float min_value;
    float max_value;
    /** @brief The value when the mix file has no key, from min to max. */
    float default_value;
} rkau_effect_setting;

/**
 * @brief An effect plug-in: own sound processing on a bus.
 *
 * A bus of the mix file uses an effect with a table [[bus.NAME.effects]],
 * at most 8 for each bus. The key `type` is the name of the effect, and the
 * other keys are its settings. The effects of a bus play in file order,
 * after the filters and the reverb of the bus and before its volume and its
 * sends.
 *
 * Set all fields to zero first, then set struct_size to
 * sizeof(rkau_effect_desc).
 */
typedef struct rkau_effect_desc {
    /** @brief The size of this struct in the header of the host. */
    uint32_t struct_size;
    /**
     * @brief The name (UTF-8, `name_length` bytes, 1 to
     * RKAU_MAX_PLUGIN_NAME_LENGTH): the `type` in the mix file.
     */
    const char* name;
    size_t name_length;
    /**
     * @brief The settings, at most RKAU_MAX_EFFECT_SETTINGS, each with
     * another name. The library copies them.
     */
    const rkau_effect_setting* settings;
    uint32_t setting_count;
    /** @brief A value that the library gives back to each callback. */
    void* user_data;
    /**
     * @brief Game thread: makes an effect for one table of the mix file,
     * during rkau_mix_load or rkau_file_changed. `settings` has a value for
     * each setting, in the order of the settings. The frames have
     * `channel_count` channels (see rkau_context_desc) at `sample_rate`.
     * Gives RKAU_OK and the effect, or another result: the load then fails
     * with RKAU_ERROR_INVALID_FILE (RKAU_ERROR_OUT_OF_MEMORY for
     * RKAU_ERROR_OUT_OF_MEMORY) and an error for the table. Required.
     */
    rkau_result (*create)(void* user_data, uint32_t sample_rate, uint32_t channel_count,
                          const float* settings, const rkau_plugin_memory* memory,
                          void** out_effect);
    /**
     * @brief Audio thread: changes `frame_count` interleaved frames in place,
     * at most 256. The library calls it for each block of the bus, also when
     * the bus is silent, so that a tail plays out. It must not wait or
     * allocate. Required.
     */
    void (*process)(void* user_data, void* effect, float* frames, uint32_t frame_count);
    /**
     * @brief Audio thread: gives an effect new settings, when a reload of the
     * mix file changes the settings of an effect with the same type at the
     * same place (the same bus, the same place in its list). The effect keeps
     * its state, so its tail plays on. Optional: with no function, the reload
     * makes a new effect.
     */
    void (*set_settings)(void* user_data, void* effect, const float* settings);
    /**
     * @brief Game thread: destroys an effect from `create`, when the audio
     * thread does not use it any more: in rkau_context_update,
     * rkau_mix_load, rkau_file_changed or rkau_context_destroy. Required.
     */
    void (*destroy)(void* user_data, void* effect, const rkau_plugin_memory* memory);
} rkau_effect_desc;

/**
 * @brief Adds an effect plug-in to the context. It stays until
 * rkau_context_destroy. Register it before the mix file that uses it loads:
 * it applies to the loads and the reloads after this call.
 * The callbacks and `user_data` must stay valid until
 * rkau_context_destroy returns, which can call them.
 *
 * The plug-in callbacks get no context. A callback that calls a game thread
 * function of the context that loads, plays, stops, updates or destroys gets
 * RKAU_ERROR_INVALID_ARGUMENT.
 *
 * @param context The context.
 * @param desc The plug-in. The library copies it and its names.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (a null or bad field, a
 * name that another effect plug-in has, or a call from a callback),
 * RKAU_ERROR_INVALID_STRUCT_SIZE, RKAU_ERROR_POOL_FULL (the context has
 * RKAU_MAX_EFFECT_PLUGINS) or RKAU_ERROR_OUT_OF_MEMORY.
 */
RKAU_API rkau_result rkau_effect_register(rkau_context* context, const rkau_effect_desc* desc);

/** @brief The most decoder plug-ins of a context. */
#define RKAU_MAX_DECODER_PLUGINS 16u
/** @brief The most file name extensions of one decoder plug-in. */
#define RKAU_MAX_DECODER_EXTENSIONS 8u
/** @brief The most bytes of the magic bytes of a decoder plug-in. */
#define RKAU_MAX_DECODER_MAGIC_SIZE 16u
/** @brief The most frames that one decode call gives. */
#define RKAU_MAX_DECODER_FRAMES 64u

/**
 * @brief A file name extension, without the dot (UTF-8, `length` bytes, 1
 * to RKAU_MAX_PLUGIN_NAME_LENGTH). The compare ignores the case of ASCII
 * letters.
 *
 * This struct is frozen: it never changes, so it has no struct_size.
 */
typedef struct rkau_file_extension {
    const char* text;
    size_t length;
} rkau_file_extension;

/**
 * @brief What a decoder plug-in tells about a sound file.
 *
 * This struct is frozen: it never changes, so it has no struct_size.
 */
typedef struct rkau_decoder_info {
    /** @brief The frames per second, from 1000 to 384000. */
    uint32_t sample_rate;
    /** @brief The channels: 1 or 2. */
    uint32_t channel_count;
    /**
     * @brief The encoded audio: `data_size` bytes from the byte
     * `data_offset` of the file. They must be in the file. In a stream, the
     * audio must start in the bytes that `open` gets, else the stream plays
     * nothing.
     */
    uint64_t data_offset;
    uint64_t data_size;
    /**
     * @brief The frames of the sound, more than 0. A stream can give 0 when
     * only its end tells its length. The decoded and the compressed load
     * modes need the frame count. A decoded sound has the frames that
     * `decode` gives, at most this count.
     */
    uint64_t frame_count;
} rkau_decoder_info;

/**
 * @brief A decoder plug-in: an own sound file format.
 *
 * A sound file uses the first decoder plug-in, in register order, whose
 * extensions have the extension of the path and whose magic bytes are the
 * first bytes of the file. When no plug-in fits, the built-in decoders
 * (WAV, Ogg Vorbis, MP3) try the file. A decoder plug-in works in each load
 * mode: the decoded mode decodes the whole sound at the load, the compressed mode
 * keeps the file bytes in memory and decodes while the sound plays, and the
 * stream mode decodes the blocks of a stream. Sounds of decoder plug-ins
 * have no markers.
 *
 * A voice that decodes while it plays uses a decoder slot of the context
 * (rkau_context_desc.max_decoders, decoder_memory_size), and a stream uses
 * the decoder memory of its stream. The slot holds the voice memory of the
 * plug-in and RKAU_MAX_DECODER_FRAMES frames. A plug-in whose voice memory
 * does not fit gives a load warning, and the variant does not load.
 *
 * Set all fields to zero first, then set struct_size to
 * sizeof(rkau_decoder_desc).
 */
typedef struct rkau_decoder_desc {
    /** @brief The size of this struct in the header of the host. */
    uint32_t struct_size;
    /**
     * @brief The name (UTF-8, `name_length` bytes, 1 to
     * RKAU_MAX_PLUGIN_NAME_LENGTH), for the diagnostics.
     */
    const char* name;
    size_t name_length;
    /**
     * @brief The file name extensions of the format, 1 to
     * RKAU_MAX_DECODER_EXTENSIONS. The library copies them.
     */
    const rkau_file_extension* extensions;
    uint32_t extension_count;
    /**
     * @brief The first bytes of each file of the format, 0 to
     * RKAU_MAX_DECODER_MAGIC_SIZE. With 0, the extension alone chooses the
     * plug-in. The library copies them.
     */
    const void* magic;
    size_t magic_size;
    /**
     * @brief The bytes of the state of one voice. The memory is aligned to
     * 16 bytes.
     */
    size_t voice_memory_size;
    /** @brief A value that the library gives back to each callback. */
    void* user_data;
    /**
     * @brief Game thread: reads the start of a file and tells its format.
     * `bytes` has the whole file in the decoded and the compressed modes,
     * and the first bytes of a stream in the stream mode (as many as the
     * stream memory holds: rkau_context_desc.stream_block_size times
     * stream_blocks_ahead + 1, or the whole file when it is smaller).
     * `file_size` is the size of the whole file. Gives RKAU_OK and
     * `out_info`, or another result for a file that it cannot decode: the
     * variant then does not load (a stream does not play). Required.
     */
    rkau_result (*open)(void* user_data, const void* bytes, size_t size, uint64_t file_size,
                        rkau_decoder_info* out_info);
    /**
     * @brief Audio thread: makes `voice` ready to decode from the frame
     * `frame` of the sound. Gives the byte where the decode goes on, from the
     * start of the encoded audio, and the frames that the library then drops
     * from the first decode calls. The library calls it at the start of each
     * pass of a sound, with frame 0 or with the start of the loop, at a start
     * in the middle (rkau_event_play_at, or a voice that was virtual), and when
     * the sound leaves its loop (rkau_instance_end_loop).
     * In the decoded mode, the game thread calls it at the load. For a
     * stream, the game thread also calls it before the voice starts, with the
     * memory of that voice, to find the bytes to read; for the same frame it
     * must always give the same byte. The frames before a loop end must come
     * from the bytes before the byte of the loop end, or from the one stream
     * block after it. Required.
     */
    void (*seek)(void* user_data, void* voice, const rkau_decoder_info* info, uint64_t frame,
                 uint64_t* out_byte, uint64_t* out_skip_frames);
    /**
     * @brief Audio thread: decodes the next frames of `voice`. `bytes` has
     * the next encoded bytes, from where the last call stopped: for a sound
     * in memory, up to the end of the encoded audio; for a stream, the rest
     * of a stream block at least, unless the encoded audio ends first.
     * Writes up to `max_frames` interleaved frames to `frames`, sets
     * `out_used` to the bytes that it used, and gives the frame count. A
     * call that gives no frames and uses no bytes asks for more bytes; when
     * the library has no more, the pass ends. A plug-in can keep frames in
     * its voice memory for the next call. Samples that are not finite play
     * as 0. In the decoded mode, the game thread calls it at the load. For a
     * stream with a part after its loop, the game thread also calls it in
     * rkau_context_update before the first play starts, to keep the start of
     * that part. Voices can decode on the audio thread at the same time, so a
     * plug-in keeps the state of a voice in the voice memory only. Required.
     */
    uint32_t (*decode)(void* user_data, void* voice, const rkau_decoder_info* info,
                       const void* bytes, size_t size, float* frames, uint32_t max_frames,
                       size_t* out_used);
} rkau_decoder_desc;

/**
 * @brief Adds a decoder plug-in to the context. It stays until
 * rkau_context_destroy. Register it before the files that use it load: it
 * applies to the loads and the reloads after this call.
 * The callbacks and `user_data` must stay valid until
 * rkau_context_destroy returns, which can call them.
 *
 * The plug-in callbacks get no context. A callback that calls a game thread
 * function of the context that loads, plays, stops, updates or destroys gets
 * RKAU_ERROR_INVALID_ARGUMENT.
 *
 * @param context The context.
 * @param desc The plug-in. The library copies it, its name, its extensions
 * and its magic bytes.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (a null or bad field, a
 * name that another decoder plug-in has, or a call from a callback),
 * RKAU_ERROR_INVALID_STRUCT_SIZE, RKAU_ERROR_POOL_FULL (the context has
 * RKAU_MAX_DECODER_PLUGINS) or RKAU_ERROR_OUT_OF_MEMORY.
 */
RKAU_API rkau_result rkau_decoder_register(rkau_context* context, const rkau_decoder_desc* desc);

#ifdef __cplusplus
}
#endif

#endif /* RAKIT_AUDIO_H */
