// Tests of the desktop watch, with real files.
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"
#include "rakit_test.hpp"
#include "temporary_folder.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <vector>

using rakit::test::TemporaryFolder;
using rakit::test::TestHost;
using Paths = std::vector<std::string>;

namespace {

// A watch of the files in `folder`, destroyed at the end of the test.
class Watch {
  public:
    explicit Watch(const TemporaryFolder& folder) {
        const std::string root = folder.path();
        ok_ = rkau_desktop_files_create(root.data(), root.size(), &files_) == RKAU_OK &&
              rkau_desktop_watch_create(files_, &watch_) == RKAU_OK &&
              rkau_desktop_watch_get_interface(watch_, &interface_) == RKAU_OK;
    }
    ~Watch() {
        rkau_desktop_watch_destroy(watch_);
        rkau_desktop_files_destroy(files_);
    }
    Watch(const Watch&) = delete;
    Watch& operator=(const Watch&) = delete;
    Watch(Watch&&) = delete;
    Watch& operator=(Watch&&) = delete;

    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] rkau_desktop_watch* get() const noexcept { return watch_; }
    [[nodiscard]] const rkau_file_interface& interface() const noexcept { return interface_; }

    // Loads and releases the file at `path`. Gives its bytes, or "failed".
    [[nodiscard]] std::string load(std::string_view path) const {
        const void* data = nullptr;
        std::size_t size = 0;
        if (interface_.load(interface_.user_data, path.data(), path.size(), &data, &size) !=
            RKAU_OK) {
            return "failed";
        }
        std::string bytes(static_cast<const char*>(data), size);
        interface_.release(interface_.user_data, data, size);
        return bytes;
    }

    // The changed files of one frame.
    [[nodiscard]] Paths poll() const {
        Paths paths;
        const char* path = nullptr;
        std::size_t length = 0;
        while (rkau_desktop_watch_poll(watch_, &path, &length) == RKAU_OK && path != nullptr) {
            paths.emplace_back(path, length);
        }
        return paths;
    }

