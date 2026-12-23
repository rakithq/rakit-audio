/*
 * Rakit Audio SDL3 backend adapter: public C API.
 *
 * A small library of its own that plays the output of a context on the
 * default audio device of SDL3. It is a host of the C API of Rakit Audio:
 * the core does not depend on SDL3. It follows the rules in
 * docs/c-api-rules.md. It must compile as C11 and as C++.
 *
 * The host calls SDL_Init(SDL_INIT_AUDIO) first, and closes each device
 * before SDL_Quit. (SDL_Quit destroys the audio streams, so a close after it
 * only frees the device. Do not close a device of an earlier SDL_Init after
 * a new SDL_Init.) Typical use:
 *
 *   uint32_t rate = 0, channels = 0;
 *   rkau_sdl3_get_default_format(&rate, &channels);
 *   ... make the context with this sample rate and channel count ...
 *   rkau_sdl3_device_open(context, rate, channels, &device);
 *   ... each frame: rkau_context_update(context, dt) ...
 *   rkau_sdl3_device_close(device);
 *   rkau_context_destroy(context);
 */
#ifndef RAKIT_AUDIO_SDL3_H
#define RAKIT_AUDIO_SDL3_H

#include "rakit_audio.h"

#if defined(RKAU_SDL3_SHARED)
#if defined(_WIN32)
#if defined(RKAU_SDL3_BUILD)
#define RKAU_SDL3_API __declspec(dllexport)
#else
#define RKAU_SDL3_API __declspec(dllimport)
#endif
#else
#define RKAU_SDL3_API __attribute__((visibility("default")))
#endif
#else
#define RKAU_SDL3_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum {
    /**
     * @brief SDL3 could not open or start the audio device. SDL_GetError
     * tells why. The value is far from the result codes of rakit_audio.h,
     * so that the two lists cannot collide.
     */
    RKAU_SDL3_ERROR_DEVICE = 1000
};

/**
 * @brief An SDL3 audio stream on the default playback device. Its callback
 * renders the output of one context.
 *
 * The callback runs on the audio thread of SDL3, which is the audio thread of
 * the context: it calls only rkau_context_render. When the default device of
 * the system changes (for example, when the user connects headphones), SDL3
 * moves the stream to the new device, and the sound continues there.
 */
typedef struct rkau_sdl3_device rkau_sdl3_device;

/**
 * @brief Gives a format for a context from the default playback device of
 * SDL3: its sample rate, limited to RKAU_MIN_SAMPLE_RATE to
 * RKAU_MAX_SAMPLE_RATE, and a channel count of 2, 6 or 8 (fewer than 6
 * device channels give 2, 6 or 7 give 6, and 8 or more give 8).
 *
 * @param out_sample_rate Gets the sample rate, or 0 on failure.
 * @param out_channel_count Gets the channel count, or 0 on failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also when the audio
 * subsystem of SDL3 is not initialized) or RKAU_SDL3_ERROR_DEVICE.
 */
RKAU_SDL3_API rkau_result rkau_sdl3_get_default_format(uint32_t* out_sample_rate,
                                                       uint32_t* out_channel_count);

/**
 * @brief Opens an SDL3 audio stream on the default playback device, with
 * 32-bit float samples, and starts it. From then on, the audio thread of
 * SDL3 calls rkau_context_render for the context. SDL3 changes the format of
 * the output to the format of the device when they are not the same.
 *
 * Open one device for each context: two devices would call
 * rkau_context_render on two threads. Close the device before the context is
 * destroyed. The device gets its memory from the C heap. Its callback
 * renders into a buffer that it makes here, so it allocates no memory itself.
 *
 * @param context The context.
 * @param sample_rate The sample rate of the context: the same value as in
 * its rkau_context_desc. A different value plays the sound at a wrong
 * speed.
 * @param channel_count The channel count of the context: the same value as
 * in its rkau_context_desc. A different value makes rkau_context_render
 * write outside the buffer of the device.
 * @param out_device Gets the new device on success, and null on failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also for a sample rate or
 * a channel count that a context does not accept, and when the audio
 * subsystem of SDL3 is not initialized), RKAU_ERROR_OUT_OF_MEMORY or
 * RKAU_SDL3_ERROR_DEVICE.
 */
RKAU_SDL3_API rkau_result rkau_sdl3_device_open(rkau_context* context, uint32_t sample_rate,
                                                uint32_t channel_count,
                                                rkau_sdl3_device** out_device);

/**
 * @brief Stops the audio stream, closes the device and destroys it. When the
 * function returns, the audio thread of SDL3 does not call
 * rkau_context_render for the context any more, so the host can destroy the
 * context. After SDL_Quit, which destroyed the stream already, it only frees
 * the device.
 *
 * @param device The device, or null. A null device does nothing.
 * @return RKAU_OK.
 */
RKAU_SDL3_API rkau_result rkau_sdl3_device_close(rkau_sdl3_device* device);

/**
 * @brief Gives the clock of SDL3 (SDL_GetTicksNS) for rkau_context_desc.clock.
 * SDL3 gives each input event the time of this clock, so a game can give the
 * `timestamp` of an event to rkau_music_get_beat. Its `now` function is safe on
 * the audio thread.
 *
 * @param out_clock Gets the clock.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT.
 */
RKAU_SDL3_API rkau_result rkau_sdl3_get_clock(rkau_clock* out_clock);

/**
 * @brief Gives an estimate of the time from the call for a frame to the moment
 * when the player hears it, for rkau_context_set_output_delay.
 *
 * It is the time of one buffer of the device, because SDL3 knows no more: the
 * sound server of the system, a TV or wireless headphones can add much more. So
 * a game where the beat counts also needs the correction of the player
 * (docs/c-api.md). The estimate can change when the default device changes: get
 * it again after SDL_EVENT_AUDIO_DEVICE_ADDED, SDL_EVENT_AUDIO_DEVICE_REMOVED
 * and SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED.
 *
 * @param device The device.
 * @param out_seconds Gets the delay, from 0 to RKAU_MAX_OUTPUT_DELAY, or 0 on
 * failure.
 * @return RKAU_OK, or RKAU_ERROR_INVALID_ARGUMENT (also after SDL_Quit) or
 * RKAU_SDL3_ERROR_DEVICE.
 */
RKAU_SDL3_API rkau_result rkau_sdl3_device_get_delay(const rkau_sdl3_device* device,
                                                     float* out_seconds);

#ifdef __cplusplus
}
#endif

#endif /* RAKIT_AUDIO_SDL3_H */
