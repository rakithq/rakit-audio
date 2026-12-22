/*
 * Rakit Audio debug tools: public C API.
 *
 * Optional calls that help a developer look into a context, for example to
 * find why a sound does not play: the memory of each memory tag, the use of
 * the fixed-size pools, the counters and the render times. They are part of the Rakit Audio
 * library, as the calls of rakit_audio.h. This header has a weaker stability promise than
 * rakit_audio.h (docs/adr/0003-semantic-versioning.md). It follows the rules
 * in docs/c-api-rules.md. It must compile as C11 and as C++.
 */
#ifndef RAKIT_AUDIO_DEBUG_H
#define RAKIT_AUDIO_DEBUG_H

#include "rakit_audio.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------
 * Debug data on the audio thread
 * ------------------------------------------------------------------------ */

/**
 * @brief The parts of the debug data that a game turns on, for
 * rkau_debug_desc.flags. They are off until rkau_debug_enable turns them on.
 * The render times and the bus levels cost time on the audio thread.
 * The memory, the pools and the counters are always on.
 */
typedef uint32_t rkau_debug_flags;
enum {
    /** @brief The render times: rkau_debug_get_render_times. */
    RKAU_DEBUG_RENDER_TIMES = 1,
    /** @brief The play positions of rkau_debug_voice. */
    RKAU_DEBUG_PLAY_POSITIONS = 2,
    /**
     * @brief The bus levels: rkau_debug_get_bus_levels. The first
     * rkau_debug_enable that turns them on allocates their memory, about
     * 70 KB, with RKAU_MEMORY_TAG_CONTEXT. The context keeps it until
     * rkau_context_destroy.
     */
    RKAU_DEBUG_BUS_LEVELS = 4,
    /** @brief All parts. */
    RKAU_DEBUG_ALL = 7
};

/**
 * @brief A clock for the render times.
 *
 * The audio thread can call a clock some time after the update that turns
 * the render times off or gives a new clock, so `now` and `user_data` must
 * stay valid until rkau_context_destroy.
 *
 * This struct is frozen: it never changes, so it has no struct_size.
 */
typedef struct rkau_debug_clock {
    /** @brief A value that the library gives back to `now`. */
    void* user_data;
    /**
     * @brief Gives the time of now in nanoseconds, from any start, never
     * less than at the last call. The library calls it on the audio thread,
     * twice in each rkau_context_render, so it must not wait or allocate.
     */
    uint64_t (*now)(void* user_data);
} rkau_debug_clock;

/**
 * @brief The settings of the debug data on the audio thread.
 *
 * Set all fields to zero first, then set struct_size to
 * sizeof(rkau_debug_desc).
 */
typedef struct rkau_debug_desc {
    /** @brief The size of this struct in the header of the host. */
    uint32_t struct_size;
    /** @brief The parts to turn on: RKAU_DEBUG_ values, or 0 for none. */
    rkau_debug_flags flags;
    /** @brief The clock. Required for RKAU_DEBUG_RENDER_TIMES. */
    rkau_debug_clock clock;
} rkau_debug_desc;

/**
 * @brief The time of output that each window of the debug data has: 100 ms,
 * rounded up to whole render calls or mixer blocks.
 *
 * A read gives the values of the last complete window. When the audio
 * thread writes new values during each try of a read, which is rare, the
 * read gives the values of the last read of the same values.
 */
#define RKAU_DEBUG_WINDOW_MILLISECONDS 100u

/**
 * @brief Turns the parts of the debug data on the audio thread on and off.
 *
 * The change applies at the next rkau_context_update. From then on, the
 * audio thread collects the data of the parts in windows of
 * RKAU_DEBUG_WINDOW_MILLISECONDS of output. At the end of each window, it
 * gives the values of the window to the game thread, which the get calls
 * read. A part that is off keeps the values of its last window. Call it on
 * the game thread.
 *
 * @param context The context.
 * @param desc The settings.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for a flag that is not
 * an RKAU_DEBUG_ value, and for RKAU_DEBUG_RENDER_TIMES with no clock),
 * RKAU_ERROR_INVALID_STRUCT_SIZE, or RKAU_ERROR_OUT_OF_MEMORY when the host
 * gives no memory for the bus levels. On failure, nothing changes.
 */
RKAU_API rkau_result rkau_debug_enable(rkau_context* context, const rkau_debug_desc* desc);

