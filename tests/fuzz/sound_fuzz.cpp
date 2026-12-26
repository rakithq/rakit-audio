#include "sound_fuzz.hpp"

#include "codec/mp3_file.hpp"
#include "codec/vorbis.hpp"
#include "codec/vorbis_file.hpp"
#include "codec/wav.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"
#include "test_host.hpp"

#include <algorithm>
#include <array>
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

// The samples of the packets that `next` gives, up to the end of the file.
template <class Next> std::vector<float> all_samples(std::uint32_t channels, const Next& next) {
    std::vector<float> samples;
    for (;;) {
        const audio::codec::VorbisPacket packet = next();
        if (packet.bytes_used == 0) {
            return samples;
        }
        for (std::uint32_t frame = 0; frame < packet.frame_count; ++frame) {
            for (std::uint32_t channel = 0; channel < channels; ++channel) {
                samples.push_back(audio::codec::safe_sample(packet.channels[channel][frame]));
            }
        }
    }
}

// A reader with shared tables gives the samples of a decoder of its own, also
// for a broken file: the walk over the packets, which decodes no audio, finds
// the same packets and frames. After a seek, only the count of the frames is
// the same: a broken packet can play a rest of the packets before it, which
// the seek did not decode.
bool check_reader(const audio::codec::VorbisDecoder& decoder, std::string_view bytes) {
    const std::uint32_t channels = decoder.channel_count();
    std::size_t offset = decoder.header_size();
    const std::vector<float> wanted = all_samples(channels, [&] {
        const audio::codec::VorbisPacket packet = decoder.decode(bytes.substr(offset));
        offset += packet.bytes_used;
        return packet;
    });
    decoder.restart();
    std::vector<audio::codec::VorbisMemoryUnit> units;
    const std::span<std::byte> work = work_memory(units);
    CountingAllocator allocator;
    const rkau_allocator callbacks = allocator.interface();
    bool passed = true;
    {
        const auto setup =
            audio::codec::VorbisSetup::make(bytes, work_size, HostAllocator(callbacks), 3);
        if (!setup || !setup->fits(bytes)) {
            return false;
        }
        const auto file =
            audio::codec::VorbisFile::open(bytes, *setup, work, HostAllocator(callbacks), 3);
        if (!file || file->frame_count() * channels != wanted.size()) {
            return false;
        }
        std::vector<audio::codec::VorbisMemoryUnit> memory(
            audio::codec::vorbis_memory_units(file->reader_memory_size()));
        audio::codec::VorbisReader reader;
        reader.start(*file, std::as_writable_bytes(std::span(memory)));
        const auto next = [&reader] { return reader.next(); };
        passed = all_samples(channels, next) == wanted;
        for (const std::uint64_t part : {1U, 2U, 5U, 7U}) {
            const std::uint64_t frame = file->frame_count() * part / 8;
            const std::uint64_t before = reader.seek(frame);
            const std::vector<float> rest = all_samples(channels, next);
            passed = passed && rest.size() == ((file->frame_count() - frame) + before) * channels;
        }
    }
    return passed && allocator.live_allocations() == 0 && allocator.errors() == 0;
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
    return passed &&
           (!decoder || (check_reader(*decoder, bytes) && decode_like_a_stream(*decoder, bytes)));
}

// The samples of an MP3 reader up to the end of the file.
std::vector<float> all_samples(audio::codec::Mp3Reader& reader, std::uint32_t channels) {
    std::vector<float> samples;
    for (;;) {
        const audio::codec::Mp3Packet packet = reader.next();
        if (packet.frame_count == 0) {
            return samples;
        }
        for (std::size_t index = 0; index < std::size_t{packet.frame_count} * channels; ++index) {
            samples.push_back(audio::codec::safe_sample(packet.samples[index]));
        }
    }
}

