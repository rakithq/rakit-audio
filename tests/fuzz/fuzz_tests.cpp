// The fuzz test of the decoders: broken Vorbis, MP3 and WAV files, made from the
// fixtures with a fixed seed, give an error or a safe sound, and no crash.
// CI runs it in each job, with the sanitizers in the sanitizer jobs. The
// libFuzzer program (libfuzzer_main.cpp) runs the same check for longer.
#include "golden_audio.hpp"
#include "rakit_test.hpp"
#include "sound_fuzz.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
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
    constexpr std::array<std::string_view, 17> names = {
        "input_vorbis_tone_mono.ogg",    "input_vorbis_chord_stereo.ogg",
        "input_vorbis_loop_stereo.ogg",  "input_vorbis_three_channels.ogg",
        "input_tone_16bit_mono.wav",     "input_stereo_24bit.wav",
        "input_tone_24k_float_mono.wav", "input_vorbis_intro_loop.ogg",
        "input_intro_loop_stereo.wav",   "input_mp3_chord_stereo.mp3",
        "input_mp3_intro_loop_cbr.mp3",  "input_mp3_intro_loop_crc.mp3",
        "input_mp3_intro_loop_vbr.mp3",  "input_mp3_sweep_mono.mp3",
        "input_mp3_tone_mono.mp3",       "input_mp3_long_cbr.mp3",
        "input_mp3_long_vbr.mp3",
    };
    for (const std::string_view name : names) {
        std::string bytes = rakit::test::golden_bytes(name);
        if (!bytes.empty()) {
            files.push_back(std::move(bytes));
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

constexpr std::uint64_t broken_files_seed = 0x52414B4954415544U;
// Sanitizers make the decoders slow, so they run fewer files.
constexpr int broken_file_count = RAKIT_TEST_SANITIZED ? 1200 : 5000;
// The parts of the broken files, one test case each, so that CTest can run
// them at the same time.
constexpr int broken_file_parts = 8;

std::string next_broken_file(const std::vector<std::string>& files, Random& random) {
    return mutate(files[random.below(files.size())], random);
}

// Broken sound files give an error or a safe sound, and no crash. Checks each
// eighth file from file `part`. The random numbers go on from file to file, so
// each part makes all files.
void check_broken_files(int part) {
    const std::vector<std::string> files = seed_files();
    REQUIRE(!files.empty());
    Random random(broken_files_seed);
    int failures = 0;
    for (int index = 0; index < broken_file_count; ++index) {
        const std::string broken = next_broken_file(files, random);
        if (index % broken_file_parts == part && !rakit::test::check_sound_bytes(broken)) {
            std::printf("fuzz: file %d breaks a rule\n", index);
            ++failures;
        }
    }
    CHECK(failures == 0);
}

} // namespace

TEST_CASE("fuzz: the decoders take each fixture") {
    const std::vector<std::string> files = seed_files();
    REQUIRE(files.size() == 17);
    for (const std::string& file : files) {
        CHECK(rakit::test::check_sound_bytes(file));
    }
}

TEST_CASE("fuzz: an Ogg file with MP3 frames in it plays as Vorbis") {
    // The Vorbis audio is longer than the MP3 frames after it.
    const std::string vorbis = rakit::test::golden_bytes("input_vorbis_intro_loop.ogg");
    const std::string mp3 = rakit::test::golden_bytes("input_mp3_tone_mono.mp3");
    REQUIRE(!vorbis.empty());
    REQUIRE(!mp3.empty());
    CHECK(rakit::test::check_sound_bytes(vorbis + mp3));
}

TEST_CASE("fuzz: broken sound files, part 1 of 8") {
    check_broken_files(0);
}
TEST_CASE("fuzz: broken sound files, part 2 of 8") {
    check_broken_files(1);
}
TEST_CASE("fuzz: broken sound files, part 3 of 8") {
    check_broken_files(2);
}
TEST_CASE("fuzz: broken sound files, part 4 of 8") {
    check_broken_files(3);
}
TEST_CASE("fuzz: broken sound files, part 5 of 8") {
    check_broken_files(4);
}
TEST_CASE("fuzz: broken sound files, part 6 of 8") {
    check_broken_files(5);
}
TEST_CASE("fuzz: broken sound files, part 7 of 8") {
    check_broken_files(6);
}
TEST_CASE("fuzz: broken sound files, part 8 of 8") {
    check_broken_files(7);
}

TEST_CASE("fuzz: random bytes after the start of a sound file give no crash") {
    const std::vector<std::string> files = seed_files();
    REQUIRE(!files.empty());
    Random random(broken_files_seed);
    for (int index = 0; index < broken_file_count; ++index) {
        static_cast<void>(next_broken_file(files, random));
    }
    // Random bytes with the start of an Ogg, a WAV and an MP3 file.
    for (int index = 0; index < 50; ++index) {
        std::string bytes(random.below(9000), '\0');
        for (char& byte : bytes) {
            byte = static_cast<char>(random.next());
        }
        CHECK(rakit::test::check_sound_bytes("OggS" + bytes));
        CHECK(rakit::test::check_sound_bytes(std::string("RIFF\x10\x00\x00\x00WAVE", 12) + bytes));
        CHECK(rakit::test::check_sound_bytes("ID3" + bytes));
        // Frames of random bytes: each has a header of 128 kbit/s and 384 bytes.
        for (std::size_t offset = 0; offset + 4 <= bytes.size(); offset += 384) {
            bytes.replace(offset, 4, "\xFF\xFB\x94\x64");
        }
        CHECK(rakit::test::check_sound_bytes(bytes));
    }
}
