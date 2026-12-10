#include "rakit_test.hpp"

#include <cstdio>
#include <cstring>

namespace rakit::test {
namespace {

struct Registry {
    TestCase* first = nullptr;
    TestCase* last = nullptr;
    int failures_in_current = 0;
};

Registry& registry() noexcept {
    static Registry instance;
    return instance;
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
    const char* filter = nullptr;
    bool list_only = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--list") == 0) {
            list_only = true;
        } else {
            filter = argv[i];
        }
    }

    auto& list = rakit::test::registry();
    int run = 0;
    int failed = 0;
    for (TestCase* test_case = list.first; test_case != nullptr; test_case = test_case->next) {
        if (filter != nullptr && std::strstr(test_case->name, filter) == nullptr) {
            continue;
        }
        if (list_only) {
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
    if (list_only) {
        return 0;
    }
    std::printf("%d test cases run, %d failed\n", run, failed);
    // A run with no test case proves nothing, so it fails.
    if (run == 0) {
        if (filter != nullptr) {
            std::fprintf(stderr, "no test case name contains '%s'\n", filter);
        } else {
            std::fprintf(stderr, "the program has no test case\n");
        }
        return 1;
    }
    return failed == 0 ? 0 : 1;
}
