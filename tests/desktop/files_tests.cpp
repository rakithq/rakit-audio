// Tests of the desktop file interface, with real files.
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"
#include "rakit_test.hpp"
#include "temporary_folder.hpp"
#include "test_host.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <vector>

using rakit::test::matches_golden_wav;
using rakit::test::TemporaryFolder;
using rakit::test::TestHost;
using rakit::test::WavAudio;

namespace {

// A desktop file interface, destroyed at the end of the test.
class DesktopFiles {
  public:
    explicit DesktopFiles(std::string_view root = {})
        : result_(rkau_desktop_files_create(root.empty() ? nullptr : root.data(), root.size(),
                                            &files_)) {
        if (result_ == RKAU_OK) {
            rkau_desktop_files_get_interface(files_, &interface_);
        }
    }
    ~DesktopFiles() { rkau_desktop_files_destroy(files_); }
    DesktopFiles(const DesktopFiles&) = delete;
    DesktopFiles& operator=(const DesktopFiles&) = delete;
    DesktopFiles(DesktopFiles&&) = delete;
    DesktopFiles& operator=(DesktopFiles&&) = delete;

    [[nodiscard]] bool ok() const noexcept { return result_ == RKAU_OK && files_ != nullptr; }
    [[nodiscard]] const rkau_file_interface& interface() const noexcept { return interface_; }

  private:
    rkau_desktop_files* files_ = nullptr;
    rkau_file_interface interface_{};
    rkau_result result_ = RKAU_ERROR_INVALID_ARGUMENT;
};

// The result of one load through a file interface.
struct Loaded {
    rkau_result result = RKAU_ERROR_INVALID_ARGUMENT;
    // The bytes of the file, copied before the release.
    std::string bytes;
    // The data pointer and size that the load gave.
    const void* data = nullptr;
    std::size_t size = 0;
};

// Loads the file at `path`, copies its bytes, and releases it.
Loaded load(const rkau_file_interface& files, std::string_view path) {
    Loaded loaded;
    loaded.data = &loaded; // Not null, so that the test sees that the load clears it.
    loaded.size = 99;
    loaded.result =
        files.load(files.user_data, path.data(), path.size(), &loaded.data, &loaded.size);
    if (loaded.result == RKAU_OK) {
        loaded.bytes.assign(static_cast<const char*>(loaded.data), loaded.size);
        files.release(files.user_data, loaded.data, loaded.size);
    }
    return loaded;
}

// Makes a folder the working directory until the end of the scope.
class WorkingDirectory {
  public:
    explicit WorkingDirectory(const std::filesystem::path& folder) {
        std::error_code error;
        earlier_ = std::filesystem::current_path(error);
        if (!error) {
            std::filesystem::current_path(folder, error);
            ok_ = !error;
        }
    }
    ~WorkingDirectory() {
        std::error_code ignored;
        std::filesystem::current_path(earlier_, ignored);
    }
    WorkingDirectory(const WorkingDirectory&) = delete;
    WorkingDirectory& operator=(const WorkingDirectory&) = delete;
    WorkingDirectory(WorkingDirectory&&) = delete;
    WorkingDirectory& operator=(WorkingDirectory&&) = delete;

    [[nodiscard]] bool ok() const noexcept { return ok_; }

