// Tests of the golden WAV compare (tests/support/golden_wav.hpp).
#include "golden_wav.hpp"
#include "rakit_test.hpp"
#include "temporary_folder.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

using rakit::test::matches_golden_wav;
using rakit::test::read_wav;
using rakit::test::TemporaryFolder;
using rakit::test::WavAudio;

namespace {

constexpr std::uint32_t sample_rate = 48000;
constexpr std::size_t sine_frames = 4800;

// The signal of tests/golden/sine_440_880_stereo.wav, made here with its own
// code: left 440 Hz at `left_amplitude`, right 880 Hz at `right_amplitude`.
WavAudio make_sine(double left_amplitude, double right_amplitude) {
    WavAudio audio{.sample_rate = sample_rate, .channel_count = 2, .samples = {}};
    for (std::size_t frame = 0; frame < sine_frames; ++frame) {
        const double time = static_cast<double>(frame) / sample_rate;
        audio.samples.push_back(
            static_cast<float>(left_amplitude * std::sin(2.0 * std::numbers::pi * 440.0 * time)));
        audio.samples.push_back(
            static_cast<float>(right_amplitude * std::sin(2.0 * std::numbers::pi * 880.0 * time)));
    }
    return audio;
}

// A copy of a golden file in a temporary folder, so that a failed compare
// writes its files there and not into the repository.
std::string copy_golden(const TemporaryFolder& folder, const std::string& name) {
    std::filesystem::copy_file(std::filesystem::path(RAKIT_AUDIO_GOLDEN_DIR) / (name + ".wav"),
                               std::filesystem::path(folder.path()) / (name + ".wav"));
    return folder.path();
}

bool exists(const std::string& folder, const std::string& file) {
    return std::filesystem::exists(std::filesystem::path(folder) / file);
}

} // namespace

TEST_CASE("golden wav compare passes for a sine that matches the hand-made golden") {
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "sine_440_880_stereo", make_sine(0.5, 0.25)));
    CHECK(!exists(RAKIT_AUDIO_GOLDEN_DIR, "sine_440_880_stereo.actual.wav"));
}

// A failed run leaves its files behind, and a later pass must not show them
// as a current failure.
TEST_CASE("golden wav compare removes old actual and diff wav files when it passes") {
    const TemporaryFolder temporary("golden_wav_stale");
    const std::string folder = copy_golden(temporary, "sine_440_880_stereo");
    CHECK(!matches_golden_wav(folder, "sine_440_880_stereo", make_sine(0.5, 0.26)));
    REQUIRE(exists(folder, "sine_440_880_stereo.actual.wav"));
    REQUIRE(exists(folder, "sine_440_880_stereo.diff.wav"));
    CHECK(matches_golden_wav(folder, "sine_440_880_stereo", make_sine(0.5, 0.25)));
    CHECK(!exists(folder, "sine_440_880_stereo.actual.wav"));
    CHECK(!exists(folder, "sine_440_880_stereo.diff.wav"));
}

TEST_CASE("golden wav compare fails for a changed sine and writes the actual and diff wav") {
    const TemporaryFolder temporary("golden_wav_changed");
    const std::string folder = copy_golden(temporary, "sine_440_880_stereo");
    const WavAudio changed = make_sine(0.5, 0.26);
    CHECK(!matches_golden_wav(folder, "sine_440_880_stereo", changed));

    const std::optional<WavAudio> actual = read_wav(folder + "/sine_440_880_stereo.actual.wav");
    REQUIRE(actual.has_value());
    CHECK(actual->sample_rate == sample_rate);
    CHECK(actual->channel_count == 2);
    CHECK(actual->samples == changed.samples);

    // The difference is 0.01 of the 880 Hz sine on the right channel, and
    // nothing on the left channel.
    const std::optional<WavAudio> diff = read_wav(folder + "/sine_440_880_stereo.diff.wav");
    REQUIRE(diff.has_value());
    REQUIRE(diff->samples.size() == changed.samples.size());
    const WavAudio expected = make_sine(0.0, 0.01);
    std::size_t near = 0;
    for (std::size_t i = 0; i < expected.samples.size(); ++i) {
        if (std::fabs(diff->samples[i] - expected.samples[i]) <= 1e-6F) {
            ++near;
        }
    }
    CHECK(near == expected.samples.size());
}

TEST_CASE("golden wav compare fails for another length, channel count or rate with no diff wav") {
    const TemporaryFolder temporary("golden_wav_shape");
    const std::string folder = copy_golden(temporary, "sine_440_880_stereo");
    WavAudio shorter = make_sine(0.5, 0.25);
    shorter.samples.resize(shorter.samples.size() - 2);
    CHECK(!matches_golden_wav(folder, "sine_440_880_stereo", shorter));
    WavAudio mono = make_sine(0.5, 0.25);
    mono.channel_count = 1;
    CHECK(!matches_golden_wav(folder, "sine_440_880_stereo", mono));
    WavAudio other_rate = make_sine(0.5, 0.25);
    other_rate.sample_rate = 44100;
    CHECK(!matches_golden_wav(folder, "sine_440_880_stereo", other_rate));
    const std::optional<WavAudio> actual = read_wav(folder + "/sine_440_880_stereo.actual.wav");
    REQUIRE(actual.has_value());
    CHECK(actual->sample_rate == 44100);
    CHECK(!exists(folder, "sine_440_880_stereo.diff.wav"));
}

TEST_CASE("golden wav compare fails for a missing golden and writes the actual wav") {
    const TemporaryFolder temporary("golden_wav_missing");
    CHECK(!matches_golden_wav(temporary.path(), "nothing", make_sine(0.5, 0.25)));
    CHECK(read_wav(temporary.path() + "/nothing.actual.wav").has_value());
}

