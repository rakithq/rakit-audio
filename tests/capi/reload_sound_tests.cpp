// Tests of rkau_file_changed for sound files through the C API.
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"
#include "test_host.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::change_file;
using rakit::test::constant_wav;
using rakit::test::file_changed;
using rakit::test::golden_bytes;
using rakit::test::level_after_frame;
using rakit::test::MixContext;
using rakit::test::near;

namespace {

// A context with the event "one", which loops the value 1 of one.wav.
void load_one(MixContext& context, std::string_view keys = "") {
    context.host.files.add("one.wav", constant_wav(1.0, 4800));
    REQUIRE(context.load_events("[events.one]\nsounds = ['one.wav']\nloop = true\n" +
                                std::string(keys)) == RKAU_OK);
}

} // namespace

TEST_CASE("a changed sound file plays from the next play on") {
    MixContext context;
    load_one(context);
    REQUIRE(context.play("one") != 0);
    CHECK(near(level_after_frame(context), 1.0));
    REQUIRE(change_file(context, "one.wav", constant_wav(0.25, 4800)) == RKAU_OK);
    // The loop keeps the old samples, also after its end.
    for (int frame = 0; frame < 12; ++frame) {
        CHECK(near(level_after_frame(context), 1.0));
    }
    REQUIRE(context.play("one") != 0);
    CHECK(near(level_after_frame(context), 1.25));
    CHECK(context.host.diagnostics.text().empty());
    CHECK(context.host.files.loads("events.toml") == 1);
}

TEST_CASE("an old sound goes when its last instance ends") {
    MixContext context;
    load_one(context);
    const std::size_t memory = context.host.allocator.live_bytes(RKAU_MEMORY_TAG_SOUND);
    const rkau_instance instance = context.play("one");
    static_cast<void>(level_after_frame(context));
    for (const double value : {0.5, 0.25}) {
        REQUIRE(change_file(context, "one.wav", constant_wav(value, 4800)) == RKAU_OK);
    }
    static_cast<void>(level_after_frame(context));
    // The one that plays and the new one: nothing used the one between.
    CHECK(context.host.allocator.live_bytes(RKAU_MEMORY_TAG_SOUND) == 2 * memory);
    REQUIRE(rkau_instance_stop(context.get(), instance, 0.0F) == RKAU_OK);
    static_cast<void>(level_after_frame(context));
    static_cast<void>(level_after_frame(context));
    CHECK(context.host.allocator.live_bytes(RKAU_MEMORY_TAG_SOUND) == memory);
}

TEST_CASE("the host gets the old bytes of a compressed sound back after its last instance") {
    for (const std::string_view name :
         {"input_vorbis_tone_mono.ogg", "input_adpcm_tone_mono.wav"}) {
        MixContext context;
        context.host.files.add("tone", golden_bytes(name));
        REQUIRE(context.load_events("[events.tone]\nsounds = ['tone']\nloop = true\n") == RKAU_OK);
        const rkau_instance instance = context.play("tone");
        static_cast<void>(level_after_frame(context));
        CHECK(context.host.files.live_files() == 1);
        REQUIRE(file_changed(context, "tone") == RKAU_OK);
        static_cast<void>(level_after_frame(context));
        CHECK(context.host.files.live_files() == 2);
        REQUIRE(rkau_instance_stop(context.get(), instance, 0.0F) == RKAU_OK);
        static_cast<void>(level_after_frame(context));
        static_cast<void>(level_after_frame(context));
        CHECK(context.host.files.live_files() == 1);
    }
}

TEST_CASE("a broken new sound file keeps the old one with a warning") {
    MixContext context;
    load_one(context);
    CHECK(change_file(context, "one.wav", "not a sound") == RKAU_ERROR_INVALID_FILE);
    CHECK(context.host.diagnostics.text() ==
          "warning one.wav:0:0 cannot use the sound file 'one.wav': the file is not a WAV "
          "file; the old sound stays\n");
    context.host.files.remove("one.wav");
    CHECK(file_changed(context, "one.wav") == RKAU_ERROR_FILE_READ);
    REQUIRE(context.play("one") != 0);
    CHECK(near(level_after_frame(context), 1.0));
}

