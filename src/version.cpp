#include "rakit_audio.h"

#include <cstdint>

extern "C" std::uint32_t rkau_get_version(void) {
    return RKAU_VERSION;
}
