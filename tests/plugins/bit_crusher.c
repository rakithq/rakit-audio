/* A bit-crusher: an effect plug-in that makes a sound rough. It rounds each
 * sample to fewer bits, and it keeps each value for more than one frame. */
#include "example_plugins.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>

/* The places of the settings in the settings array. */
enum { setting_bits, setting_downsample };

typedef struct crusher {
    uint32_t channel_count;
    /* The steps of the rounding for one unit: 2 to the power bits - 1. */
    float steps;
    /* The number of frames that keep one value. */
    uint32_t downsample;
    /* The frames since the last new value. */
    uint32_t counter;
    /* The kept value of each channel. */
    float* held;
} crusher;

static void crusher_set(crusher* effect, const float* settings) {
    const uint32_t bits = (uint32_t)(settings[setting_bits] + 0.5f);
    effect->steps = ldexpf(1.0f, (int)bits - 1);
    effect->downsample = (uint32_t)(settings[setting_downsample] + 0.5f);
    if (effect->counter >= effect->downsample) {
        effect->counter = 0;
    }
}

static size_t crusher_size(uint32_t channel_count) {
    return sizeof(crusher) + (sizeof(float) * channel_count);
}

/* Game thread: gets memory for the effect and its channels. */
static rkau_result crusher_create(void* user_data, uint32_t sample_rate, uint32_t channel_count,
                                  const float* settings, const rkau_plugin_memory* memory,
                                  void** out_effect) {
    crusher* effect;
    uint32_t channel;
    (void)user_data;
    (void)sample_rate;
    effect =
        (crusher*)memory->allocate(memory->user_data, crusher_size(channel_count), sizeof(void*));
    if (effect == NULL) {
        return RKAU_ERROR_OUT_OF_MEMORY;
    }
    effect->channel_count = channel_count;
    effect->counter = 0;
    effect->held = (float*)(effect + 1);
    for (channel = 0; channel < channel_count; ++channel) {
        effect->held[channel] = 0.0f;
    }
    crusher_set(effect, settings);
    *out_effect = effect;
    return RKAU_OK;
}

/* Audio thread: changes the frames in place. It asks for no memory. */
static void crusher_process(void* user_data, void* effect_memory, float* frames,
                            uint32_t frame_count) {
    crusher* effect = (crusher*)effect_memory;
    uint32_t frame;
    uint32_t channel;
    (void)user_data;
    for (frame = 0; frame < frame_count; ++frame) {
        float* samples = frames + ((size_t)frame * effect->channel_count);
        for (channel = 0; channel < effect->channel_count; ++channel) {
            if (effect->counter == 0) {
                effect->held[channel] =
                    floorf((samples[channel] * effect->steps) + 0.5f) / effect->steps;
            }
            samples[channel] = effect->held[channel];
        }
        effect->counter = (effect->counter + 1) % effect->downsample;
    }
}

/* Audio thread: a hot reload of the mix file changed the settings. */
static void crusher_set_settings(void* user_data, void* effect, const float* settings) {
    (void)user_data;
    crusher_set((crusher*)effect, settings);
}

/* Game thread: gives the memory back. */
static void crusher_destroy(void* user_data, void* effect, const rkau_plugin_memory* memory) {
    (void)user_data;
    memory->deallocate(memory->user_data, effect,
                       crusher_size(((const crusher*)effect)->channel_count), sizeof(void*));
}

rkau_result example_bit_crusher_register(rkau_context* context) {
    static const rkau_effect_setting settings[] = {
        {"bits", 4, 1.0f, 16.0f, 8.0f},
        {"downsample", 10, 1.0f, 32.0f, 1.0f},
    };
    rkau_effect_desc desc = {0};
    desc.struct_size = sizeof(desc);
    desc.name = "bit_crusher";
    desc.name_length = 11;
    desc.settings = settings;
    desc.setting_count = 2;
    desc.user_data = NULL;
    desc.create = crusher_create;
    desc.process = crusher_process;
    desc.set_settings = crusher_set_settings;
    desc.destroy = crusher_destroy;
    return rkau_effect_register(context, &desc);
}
