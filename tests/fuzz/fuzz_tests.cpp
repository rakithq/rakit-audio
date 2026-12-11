// The fuzz test of the decoders: broken Vorbis and WAV files, made from the
// fixtures with a fixed seed, give an error or a safe sound, and no crash.
// CI runs it in each job, with the sanitizers in the sanitizer jobs. The
// libFuzzer program (libfuzzer_main.cpp) runs the same check for longer.
#include "golden_wav.hpp"
#include "rakit_test.hpp"
#include "sound_fuzz.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

// A small random number generator (xorshift64), so that each run makes the
// same files.
class Random {
  public:
    explicit Random(std::uint64_t seed) : state_(seed) {}
    std::uint64_t next() {
        state_ ^= state_ << 13U;
        state_ ^= state_ >> 7U;
        state_ ^= state_ << 17U;
        return state_;
    }
    std::size_t below(std::size_t limit) { return limit == 0 ? 0 : next() % limit; }

  private:
    std::uint64_t state_;
};

std::vector<std::string> seed_files() {
    std::vector<std::string> files;
    constexpr std::array<std::string_view, 7> names = {
        "input_vorbis_tone_mono.ogg",    "input_vorbis_chord_stereo.ogg",
        "input_vorbis_loop_stereo.ogg",  "input_vorbis_three_channels.ogg",
        "input_tone_16bit_mono.wav",     "input_stereo_24bit.wav",
        "input_tone_24k_float_mono.wav",
    };
    for (const std::string_view name : names) {
        const std::optional<std::string> bytes = rakit::test::read_file_bytes(
            std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/" + std::string(name));
        if (bytes) {
            files.push_back(*bytes);
        }
    }
    return files;
}

// One broken copy of `file`: a few random changes of one kind.
std::string mutate(std::string file, Random& random) {
    const std::size_t changes = 1 + random.below(8);
    switch (random.below(6)) {
    case 0:
        // Flip bits.
        for (std::size_t i = 0; i < changes && !file.empty(); ++i) {
            const std::size_t place = random.below(file.size());
            file[place] = static_cast<char>(static_cast<unsigned char>(file[place]) ^
                                            (1U << random.below(8)));
        }
        break;
    case 1:
        // Set bytes to values that break sizes and counts.
        for (std::size_t i = 0; i < changes && !file.empty(); ++i) {
            constexpr std::string_view values("\x00\x01\x7F\x80\xFE\xFF", 6);
            file[random.below(file.size())] = values[random.below(values.size())];
        }
        break;
    case 2:
        // Cut the file.
        file.resize(random.below(file.size() + 1));
        break;
    case 3: {
        // Remove a part.
        const std::size_t start = random.below(file.size());
        file.erase(start, random.below(file.size() - start + 1));
        break;
    }
    case 4: {
        // Repeat a part.
        const std::size_t start = random.below(file.size());
        const std::string part = file.substr(start, random.below(file.size() - start + 1));
        file.insert(random.below(file.size() + 1), part);
        break;
    }
    default:
        // Random bytes in a part of the header.
        for (std::size_t i = 0; i < changes && !file.empty(); ++i) {
            file[random.below(std::min<std::size_t>(file.size(), 4096))] =
                static_cast<char>(random.next());
        }
        break;
    }
    return file;
}

} // namespace

TEST_CASE("fuzz: the decoders take each fixture") {
    const std::vector<std::string> files = seed_files();
    REQUIRE(files.size() == 7);
    for (const std::string& file : files) {
        CHECK(rakit::test::check_sound_bytes(file));
    }
}

TEST_CASE("fuzz: broken Vorbis and WAV files give an error or a safe sound, and no crash") {
    const std::vector<std::string> files = seed_files();
    REQUIRE(!files.empty());
    Random random(0x52414B4954415544U);
    // Sanitizers make the decoders slow, so they run fewer files.
    const int count = RAKIT_TEST_SANITIZED ? 800 : 3000;
    int failures = 0;
    for (int index = 0; index < count; ++index) {
        const std::string broken = mutate(files[random.below(files.size())], random);
        if (!rakit::test::check_sound_bytes(broken)) {
            std::printf("fuzz: file %d breaks a rule\n", index);
            ++failures;
        }
    }
    CHECK(failures == 0);
    // Random bytes with the start of an Ogg file and of a WAV file.
    for (int index = 0; index < 50; ++index) {
        std::string bytes(random.below(9000), '\0');
        for (char& byte : bytes) {
            byte = static_cast<char>(random.next());
        }
        CHECK(rakit::test::check_sound_bytes("OggS" + bytes));
        CHECK(rakit::test::check_sound_bytes(std::string("RIFF\x10\x00\x00\x00WAVE", 12) + bytes));
    }
}
