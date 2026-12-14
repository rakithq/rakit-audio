// The libFuzzer program of the decoders. Build it with Clang and
// -DRAKIT_AUDIO_BUILD_FUZZER=ON; CI runs it for a short time on the
// fixtures in tests/golden.
#include "sound_fuzz.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

// libFuzzer calls the function by this name.
// NOLINTNEXTLINE(misc-use-internal-linkage,readability-identifier-naming): name of libFuzzer.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (!rakit::test::check_sound_bytes(
            std::string_view(reinterpret_cast<const char*>(data), size))) {
        std::abort();
    }
    return 0;
}
