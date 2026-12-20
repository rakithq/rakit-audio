// Tests of the desktop watch list (the desktop family files). Most tests give
// the list fake file states and fake times, so that they need no wait and no
// file system.
#include "desktop/file_system.hpp"
#include "desktop/namespace.hpp"
#include "desktop/watch_list.hpp"
#include "rakit_test.hpp"
#include "temporary_folder.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::TemporaryFolder;
using RAKIT_DESKTOP_NAMESPACE::FileStamp;
using RAKIT_DESKTOP_NAMESPACE::ReadAgain;
using RAKIT_DESKTOP_NAMESPACE::WatchList;
using Time = std::chrono::steady_clock::time_point;
using std::chrono::milliseconds;

namespace {

// Fake file states: a path with no state is not there.
class FakeFiles {
  public:
    void set(const std::string& path, std::uint64_t size, std::int64_t time = 1) {
        stamps_[path] = FileStamp{.exists = true, .time = time, .size = size};
    }
    void remove(const std::string& path) { stamps_.erase(path); }

    static FileStamp stamp(void* user_data, std::string_view path) noexcept {
        const auto& files = *static_cast<const FakeFiles*>(user_data);
        const auto found = files.stamps_.find(std::string(path));
        return found == files.stamps_.end() ? FileStamp() : found->second;
    }

  private:
    std::map<std::string, FileStamp, std::less<>> stamps_;
};

// The paths that a poll gives. With a stop count, the callback stops the
// poll after that number of paths.
struct Changes {
    std::vector<std::string> paths;
    std::size_t stop_after = 0;
    // A list to record more paths in, during the poll.
    WatchList* record_in = nullptr;
    int records = 0;

    static bool add(void* user_data, std::string_view path) noexcept {
        auto& changes = *static_cast<Changes*>(user_data);
        changes.paths.emplace_back(path);
        if (changes.record_in != nullptr) {
            for (int index = 0; index < changes.records; ++index) {
                const std::string name = "new" + std::to_string(index) + ".css";
                if (!changes.record_in->record(name)) {
                    return false;
                }
            }
        }
        return changes.stop_after == 0 || changes.paths.size() < changes.stop_after;
    }
};

const Time start{};

// The paths that a poll at `time` gives.
std::vector<std::string> poll(WatchList& list, Time time) {
    Changes changes;
    list.poll(time, &Changes::add, &changes);
    return changes.paths;
}

using Paths = std::vector<std::string>;

} // namespace

TEST_CASE("watch list reports no change of a file that stays the same") {
    FakeFiles files;
    files.set("menu.css", 10);
    WatchList list(ReadAgain::take_new_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record("menu.css"));

    CHECK(poll(list, start).empty());
    CHECK(poll(list, start + milliseconds(500)).empty());
}

TEST_CASE("watch list reports a change once after it stays the same for 100 ms") {
    FakeFiles files;
    files.set("menu.css", 10);
    WatchList list(ReadAgain::take_new_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record("menu.css"));

    files.set("menu.css", 20);
    CHECK(poll(list, start).empty());
    CHECK(poll(list, start + milliseconds(99)).empty());
    CHECK(poll(list, start + milliseconds(100)) == Paths{"menu.css"});
    CHECK(poll(list, start + milliseconds(300)).empty());
}

TEST_CASE("watch list reports a new time of change at the same size") {
    FakeFiles files;
    files.set("menu.css", 10, 1);
    WatchList list(ReadAgain::take_new_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record("menu.css"));

    files.set("menu.css", 10, 2);
    CHECK(poll(list, start).empty());
    CHECK(poll(list, start + milliseconds(100)) == Paths{"menu.css"});
}

TEST_CASE("watch list waits while a file keeps changing") {
    FakeFiles files;
    files.set("menu.css", 10);
    WatchList list(ReadAgain::take_new_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record("menu.css"));

    files.set("menu.css", 20);
    CHECK(poll(list, start).empty());
    files.set("menu.css", 30);
    CHECK(poll(list, start + milliseconds(80)).empty());
    CHECK(poll(list, start + milliseconds(160)).empty());
    CHECK(poll(list, start + milliseconds(180)) == Paths{"menu.css"});
}

TEST_CASE("watch list forgets a change that goes back to the recorded state") {
    FakeFiles files;
    files.set("menu.css", 10);
    WatchList list(ReadAgain::take_new_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record("menu.css"));

    files.set("menu.css", 20);
    CHECK(poll(list, start).empty());
    files.set("menu.css", 10);
    CHECK(poll(list, start + milliseconds(50)).empty());
    // The same new state again starts a new wait.
    files.set("menu.css", 20);
    CHECK(poll(list, start + milliseconds(60)).empty());
    CHECK(poll(list, start + milliseconds(120)).empty());
    CHECK(poll(list, start + milliseconds(160)) == Paths{"menu.css"});
}

TEST_CASE("watch list reports a file that goes away and a file that comes") {
    FakeFiles files;
    files.set("menu.css", 10);
    WatchList list(ReadAgain::take_new_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record("menu.css"));
    REQUIRE(list.record("later.css"));

    files.remove("menu.css");
    files.set("later.css", 5);
    CHECK(poll(list, start).empty());
    CHECK(poll(list, start + milliseconds(100)) == (Paths{"menu.css", "later.css"}));
}