/* ------------------------------------------------------------------------
 * Render times
 * ------------------------------------------------------------------------ */

/**
 * @brief The times of the calls of rkau_context_render, from the clock of
 * rkau_debug_desc.
 *
 * Set all fields to zero first, then set struct_size to
 * sizeof(rkau_debug_render_times). All values are 0 until the first window
 * of RKAU_DEBUG_RENDER_TIMES is complete.
 */
typedef struct rkau_debug_render_times {
    /** @brief The size of this struct in the header of the host. */
    uint32_t struct_size;
    /** @brief The frames of the last call. */
    uint32_t last_frames;
    /** @brief The time of the last call, in microseconds. */
    float last_microseconds;
    /** @brief The calls in the last complete window. */
    uint32_t window_calls;
    /** @brief The average time of a call in the last complete window. */
    float average_microseconds;
    /** @brief The longest time of a call in the last complete window. */
    float max_microseconds;
    /**
     * @brief The time of all calls in the last complete window, divided by
     * the time of the output that they made. 1 means that the render takes
     * all of the real time.
     */
    float average_load;
    /**
     * @brief The largest load of one call in the last complete window: its
     * time divided by the time of its frames.
     */
    float max_load;
} rkau_debug_render_times;

/**
 * @brief Gives the render times of a context. Call it on the game thread.
 *
 * @param context The context.
 * @param out_times Gets the values. The host sets its struct_size first. On
 * failure, all fields after struct_size are zero.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT or
 * RKAU_ERROR_INVALID_STRUCT_SIZE.
 */
RKAU_API rkau_result rkau_debug_get_render_times(const rkau_context* context,
                                                 rkau_debug_render_times* out_times);

/* ------------------------------------------------------------------------
 * Bus levels
 * ------------------------------------------------------------------------ */

/** @brief The most output channels: the size of the arrays of the levels. */
#define RKAU_DEBUG_MAX_CHANNELS 8u

/**
 * @brief The levels of one bus in the last complete window, as linear
 * amplitudes (1 is full scale). They are measured at the output of the bus:
 * after its filters, reverb, effects, volume, ducking, player volume and
 * pause. For the master bus, this is after the limiter.
 *
 * Set all fields to zero first, then set struct_size to
 * sizeof(rkau_debug_bus_levels). All levels are 0 until the first window of
 * RKAU_DEBUG_BUS_LEVELS is complete, and for a bus of a new mix until its
 * first window.
 */
typedef struct rkau_debug_bus_levels {
    /** @brief The size of this struct in the header of the host. */
    uint32_t struct_size;
    /** @brief The output channels: the items of `peak` and `rms` with values. */
    uint32_t channel_count;
    /** @brief The largest absolute sample of each channel. */
    float peak[RKAU_DEBUG_MAX_CHANNELS];
    /** @brief The root mean square of the samples of each channel. */
    float rms[RKAU_DEBUG_MAX_CHANNELS];
    /**
     * @brief The player volume that the game set last for the bus
     * (rkau_bus_set_volume), 1 when it set none. It needs no
     * RKAU_DEBUG_BUS_LEVELS. For a bus that the mix of now does not have, it
     * is the one that the bus gets when it is back.
     */
    float player_volume;
} rkau_debug_bus_levels;

/**
 * @brief Gives the levels of a bus. Call it on the game thread.
 *
 * @param context The context.
 * @param bus An id from rkau_bus_find. A bus that the mix of now does not
 * have gives levels of 0.
 * @param out_levels Gets the levels. The host sets its struct_size first. On
 * failure, all fields after struct_size are zero.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for an id that
 * rkau_bus_find never gave) or RKAU_ERROR_INVALID_STRUCT_SIZE.
 */
RKAU_API rkau_result rkau_debug_get_bus_levels(const rkau_context* context, rkau_bus_id bus,
                                               rkau_debug_bus_levels* out_levels);

/* ------------------------------------------------------------------------
 * Voices
 * ------------------------------------------------------------------------ */

/**
 * @brief One live event instance and its voice, for rkau_debug_get_voices.
 */
