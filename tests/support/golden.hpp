// Golden file compare: checks a text against a reviewed copy in the
// repository.
#pragma once

#include <string>
#include <string_view>

namespace rakit::test {

// Compares `actual` with the golden file <folder>/<name>.txt. On a
// difference, prints both and writes `actual` to <name>.actual.txt in the
// working directory, so that a person can check it and copy it over the
// golden file. Gives true when they are equal. A missing golden file is a
// difference.
bool matches_golden(std::string_view folder, std::string_view name, const std::string& actual);

} // namespace rakit::test