// A reader gives the samples of the decoded file, and a seek gives exactly the
// rest of a play from the start, also for a broken file.
bool check_mp3(std::string_view bytes) {
    CountingAllocator allocator;
    const rkau_allocator callbacks = allocator.interface();
    bool passed = true;
    {
        const auto sound = audio::codec::decode_mp3(bytes, HostAllocator(callbacks), 3);
        const auto file = audio::codec::Mp3File::open(bytes, HostAllocator(callbacks), 3);
        passed = sound.has_value() == file.has_value();
        if (passed && file) {
            const std::uint32_t channels = file->channel_count();
            const std::size_t count = sound->frame_count() * channels;
            const std::vector<float> wanted(sound->samples(), sound->samples() + count);
            std::vector<audio::codec::VorbisMemoryUnit> memory(
                audio::codec::vorbis_memory_units(audio::codec::Mp3Reader::memory_size()));
            audio::codec::Mp3Reader reader;
            reader.start(*file, std::as_writable_bytes(std::span(memory)));
            passed = samples_are_safe(*sound) && file->frame_count() == sound->frame_count() &&
                     all_samples(reader, channels) == wanted;
            for (const std::uint64_t part : {1U, 2U, 5U, 7U, 8U}) {
                const std::uint64_t frame = file->frame_count() * part / 8;
                const std::uint64_t before = reader.seek(frame);
                const std::vector<float> rest = all_samples(reader, channels);
                passed =
                    passed && before <= frame &&
                    std::ranges::equal(rest, std::span(wanted).subspan(static_cast<std::size_t>(
                                                 (frame - before) * channels)));
            }
        }
    }
    return passed && allocator.live_allocations() == 0 && allocator.errors() == 0;
}

// A piece of music with one section of 12000 frames at 48 kHz.
std::string music_piece(const std::string& name, const std::string& mode) {
    return "[music." + name + "]\nbpm = 240\nbeats_per_bar = 1\nload = '" + mode + "'\n[music." +
           name + ".sections.one]\nbars = 1\nlayers = [{ sound = 'a' }]\n";
}

// Renders 16384 frames, and checks that at most 10 sounds are in them.
bool renders_safely(rkau_context* context) {
    std::vector<float> block(std::size_t{4096} * 2);
    bool safe = true;
    for (int step = 0; safe && step < 4; ++step) {
        safe = rkau_context_update(context, 0.0F) == RKAU_OK &&
               rkau_context_render(context, block.data(), 4096) == RKAU_OK &&
               std::ranges::all_of(block, [](float sample) {
                   return std::isfinite(sample) && std::fabs(sample) <= 10.0F * max_resampled;
               });
    }
    return safe;
}

// Plays the file in a context in each load mode, two of them looped, from its
// start, from a place in the middle, and with loop points, and as music, and
// checks the output and the host side after the destroy.
bool check_context(std::string_view bytes) {
    TestHost host;
    host.files.add("events.toml",
                   std::string("[events.c]\nsounds = ['a']\nloop = true\n"
                               "[events.d]\nsounds = ['a']\nload = 'decoded'\n"
                               "[events.s]\nsounds = ['a']\nload = 'stream'\nloop = true\n"
                               "[events.e]\nsounds = ['a']\nloop = true\n"
                               "loop_start = 1500\nloop_end = 4000\n"
                               "[events.f]\nsounds = ['a']\nload = 'decoded'\nloop = true\n"
                               "loop_start = 1500\nloop_end = 4000\n"
                               "[events.t]\nsounds = ['a']\nload = 'stream'\nloop = true\n"
                               "loop_start = 1500\nloop_end = 14000\n") +
                       music_piece("c", "compressed") + music_piece("d", "decoded") +
                       music_piece("s", "stream"));
    host.files.add("a", std::string(bytes));
    host.streams.add("a", std::string(bytes));
    rkau_context_desc desc = host.context_desc();
    desc.max_decoders = 8;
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
    for (const char* name : {"e", "f", "t", "s"}) {
        constexpr double start_seconds = 0.19;
        rkau_event_id event = 0;
        passed = passed && rkau_event_find(context, name, 1, &event) == RKAU_OK;
        passed = passed && rkau_event_play_at(context, event, start_seconds, nullptr) == RKAU_OK;
    }
    passed = passed && renders_safely(context);
    for (const char* name : {"c", "d", "s"}) {
        rkau_music_id music = 0;
        passed = passed && rkau_music_find(context, name, 1, &music) == RKAU_OK;
        passed = passed && rkau_music_play(context, music, 0) == RKAU_OK && renders_safely(context);
    }
    passed = rkau_context_destroy(context) == RKAU_OK && passed;
    return passed && host.allocator.live_allocations() == 0 && host.allocator.errors() == 0 &&
           host.files.live_files() == 0 && host.files.errors() == 0 &&
           host.streams.open_streams() == 0 && host.streams.errors() == 0;
}

