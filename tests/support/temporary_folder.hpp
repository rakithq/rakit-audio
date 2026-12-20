// A new, empty folder for the files of one test.
#pragma once

#include <chrono>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>
#include <system_error>

namespace rakit::test {

// A new, empty folder for the files of one test, removed at the end.
class TemporaryFolder {
  public:
    // The name gets a number from the clock, so that two test runs at the same
    // time, or a folder that an earlier run left, cannot collide. The
    // functions use error codes: with exceptions off, a throw stops the
    // whole test program.
    explicit TemporaryFolder(std::string_view name)
        : path_(std::filesystem::temp_directory_path() /
                ("rakit_audio_" + std::string(name) + "_" +
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::error_code ignored;
        std::filesystem::create_directories(path_, ignored);
    }
    ~TemporaryFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    TemporaryFolder(const TemporaryFolder&) = delete;
    TemporaryFolder& operator=(const TemporaryFolder&) = delete;
    TemporaryFolder(TemporaryFolder&&) = delete;
    TemporaryFolder& operator=(TemporaryFolder&&) = delete;

    // Writes `text` to the file `name` in the folder, and gives its path as
    // UTF-8.
    [[nodiscard]] std::string write(std::u8string_view name, std::string_view text) const {
        const std::filesystem::path file = path_ / name;
        std::ofstream(file, std::ios::binary) << text;
        const std::u8string utf8 = file.u8string();
        return {utf8.begin(), utf8.end()};
    }

    // The path of the folder as UTF-8.
    [[nodiscard]] std::string path() const {
        const std::u8string utf8 = path_.u8string();
        return {utf8.begin(), utf8.end()};
    }

  private:
    std::filesystem::path path_;
};

} // namespace rakit::test
