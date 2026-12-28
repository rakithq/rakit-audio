#include "rkau_build_options.h"

#include "rakit_audio.h"

#include <cstdint>

extern "C" std::uint32_t rkau_get_build_options(void) {
    std::uint32_t options = 0;
#if RKAU_VORBIS
    options |= RKAU_BUILD_OPTION_VORBIS;
#endif
#if RKAU_MP3
    options |= RKAU_BUILD_OPTION_MP3;
#endif
    return options;
}