  private:
    std::filesystem::path earlier_;
    bool ok_ = false;
};

// The bytes of an input_*.wav file of the golden folder.
std::string fixture(std::string_view name) {
    const std::optional<std::string> bytes =
        rakit::test::read_file_bytes(std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/" + std::string(name));
    return bytes ? *bytes : std::string();
}

// The path of `name` in `folder`, as UTF-8.
std::string path_in(const TemporaryFolder& folder, std::u8string_view name) {
    const std::u8string utf8 = (rakit::test::utf8_path(folder.path()) / name).u8string();
    return {utf8.begin(), utf8.end()};
}

} // namespace

TEST_CASE("desktop files load a path relative to the root folder") {
    const TemporaryFolder folder("files_root");
    std::ignore = folder.write(u8"events.toml", "[events.a]\n");
    const DesktopFiles files(folder.path());
    REQUIRE(files.ok());
    const Loaded loaded = load(files.interface(), "events.toml");
    CHECK(loaded.result == RKAU_OK);
    CHECK(loaded.bytes == "[events.a]\n");
}

TEST_CASE("desktop files load a path in a sub folder of the root folder") {
    const TemporaryFolder folder("files_sub");
    std::error_code ignored;
    std::filesystem::create_directories(rakit::test::utf8_path(folder.path()) / "sfx", ignored);
    std::ignore = folder.write(u8"sfx/tone.wav", "RIFF");
    const DesktopFiles files(folder.path() + "/");
    REQUIRE(files.ok());
    CHECK(load(files.interface(), "sfx/tone.wav").bytes == "RIFF");
}

TEST_CASE("desktop files load an absolute path without the root folder") {
    const TemporaryFolder folder("files_absolute");
    const std::string path = folder.write(u8"a.txt", "absolute");
    const DesktopFiles files(folder.path() + "/no-such-folder");
    REQUIRE(files.ok());
    CHECK(load(files.interface(), path).bytes == "absolute");
}

TEST_CASE("desktop files with no root folder load a path relative to the working directory") {
    // The test goes into the folder, because a relative path from the
    // working directory to a temporary folder on another drive (Windows) does
    // not exist.
    const TemporaryFolder folder("files_cwd");
    std::ignore = folder.write(u8"b.txt", "working directory");
    const WorkingDirectory working_directory(rakit::test::utf8_path(folder.path()));
    REQUIRE(working_directory.ok());
    const DesktopFiles files;
    REQUIRE(files.ok());
    CHECK(load(files.interface(), "b.txt").bytes == "working directory");
}

TEST_CASE("desktop files load an empty file and a file larger than one read block") {
    const TemporaryFolder folder("files_sizes");
    std::ignore = folder.write(u8"empty.txt", "");
    std::string large(1000003, '\0');
    for (std::size_t i = 0; i < large.size(); ++i) {
        large[i] = static_cast<char>(i * 7);
    }
    std::ignore = folder.write(u8"large.bin", large);
    const DesktopFiles files(folder.path());
    REQUIRE(files.ok());
    const Loaded empty = load(files.interface(), "empty.txt");
    CHECK(empty.result == RKAU_OK);
    CHECK(empty.size == 0);
    const Loaded loaded = load(files.interface(), "large.bin");
    CHECK(loaded.result == RKAU_OK);
    CHECK(loaded.bytes == large);
}

TEST_CASE("desktop files load a path with characters outside ASCII") {
    const TemporaryFolder folder("files_unicode");
    std::ignore = folder.write(u8"suara-é音.toml", "unicode");
    const DesktopFiles files(folder.path());
    REQUIRE(files.ok());
    CHECK(load(files.interface(), "suara-\xc3\xa9\xe9\x9f\xb3.toml").bytes == "unicode");
}

TEST_CASE("desktop files give a file read error for a missing file, a folder and a bad path") {
    const TemporaryFolder folder("files_missing");
    std::error_code ignored;
    std::filesystem::create_directories(rakit::test::utf8_path(folder.path()) / "sub", ignored);
    const DesktopFiles files(folder.path());
    REQUIRE(files.ok());
    for (const std::string_view path : {
             std::string_view("missing.toml"),
             std::string_view("sub"),
             std::string_view(""),
             std::string_view("a\0b", 3),
         }) {
        const Loaded loaded = load(files.interface(), path);
        CHECK(loaded.result == RKAU_ERROR_FILE_READ);
        CHECK(loaded.data == nullptr);
        CHECK(loaded.size == 0);
    }
}

TEST_CASE("desktop files load rejects null outputs and a null path") {
    const DesktopFiles files;
    REQUIRE(files.ok());
    const rkau_file_interface& callbacks = files.interface();
    const void* data = &files;
    std::size_t size = 99;
    CHECK(callbacks.load(callbacks.user_data, nullptr, 3, &data, &size) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(data == nullptr);
    CHECK(size == 0);
    CHECK(callbacks.load(callbacks.user_data, "a", 1, nullptr, &size) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(callbacks.load(callbacks.user_data, "a", 1, &data, nullptr) ==
          RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("desktop files create rejects bad arguments and clears the output") {
    rkau_desktop_files* files = nullptr;
    CHECK(rkau_desktop_files_create(nullptr, 0, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    files = reinterpret_cast<rkau_desktop_files*>(&files);
    CHECK(rkau_desktop_files_create(nullptr, 4, &files) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(files == nullptr);
    files = reinterpret_cast<rkau_desktop_files*>(&files);
    CHECK(rkau_desktop_files_create("a\0b", 3, &files) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(files == nullptr);
}

TEST_CASE("desktop files get interface rejects null arguments and clears the output") {
    rkau_file_interface callbacks{};
    callbacks.user_data = &callbacks;
    CHECK(rkau_desktop_files_get_interface(nullptr, &callbacks) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(callbacks.user_data == nullptr);
    CHECK(callbacks.load == nullptr);
    CHECK(callbacks.release == nullptr);
    rkau_desktop_files* handle = nullptr;
    REQUIRE(rkau_desktop_files_create(nullptr, 0, &handle) == RKAU_OK);
    CHECK(rkau_desktop_files_get_interface(handle, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_desktop_files_destroy(handle) == RKAU_OK);
}

TEST_CASE("desktop files destroy accepts null") {
    CHECK(rkau_desktop_files_destroy(nullptr) == RKAU_OK);
}

TEST_CASE("desktop files give a context its event file and sound file from disk") {
    const TemporaryFolder folder("files_context");
    std::error_code ignored;
    std::filesystem::create_directories(rakit::test::utf8_path(folder.path()) / "sfx", ignored);
    std::ignore = folder.write(u8"sfx/events.toml", "[events.tone]\nsounds = ['tone.wav']\n");
    std::ignore = folder.write(u8"sfx/tone.wav", fixture("input_tone_16bit_mono.wav"));
    const DesktopFiles files(path_in(folder, u8""));
    REQUIRE(files.ok());

    TestHost host;
    rkau_context_desc desc = host.context_desc();
    desc.files = files.interface();
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    const std::string_view path = "sfx/events.toml";
    CHECK(rkau_event_file_load(context, path.data(), path.size()) == RKAU_OK);
    rkau_event_id event = 0;
    CHECK(rkau_event_find(context, "tone", 4, &event) == RKAU_OK);
    CHECK(rkau_event_play(context, event, nullptr) == RKAU_OK);
    CHECK(rkau_context_update(context, 0.0F) == RKAU_OK);
    WavAudio audio{
        .sample_rate = rakit::test::default_sample_rate,
        .channel_count = 2,
        .samples = std::vector<float>(std::size_t{14400} * 2),
    };
    CHECK(rkau_context_render(context, audio.samples.data(), 14400) == RKAU_OK);
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "event_tone_stereo", audio));
    CHECK(host.diagnostics.text().empty());
    rkau_context_destroy(context);
}

#ifndef _WIN32
TEST_CASE("desktop files treat a backslash as a part of a name outside Windows") {
    const TemporaryFolder folder("files_backslash");
    std::error_code ignored;
    std::filesystem::create_directories(rakit::test::utf8_path(folder.path()) / "root\\", ignored);
    std::ignore = folder.write(u8"\\a.txt", "outside the root");
    std::ignore = folder.write(u8"root\\/\\a.txt", "in the root");
    const DesktopFiles files(folder.path() + "/root\\");
    REQUIRE(files.ok());
    CHECK(load(files.interface(), "\\a.txt").bytes == "in the root");
}
#endif
