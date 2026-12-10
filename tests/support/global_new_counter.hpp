// Counts the calls to the global operator new of the test program.
#pragma once

#include <cstddef>

namespace rakit::test {

// The number of calls to the global operator new in this program so far.
// The library must not call it: it must use the host allocator.
std::size_t global_new_calls() noexcept;

} // namespace rakit::test
