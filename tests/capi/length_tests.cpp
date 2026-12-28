// Tests of the length of an instance (rkau_instance_get_length) through the C
// API: WAV files and the files of a decoder plug-in.
#include "byte_decoder.hpp"
#include "file_context.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "wav_chunks.hpp"

#include <string>
#include <string_view>

using rakit::test::adpcm_wav;
using rakit::test::byte_file;
using rakit::test::ByteDecoder;
using rakit::test::file_desc;
using rakit::test::FileContext;
using rakit::test::load_modes;
using rakit::test::MemoryStreams;
using rakit::test::ramp_wav;

namespace {

using Length = FileContext::Length;

constexpr Length unknown{.seconds = 0.0, .kind = RKAU_LENGTH_UNKNOWN};

constexpr Length exact(double frames) {
    return {.seconds = frames / 48000.0, .kind = RKAU_LENGTH_EXACT};
}

} // namespace

TEST_CASE("length: a WAV file has an exact length in each load mode") {
    for (const std::string& bytes : {ramp_wav(12345), adpcm_wav(12345)}) {
        for (const rkau_load_mode mode : load_modes) {
            FileContext files;
            files.add("sound.wav", bytes);
            const rkau_instance instance = files.play(file_desc("sound.wav", mode));
            files.settle();
            CHECK(files.length(instance) == exact(12345));
            // It stays while the file plays.
            static_cast<void>(files.render(5000));
            CHECK(files.length(instance) == exact(12345));
        }
    }
}

TEST_CASE("length: a stream does not know it before its first blocks") {
    FileContext files;
    files.host.streams.set_mode(MemoryStreams::Mode::deferred);
    files.add("sound.wav", ramp_wav(12345));
    const rkau_instance instance = files.play(file_desc("sound.wav"));
    CHECK(files.length(instance) == unknown);
    CHECK(rkau_context_update(files.get(), 0.0F) == RKAU_OK);
    CHECK(files.length(instance) == unknown);
    files.settle();
    CHECK(files.length(instance) == exact(12345));
}

TEST_CASE("length: the start and the loop do not change it") {
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        files.add("sound.wav", ramp_wav(48000));
        rkau_file_play_desc desc = file_desc("sound.wav", mode);
        desc.loop = 1;
        desc.start_seconds = 0.5;
        const rkau_instance instance = files.play(desc);
        files.settle();
        CHECK(files.length(instance) == exact(48000));
        static_cast<void>(files.render(60000));
        CHECK(files.length(instance) == exact(48000));
    }
}

TEST_CASE("length: an instance of an event has the length of its file, with no pitch") {
    for (const std::string_view mode : {"stream", "compressed", "decoded"}) {
        FileContext files;
        files.add("sound.wav", ramp_wav(24000));
        files.host.files.add(
            "events.toml", "[events.a]\nsounds = ['sound.wav']\npitch_semitones = 12.0\nload = '" +
                               std::string(mode) + "'\n");
        REQUIRE(rkau_event_file_load(files.get(), "events.toml", 11) == RKAU_OK);
        rkau_event_id event = 0;
        REQUIRE(rkau_event_find(files.get(), "a", 1, &event) == RKAU_OK);
        rkau_instance instance = 0;
        REQUIRE(rkau_event_play(files.get(), event, &instance) == RKAU_OK);
        files.settle();
        CHECK(files.length(instance) == exact(24000));
    }
}

TEST_CASE("length: a decoder plug-in gives it, or it is not known") {
    for (const rkau_load_mode mode : load_modes) {
        for (const bool hidden : {false, true}) {
            if (hidden && mode != RKAU_LOAD_MODE_STREAM) {
                // Only a stream can have no frame count.
                continue;
            }
            ByteDecoder decoder;
            decoder.hides_frame_count = hidden;
            FileContext files;
            decoder.add_to(files.get());
            files.add("sound.tst", byte_file(4000));
            const rkau_instance instance = files.play(file_desc("sound.tst", mode));
            files.settle();
            CHECK(files.length(instance) == (hidden ? unknown : exact(4000)));
        }
    }
}

TEST_CASE("length: bad arguments and an instance that ended give an error") {
    FileContext files;
    files.add("sound.wav", ramp_wav(100));
    const rkau_instance instance = files.play(file_desc("sound.wav", RKAU_LOAD_MODE_DECODED));
    double seconds = 5.0;
    rkau_length_kind kind = 5;
    CHECK(rkau_instance_get_length(nullptr, instance, &seconds, &kind) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(seconds == 0.0);
    CHECK(kind == RKAU_LENGTH_UNKNOWN);
    CHECK(rkau_instance_get_length(files.get(), instance, nullptr, &kind) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_get_length(files.get(), instance, &seconds, nullptr) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_get_length(files.get(), 0, &seconds, &kind) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_get_length(files.get(), instance + 1, &seconds, &kind) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    files.update();
    static_cast<void>(files.render(512));
    seconds = 5.0;
    kind = 5;
    CHECK(rkau_instance_get_length(files.get(), instance, &seconds, &kind) ==
          RKAU_ERROR_STALE_HANDLE);
    CHECK(seconds == 0.0);
    CHECK(kind == RKAU_LENGTH_UNKNOWN);
}

TEST_CASE("length: an event with no sound that can play has no known length") {
    FileContext files;
    files.host.files.add("events.toml", "[events.a]\nsounds = ['gone.wav']\n");
    REQUIRE(rkau_event_file_load(files.get(), "events.toml", 11) == RKAU_OK);
    rkau_event_id event = 0;
    REQUIRE(rkau_event_find(files.get(), "a", 1, &event) == RKAU_OK);
    rkau_instance instance = 0;
    REQUIRE(rkau_event_play(files.get(), event, &instance) == RKAU_OK);
    CHECK(files.length(instance) == unknown);
}

TEST_CASE("length: a WAV file with no frames has the exact length 0") {
    for (const rkau_load_mode mode : {RKAU_LOAD_MODE_COMPRESSED, RKAU_LOAD_MODE_DECODED}) {
        FileContext files;
        files.add("sound.wav", ramp_wav(0));
        CHECK(files.length(files.play(file_desc("sound.wav", mode))) == exact(0));
    }
}