// Plays an MP3 file as a stream whose blocks do not have the whole file and
// need an update each: once from the start and from a place in the middle, and
// looped, whose first play counts the frames. All plays that do not loop must
// end, also when parts of the file are broken, and no play reads for ever
// without a sound.
bool check_mp3_stream(std::string_view bytes) {
    // An Ogg or a WAV file can have MP3 frames in it. It plays in its own format,
    // with another length.
    if (!audio::codec::is_mp3_file(bytes)) {
        return true;
    }
    std::size_t frames = 0;
    {
        CountingAllocator allocator;
        const rkau_allocator callbacks = allocator.interface();
        const auto file = audio::codec::Mp3File::open(bytes, HostAllocator(callbacks), 3);
        if (!file) {
            return true;
        }
        // As many frames of the mixer, for each sample rate of a file, and one
        // second for the parts with no audio.
        frames =
            (static_cast<std::size_t>(file->frame_count()) * 48000 / file->sample_rate()) + 48000;
    }
    TestHost host;
    host.files.add("events.toml",
                   "[events.a]\nsounds = ['a']\nload = 'stream'\n"
                   "[events.b]\nsounds = ['a']\nload = 'stream'\nloop = true\n"
                   "loop_start = 1500\nloop_end = 14000\nloop_exit = 'now'\n"
                   "[events.c]\nsounds = ['a']\nload = 'stream'\nloop = true\nloop_end = 60000\n");
    host.streams.add("a", std::string(bytes));
    host.streams.set_mode(MemoryStreams::Mode::deferred);
    rkau_context_desc desc = host.context_desc();
    desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    rkau_context* context = nullptr;
    if (rkau_context_create(&desc, &context) != RKAU_OK) {
        return false;
    }
    bool passed = rkau_event_file_load(context, "events.toml", 11) == RKAU_OK;
    const auto play = [&](const char* name, double seconds) {
        rkau_event_id event = 0;
        rkau_instance instance = 0;
        passed = passed && rkau_event_find(context, name, 1, &event) == RKAU_OK;
        passed = passed && rkau_event_play_at(context, event, seconds, &instance) == RKAU_OK;
        return instance;
    };
    const auto update = [&] {
        host.streams.complete_reads();
        passed = passed && rkau_context_update(context, 0.01F) == RKAU_OK;
    };
    const auto has_ended = [&](rkau_instance instance) {
        rkau_instance_state state = RKAU_INSTANCE_STATE_PLAYING;
        passed = passed && rkau_instance_get_state(context, instance, &state) == RKAU_OK;
        return state == RKAU_INSTANCE_STATE_ENDED;
    };
    const std::array<rkau_instance, 2> once{play("a", 0.0), play("a", 0.19)};
    const std::array<rkau_instance, 3> looped{play("b", 0.0), play("b", 0.19), play("c", 0.0)};
    // Renders `count` frames, or fewer when all instances ended: the rest is
    // silence.
    const auto render = [&](std::size_t count) {
        std::vector<float> block(std::size_t{512} * 2);
        for (std::size_t frame = 0; passed && frame < count; frame += 512) {
            if (std::ranges::all_of(once, has_ended) && std::ranges::all_of(looped, has_ended)) {
                return;
            }
            passed = rkau_context_render(context, block.data(), 512) == RKAU_OK &&
                     std::ranges::all_of(block, [](float sample) {
                         return std::isfinite(sample) && std::fabs(sample) <= 10.0F * max_resampled;
                     });
            update();
        }
    };
    // The updates that a start needs. Each start reads the file at most a few
    // times.
    const std::size_t start_updates = 64 + (16 * (bytes.size() / RKAU_MIN_STREAM_BLOCK_SIZE));
    for (std::size_t count = 0; count < start_updates; ++count) {
        update();
    }
    const std::size_t reads = host.streams.total_reads();
    update();
    update();
    passed = passed && host.streams.total_reads() == reads;
    render(12000);
    for (const rkau_instance instance : looped) {
        // It can have ended.
        static_cast<void>(rkau_instance_end_loop(context, instance));
    }
    render(frames);
    passed = std::ranges::all_of(once, has_ended) && passed;
    while (host.streams.pending_reads() > 0) {
        host.streams.complete_reads();
    }
    passed = rkau_context_destroy(context) == RKAU_OK && passed;
    return passed && host.allocator.live_allocations() == 0 && host.allocator.errors() == 0 &&
           host.streams.open_streams() == 0 && host.streams.errors() == 0;
}

