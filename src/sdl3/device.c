/*
 * The SDL3 backend adapter: an SDL3 audio stream whose callback renders the
 * output of a context. It is written in C, as a host of the C API.
 */
#include "rakit_audio_sdl3.h"

#include "rakit_audio.h"
#include "sdl3/format.h"

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

/* The frames of one rkau_context_render call in the callback. The callback
 * renders larger requests in more calls. */
#define RENDER_BLOCK_FRAMES 512u

struct rkau_sdl3_device {
    rkau_context* context;
    SDL_AudioStream* stream;
    /* The bytes of one frame: channel count x 4. */
    uint32_t frame_bytes;
    /* RENDER_BLOCK_FRAMES frames. */
    float* buffer;
};

static int is_supported_format(uint32_t sample_rate, uint32_t channel_count) {
    return sample_rate >= RKAU_MIN_SAMPLE_RATE && sample_rate <= RKAU_MAX_SAMPLE_RATE &&
           (channel_count == 2u || channel_count == 6u || channel_count == 8u);
}

/* Runs on the audio thread of SDL3. SDL3 asks for at least
 * `additional_amount` more bytes. */
static void SDLCALL render_more(void* user_data, SDL_AudioStream* stream, int additional_amount,
                                int total_amount) {
    (void)total_amount;
    const rkau_sdl3_device* device = (const rkau_sdl3_device*)user_data;
    if (additional_amount <= 0) {
        return;
    }
    /* Round up to whole frames: SDL3 accepts only whole frames. */
    uint32_t frames =
        ((uint32_t)additional_amount + device->frame_bytes - 1u) / device->frame_bytes;
    while (frames > 0u) {
        const uint32_t count = frames < RENDER_BLOCK_FRAMES ? frames : RENDER_BLOCK_FRAMES;
        rkau_context_render(device->context, device->buffer, count);
        if (!SDL_PutAudioStreamData(stream, device->buffer, (int)(count * device->frame_bytes))) {
            return;
        }
        frames -= count;
    }
}

static uint64_t ticks_now(void* user_data) {
    (void)user_data;
    return SDL_GetTicksNS();
}

rkau_result rkau_sdl3_get_default_format(uint32_t* out_sample_rate, uint32_t* out_channel_count) {
    if (out_sample_rate != NULL) {
        *out_sample_rate = 0;
    }
    if (out_channel_count != NULL) {
        *out_channel_count = 0;
    }
    if (out_sample_rate == NULL || out_channel_count == NULL || SDL_WasInit(SDL_INIT_AUDIO) == 0) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    SDL_AudioSpec spec;
    SDL_zero(spec);
    if (!SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL)) {
        return RKAU_SDL3_ERROR_DEVICE;
    }
    rakit_audio_sdl3_choose_context_format(spec.freq, spec.channels, out_sample_rate,
                                           out_channel_count);
    return RKAU_OK;
}

rkau_result rkau_sdl3_device_open(rkau_context* context, uint32_t sample_rate,
                                  uint32_t channel_count, rkau_sdl3_device** out_device) {
    if (out_device == NULL) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_device = NULL;
    if (context == NULL || !is_supported_format(sample_rate, channel_count) ||
        SDL_WasInit(SDL_INIT_AUDIO) == 0) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    rkau_sdl3_device* device = (rkau_sdl3_device*)calloc(1, sizeof(rkau_sdl3_device));
    if (device == NULL) {
        return RKAU_ERROR_OUT_OF_MEMORY;
    }
    device->context = context;
    device->frame_bytes = channel_count * (uint32_t)sizeof(float);
    device->buffer = (float*)malloc((size_t)RENDER_BLOCK_FRAMES * device->frame_bytes);
    if (device->buffer == NULL) {
        free(device);
        return RKAU_ERROR_OUT_OF_MEMORY;
    }
    SDL_AudioSpec spec;
    SDL_zero(spec);
    spec.format = SDL_AUDIO_F32;
    spec.channels = (int)channel_count;
    spec.freq = (int)sample_rate;
    /* The default device, not a device id: SDL3 then moves the stream when
     * the default device of the system changes. */
    device->stream =
        SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, render_more, device);
    if (device->stream == NULL) {
        free(device->buffer);
        free(device);
        return RKAU_SDL3_ERROR_DEVICE;
    }
    /* SDL3 opens the device paused. */
    if (!SDL_ResumeAudioStreamDevice(device->stream)) {
        SDL_DestroyAudioStream(device->stream);
        free(device->buffer);
        free(device);
        return RKAU_SDL3_ERROR_DEVICE;
    }
    *out_device = device;
    return RKAU_OK;
}

rkau_result rkau_sdl3_device_close(rkau_sdl3_device* device) {
    if (device == NULL) {
        return RKAU_OK;
    }
    /* SDL3 runs the callback with the device locked, and the destroy takes
     * that lock to unbind the stream, so no render runs after this call.
     * After SDL_Quit, SDL3 destroyed the stream already. */
    if (SDL_WasInit(SDL_INIT_AUDIO) != 0) {
        SDL_DestroyAudioStream(device->stream);
    }
    free(device->buffer);
    free(device);
    return RKAU_OK;
}

rkau_result rkau_sdl3_get_clock(rkau_clock* out_clock) {
    if (out_clock == NULL) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    out_clock->user_data = NULL;
    out_clock->now = ticks_now;
    return RKAU_OK;
}

rkau_result rkau_sdl3_device_get_delay(const rkau_sdl3_device* device, float* out_seconds) {
    if (out_seconds == NULL) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_seconds = 0.0f;
    if (device == NULL || SDL_WasInit(SDL_INIT_AUDIO) == 0) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    SDL_AudioSpec spec;
    SDL_zero(spec);
    int buffer_frames = 0;
    if (!SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(device->stream), &spec,
                                  &buffer_frames) ||
        spec.freq <= 0) {
        return RKAU_SDL3_ERROR_DEVICE;
    }
    /* The device plays the buffer before, while SDL3 asks for the next one. */
    const float seconds = (float)buffer_frames / (float)spec.freq;
    *out_seconds = SDL_clamp(seconds, 0.0f, RKAU_MAX_OUTPUT_DELAY);
    return RKAU_OK;
}
