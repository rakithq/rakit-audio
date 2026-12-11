#include "format.h"

#include "rakit_audio.h"

#include <stdint.h>

void rakit_audio_sdl3_choose_context_format(int device_rate, int device_channels,
                                            uint32_t* out_sample_rate,
                                            uint32_t* out_channel_count) {
    if (device_rate < (int)RKAU_MIN_SAMPLE_RATE) {
        *out_sample_rate = RKAU_MIN_SAMPLE_RATE;
    } else if (device_rate > (int)RKAU_MAX_SAMPLE_RATE) {
        *out_sample_rate = RKAU_MAX_SAMPLE_RATE;
    } else {
        *out_sample_rate = (uint32_t)device_rate;
    }
    /* A context has no layout between stereo and 5.1, so a device with 3 to
     * 5 channels gets stereo: SDL3 puts it on the front pair. */
    if (device_channels < 6) {
        *out_channel_count = 2u;
    } else if (device_channels < 8) {
        *out_channel_count = 6u;
    } else {
        *out_channel_count = 8u;
    }
}
