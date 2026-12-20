#include "rakit_test.hpp"

#include <cstdio>
#include <cstring>

namespace rakit::test {
namespace {

// One part of the test cases: part `number` of `count`, from 1.
struct Shard {
    int number = 1;
    int count = 1;
};

struct Registry {
    TestCase* first = nullptr;
    TestCase* last = nullptr;
    int failures_in_current = 0;
};

Registry& registry() noexcept {
    static Registry instance;
    return instance;
}

// Reads a number from 1 to 9999 and moves `text` after it. Returns 0 when
// there is none.
int read_number(const char*& text) noexcept {
    int value = 0;
    while (*text >= '0' && *text <= '9' && value < 1000) {
        value = (value * 10) + (*text - '0');
        ++text;
    }
    return value;
}

// Reads "NUMBER/COUNT", for example "2/8". Returns false for other text.
bool read_shard(const char* text, Shard& shard) noexcept {
    shard.number = read_number(text);
    if (*text != '/') {
        return false;
    }
    ++text;
    shard.count = read_number(text);
    return *text == '\0' && shard.number >= 1 && shard.number <= shard.count;
}

// The command line: [NAME_PART] [--list] [--shard NUMBER/COUNT].
struct Options {
    const char* filter = nullptr;
    bool list_only = false;
    Shard shard;
};

// Returns false, with a message, when the command line is wrong.
bool read_options(int argc, const char* const* argv, Options& options) noexcept {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--list") == 0) {
            options.list_only = true;
        } else if (std::strcmp(argv[i], "--shard") == 0) {
            ++i;
            if (i == argc || !read_shard(argv[i], options.shard)) {
                std::fprintf(stderr, "--shard needs NUMBER/COUNT, for example 2/8\n");
                return false;
            }
        } else {
            options.filter = argv[i];
        }
    }
    return true;
}

// Says why no test case ran.
void report_no_run(const Options& options, int matched) noexcept {
    if (matched != 0) {
        std::fprintf(stderr, "no test case is in shard %d/%d\n", options.shard.number,
                     options.shard.count);
    } else if (options.filter != nullptr) {
        std::fprintf(stderr, "no test case name contains '%s'\n", options.filter);
    } else {
        std::fprintf(stderr, "the program has no test case\n");
    }
}

} // namespace

bool register_test_case(TestCase& test_case) noexcept {
    Registry& list = registry();
    test_case.next = nullptr;
    if (list.last != nullptr) {
        list.last->next = &test_case;
    } else {
        list.first = &test_case;
    }
    list.last = &test_case;
    return true;
}

void report_failure(const char* file, int line, const char* expression) noexcept {
    std::fprintf(stderr, "%s:%d: check failed: %s\n", file, line, expression);
    ++registry().failures_in_current;
}

} // namespace rakit::test

// NOLINTNEXTLINE(misc-const-correctness): the standard gives main this type.
int main(int argc, char** argv) {
    using rakit::test::TestCase;
    rakit::test::Options options;
    if (!rakit::test::read_options(argc, argv, options)) {
        return 1;
    }
    const char* const filter = options.filter;
    const rakit::test::Shard shard = options.shard;

    auto& list = rakit::test::registry();
    int matched = 0;
    int run = 0;
    int failed = 0;
    for (TestCase* test_case = list.first; test_case != nullptr; test_case = test_case->next) {
        if (filter != nullptr && std::strstr(test_case->name, filter) == nullptr) {
            continue;
        }
        // The shards take the test cases in turns, so each test case is in
        // one shard.
        const bool in_shard = matched % shard.count == shard.number - 1;
        ++matched;
        if (!in_shard) {
            continue;
        }
        if (options.list_only) {
            std::printf("%s\n", test_case->name);
            continue;
        }
        list.failures_in_current = 0;
        test_case->function();
        ++run;
        if (list.failures_in_current != 0) {
            ++failed;
            std::fprintf(stderr, "FAILED: %s (%s:%d)\n", test_case->name, test_case->file,
                         test_case->line);
        }
    }
    if (options.list_only) {
        return 0;
    }
    std::printf("%d test cases run, %d failed\n", run, failed);
    // A run with no test case proves nothing, so it fails.
    if (run == 0) {
        rakit::test::report_no_run(options, matched);
        return 1;
    }
    return failed == 0 ? 0 : 1;
}