TEST_CASE("a sound file that was missing or broken joins its events when it changes") {
    MixContext context;
    context.host.files.add("half.wav", constant_wav(0.5, 480));
    context.host.files.add("late.wav", "not a sound");
    REQUIRE(context.load_events("[events.a]\nsounds = ['half.wav', 'late.wav']\n"
                                "pick = 'sequence'\n") == RKAU_OK);
    REQUIRE(context.load_events("[events.b]\nsounds = ['late.wav']\nload = 'decoded'\n",
                                "more.toml") == RKAU_OK);
    REQUIRE(context.play("b") != 0);
    CHECK(near(level_after_frame(context), 0.0));
    REQUIRE(change_file(context, "late.wav", constant_wav(1.0, 480)) == RKAU_OK);
    REQUIRE(context.play("b") != 0);
    CHECK(near(level_after_frame(context), 1.0));
    REQUIRE(context.play("a") != 0);
    CHECK(near(level_after_frame(context), 0.5));
    REQUIRE(context.play("a") != 0);
    CHECK(near(level_after_frame(context), 1.0));
}

TEST_CASE("a missing sound that another event file found joins all its events at its report") {
    MixContext context;
    context.host.files.add("one.wav", constant_wav(0.5, 480));
    const std::string second = "[events.b]\nsounds = ['late.wav']\n";
    REQUIRE(context.load_events("[events.a]\nsounds = ['late.wav']\n") == RKAU_OK);
    REQUIRE(context.load_events(second, "more.toml") == RKAU_OK);
    context.host.files.add("late.wav", constant_wav(1.0, 480));
    // The first event file reads the sound, and then the report of the sound
    // comes.
    REQUIRE(change_file(context, "events.toml", "[events.a]\nsounds = ['late.wav']\n") == RKAU_OK);
    REQUIRE(file_changed(context, "late.wav") == RKAU_OK);
    REQUIRE(context.play("b") != 0);
    CHECK(near(level_after_frame(context), 1.0));
}

TEST_CASE("a broken event file keeps its missing sound while the sound changes") {
    MixContext context;
    const std::string second = "[events.b]\nsounds = ['late.wav']\n";
    REQUIRE(context.load_events("[events.a]\nsounds = ['late.wav']\n") == RKAU_OK);
    REQUIRE(context.load_events(second, "more.toml") == RKAU_OK);
    context.host.files.add("more.toml", "[events.b\n");
    context.host.files.add("late.wav", constant_wav(1.0, 480));
    CHECK(file_changed(context, "late.wav") == RKAU_ERROR_INVALID_FILE);
    CHECK(context.host.diagnostics.text().contains("error more.toml:1:"));
    REQUIRE(context.play("a") != 0);
    CHECK(near(level_after_frame(context), 1.0));
    // The sound changes again before the event file is good.
    static_cast<void>(change_file(context, "late.wav", constant_wav(0.25, 480)));
    REQUIRE(change_file(context, "more.toml", second) == RKAU_OK);
    REQUIRE(context.play("b") != 0);
    CHECK(near(level_after_frame(context), 0.25));
}

TEST_CASE("one changed sound file changes the sounds of all load modes") {
    MixContext context;
    context.host.files.add("one.wav", constant_wav(1.0, 480));
    REQUIRE(context.load_events("[events.a]\nsounds = ['one.wav']\n"
                                "[events.b]\nsounds = ['one.wav']\nload = 'decoded'\n") == RKAU_OK);
    REQUIRE(change_file(context, "one.wav", constant_wav(0.25, 480)) == RKAU_OK);
    REQUIRE(context.play("a") != 0);
    CHECK(near(level_after_frame(context), 0.25));
    REQUIRE(context.play("b") != 0);
    CHECK(near(level_after_frame(context), 0.25));
}

