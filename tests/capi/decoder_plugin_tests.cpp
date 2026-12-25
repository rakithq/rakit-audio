// Tests of the decoder plug-ins (rkau_decoder_register) through the C API.
#include "byte_decoder.hpp"
#include "global_new_counter.hpp"
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::byte_file;
using rakit::test::ByteDecoder;
using rakit::test::MixContext;
using rakit::test::TestHost;
using rakit::test::value_at;

namespace {

// A context with small stream blocks, so that a short file fills more than
// one ring.
struct SmallStreams {
    SmallStreams() {
        rkau_context_desc desc = host.context_desc();
        desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
        desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
        rkau_context_create(&desc, &handle);
    }
    ~SmallStreams() { rkau_context_destroy(handle); }
    SmallStreams(const SmallStreams&) = delete;
    SmallStreams& operator=(const SmallStreams&) = delete;
    SmallStreams(SmallStreams&&) = delete;
    SmallStreams& operator=(SmallStreams&&) = delete;

    [[nodiscard]] rkau_context* get() const noexcept { return handle; }
    [[nodiscard]] rkau_result load(std::string_view events) {
        host.files.add("events.toml", std::string(events));
        return rkau_event_file_load(handle, "events.toml", 11);
    }
    void play(std::string_view name) const {
        rkau_event_id event = 0;
        REQUIRE(rkau_event_find(handle, name.data(), name.size(), &event) == RKAU_OK);
        REQUIRE(rkau_event_play(handle, event, nullptr) == RKAU_OK);
    }
    // The left channel of the next `frames` frames, with an update before
    // each block of 512 frames, so that the stream reads go on.
    [[nodiscard]] std::vector<float> render_left(std::size_t frames) const {
        std::vector<float> left;
        std::vector<float> block(std::size_t{512} * 2);
        while (left.size() < frames) {
            rkau_context_update(handle, 0.0F);
            rkau_context_render(handle, block.data(), 512);
            for (std::size_t frame = 0; frame < 512 && left.size() < frames; ++frame) {
                left.push_back(block[frame * 2]);
            }
        }
        return left;
    }

    TestHost host;
    rkau_context* handle = nullptr;
};

// The number of frames of `left` from `first` on that are not value_at() of
// the sample (`first` + frame) % `length`.
std::size_t count_wrong(const std::vector<float>& left, std::size_t length, std::size_t first = 0) {
    std::size_t wrong = 0;
    for (std::size_t frame = first; frame < left.size(); ++frame) {
        wrong += left[frame] == value_at(frame % length) ? 0U : 1U;
    }
    return wrong;
}

} // namespace

