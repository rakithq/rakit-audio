// A decoder plug-in for tests (rkau_decoder_register), and its files.
#pragma once

#include "rakit_audio.h"
#include "rakit_test.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rakit::test {

// A test decoder: files that start with "TEST", whose samples are bytes
// after a header of 8 bytes: each byte b plays as (b - 128) / 128. It
// decodes whole units of `unit` frames, and the first `priming` frames of a
// file do not play, as the encoder delay of some formats.
struct ByteDecoder {
    std::array<rkau_file_extension, 1> extensions{{{.text = "tst", .length = 3}}};
    std::string magic = "TEST";
    std::uint32_t channel_count = 1;
    std::uint32_t sample_rate = 48000;
    std::uint32_t unit = 1;
    std::uint32_t priming = 0;
    std::size_t voice_memory_size = 0;
    // A frame count of 0, as a stream can give.
    bool hides_frame_count = false;
    // Bytes of encoded audio that the file does not have.
    std::uint64_t extra_data = 0;
    // The decode gives frames only when it gets at least these bytes.
    std::size_t min_bytes = 0;
    // Frames that the frame count tells and the file does not have, as a
    // broken header can tell.
    std::uint64_t extra_frames = 0;
    // The bytes before the samples.
    std::uint64_t header_size = 8;
    rkau_result open_result = RKAU_OK;
    // When set, open() calls functions of this context and keeps their
    // results.
    rkau_context* reenter = nullptr;
    std::vector<rkau_result> reentry_results;
    int opens = 0;
    // The seeks to a frame that the file does not have, and all frames that
    // decode() gave.
    int seeks_past_end = 0;
    std::size_t decoded_frames = 0;

    static rkau_result open(void* user_data, const void* /*bytes*/, std::size_t /*size*/,
                            std::uint64_t file_size, rkau_decoder_info* out_info) {
        auto* decoder = static_cast<ByteDecoder*>(user_data);
        ++decoder->opens;
        if (decoder->reenter != nullptr) {
            rkau_context* context = std::exchange(decoder->reenter, nullptr);
            rkau_event_id event = 0;
            rkau_event_find(context, "other", 5, &event);
            rkau_file_play_desc play{};
            play.struct_size = sizeof(play);
            play.path = "other.wav";
            play.path_length = 9;
            decoder->reentry_results = {
                rkau_event_file_load(context, "events2.toml", 12),
                rkau_mix_load(context, "mix.toml", 8),
                rkau_event_play(context, event, nullptr),
                rkau_file_play(context, &play, nullptr),
                rkau_context_update(context, 0.0F),
                rkau_file_changed(context, "events.toml", 11),
                rkau_context_destroy(context),
            };
        }
        if (decoder->open_result != RKAU_OK || file_size < decoder->header_size) {
            return decoder->open_result;
        }
        out_info->sample_rate = decoder->sample_rate;
        out_info->channel_count = decoder->channel_count;
        out_info->data_offset = decoder->header_size;
        const std::uint64_t frames = (file_size - decoder->header_size) / decoder->channel_count;
        out_info->data_size = (frames * decoder->channel_count) + decoder->extra_data;
        out_info->frame_count =
            (frames > decoder->priming ? frames - decoder->priming : 1) + decoder->extra_frames;
        if (decoder->hides_frame_count) {
            out_info->frame_count = 0;
        }
        return RKAU_OK;
    }
    static void seek(void* user_data, void* /*voice*/, const rkau_decoder_info* info,
                     std::uint64_t frame, std::uint64_t* out_byte, std::uint64_t* out_skip_frames) {
        // From the start of the unit of the frame, after the priming.
        auto* decoder = static_cast<ByteDecoder*>(user_data);
        decoder->seeks_past_end += info->frame_count > 0 && frame >= info->frame_count ? 1 : 0;
        const std::uint64_t file_frame = frame + decoder->priming;
        *out_byte = file_frame / decoder->unit * decoder->unit * info->channel_count;
        *out_skip_frames = file_frame % decoder->unit;
    }
    static std::uint32_t decode(void* user_data, void* /*voice*/, const rkau_decoder_info* info,
                                const void* bytes, std::size_t size, float* frames,
                                std::uint32_t max_frames, std::size_t* out_used) {
        const std::uint32_t unit = static_cast<ByteDecoder*>(user_data)->unit;
        if (size < static_cast<ByteDecoder*>(user_data)->min_bytes) {
            *out_used = 0;
            return 0;
        }
        const auto* samples = static_cast<const unsigned char*>(bytes);
        std::size_t count = std::min<std::size_t>(size / info->channel_count, max_frames);
        count = count / unit * unit;
        for (std::size_t index = 0; index < count * info->channel_count; ++index) {
            frames[index] = (static_cast<float>(samples[index]) - 128.0F) / 128.0F;
        }
        *out_used = count * info->channel_count;
        static_cast<ByteDecoder*>(user_data)->decoded_frames += count;
        return static_cast<std::uint32_t>(count);
    }

    [[nodiscard]] rkau_decoder_desc desc(std::string_view name = "bytes") {
        return rkau_decoder_desc{
            .struct_size = sizeof(rkau_decoder_desc),
            .name = name.data(),
            .name_length = name.size(),
            .extensions = extensions.data(),
            .extension_count = static_cast<std::uint32_t>(extensions.size()),
            .magic = magic.data(),
            .magic_size = magic.size(),
            .voice_memory_size = voice_memory_size,
            .user_data = this,
            .open = &ByteDecoder::open,
            .seek = &ByteDecoder::seek,
            .decode = &ByteDecoder::decode,
        };
    }

    void add_to(rkau_context* context, std::string_view name = "bytes") {
        const rkau_decoder_desc made = desc(name);
        REQUIRE(rkau_decoder_register(context, &made) == RKAU_OK);
    }
};

// The byte of the sample `index` of the test files.
inline unsigned char byte_at(std::size_t index) {
    return static_cast<unsigned char>((index * 7) % 256);
}

// What the test decoder plays for byte_at(index).
inline float value_at(std::size_t index) {
    return (static_cast<float>(byte_at(index)) - 128.0F) / 128.0F;
}

// A file of the test decoder with `samples` samples.
inline std::string byte_file(std::size_t samples, std::string_view magic = "TEST",
                             std::size_t header_size = 8) {
    std::string bytes(magic);
    bytes.resize(header_size, '\0');
    for (std::size_t index = 0; index < samples; ++index) {
        bytes.push_back(static_cast<char>(byte_at(index)));
    }
    return bytes;
}

} // namespace rakit::test
