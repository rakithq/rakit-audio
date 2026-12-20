// Tests of the desktop file functions (the desktop family files), with real
// files in a new folder.
#include "desktop/file_system.hpp"
#include "desktop/namespace.hpp"
#include "desktop/native_path.hpp"
#include "rakit_test.hpp"
#include "temporary_folder.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>

#include <ctime>
#endif

using rakit::test::TemporaryFolder;
using RAKIT_DESKTOP_NAMESPACE::FileData;
using RAKIT_DESKTOP_NAMESPACE::FileError;
using RAKIT_DESKTOP_NAMESPACE::FileStamp;
using RAKIT_DESKTOP_NAMESPACE::NativePath;

namespace {

// The text of the file at `path`, or "<error N>" when the read fails.
std::string read_text(std::string_view path) {
    const std::expected<FileData, FileError> file = RAKIT_DESKTOP_NAMESPACE::read_file(path);
    if (!file) {
        return "<error " + std::to_string(static_cast<int>(file.error())) + ">";
    }
    std::string text(static_cast<const char*>(file->data), file->size);
    RAKIT_DESKTOP_NAMESPACE::free_file(file->data);
    return text;
}

// The error of a read of `path`, or no value when the read does not fail.
std::optional<FileError> read_error(std::string_view path) {
    const std::expected<FileData, FileError> file = RAKIT_DESKTOP_NAMESPACE::read_file(path);
    if (file) {
        RAKIT_DESKTOP_NAMESPACE::free_file(file->data);
        return std::nullopt;
    }
    return file.error();
}

std::string text_of_size(std::size_t size) {
    std::string text;
    for (std::size_t index = 0; index < size; ++index) {
        text += static_cast<char>('a' + (index % 26));
    }
    return text;
}

// Sets the time of the last change of a file to the time of another file.
void copy_time(const std::string& from, const std::string& into) {
    const auto path = [](const std::string& utf8) {
        return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
    };
    std::filesystem::last_write_time(path(into), std::filesystem::last_write_time(path(from)));
}

} // namespace

TEST_CASE("desktop read gives all bytes of a file") {
    const TemporaryFolder folder("read_all_bytes");
    // A zero byte and CR LF must come back with no change.
    std::string text = "<div>\r\n</div>";
    text += '\0';
    text += "end";
    const std::string path = folder.write(u8"menu.html", text);

    CHECK(read_text(path) == text);
}

TEST_CASE("desktop read gives an empty file") {
    const TemporaryFolder folder("read_empty");
    const std::string path = folder.write(u8"empty.txt", "");

    CHECK(read_text(path).empty());
}

TEST_CASE("desktop read gives files of the size of its first block and larger") {
    const TemporaryFolder folder("read_blocks");
    for (const std::size_t size : {4095U, 4096U, 4097U, 8192U, 10000U}) {
        const std::string text = text_of_size(size);
        const std::string path = folder.write(u8"block.txt", text);
        CHECK(read_text(path) == text);
    }
}

TEST_CASE("desktop read takes a UTF-8 path with letters outside ASCII") {
    const TemporaryFolder folder("read_utf8");
    const std::string path = folder.write(u8"menü ñ 日本.txt", "text");

    CHECK(read_text(path) == "text");
}

TEST_CASE("desktop read fails for a file that is not there") {
    const TemporaryFolder folder("read_missing");

    CHECK(read_error(folder.path() + "/missing.txt") == FileError::read_failed);
}

TEST_CASE("desktop read fails for a folder") {
    const TemporaryFolder folder("read_folder");

    CHECK(read_error(folder.path()) == FileError::read_failed);
}

TEST_CASE("desktop read rejects an empty path and a path with a zero byte") {
    const TemporaryFolder folder("read_zero_byte");
    const std::string path = folder.write(u8"a", "text");
    // Without the check, the name would end at the zero byte and open "a".
    const std::string with_zero = path + std::string(1, '\0') + "b";

    CHECK(read_error("") == FileError::invalid_path);
    CHECK(read_error(with_zero) == FileError::invalid_path);
}

TEST_CASE("desktop read reads only the bytes of the path, with no terminating zero") {
    const TemporaryFolder folder("read_path_size");
    const std::string path = folder.write(u8"menu", "short name");
    static_cast<void>(folder.write(u8"menu.css", "long name"));
    const std::string long_path = path + ".css";

    CHECK(read_text(std::string_view(long_path).substr(0, path.size())) == "short name");
}

TEST_CASE("desktop free file takes null") {
    RAKIT_DESKTOP_NAMESPACE::free_file(nullptr);
    CHECK(true);
}

TEST_CASE("desktop native path rejects an empty path and a zero byte") {
    const NativePath empty("");
    const NativePath zero(std::string_view("a\0b", 3));
    const NativePath good("a");

    CHECK(empty.get() == nullptr);
    CHECK(empty.error() == FileError::invalid_path);
    CHECK(zero.get() == nullptr);
    CHECK(zero.error() == FileError::invalid_path);
    CHECK(good.get() != nullptr);
}

