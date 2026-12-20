#pragma once

#include <string_view>

namespace rakit::audio {

// The nearest double to a decimal number, with round half to even. `text` is
// digits with an optional '.' between or before them, then an optional
// exponent: 'e' or 'E', a sign and digits. It has no sign of its own and no
// '_'. A number too large for a double gives infinity, and one too small
// gives 0. It does not use the C library, so the result does not depend on
// the locale.
double decimal_to_double(std::string_view text) noexcept;

} // namespace rakit::audio
