// Self-test of the shared test code: the golden file compare and the operator
// new counter.
#include "global_new_counter.hpp"
#include "golden.hpp"
#include "rakit_test.hpp"

#include <array>
#include <cstddef>
#include <cstdio>
#include <new>
#include <string>

namespace {

// Gives the text of a file, or "(no file)" when it cannot be read.
std::string read_file(const char* path) {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) {
        return "(no file)";
    }
    std::string text;
    std::array<char, 256> block{};
    std::size_t count = 0;
    while ((count = std::fread(block.data(), 1, block.size(), file)) > 0) {
        text.append(block.data(), count);
    }
    std::fclose(file);
    return text;
}

} // namespace

TEST_CASE("golden compare accepts the same text") {
    std::remove("same.actual.txt");
    CHECK(rakit::test::matches_golden(RAKIT_TEST_GOLDEN_DIR, "same", "line one\nline two\n"));
    CHECK(read_file("same.actual.txt") == "(no file)");
}

TEST_CASE("golden compare refuses a different text and writes it") {
    std::remove("different.actual.txt");
    CHECK(!rakit::test::matches_golden(RAKIT_TEST_GOLDEN_DIR, "different", "the new text\n"));
    CHECK(read_file("different.actual.txt") == "the new text\n");
}

TEST_CASE("golden compare refuses a text with one more line") {
    std::remove("same.actual.txt");
    CHECK(!rakit::test::matches_golden(RAKIT_TEST_GOLDEN_DIR, "same",
                                       "line one\nline two\nline three\n"));
    CHECK(read_file("same.actual.txt") == "line one\nline two\nline three\n");
}

TEST_CASE("golden compare refuses a missing golden file") {
    std::remove("missing.actual.txt");
    CHECK(!rakit::test::matches_golden(RAKIT_TEST_GOLDEN_DIR, "missing", ""));
    CHECK(read_file("missing.actual.txt").empty());
}

TEST_CASE("new counter counts each call to operator new") {
    // Direct calls, not new expressions: the compiler can remove a new
    // expression whose memory nothing reads.
    const std::size_t before = rakit::test::global_new_calls();
    void* one = ::operator new(sizeof(int));
    void* aligned = ::operator new(64, std::align_val_t{64});
    CHECK(rakit::test::global_new_calls() == before + 2);
    ::operator delete(aligned, std::align_val_t{64});
    ::operator delete(one);
    CHECK(rakit::test::global_new_calls() == before + 2);
}