// The length of an instance is a time, or not known.
bool has_good_length(rkau_context* context, rkau_instance instance) {
    double seconds = 0.0;
    rkau_length_kind kind = RKAU_LENGTH_UNKNOWN;
    const rkau_result result = rkau_instance_get_length(context, instance, &seconds, &kind);
    return (result == RKAU_OK || result == RKAU_ERROR_STALE_HANDLE) && std::isfinite(seconds) &&
           seconds >= 0.0 && (kind != RKAU_LENGTH_UNKNOWN || seconds == 0.0);
}

// Plays the file by its path in each load mode, from its start and looped from a
// place in the middle, with reads that need an update each. A file with no known
// audio fails or ends, and a length is a time.
bool check_file_play(std::string_view bytes) {
    TestHost host;
    host.files.add("a", std::string(bytes));
    host.streams.add("a", std::string(bytes));
    host.streams.set_mode(MemoryStreams::Mode::deferred);
    rkau_context_desc desc = host.context_desc();
    desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    rkau_context* context = nullptr;
    if (rkau_context_create(&desc, &context) != RKAU_OK) {
        return false;
    }
    bool passed = true;
    std::vector<rkau_instance> instances;
    for (const rkau_load_mode mode :
         {RKAU_LOAD_MODE_STREAM, RKAU_LOAD_MODE_COMPRESSED, RKAU_LOAD_MODE_DECODED}) {
        for (const std::uint32_t loop : {0U, 1U}) {
            rkau_file_play_desc play{};
            play.struct_size = sizeof(play);
            play.load_mode = mode;
            play.path = "a";
            play.path_length = 1;
            play.loop = loop;
            play.start_seconds = loop == 0 ? 0.0 : 0.19;
            rkau_instance instance = 0;
            const rkau_result result = rkau_file_play(context, &play, &instance);
            const bool can_fail = mode != RKAU_LOAD_MODE_STREAM;
            passed =
                passed && (result == RKAU_OK || (can_fail && result == RKAU_ERROR_INVALID_FILE));
            if (result == RKAU_OK) {
                instances.push_back(instance);
            }
        }
    }
    for (int step = 0; passed && step < 8; ++step) {
        for (int reads = 0; reads < 8; ++reads) {
            // A slow disk: a search can start when the ring has a part of its blocks.
            // The size of the file tells how many reads are done in an update.
            host.streams.complete_reads(1 + (bytes.size() % 4));
            passed = passed && rkau_context_update(context, 0.0F) == RKAU_OK;
        }
        passed = passed && std::ranges::all_of(instances, [&](rkau_instance instance) {
                     return has_good_length(context, instance);
                 });
        std::vector<float> block(std::size_t{1024} * 2);
        passed = passed && rkau_context_render(context, block.data(), 1024) == RKAU_OK &&
                 std::ranges::all_of(block, [](float sample) {
                     return std::isfinite(sample) && std::fabs(sample) <= 10.0F * max_resampled;
                 });
    }
    host.streams.set_mode(MemoryStreams::Mode::synchronous);
    while (host.streams.pending_reads() > 0) {
        host.streams.complete_reads();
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
    const bool mp3 = check_mp3(bytes);
    const bool mp3_stream = check_mp3_stream(bytes);
    const bool context = check_context(bytes);
    const bool file_play = check_file_play(bytes);
    return wav && vorbis && mp3 && mp3_stream && context && file_play;
}

} // namespace rakit::test