TEST_CASE("a decoder plug-in registers once by its name") {
    ByteDecoder decoder;
    MixContext context;
    const rkau_decoder_desc desc = decoder.desc();
    CHECK(rkau_decoder_register(context.get(), &desc) == RKAU_OK);
    CHECK(rkau_decoder_register(context.get(), &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    const rkau_decoder_desc other = decoder.desc("other");
    CHECK(rkau_decoder_register(context.get(), &other) == RKAU_OK);
}

TEST_CASE("a decoder plug-in with a bad field does not register") {
    ByteDecoder decoder;
    MixContext context;
    const rkau_decoder_desc good = decoder.desc();
    CHECK(rkau_decoder_register(nullptr, &good) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_decoder_register(context.get(), nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    const auto rejects = [&](auto change, rkau_result expected = RKAU_ERROR_INVALID_ARGUMENT) {
        rkau_decoder_desc desc = decoder.desc();
        change(desc);
        return rkau_decoder_register(context.get(), &desc) == expected;
    };
    CHECK(rejects([](rkau_decoder_desc& desc) { desc.struct_size = 4; },
                  RKAU_ERROR_INVALID_STRUCT_SIZE));
    CHECK(rejects([](rkau_decoder_desc& desc) { desc.name_length = 0; }));
    CHECK(rejects([](rkau_decoder_desc& desc) { desc.name = nullptr; }));
    const std::string long_name(65, 'n');
    CHECK(rejects([&](rkau_decoder_desc& desc) {
        desc.name = long_name.data();
        desc.name_length = long_name.size();
    }));
    CHECK(rejects([](rkau_decoder_desc& desc) { desc.open = nullptr; }));
    CHECK(rejects([](rkau_decoder_desc& desc) { desc.seek = nullptr; }));
    CHECK(rejects([](rkau_decoder_desc& desc) { desc.decode = nullptr; }));
    CHECK(rejects([](rkau_decoder_desc& desc) { desc.extension_count = 0; }));
    CHECK(rejects([](rkau_decoder_desc& desc) { desc.extensions = nullptr; }));
    CHECK(rejects([](rkau_decoder_desc& desc) { desc.extension_count = 9; }));
    CHECK(rejects([](rkau_decoder_desc& desc) { desc.magic = nullptr; }));
    CHECK(rejects([](rkau_decoder_desc& desc) { desc.magic_size = 17; }));
    std::array<rkau_file_extension, 1> bad{};
    for (const std::string_view extension : {
             std::string_view(),
             std::string_view(".tst"),
             std::string_view("a/b"),
             std::string_view("a\\b"),
             std::string_view(long_name),
         }) {
        bad[0] = rkau_file_extension{.text = extension.data(), .length = extension.size()};
        CHECK(rejects([&](rkau_decoder_desc& desc) { desc.extensions = bad.data(); }));
    }
    // With no magic bytes, the extension alone chooses the plug-in.
    CHECK(!rejects([](rkau_decoder_desc& desc) {
        desc.magic = nullptr;
        desc.magic_size = 0;
    }));
}

TEST_CASE("a context takes at most 16 decoder plug-ins") {
    ByteDecoder decoder;
    MixContext context;
    for (int index = 0; index < 17; ++index) {
        const std::string name = "decoder" + std::to_string(index);
        const rkau_decoder_desc desc = decoder.desc(name);
        CHECK(rkau_decoder_register(context.get(), &desc) ==
              (index < 16 ? RKAU_OK : RKAU_ERROR_POOL_FULL));
    }
}

TEST_CASE("a sound file plays with the first decoder plug-in whose extension and magic fit") {
    ByteDecoder first;
    ByteDecoder second;
    ByteDecoder no_magic;
    MixContext context;
    first.add_to(context.get(), "first");
    second.add_to(context.get(), "second");
    no_magic.magic.clear();
    no_magic.extensions[0] = rkau_file_extension{.text = "raw", .length = 3};
    no_magic.add_to(context.get(), "no magic");
    context.host.files.add("a.TsT", byte_file(1000));
    context.host.files.add("b.raw", byte_file(1000, "ANY!"));
    // The extension fits, the magic bytes do not: the built-in decoders try
    // the file, and cannot read it.
    context.host.files.add("c.tst", byte_file(1000, "NOPE"));
    // The magic bytes fit, the extension does not.
    context.host.files.add("d.wav", byte_file(1000));
    REQUIRE(context.load_events(
                "[events.a]\nsounds = ['a.TsT']\n[events.b]\nsounds = ['b.raw']\n"
                "[events.c]\nsounds = ['c.tst']\n[events.d]\nsounds = ['d.wav']\n") == RKAU_OK);
    CHECK(first.opens == 1);
    CHECK(second.opens == 0);
    CHECK(no_magic.opens == 1);
    CHECK(context.host.diagnostics.text() ==
          "warning events.toml:6:11 cannot use the sound file 'c.tst': the file is not a WAV "
          "file\n"
          "warning events.toml:8:11 cannot use the sound file 'd.wav': the file is not a WAV "
          "file\n");
    for (const std::string_view event : {"a", "b"}) {
        REQUIRE(context.play(event) != 0);
        context.update();
        const std::vector<float> left = context.render_left(1000);
        CHECK(count_wrong(left, 1000) == 0);
    }
}

// Also in a build without the MP3 decoder.
TEST_CASE("a decoder plug-in for MP3 files gets them before the decoder of the library") {
    ByteDecoder decoder;
    decoder.extensions[0] = rkau_file_extension{.text = "mp3", .length = 3};
    decoder.magic.clear();
    MixContext context;
    decoder.add_to(context.get());
    const std::string bytes = rakit::test::golden_bytes("input_mp3_tone_mono.mp3");
    context.host.files.add("a.mp3", bytes);
    context.host.streams.add("a.mp3", bytes);
    REQUIRE(context.load_events("[events.compressed]\nsounds = ['a.mp3']\n"
                                "[events.decoded]\nsounds = ['a.mp3']\nload = 'decoded'\n"
                                "[events.stream]\nsounds = ['a.mp3']\nload = 'stream'\n") ==
            RKAU_OK);
    for (const std::string_view event : {"compressed", "decoded", "stream"}) {
        REQUIRE(context.play(event) != 0);
        context.update();
        const std::vector<float> left = context.render_left(bytes.size() - decoder.header_size);
        std::size_t wrong = 0;
        for (std::size_t frame = 0; frame < left.size(); ++frame) {
            const auto byte = static_cast<unsigned char>(bytes[decoder.header_size + frame]);
            wrong += left[frame] == (static_cast<float>(byte) - 128.0F) / 128.0F ? 0U : 1U;
        }
        CHECK(wrong == 0);
        context.update();
        context.skip(512);
        context.update();
    }
    CHECK(context.host.diagnostics.text().empty());
}

TEST_CASE("a file that its decoder plug-in cannot use does not load, with a warning") {
    ByteDecoder decoder;
    MixContext context;
    decoder.add_to(context.get());
    context.host.files.add("a.tst", byte_file(100));
    // The warning of a load of a new event file, without its place.
    int loads = 0;
    const auto load = [&](std::string_view mode) {
        const std::size_t before = context.host.diagnostics.text().size();
        ++loads;
        const std::string path = "events" + std::to_string(loads) + ".toml";
        const std::string events = "[events.a" + std::to_string(loads) +
                                   "]\nsounds = ['a.tst']\nload = '" + std::string(mode) + "'\n";
        CHECK(context.load_events(events, path) == RKAU_OK);
        const std::string text = context.host.diagnostics.text().substr(before);
        const std::size_t start = text.find("cannot use");
        return start == std::string::npos ? text : text.substr(start);
    };
    constexpr std::string_view unreadable =
        "cannot use the sound file 'a.tst': its decoder plug-in cannot read it\n";
    decoder.open_result = RKAU_ERROR_INVALID_FILE;
    CHECK(load("compressed") == unreadable);
    decoder.open_result = RKAU_OK;
    decoder.channel_count = 3;
    CHECK(load("decoded") == unreadable);
    decoder.channel_count = 1;
    decoder.sample_rate = 999;
    CHECK(load("compressed") == unreadable);
    decoder.sample_rate = 48000;
    decoder.hides_frame_count = true;
    CHECK(load("decoded") == "cannot use the sound file 'a.tst': its decoder plug-in gives no "
                             "frame count, which the decoded and the compressed load modes "
                             "need\n");
    decoder.hides_frame_count = false;
    decoder.extra_data = 1;
    CHECK(load("compressed") == unreadable);
    decoder.extra_data = 0;
    CHECK(load("compressed").empty());
}

TEST_CASE("a decoder plug-in whose voice memory does not fit in a decoder slot gives a warning") {
    ByteDecoder decoder;
    decoder.voice_memory_size = std::size_t{1} << 30U;
    MixContext context;
    decoder.add_to(context.get());
    context.host.files.add("a.tst", byte_file(100));
    context.host.streams.add("a.tst", byte_file(100));
    // In each load mode. A stream checks it at the load too, by the
    // extension: the first play reads the file.
    CHECK(context.load_events("[events.a]\nsounds = ['a.tst']\n"
                              "[events.b]\nsounds = ['a.tst']\nload = 'decoded'\n"
                              "[events.c]\nsounds = ['a.tst']\nload = 'stream'\n") == RKAU_OK);
    const std::string warning = "cannot use the sound file 'a.tst': the voice memory of its "
                                "decoder plug-in does not fit in a decoder slot "
                                "(decoder_memory_size)\n";
    CHECK(context.host.diagnostics.text() == "warning events.toml:2:11 " + warning +
                                                 "warning events.toml:4:11 " + warning +
                                                 "warning events.toml:7:11 " + warning);
}

TEST_CASE("a sound of a decoder plug-in loops in each load mode") {
    ByteDecoder decoder;
    MixContext context;
    decoder.unit = 3;
    decoder.add_to(context.get());
    // 999 frames: whole units.
    context.host.files.add("a.tst", byte_file(999));
    context.host.streams.add("a.tst", byte_file(999));
    REQUIRE(context.load_events("[events.compressed]\nsounds = ['a.tst']\nloop = true\n"
                                "[events.decoded]\nsounds = ['a.tst']\nloop = true\n"
                                "load = 'decoded'\n"
                                "[events.stream]\nsounds = ['a.tst']\nloop = true\n"
                                "load = 'stream'\n") == RKAU_OK);
    for (const std::string_view event : {"compressed", "decoded", "stream"}) {
        const rkau_instance instance = context.play(event);
        REQUIRE(instance != 0);
        context.update();
        CHECK(count_wrong(context.render_left(3500), 999) == 0);
        rkau_instance_stop(context.get(), instance, 0.0F);
        context.update();
        context.skip(512);
    }
}

TEST_CASE("a stream of a decoder plug-in plays over many blocks, with units across blocks") {
    for (const std::uint32_t unit : {1U, 3U, 7U}) {
        ByteDecoder decoder;
        SmallStreams context;
        decoder.unit = unit;
        decoder.add_to(context.get());
        // Many rings of 3 blocks of 4096 bytes, and a part of a unit at the
        // end, which does not play.
        const std::size_t frames = std::size_t{50000} / unit * unit;
        context.host.streams.add("long.tst", byte_file(frames + unit - 1));
        REQUIRE(context.load("[events.a]\nsounds = ['long.tst']\nload = 'stream'\n") == RKAU_OK);
        context.play("a");
        const std::vector<float> left = context.render_left(frames + 1000);
        CHECK(count_wrong(std::vector<float>(left.begin(),
                                             left.begin() + static_cast<std::ptrdiff_t>(frames)),
                          frames) == 0);
        CHECK(std::all_of(left.begin() + static_cast<std::ptrdiff_t>(frames), left.end(),
                          [](float sample) { return sample == 0.0F; }));
    }
}

TEST_CASE("a stream of a decoder plug-in that gives no frame count plays and loops") {
    ByteDecoder decoder;
    SmallStreams context;
    decoder.hides_frame_count = true;
    decoder.unit = 5;
    decoder.add_to(context.get());
    context.host.streams.add("a.tst", byte_file(10000));
    REQUIRE(context.load("[events.a]\nsounds = ['a.tst']\nload = 'stream'\nloop = true\n") ==
            RKAU_OK);
    context.play("a");
    CHECK(count_wrong(context.render_left(25000), 10000) == 0);
}

TEST_CASE("a stereo sound of a decoder plug-in plays its two channels") {
    ByteDecoder decoder;
    MixContext context;
    decoder.channel_count = 2;
    decoder.add_to(context.get());
    context.host.files.add("a.tst", byte_file(2000));
    REQUIRE(context.load_events("[events.a]\nsounds = ['a.tst']\n") == RKAU_OK);
    REQUIRE(context.play("a") != 0);
    context.update();
    const std::vector<float> samples = context.render(1000);
    std::size_t wrong = 0;
    for (std::size_t index = 0; index < samples.size(); ++index) {
        wrong += samples[index] == value_at(index) ? 0U : 1U;
    }
    CHECK(wrong == 0);
}

TEST_CASE("a sample of a decoder plug-in that is not finite plays as 0") {
    struct Broken {
        static std::uint32_t decode(void* /*user_data*/, void* /*voice*/,
                                    const rkau_decoder_info* /*info*/, const void* /*bytes*/,
                                    std::size_t size, float* frames, std::uint32_t max_frames,
                                    std::size_t* out_used) {
            const auto count = static_cast<std::uint32_t>(std::min<std::size_t>(size, max_frames));
            for (std::uint32_t frame = 0; frame < count; ++frame) {
                frames[frame] = frame % 2 == 0 ? std::numeric_limits<float>::quiet_NaN()
                                               : std::numeric_limits<float>::infinity();
            }
            *out_used = count;
            return count;
        }
    };
    for (const std::string_view mode : {"compressed", "decoded"}) {
        ByteDecoder decoder;
        MixContext context;
        rkau_decoder_desc desc = decoder.desc();
        desc.decode = &Broken::decode;
        REQUIRE(rkau_decoder_register(context.get(), &desc) == RKAU_OK);
        context.host.files.add("a.tst", byte_file(1000));
        REQUIRE(context.load_events(std::string("[events.a]\nsounds = ['a.tst']\nload = '")
                                        .append(mode)
                                        .append("'\n")) == RKAU_OK);
        REQUIRE(context.play("a") != 0);
        context.update();
        CHECK(context.render(1000) == std::vector<float>(2000, 0.0F));
    }
}

TEST_CASE("the callbacks of a decoder plug-in cannot load, play, update or destroy") {
    ByteDecoder decoder;
    MixContext context;
    decoder.add_to(context.get());
    context.host.files.add("a.tst", byte_file(100));
    context.host.files.add("events2.toml", "[events.other]\n");
    REQUIRE(context.load_mix("[bus.sfx]\n") == RKAU_OK);
    REQUIRE(context.load_events("[events.other]\nsounds = ['tone.wav']\n", "first.toml") ==
            RKAU_OK);
    decoder.reenter = context.get();
    REQUIRE(context.load_events("[events.a]\nsounds = ['a.tst']\n") == RKAU_OK);
    CHECK(decoder.reentry_results == std::vector<rkau_result>(6, RKAU_ERROR_INVALID_ARGUMENT));
}

TEST_CASE("the sounds of decoder plug-ins give all their memory back") {
    TestHost host;
    host.files.add("a.tst", byte_file(1000));
    host.files.add("events.toml", "[events.a]\nsounds = ['a.tst']\n"
                                  "[events.b]\nsounds = ['a.tst']\nload = 'decoded'\n");
    ByteDecoder decoder;
    {
        const rakit::test::TestContext context(host);
        REQUIRE(context.ok());
        decoder.add_to(context.get());
        REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
        CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_TEMPORARY) == 0);
    }
    CHECK(host.allocator.live_allocations() == 0);
    CHECK(host.allocator.errors() == 0);
    CHECK(host.files.live_files() == 0);
}

TEST_CASE("a stream whose decoder plug-in needs more than two blocks plays nothing and ends") {
    ByteDecoder decoder;
    SmallStreams context;
    decoder.min_bytes = (std::size_t{RKAU_MIN_STREAM_BLOCK_SIZE} * 2U) + 1U;
    decoder.add_to(context.get());
    context.host.streams.add("a.tst", byte_file(30000));
    REQUIRE(context.load("[events.a]\nsounds = ['a.tst']\nload = 'stream'\n") == RKAU_OK);
    rkau_event_id event = 0;
    REQUIRE(rkau_event_find(context.get(), "a", 1, &event) == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), event, &instance) == RKAU_OK);
    const std::vector<float> left = context.render_left(4096);
    CHECK(std::ranges::all_of(left, [](float sample) { return sample == 0.0F; }));
    rkau_context_update(context.get(), 0.0F);
    rkau_instance_state state = 99;
    rkau_instance_get_state(context.get(), instance, &state);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
}