TEST_CASE("golden wav compare accepts differences up to the tolerance only") {
    const TemporaryFolder temporary("golden_wav_tolerance");
    const std::string folder = copy_golden(temporary, "sine_440_880_stereo");
    // Two sines with one changed sample each. Each comes from its own
    // make_sine() call: GCC 14 at -O3 gives a false null pointer warning for
    // an index into a copied vector.
    WavAudio near = make_sine(0.5, 0.25);
    WavAudio far = make_sine(0.5, 0.25);
    REQUIRE(near.samples.size() > 100);
    REQUIRE(far.samples.size() > 100);
    near.samples[100] += 0.5e-5F;
    far.samples[100] += 2e-5F;
    CHECK(matches_golden_wav(folder, "sine_440_880_stereo", near));
    CHECK(!matches_golden_wav(folder, "sine_440_880_stereo", far));
    CHECK(matches_golden_wav(folder, "sine_440_880_stereo", far, 3e-5F));
}

TEST_CASE("golden wav compare fails for a NaN sample") {
    const TemporaryFolder temporary("golden_wav_nan");
    const std::string folder = copy_golden(temporary, "sine_440_880_stereo");
    WavAudio audio = make_sine(0.5, 0.25);
    audio.samples[7] = std::nanf("");
    CHECK(!matches_golden_wav(folder, "sine_440_880_stereo", audio));
}

TEST_CASE("read wav reads a float wav in the extensible format") {
    const TemporaryFolder temporary("golden_wav_extensible");
    // Two frames of stereo, with a channel mask and the float sub-format.
    const std::string bytes{
        "RIFF\x4C\x00\x00\x00WAVEfmt \x28\x00\x00\x00\xFE\xFF\x02\x00\x80\xBB\x00\x00"
        "\x00\xDC\x05\x00\x08\x00\x20\x00\x16\x00\x20\x00\x03\x00\x00\x00"
        "\x03\x00\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71"
        "data\x10\x00\x00\x00\x00\x00\x80\x3F\x00\x00\x00\xBF\x00\x00\x00\x00\x00\x00\x80\x3E",
        84};
    const std::optional<WavAudio> audio = read_wav(temporary.write(u8"x.wav", bytes));
    REQUIRE(audio.has_value());
    CHECK(audio->sample_rate == sample_rate);
    CHECK(audio->channel_count == 2);
    CHECK(audio->samples == std::vector<float>({1.0F, -0.5F, 0.0F, 0.25F}));
}

TEST_CASE("read wav rejects an extensible wav with another sub-format") {
    const TemporaryFolder temporary("golden_wav_sub_format");
    // As in the test above, but the GUID is not the float GUID.
    const std::string bytes{
        "RIFF\x4C\x00\x00\x00WAVEfmt \x28\x00\x00\x00\xFE\xFF\x02\x00\x80\xBB\x00\x00"
        "\x00\xDC\x05\x00\x08\x00\x20\x00\x16\x00\x20\x00\x03\x00\x00\x00"
        "\x03\x00\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x72"
        "data\x10\x00\x00\x00\x00\x00\x80\x3F\x00\x00\x00\xBF\x00\x00\x00\x00\x00\x00\x80\x3E",
        84};
    CHECK(!read_wav(temporary.write(u8"x.wav", bytes)).has_value());
}

TEST_CASE("read wav rejects a 16-bit wav, a broken wav and a missing file") {
    const TemporaryFolder temporary("golden_wav_reject");
    const std::string pcm16{"RIFF\x28\x00\x00\x00WAVEfmt \x10\x00\x00\x00\x01\x00\x01\x00"
                            "\x80\xBB\x00\x00\x00\x77\x01\x00\x02\x00\x10\x00"
                            "data\x04\x00\x00\x00\x00\x00\xFF\x7F",
                            48};
    CHECK(!read_wav(temporary.write(u8"pcm16.wav", pcm16)).has_value());
    // The data chunk says 16 bytes, but the file ends after 4.
    const std::string cut{"RIFF\x28\x00\x00\x00WAVEfmt \x10\x00\x00\x00\x03\x00\x01\x00"
                          "\x80\xBB\x00\x00\x00\xEE\x02\x00\x04\x00\x20\x00"
                          "data\x10\x00\x00\x00\x00\x00\x80\x3F",
                          48};
    CHECK(!read_wav(temporary.write(u8"cut.wav", cut)).has_value());
    // Format 3 with 64-bit samples.
    const std::string doubles{"RIFF\x2C\x00\x00\x00WAVEfmt \x10\x00\x00\x00\x03\x00\x01\x00"
                              "\x80\xBB\x00\x00\x00\xDC\x05\x00\x08\x00\x40\x00"
                              "data\x08\x00\x00\x00\x00\x00\x00\x00\x00\x00\xF0\x3F",
                              52};
    CHECK(!read_wav(temporary.write(u8"doubles.wav", doubles)).has_value());
    // Stereo with three samples: not whole frames.
    const std::string half_frame{"RIFF\x30\x00\x00\x00WAVEfmt \x10\x00\x00\x00\x03\x00\x02\x00"
                                 "\x80\xBB\x00\x00\x00\xDC\x05\x00\x08\x00\x20\x00"
                                 "data\x0C\x00\x00\x00\x00\x00\x80\x3F\x00\x00\x80\x3F"
                                 "\x00\x00\x80\x3F",
                                 56};
    CHECK(!read_wav(temporary.write(u8"half_frame.wav", half_frame)).has_value());
    CHECK(!read_wav(temporary.write(u8"text.wav", "not a wav file")).has_value());
    CHECK(!read_wav(temporary.path() + "/missing.wav").has_value());
}