TEST_CASE("watch list gives all changed files in one poll, in the order of their records") {
    FakeFiles files;
    files.set("a.css", 1);
    files.set("b.css", 1);
    files.set("c.css", 1);
    WatchList list(ReadAgain::take_new_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record("a.css"));
    REQUIRE(list.record("b.css"));
    REQUIRE(list.record("c.css"));

    files.set("a.css", 2);
    files.set("c.css", 2);
    CHECK(poll(list, start).empty());
    CHECK(poll(list, start + milliseconds(100)) == (Paths{"a.css", "c.css"}));
}

TEST_CASE("watch list that takes the new state at a read again reports no change") {
    FakeFiles files;
    files.set("menu.css", 10);
    WatchList list(ReadAgain::take_new_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record("menu.css"));

    files.set("menu.css", 20);
    CHECK(poll(list, start).empty());
    REQUIRE(list.record("menu.css"));
    CHECK(poll(list, start + milliseconds(100)).empty());
    CHECK(poll(list, start + milliseconds(300)).empty());
    CHECK(list.size() == 1);
}

TEST_CASE("watch list that takes the new state at a read again starts a new wait") {
    FakeFiles files;
    files.set("menu.css", 10);
    WatchList list(ReadAgain::take_new_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record("menu.css"));
    files.set("menu.css", 20);
    CHECK(poll(list, start).empty());
    files.set("menu.css", 30);
    REQUIRE(list.record("menu.css"));

    // The state of the first change comes back: it is a new change.
    files.set("menu.css", 20);
    CHECK(poll(list, start + milliseconds(100)).empty());
    CHECK(poll(list, start + milliseconds(200)) == Paths{"menu.css"});
}

TEST_CASE("watch list that keeps the state at a read again still reports the change") {
    FakeFiles files;
    files.set("menu.css", 10);
    WatchList list(ReadAgain::keep_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record("menu.css"));

    files.set("menu.css", 20);
    CHECK(poll(list, start).empty());
    REQUIRE(list.record("menu.css"));
    CHECK(poll(list, start + milliseconds(100)) == Paths{"menu.css"});
    CHECK(list.size() == 1);
}

TEST_CASE("watch list that keeps the state reports a change before the first poll") {
    FakeFiles files;
    files.set("menu.css", 10);
    WatchList list(ReadAgain::keep_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record("menu.css"));

    files.set("menu.css", 20);
    REQUIRE(list.record("menu.css"));
    CHECK(poll(list, start).empty());
    CHECK(poll(list, start + milliseconds(100)) == Paths{"menu.css"});
}

TEST_CASE("watch list poll that stops goes on at the next file in the next poll") {
    FakeFiles files;
    files.set("a.css", 1);
    files.set("b.css", 1);
    files.set("c.css", 1);
    WatchList list(ReadAgain::keep_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record("a.css"));
    REQUIRE(list.record("b.css"));
    REQUIRE(list.record("c.css"));
    files.set("a.css", 2);
    files.set("b.css", 2);
    CHECK(poll(list, start).empty());

    Changes first{.paths = {}, .stop_after = 1};
    list.poll(start + milliseconds(100), &Changes::add, &first);
    CHECK(first.paths == Paths{"a.css"});
    files.set("a.css", 3);
    Changes second{.paths = {}, .stop_after = 1};
    list.poll(start + milliseconds(100), &Changes::add, &second);
    CHECK(second.paths == Paths{"b.css"});
    // The last stop was at the last change: this poll ends the pass and the
    // next one starts at the first file again.
    CHECK(poll(list, start + milliseconds(110)).empty());
    CHECK(poll(list, start + milliseconds(250)).empty());
    CHECK(poll(list, start + milliseconds(350)) == Paths{"a.css"});
}

TEST_CASE("watch list callback can record new paths while the poll runs") {
    FakeFiles files;
    files.set("menu.css", 10);
    WatchList list(ReadAgain::take_new_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record("menu.css"));
    files.set("menu.css", 20);
    CHECK(poll(list, start).empty());

    // More records than the first array can hold, so the array moves.
    Changes changes{.paths = {}, .stop_after = 0, .record_in = &list, .records = 20};
    list.poll(start + milliseconds(100), &Changes::add, &changes);
    CHECK(changes.paths == Paths{"menu.css"});
    CHECK(list.size() == 21);
    CHECK(poll(list, start + milliseconds(300)).empty());
}

TEST_CASE("watch list records an empty path") {
    FakeFiles files;
    WatchList list(ReadAgain::take_new_state, &FakeFiles::stamp, &files);
    REQUIRE(list.record(""));
    files.set("", 1);

    CHECK(poll(list, start).empty());
    CHECK(poll(list, start + milliseconds(100)) == Paths{""});
}

TEST_CASE("watch list with no stamp function reads the state of real files") {
    const TemporaryFolder folder("watch_list_real");
    const std::string path = folder.write(u8"menu.css", "#a { width: 10px }");
    WatchList list(ReadAgain::take_new_state);
    REQUIRE(list.record(path));
    const Time now = std::chrono::steady_clock::now();
    CHECK(poll(list, now).empty());

    static_cast<void>(folder.write(u8"menu.css", "#a { width: 300px }"));
    CHECK(poll(list, now).empty());
    CHECK(poll(list, now + milliseconds(100)) == Paths{path});
}
