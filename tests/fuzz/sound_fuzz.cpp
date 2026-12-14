#include "sound_fuzz.hpp"

#include "codec/vorbis.hpp"
#include "codec/wav.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"
#include "test_host.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rakit::test {
namespace {

using audio::HostAllocator;
using audio::codec::DecodedSound;

// The largest sample that a decoder may give (codec::safe_sample).
constexpr float max_sample = 65536.0F;
// The Hermite curve of the resampler goes up to 1.25 times past the largest
// of its four samples.
constexpr float max_resampled = 1.25F * max_sample;
constexpr std::size_t work_size = std::size_t{256} * 1024;

bool samples_are_safe(const DecodedSound& sound) {
    const std::size_t count = sound.frame_count() * sound.channel_count();
    return std::all_of(sound.samples(), sound.samples() + count, [](float sample) {
        return std::isfinite(sample) && std::fabs(sample) <= max_sample;
    });
}

bool check_wav(std::string_view bytes) {
    CountingAllocator allocator;
    const rkau_allocator callbacks = allocator.interface();
    bool passed = true;
    {
        const auto sound = audio::codec::decode_wav(bytes, HostAllocator(callbacks), 3);
        passed = !sound || samples_are_safe(*sound);
    }
    // The header of a stream comes from the start of the file only.
    for (const std::size_t size : {bytes.size() / 3, bytes.size() / 2, bytes.size()}) {
        const auto layout = audio::codec::read_wav_layout(bytes.substr(0, size), bytes.size());
        if (layout && (layout->format.block_align == 0 || layout->data_offset > size)) {
            passed = false;
        }
    }
    return passed && allocator.live_allocations() == 0 && allocator.errors() == 0;
}

// A buffer for decoder work memory with the alignment of the library.
std::span<std::byte> work_memory(std::vector<audio::codec::VorbisMemoryUnit>& units) {
    units.resize(work_size / sizeof(audio::codec::VorbisMemoryUnit));
    return {reinterpret_cast<std::byte*>(units.data()), work_size};
}

// Reads each sample of a packet, so that the sanitizer checks it.
bool channels_are_readable(const audio::codec::VorbisDecoder& decoder,
                           const audio::codec::VorbisPacket& packet) {
    for (std::uint32_t channel = 0; channel < decoder.channel_count(); ++channel) {
        for (std::uint32_t frame = 0; frame < packet.frame_count; ++frame) {
            if (std::isnan(audio::codec::safe_sample(packet.channels[channel][frame]))) {
                return false;
            }
        }
    }
    return true;
}

// The stream way: blocks of a size from the file itself, and the bytes that
// a step did not use again with the next block. Twice, with a restart in
// between, as a loop does.
bool decode_like_a_stream(const audio::codec::VorbisDecoder& decoder, std::string_view bytes) {
    const std::size_t block = 1 + (bytes.size() % 4096);
    for (int round = 0; round < 2; ++round) {
        std::string window;
        std::size_t next = decoder.header_size();
        for (;;) {
            const audio::codec::VorbisPacket packet = decoder.decode(window);
            if (packet.bytes_used == 0) {
                if (next >= bytes.size()) {
                    break;
                }
                window += bytes.substr(next, block);
                next += block;
                continue;
            }
            if (packet.bytes_used > window.size() || packet.frame_count > 8192) {
                return false;
            }
            window.erase(0, packet.bytes_used);
            if (!channels_are_readable(decoder, packet)) {
                return false;
            }
        }
        decoder.restart();
    }
    return true;
}

bool check_vorbis(std::string_view bytes) {
    std::vector<audio::codec::VorbisMemoryUnit> units;
    const std::span<std::byte> memory = work_memory(units);
    CountingAllocator allocator;
    const rkau_allocator callbacks = allocator.interface();
    bool passed = true;
    {
        const auto sound = audio::codec::decode_vorbis(bytes, memory, HostAllocator(callbacks), 3);
        passed = !sound || samples_are_safe(*sound);
    }
    passed = passed && allocator.live_allocations() == 0 && allocator.errors() == 0;
    const auto decoder = audio::codec::VorbisDecoder::open(memory, bytes);
    return passed && (!decoder || decode_like_a_stream(*decoder, bytes));
}

// Plays the file in a context in each load mode, two of them looped, and
// checks the output and the host side after the destroy.
bool check_context(std::string_view bytes) {
    TestHost host;
    host.files.add("events.toml", "[events.c]\nsounds = ['a']\nloop = true\n"
                                  "[events.d]\nsounds = ['a']\nload = 'decoded'\n"
                                  "[events.s]\nsounds = ['a']\nload = 'stream'\nloop = true\n");
    host.files.add("a", std::string(bytes));
    host.streams.add("a", std::string(bytes));
    rkau_context_desc desc = host.context_desc();
    desc.max_decoders = 4;
    desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    rkau_context* context = nullptr;
    if (rkau_context_create(&desc, &context) != RKAU_OK) {
        return false;
    }
    bool passed = rkau_event_file_load(context, "events.toml", 11) == RKAU_OK;
    for (const char* name : {"c", "d", "s"}) {
        rkau_event_id event = 0;
        passed = passed && rkau_event_find(context, name, 1, &event) == RKAU_OK;
        passed = passed && rkau_event_play(context, event, nullptr) == RKAU_OK;
    }
    std::vector<float> block(std::size_t{4096} * 2);
    for (int step = 0; passed && step < 4; ++step) {
        passed = rkau_context_update(context, 0.0F) == RKAU_OK &&
                 rkau_context_render(context, block.data(), 4096) == RKAU_OK &&
                 std::ranges::all_of(block, [](float sample) {
                     return std::isfinite(sample) && std::fabs(sample) <= 3.0F * max_resampled;
                 });
    }
    passed = rkau_context_destroy(context) == RKAU_OK && passed;
    return passed && host.allocator.live_allocations() == 0 && host.allocator.errors() == 0 &&
           host.files.live_files() == 0 && host.files.errors() == 0 &&
           host.streams.open_streams() == 0 && host.streams.errors() == 0;
}

} // namespace

bool check_sound_bytes(std::string_view bytes) {
    const bool wav = check_wav(bytes);
    const bool vorbis = check_vorbis(bytes);
    const bool context = check_context(bytes);
    return wav && vorbis && context;
}

} // namespace rakit::test