typedef struct rkau_debug_voice {
    /**
     * @brief The size of this struct in the header of the host. The host
     * sets it in the first item of the array.
     */
    uint32_t struct_size;
    /** @brief The state, as rkau_instance_get_state gives it. */
    rkau_instance_state state;
    /**
     * @brief The handle of the instance. The functions that change an instance
     * refuse the handle of a layer of the music.
     */
    rkau_instance instance;
    /** @brief The event of the instance, or 0 for a layer of the music. */
    rkau_event_id event;
    /** @brief The bus of the voice, and its name. */
    rkau_bus_id bus;
    /**
     * @brief The name of the event, or of the piece of music for a layer of
     * it, with no terminating zero. It stays valid
     * until the next event file load, reload or unload, or rkau_context_destroy.
     */
    const char* event_name;
    size_t event_name_length;
    /**
     * @brief The name of the bus, with no terminating zero. It stays valid
     * until the next mix load or reload, or rkau_context_destroy.
     */
    const char* bus_name;
    size_t bus_name_length;
    /** @brief The priority of the event, 0 to 255. */
    uint32_t priority;
    /** @brief 1 for an instance of a 3D event, else 0. */
    uint32_t spatial;
    /**
     * @brief The volume that the voice choice uses, in dB: the volume of the
     * instance with its random volume, curves and 3D values, the volume of
     * its bus with all parents, and its fade. -120 or less is silence: an
     * instance on a paused bus also gets -120.
     */
    float loudness_db;
    /**
     * @brief The play position in seconds of the sound, at the end of the
     * last render call. A virtual voice moves on too. Only with
     * RKAU_DEBUG_PLAY_POSITIONS, else 0.
     */
    double play_seconds;
    /** @brief The position of a 3D instance in the world, else 0. */
    rkau_vector3 position;
} rkau_debug_voice;

/** @brief The loudness_db of silence in rkau_debug_voice. */
#define RKAU_DEBUG_SILENCE_DB (-120.0f)

/**
 * @brief Gives a row for each live instance: one that plays, is virtual or
 * fades out after a stop. The rows come in the order of the instance slots,
 * which is not the order of the plays. Call it on the game thread.
 *
 * @param context The context.
 * @param voices The array for the rows, or null when `capacity` is 0. The
 * host sets the struct_size of the first item: the library uses it as the
 * size of each item.
 * @param capacity The number of items of `voices`.
 * @param out_count Gets the number of live instances, also when it is more
 * than `capacity`: then only the first `capacity` rows are written. 0 on
 * failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT or
 * RKAU_ERROR_INVALID_STRUCT_SIZE.
 */
RKAU_API rkau_result rkau_debug_get_voices(const rkau_context* context, rkau_debug_voice* voices,
                                           uint32_t capacity, uint32_t* out_count);

/* ------------------------------------------------------------------------
 * Memory
 * ------------------------------------------------------------------------ */

/**
 * @brief The memory of a context with one memory tag.
 *
 * Set all fields to zero first, then set struct_size to
 * sizeof(rkau_debug_memory).
 */
typedef struct rkau_debug_memory {
    /** @brief The size of this struct in the header of the host. */
    uint32_t struct_size;
    /**
     * @brief The bytes that the context got from the host allocator with the
     * tag and did not give back yet: the sum of the sizes of these blocks.
     */
    uint64_t current_bytes;
    /** @brief The largest value of current_bytes since rkau_context_create. */
    uint64_t peak_bytes;
} rkau_debug_memory;

/**
 * @brief Gives the memory of a context with one memory tag.
 *
 * The values count all memory of the context with the tag, also the memory
 * of the context object and of the plug-ins. They are the sizes that the
 * library gives to the allocate and deallocate functions of the host
 * allocator, so a host that counts in its allocator gets the same values.
 * Call it on the game thread.
 *
 * @param context The context.
 * @param tag A memory tag, for example RKAU_MEMORY_TAG_SOUND.
 * @param out_memory Gets the values. The host sets its struct_size first. On
 * failure, all fields after struct_size are zero.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for a tag that is not
 * an RKAU_MEMORY_TAG_ value) or RKAU_ERROR_INVALID_STRUCT_SIZE.
 */
RKAU_API rkau_result rkau_debug_get_memory(const rkau_context* context, rkau_memory_tag tag,
                                           rkau_debug_memory* out_memory);

/* ------------------------------------------------------------------------
 * Pools
 * ------------------------------------------------------------------------ */

