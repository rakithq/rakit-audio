// The fuzz check of the decoders: one sound file in, all decoder paths run,
// and the result checked. The fuzz test and the libFuzzer program use it.
#pragma once

#include <string_view>

namespace rakit::test {

// Gives `bytes` to the WAV and Vorbis decoders of the codec module, and to a
// context as a sound in each load mode, which plays and loops it. Gives
// false when a result breaks a rule: a sample that is not finite or too
// large, a leak, or a wrong call of a host interface. A broken file must
// give an error or a sound, never a crash: the sanitizers find a memory
// fault.
bool check_sound_bytes(std::string_view bytes);

} // namespace rakit::test
