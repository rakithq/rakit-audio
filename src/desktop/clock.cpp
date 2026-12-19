#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_audio_desktop.h"

#include <chrono>
#include <cstdint>

namespace {

// The steady clock in nanoseconds. It only reads the clock of the operating
// system, so the audio thread can call it.
std::uint64_t steady_now(void* /*user_data*/) noexcept {
    const auto since_start = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(since_start).count());
}

} // namespace

extern "C" rkau_result rkau_desktop_clock_get(rkau_debug_clock* out_clock) {
    if (out_clock == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_clock = rkau_debug_clock{.user_data = nullptr, .now = &steady_now};
    return RKAU_OK;
}