/** @brief A fixed-size pool of a context, for rkau_debug_get_pool. */
typedef uint32_t rkau_debug_pool;
enum {
    /** @brief The event instances: rkau_context_desc.max_instances. */
    RKAU_DEBUG_POOL_INSTANCES = 0,
    /**
     * @brief The voices that make sound: rkau_context_desc.max_voices. An
     * instance uses one while it is real, and also while it fades out to
     * become virtual. Its bytes are the voice memory of all instances: each
     * instance has a voice, real or virtual. A new voice can start before
     * the voice that it replaces finishes its fade, so `used` and
     * `peak_used` can be more than `size` for the time of a fade.
     */
    RKAU_DEBUG_POOL_VOICES = 1,
    /**
     * @brief The queue of changes from the game thread to the audio thread:
     * rkau_context_desc.max_commands, rounded up to a power of two.
     */
    RKAU_DEBUG_POOL_COMMANDS = 2,
    /**
     * @brief The Ogg Vorbis decoders of sound files in memory:
     * rkau_context_desc.max_decoders.
     */
    RKAU_DEBUG_POOL_DECODERS = 3,
    /** @brief The streams: rkau_context_desc.max_streams. */
    RKAU_DEBUG_POOL_STREAMS = 4,
    /**
     * @brief The queue of marker notifications from the audio thread to the
     * game thread: rkau_context_desc.max_markers, rounded up to a power of
     * two. Its size is 0 when the context has no notification callback.
     */
    RKAU_DEBUG_POOL_MARKERS = 5
};

/**
 * @brief The use of one fixed-size pool of a context.
 *
 * Set all fields to zero first, then set struct_size to
 * sizeof(rkau_debug_pool_use).
 */
typedef struct rkau_debug_pool_use {
    /** @brief The size of this struct in the header of the host. */
    uint32_t struct_size;
    /** @brief The items that the pool has room for. */
    uint32_t size;
    /**
     * @brief The items in use after the last call that changed them. For the
     * queues, the items that wait in the queue: for the command queue, after
     * the last rkau_context_update; for the marker queue, the markers that
     * the last rkau_context_update found.
     */
    uint32_t used;
    /** @brief The largest value of `used` since rkau_context_create. */
    uint32_t peak_used;
    /** @brief The bytes of the memory of the pool. */
    uint64_t bytes;
} rkau_debug_pool_use;

/**
 * @brief Gives the use of one fixed-size pool of a context.
 *
 * When `used` reaches `size`, the pool is full: a play can fail with
 * RKAU_ERROR_POOL_FULL, an instance stays virtual, or changes wait for the
 * next rkau_context_update. Call it on the game thread.
 *
 * @param context The context.
 * @param pool An RKAU_DEBUG_POOL_ value.
 * @param out_use Gets the values. The host sets its struct_size first. On
 * failure, all fields after struct_size are zero.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for a pool that is
 * not an RKAU_DEBUG_POOL_ value) or RKAU_ERROR_INVALID_STRUCT_SIZE.
 */
RKAU_API rkau_result rkau_debug_get_pool(const rkau_context* context, rkau_debug_pool pool,
                                         rkau_debug_pool_use* out_use);

/* ------------------------------------------------------------------------
 * Counters
 * ------------------------------------------------------------------------ */

/**
 * @brief Counts of events that a host must fix, since rkau_context_create.
 *
 * Set all fields to zero first, then set struct_size to
 * sizeof(rkau_debug_counters).
 */
typedef struct rkau_debug_counters {
    /** @brief The size of this struct in the header of the host. */
    uint32_t struct_size;
    /**
     * @brief The times that a stream had no data in time: one for each time
     * that a stream played silence until its late read was complete. Give
     * more stream_blocks_ahead, or complete the reads sooner.
     */
    uint64_t stream_underruns;
    /**
     * @brief The marker notifications that the audio thread dropped because
     * the marker queue was full. Give more max_markers, or call
     * rkau_context_update more often.
     */
    uint64_t dropped_markers;
} rkau_debug_counters;

/**
 * @brief Gives the counters of a context.
 *
 * Call it on the game thread. The audio thread counts at the same time, so a
 * counter can be higher at the next call.
 *
 * @param context The context.
 * @param out_counters Gets the values. The host sets its struct_size first. On
 * failure, all fields after struct_size are zero.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT or
 * RKAU_ERROR_INVALID_STRUCT_SIZE.
 */
RKAU_API rkau_result rkau_debug_get_counters(const rkau_context* context,
                                             rkau_debug_counters* out_counters);

#ifdef __cplusplus
}
#endif

#endif /* RAKIT_AUDIO_DEBUG_H */
