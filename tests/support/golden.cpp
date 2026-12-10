#include "golden.hpp"

#include <array>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>

namespace rakit::test {

bool matches_golden(std::string_view folder, std::string_view name, const std::string& actual) {
    // C file functions, not streams: GCC 14 gives a false null dereference
    // warning in the stream buffer code at -O3.
    const std::string path = std::string(folder) + "/" + std::string(name) + ".txt";
    std::string expected;
    bool found = false;
    if (std::FILE* file = std::fopen(path.c_str(), "rb"); file != nullptr) {
        found = true;
        std::array<char, 4096> block{};
        std::size_t count = 0;
        while ((count = std::fread(block.data(), 1, block.size(), file)) > 0) {
            expected.append(block.data(), count);
        }
        std::fclose(file);
    }
    if (found && expected == actual) {
        return true;
    }
    const std::string actual_path = std::string(name) + ".actual.txt";
    if (std::FILE* file = std::fopen(actual_path.c_str(), "wb"); file != nullptr) {
        std::fwrite(actual.data(), 1, actual.size(), file);
        std::fclose(file);
    }
    std::fprintf(stderr,
                 "golden file %s does not match (actual output in %s)\n--- expected\n%s--- "
                 "actual\n%s",
                 path.c_str(), actual_path.c_str(), expected.c_str(), actual.c_str());
    return false;
}

} // namespace rakit::test