namespace {

// Plays a stream of 30000 frames after a header of `header_size` bytes, in
// a ring of 3 blocks of 4096 bytes, which the plug-in sees at open. Gives
// its left channel, and the state of the instance after it.
void play_after_header(std::size_t header_size, std::vector<float>& left,
                       rkau_instance_state& state) {
    ByteDecoder decoder;
    decoder.header_size = header_size;
    SmallStreams context;
    decoder.add_to(context.get());
    context.host.streams.add("a.tst", byte_file(30000, "TEST", header_size));
    REQUIRE(context.load("[events.a]\nsounds = ['a.tst']\nload = 'stream'\n") == RKAU_OK);
    rkau_event_id event = 0;
    REQUIRE(rkau_event_find(context.get(), "a", 1, &event) == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(context.get(), event, &instance) == RKAU_OK);
    left = context.render_left(30000);
    rkau_context_update(context.get(), 0.0F);
    rkau_instance_get_state(context.get(), instance, &state);
}

} // namespace

TEST_CASE("a stream of a decoder plug-in plays when its audio starts in the first blocks") {
    std::vector<float> left;
    rkau_instance_state state = 99;
    play_after_header(10000, left, state);
    CHECK(count_wrong(left, 30000) == 0);
}

TEST_CASE("a stream of a decoder plug-in whose audio starts after the first blocks plays nothing") {
    std::vector<float> left;
    rkau_instance_state state = 99;
    play_after_header(20000, left, state);
    CHECK(left.size() == 30000);
    CHECK(std::ranges::all_of(left, [](float sample) { return sample == 0.0F; }));
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("the frames that a seek of a decoder plug-in drops do not play, in each load mode") {
    // The first 2 frames of the file do not play, and a decode gives units
    // of 3 frames, so each seek drops frames.
    ByteDecoder decoder;
    decoder.unit = 3;
    decoder.priming = 2;
    MixContext context;
    decoder.add_to(context.get());
    context.host.files.add("a.tst", byte_file(3003));
    context.host.streams.add("a.tst", byte_file(3003));
    REQUIRE(context.load_events("[events.compressed]\nsounds = ['a.tst']\nloop = true\n"
                                "[events.decoded]\nsounds = ['a.tst']\nloop = true\n"
                                "load = 'decoded'\n"
                                "[events.stream]\nsounds = ['a.tst']\nloop = true\n"
                                "load = 'stream'\n") == RKAU_OK);
    for (const std::string_view event : {"compressed", "decoded", "stream"}) {
        const rkau_instance instance = context.play(event);
        REQUIRE(instance != 0);
        context.update();
        const std::vector<float> left = context.render_left(7000);
        std::size_t wrong = 0;
        for (std::size_t frame = 0; frame < left.size(); ++frame) {
            wrong += left[frame] == value_at((frame % 3001) + 2) ? 0U : 1U;
        }
        CHECK(wrong == 0);
        rkau_instance_stop(context.get(), instance, 0.0F);
        context.update();
        context.skip(512);
    }
}

TEST_CASE("rendering the sounds of a decoder plug-in asks for no memory") {
    ByteDecoder decoder;
    decoder.unit = 3;
    MixContext context;
    decoder.add_to(context.get());
    context.host.files.add("a.tst", byte_file(30000));
    context.host.streams.add("a.tst", byte_file(30000));
    REQUIRE(context.load_events("[events.compressed]\nsounds = ['a.tst']\nloop = true\n"
                                "[events.stream]\nsounds = ['a.tst']\nloop = true\n"
                                "load = 'stream'\n") == RKAU_OK);
    REQUIRE(context.play("compressed") != 0);
    REQUIRE(context.play("stream") != 0);
    context.update();
    context.skip(4096);
    std::vector<float> output(std::size_t{512} * 2);
    const std::size_t host_before = context.host.allocator.total_allocations();
    const std::size_t new_before = rakit::test::global_new_calls();
    for (int block = 0; block < 100; ++block) {
        rkau_context_render(context.get(), output.data(), 512);
    }
    CHECK(rakit::test::global_new_calls() == new_before);
    CHECK(context.host.allocator.total_allocations() == host_before);
}

TEST_CASE(
    "a decoded sound has the frames that its decoder plug-in gives, at most its frame count") {
    ByteDecoder decoder;
    MixContext context;
    decoder.add_to(context.get());
    context.host.files.add("a.tst", byte_file(1000));
    // A broken header that tells far more frames than the file has.
    decoder.extra_frames = std::uint64_t{1} << 40U;
    REQUIRE(context.load_events("[events.a]\nsounds = ['a.tst']\nload = 'decoded'\n") == RKAU_OK);
    CHECK(context.host.allocator.peak_bytes(RKAU_MEMORY_TAG_SOUND) < std::size_t{1} << 20U);
    const rkau_instance instance = context.play("a");
    REQUIRE(instance != 0);
    context.update();
    const std::vector<float> left = context.render_left(2000);
    CHECK(count_wrong(std::vector<float>(left.begin(), left.begin() + 1000), 1000) == 0);
    context.update();
    rkau_instance_state state = 99;
    rkau_instance_get_state(context.get(), instance, &state);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
}