TEST_CASE("a sound that no event names any more goes") {
    MixContext context;
    context.host.files.add("half.wav", constant_wav(0.5, 4800));
    load_one(context);
    const std::size_t memory = context.host.allocator.live_bytes(RKAU_MEMORY_TAG_SOUND);
    for (int round = 0; round < 3; ++round) {
        REQUIRE(change_file(context, "events.toml", "[events.one]\nsounds = ['half.wav']\n") ==
                RKAU_OK);
        REQUIRE(change_file(context, "events.toml", "[events.one]\nsounds = ['one.wav']\n") ==
                RKAU_OK);
    }
    context.update();
    CHECK(context.host.allocator.live_bytes(RKAU_MEMORY_TAG_SOUND) == memory);
    // It loads again when an event names it again.
    CHECK(context.host.files.loads("one.wav") == 4);
    REQUIRE(context.play("one") != 0);
    CHECK(near(level_after_frame(context), 1.0));
}

TEST_CASE("a stream that plays keeps the old file and the next play reads the new one") {
    rakit::test::TestHost host;
    host.files.add("events.toml", "[events.one]\nsounds = ['one.wav']\nload = 'stream'\n");
    host.streams.add("one.wav", constant_wav(1.0, 48000));
    rkau_context_desc desc = host.context_desc();
    desc.streams = host.streams.interface();
    desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    const rakit::test::TestContext context(desc);
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    const auto level = [&] {
        std::vector<float> samples(960);
        rkau_context_update(context.get(), 0.01F);
        rkau_context_render(context.get(), samples.data(), 480);
        return static_cast<double>(samples.back());
    };
    REQUIRE(rkau_event_play(context.get(), 1, nullptr) == RKAU_OK);
    CHECK(near(level(), 1.0));
    const std::size_t opens = host.streams.opens();
    host.streams.add("one.wav", constant_wav(0.25, 48000));
    REQUIRE(rkau_file_changed(context.get(), "one.wav", 7) == RKAU_OK);
    CHECK(host.streams.opens() == opens);
    for (int frame = 0; frame < 40; ++frame) {
        CHECK(near(level(), 1.0));
    }
    REQUIRE(rkau_event_play(context.get(), 1, nullptr) == RKAU_OK);
    CHECK(near(level(), 1.25));
    CHECK(host.streams.errors() == 0);
}

namespace {

// Replaces the sound of an event by the golden file `name`, with `count`
// allocations that work. Gives true when that was enough.
bool reload_with_allocations(std::string_view name, std::size_t count) {
    MixContext context;
    context.host.files.add("a", constant_wav(1.0, 4800));
    CHECK(context.load_events("[events.a]\nsounds = ['a']\n") == RKAU_OK);
    context.host.files.add("a", golden_bytes(name));
    context.host.allocator.fail_after(count);
    const rkau_result result = file_changed(context, "a");
    context.host.allocator.fail_after(100000);
    CHECK(context.host.diagnostics.text().empty());
    if (result == RKAU_OK) {
        return true;
    }
    CHECK(result == RKAU_ERROR_OUT_OF_MEMORY);
    CHECK(context.host.files.live_files() == 0);
    CHECK(context.play("a") != 0);
    CHECK(near(level_after_frame(context), 1.0));
    return false;
}

} // namespace

TEST_CASE("a sound reload that gets no memory keeps the old sound") {
    for (const std::string_view name :
         {"input_vorbis_tone_mono.ogg", "input_tone_16bit_mono.wav"}) {
        std::size_t count = 0;
        while (count < 1000 && !reload_with_allocations(name, count)) {
            ++count;
        }
        CHECK(count > 0);
        CHECK(count < 1000);
    }
}
