/*
 * Rakit Audio debug tools: public C API.
 *
 * Optional calls that help a developer look into a context, for example to
 * find why a sound does not play: the memory of each memory tag, the use of
 * the fixed-size pools and the counters. They are part of the Rakit Audio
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
     * become virtual.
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
 * @param out_counters Gets the values. The host sets its struct_size first.
 * On failure, all fields after struct_size are zero.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT or
 * RKAU_ERROR_INVALID_STRUCT_SIZE.
 */
RKAU_API rkau_result rkau_debug_get_counters(const rkau_context* context,
                                             rkau_debug_counters* out_counters);

#ifdef __cplusplus
}
#endif

#endif /* RAKIT_AUDIO_DEBUG_H */