TEST_CASE("desktop open for write puts a new file in place of an earlier one") {
    const TemporaryFolder folder("write_file");
    const std::string path = folder.write(u8"out.bin", "an earlier, longer text");
    const NativePath name(path);
    std::FILE* file = RAKIT_DESKTOP_NAMESPACE::open_for_write(name);
    REQUIRE(file != nullptr);
    std::fputs("new", file);
    std::fclose(file);

    CHECK(read_text(path) == "new");
}

TEST_CASE("desktop open for read and write give null for a path that is not valid") {
    const NativePath name("");

    CHECK(RAKIT_DESKTOP_NAMESPACE::open_for_read(name) == nullptr);
    CHECK(RAKIT_DESKTOP_NAMESPACE::open_for_write(name) == nullptr);
}

TEST_CASE("desktop open for write fails in a folder that is not there") {
    const TemporaryFolder folder("write_missing_folder");
    const NativePath name(folder.path() + "/missing/out.bin");

    CHECK(RAKIT_DESKTOP_NAMESPACE::open_for_write(name) == nullptr);
}

TEST_CASE("desktop stamp of a file that is not there is empty") {
    const TemporaryFolder folder("stamp_missing");

    CHECK(RAKIT_DESKTOP_NAMESPACE::stamp_file(folder.path() + "/missing.txt") == FileStamp());
    CHECK(RAKIT_DESKTOP_NAMESPACE::stamp_file("") == FileStamp());
}

TEST_CASE("desktop stamp gives the size of a file") {
    const TemporaryFolder folder("stamp_size");
    const std::string path = folder.write(u8"menu.css", "12345");

    const FileStamp stamp = RAKIT_DESKTOP_NAMESPACE::stamp_file(path);
    CHECK(stamp.exists);
    CHECK(stamp.size == 5);
}

TEST_CASE("desktop stamp changes with the time of the last change at the same size") {
    const TemporaryFolder folder("stamp_time");
    const std::string path = folder.write(u8"menu.css", "12345");
    const FileStamp before = RAKIT_DESKTOP_NAMESPACE::stamp_file(path);
    const std::filesystem::path native(std::u8string(path.begin(), path.end()));
    std::filesystem::last_write_time(native, std::filesystem::last_write_time(native) +
                                                 std::chrono::seconds(2));

    const FileStamp after = RAKIT_DESKTOP_NAMESPACE::stamp_file(path);
    CHECK(after.exists);
    CHECK(after.size == before.size);
    CHECK(after.time != before.time);
    CHECK(after.time > before.time);
}

TEST_CASE("desktop stamp changes with a change of the time of less than one second") {
    const TemporaryFolder folder("stamp_short_time");
    const std::string path = folder.write(u8"menu.css", "12345");
    const std::filesystem::path native(std::u8string(path.begin(), path.end()));
    const std::filesystem::file_time_type whole_second =
        std::chrono::floor<std::chrono::seconds>(std::filesystem::last_write_time(native));
    std::filesystem::last_write_time(native, whole_second);
    const FileStamp before = RAKIT_DESKTOP_NAMESPACE::stamp_file(path);
    std::filesystem::last_write_time(native, whole_second + std::chrono::milliseconds(250));

    CHECK(RAKIT_DESKTOP_NAMESPACE::stamp_file(path).time > before.time);
}

#ifndef _WIN32
// A time of change after the year 2262 has more nanoseconds than a signed
// 64-bit number holds. The stamp must still tell two such times apart. Some
// file systems (for example APFS) cannot keep such a time: there the test
// stops after the first change.
TEST_CASE("desktop stamp changes with a time of change after the year 2262") {
    const TemporaryFolder folder("stamp_late_time");
    const std::string path = folder.write(u8"menu.css", "12345");
    constexpr time_t year_2300 = 10413792000; // 2300-01-01 00:00:00 UTC
    const auto set_time = [&path](time_t seconds) {
        const std::array<timespec, 2> times{
            timespec{.tv_sec = seconds, .tv_nsec = 0},
            timespec{.tv_sec = seconds, .tv_nsec = 0},
        };
        return utimensat(AT_FDCWD, path.c_str(), times.data(), 0) == 0;
    };
    REQUIRE(set_time(year_2300));
    struct stat status{};
    REQUIRE(stat(path.c_str(), &status) == 0);
    if (status.st_mtime != year_2300) {
        std::printf("note: the file system cannot keep a time after the year 2262\n");
        return;
    }
    const FileStamp before = RAKIT_DESKTOP_NAMESPACE::stamp_file(path);
    REQUIRE(set_time(year_2300 + 1));

    const FileStamp after = RAKIT_DESKTOP_NAMESPACE::stamp_file(path);
    CHECK(before.exists);
    CHECK(after.exists);
    CHECK(after.time != before.time);
}
#endif

TEST_CASE("desktop stamp changes with the size at the same time of change") {
    const TemporaryFolder folder("stamp_same_time");
    const std::string path = folder.write(u8"menu.css", "12345");
    const std::string other = folder.write(u8"other.css", "x");
    copy_time(other, path);
    const FileStamp before = RAKIT_DESKTOP_NAMESPACE::stamp_file(path);
    static_cast<void>(folder.write(u8"menu.css", "1234567"));
    copy_time(other, path);

    const FileStamp after = RAKIT_DESKTOP_NAMESPACE::stamp_file(path);
    CHECK(after.time == before.time);
    CHECK(after.size == 7);
    CHECK(after != before);
}