    // The changed files of the frames until the first one with a change, for
    // at most 5 seconds.
    [[nodiscard]] Paths wait() const {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < end) {
            Paths paths = poll();
            if (!paths.empty()) {
                return paths;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return {};
    }

    // Polls for 200 ms, which is longer than a change needs. Gives true when
    // no file changed.
    [[nodiscard]] bool stays_quiet() const {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        while (std::chrono::steady_clock::now() < end) {
            if (!poll().empty()) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return true;
    }

  private:
    rkau_desktop_files* files_ = nullptr;
    rkau_desktop_watch* watch_ = nullptr;
    rkau_file_interface interface_{};
    bool ok_ = false;
};

} // namespace

TEST_CASE("a watch reads the files of its file interface and reports no change at first") {
    const TemporaryFolder folder("watch_read");
    std::ignore = folder.write(u8"a.toml", "first");
    const Watch watch(folder);
    REQUIRE(watch.ok());
    CHECK(watch.load("a.toml") == "first");
    CHECK(watch.load("missing.toml") == "failed");
    CHECK(watch.stays_quiet());
}

TEST_CASE("a watch reports a changed file once, with the path of the load") {
    const TemporaryFolder folder("watch_change");
    std::ignore = folder.write(u8"a.toml", "first");
    std::ignore = folder.write(u8"b.toml", "other");
    std::ignore = folder.write(u8"unread.toml", "never read");
    const Watch watch(folder);
    REQUIRE(watch.ok());
    std::ignore = watch.load("a.toml");
    std::ignore = watch.load("./b.toml");
    std::ignore = folder.write(u8"b.toml", "other text");
    std::ignore = folder.write(u8"unread.toml", "changed, but never read");
    CHECK(watch.wait() == Paths{"./b.toml"});
    CHECK(watch.stays_quiet());
    // A second change of the same file, with no load between them.
    std::ignore = folder.write(u8"b.toml", "more other text");
    CHECK(watch.wait() == Paths{"./b.toml"});
}

TEST_CASE("a watch gives all files that changed at the same time in one frame") {
    const TemporaryFolder folder("watch_two");
    std::ignore = folder.write(u8"a", "1");
    std::ignore = folder.write(u8"b", "1");
    std::ignore = folder.write(u8"c", "1");
    const Watch watch(folder);
    REQUIRE(watch.ok());
    for (const std::string_view name : {"a", "b", "c"}) {
        CHECK(watch.load(name) == "1");
    }
    std::ignore = folder.write(u8"a", "22");
    std::ignore = folder.write(u8"c", "22");
    // The first poll sees both changes; they settle at the same time.
    CHECK(watch.poll().empty());
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    const Paths expected{"a", "c"};
    CHECK(watch.poll() == expected);
}

TEST_CASE("a watch waits until a file stays the same for 100 ms") {
    const TemporaryFolder folder("watch_settle");
    std::ignore = folder.write(u8"a", "1");
    const Watch watch(folder);
    REQUIRE(watch.ok());
    std::ignore = watch.load("a");
    const auto start = std::chrono::steady_clock::now();
    std::ignore = folder.write(u8"a", "22");
    CHECK(watch.wait() == Paths{"a"});
    CHECK(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(100));
}

TEST_CASE("a watch reports a file that goes away and that comes") {
    const TemporaryFolder folder("watch_gone");
    std::ignore = folder.write(u8"a", "1");
    const Watch watch(folder);
    REQUIRE(watch.ok());
    CHECK(watch.load("a") == "1");
    CHECK(watch.load("new") == "failed");
    std::error_code error;
    std::filesystem::remove(rakit::test::utf8_path(folder.path()) / "a", error);
    CHECK(watch.wait() == Paths{"a"});
    std::ignore = folder.write(u8"new", "now here");
    CHECK(watch.wait() == Paths{"new"});
    CHECK(watch.load("new") == "now here");
    CHECK(watch.stays_quiet());
}

TEST_CASE("a watch reports a change that a load already read") {
    const TemporaryFolder folder("watch_load");
    std::ignore = folder.write(u8"a", "1");
    const Watch watch(folder);
    REQUIRE(watch.ok());
    std::ignore = watch.load("a");
    std::ignore = folder.write(u8"a", "22");
    CHECK(watch.poll().empty());
    // A part of the context read the new file, for example one event of two.
    CHECK(watch.load("a") == "22");
    CHECK(watch.wait() == Paths{"a"});
    CHECK(watch.load("a") == "22");
    CHECK(watch.stays_quiet());
}

TEST_CASE("a watch and rkau_file_changed reload an event file that plays") {
    const TemporaryFolder folder("watch_context");
    std::ignore = folder.write(u8"events.toml", "[events.a]\nsounds = ['one.wav']\n");
    std::ignore = folder.write(
        u8"one.wav",
        rakit::test::make_wav(rakit::test::WavSpec{.encoding = rakit::test::WavEncoding::float32},
                              std::vector<double>(48000, 1.0)));
    const Watch watch(folder);
    REQUIRE(watch.ok());
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    desc.files = watch.interface();
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    CHECK(rkau_event_file_load(context, "events.toml", 11) == RKAU_OK);
    rkau_event_id event = 0;
    CHECK(rkau_event_find(context, "a", 1, &event) == RKAU_OK);
    CHECK(rkau_event_play(context, event, nullptr) == RKAU_OK);
    const auto level = [&] {
        std::vector<float> block(std::size_t{480} * 2);
        CHECK(rkau_context_update(context, 0.01F) == RKAU_OK);
        CHECK(rkau_context_render(context, block.data(), 480) == RKAU_OK);
        return block.back();
    };
    CHECK(level() == 1.0F);
    std::ignore =
        folder.write(u8"events.toml", "[events.a]\nsounds = ['one.wav']\nvolume_db = -20\n");
    const Paths changed = watch.wait();
    CHECK(changed == Paths{"events.toml"});
    for (const std::string& path : changed) {
        CHECK(rkau_file_changed(context, path.data(), path.size()) == RKAU_OK);
    }
    const float after = level();
    CHECK(after > 0.0999F);
    CHECK(after < 0.1001F);
    CHECK(rkau_context_destroy(context) == RKAU_OK);
}

TEST_CASE("the calls of a watch check their arguments") {
    rkau_desktop_files* files = nullptr;
    REQUIRE(rkau_desktop_files_create(nullptr, 0, &files) == RKAU_OK);
    rkau_desktop_watch* watch = nullptr;
    CHECK(rkau_desktop_watch_create(files, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_desktop_watch_create(nullptr, &watch) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(watch == nullptr);
    CHECK(rkau_desktop_watch_create(files, &watch) == RKAU_OK);
    rkau_file_interface interface{};
    CHECK(rkau_desktop_watch_get_interface(watch, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_desktop_watch_get_interface(nullptr, &interface) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(interface.load == nullptr);
    const char* path = "old";
    std::size_t length = 3;
    CHECK(rkau_desktop_watch_poll(nullptr, &path, &length) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(path == nullptr);
    CHECK(length == 0);
    CHECK(rkau_desktop_watch_poll(watch, nullptr, &length) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_desktop_watch_poll(watch, &path, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_desktop_watch_destroy(watch) == RKAU_OK);
    CHECK(rkau_desktop_watch_destroy(nullptr) == RKAU_OK);
    CHECK(rkau_desktop_files_destroy(files) == RKAU_OK);
}
