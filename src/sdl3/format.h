/*
 * The choice of a context format for a device format. Internal to the SDL3
 * backend adapter; its test compiles format.c too.
 */
#ifndef RAKIT_AUDIO_SDL3_FORMAT_H
#define RAKIT_AUDIO_SDL3_FORMAT_H

#include <stdint.h>

/* Gives the sample rate and the channel count of a context for a device with
 * `device_rate` frames per second and `device_channels` channels: the rate
 * limited to the range of a context, and 2, 6 or 8 channels. */
void rakit_audio_sdl3_choose_context_format(int device_rate, int device_channels,
                                            uint32_t* out_sample_rate, uint32_t* out_channel_count);

#endif /* RAKIT_AUDIO_SDL3_FORMAT_H */
