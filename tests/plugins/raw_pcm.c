/* A decoder plug-in for a small raw PCM format: the 8 bytes "RAWPCM16",
 * the sample rate (32 bits) and the channel count (16 bits, then 16 bits of
 * zero), all little-endian, then 16-bit little-endian samples, interleaved.
 * The files have the extension "pcm". */
#include "example_plugins.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define RAW_PCM_HEADER_SIZE 16u

static uint32_t read_u32(const unsigned char* bytes) {
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

/* Game thread: reads the header. The library checked the magic bytes. */
static rkau_result raw_pcm_open(void* user_data, const void* bytes, size_t size, uint64_t file_size,
                                rkau_decoder_info* out_info) {
    const unsigned char* header = (const unsigned char*)bytes;
    uint32_t channel_count;
    (void)user_data;
    if (size < RAW_PCM_HEADER_SIZE) {
        return RKAU_ERROR_INVALID_FILE;
    }
    channel_count = (uint32_t)header[12] | ((uint32_t)header[13] << 8);
    if (channel_count != 1 && channel_count != 2) {
        return RKAU_ERROR_INVALID_FILE;
    }
    out_info->sample_rate = read_u32(header + 8);
    out_info->channel_count = channel_count;
    out_info->data_offset = RAW_PCM_HEADER_SIZE;
    out_info->frame_count = (file_size - RAW_PCM_HEADER_SIZE) / (2u * channel_count);
    out_info->data_size = out_info->frame_count * 2u * channel_count;
    return RKAU_OK;
}

/* Audio thread: each frame has a fixed size, so a seek is a product. The
 * format keeps no state in the voice. */
static void raw_pcm_seek(void* user_data, void* voice, const rkau_decoder_info* info,
                         uint64_t frame, uint64_t* out_byte, uint64_t* out_skip_frames) {
    (void)user_data;
    (void)voice;
    *out_byte = frame * 2u * info->channel_count;
    *out_skip_frames = 0;
}

/* Audio thread: converts whole frames. */
static uint32_t raw_pcm_decode(void* user_data, void* voice, const rkau_decoder_info* info,
                               const void* bytes, size_t size, float* frames, uint32_t max_frames,
                               size_t* out_used) {
    const unsigned char* samples = (const unsigned char*)bytes;
    const size_t frame_size = 2u * info->channel_count;
    size_t count = size / frame_size;
    size_t index;
    (void)user_data;
    (void)voice;
    if (count > max_frames) {
        count = max_frames;
    }
    for (index = 0; index < count * info->channel_count; ++index) {
        const int16_t value =
            (int16_t)(uint16_t)((uint16_t)samples[2 * index] |
                                (uint16_t)((uint16_t)samples[(2 * index) + 1] << 8));
        frames[index] = (float)value / 32768.0f;
    }
    *out_used = count * frame_size;
    return (uint32_t)count;
}

rkau_result example_raw_pcm_register(rkau_context* context) {
    static const rkau_file_extension extensions[] = {{"pcm", 3}};
    rkau_decoder_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.name = "raw_pcm";
    desc.name_length = 7;
    desc.extensions = extensions;
    desc.extension_count = 1;
    desc.magic = "RAWPCM16";
    desc.magic_size = 8;
    desc.voice_memory_size = 0;
    desc.user_data = NULL;
    desc.open = raw_pcm_open;
    desc.seek = raw_pcm_seek;
    desc.decode = raw_pcm_decode;
    return rkau_decoder_register(context, &desc);
}
