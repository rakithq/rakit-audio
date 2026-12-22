// Tests of the markers of plays that start in the middle of a sound and of
// loops between loop points, through the C API.
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "range_context.hpp"
#include "wav_chunks.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::adpcm_wav;
using rakit::test::CuePoint;
using rakit::test::marker_chunks;
using rakit::test::ramp_wav;
using rakit::test::RangeContext;
using rakit::test::with_chunks;

namespace {

constexpr double rate = 48000.0;
constexpr std::size_t file_frames = 48000;

// The notifications as text: "2 " for the marker with the id 2 or the start of
// its region, "-2 " for the end of its region, "ended " for the end of the
// instance.
void note(void* user_data, const rkau_notification* notification) {
    auto& text = *static_cast<std::string*>(user_data);
    if (notification->type == RKAU_NOTIFICATION_ENDED) {
        text += "ended ";
        return;
    }
    text += notification->type == RKAU_NOTIFICATION_MARKER_END ? "-" : "";
    text += std::to_string(notification->marker_id) + " ";
}

// Plays `wav` with `points` from frame `start` for `frames` frames, and writes
// the notifications to `notes`. The loop ends after `ended` frames, if any.
void play_notes(const std::string& wav, const std::vector<CuePoint>& points,
                const std::string& settings, std::size_t start, std::size_t frames,
                std::string& notes, std::size_t ended = 0) {
    const RangeContext range(
        "line.wav", with_chunks(wav, marker_chunks(points)), settings,
        [&notes](rkau_context_desc& desc) {
            desc.notifications = rkau_notification_callback{.user_data = &notes, .notify = &note};
        },
        [](rkau_context*) {});
    REQUIRE(range.ok());
    const rkau_instance instance = range.play_at(static_cast<double>(start) / rate);
    CHECK(notes.empty());
    if (ended > 0) {
        static_cast<void>(range.render(ended));
        CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
        range.update();
    }
    static_cast<void>(range.render(frames));
}

// Checks the same play in each load mode, for a PCM and an IMA ADPCM file.
void check_notes(const std::vector<CuePoint>& points, std::string_view settings, std::size_t start,
                 std::size_t frames, std::string_view wanted) {
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        const std::string all = std::string(settings) + "\nload = '" + std::string(mode) + "'";
        for (const std::string& wav : {ramp_wav(file_frames), adpcm_wav(file_frames)}) {
            std::string notes;
            play_notes(wav, points, all, start, frames, notes);
            CHECK(notes == wanted);
        }
    }
}

// Checks a play from the start in each load mode, whose loop ends after
// `ended` frames.
void check_ending_notes(const std::vector<CuePoint>& points, std::string_view settings,
                        std::size_t ended, std::string_view wanted) {
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        const std::string all = std::string(settings) + "\nload = '" + std::string(mode) + "'";
        for (const std::string& wav : {ramp_wav(file_frames), adpcm_wav(file_frames)}) {
            std::string notes;
            play_notes(wav, points, all, 0, 2 * file_frames, notes, ended);
            CHECK(notes == wanted);
        }
    }
}

const std::vector<CuePoint> line{
    {.id = 1, .position = 1000, .name = "before"},
    {.id = 2, .position = 2000, .name = "region", .length = 3000},
    {.id = 3, .position = 3000, .name = "inside"},
    {.id = 4, .position = 14000, .name = "late", .length = 6000},
    {.id = 5, .position = 24000, .name = "after"},
};

} // namespace

TEST_CASE("a start in the middle of a region gives its start, and no marker before it") {
    check_notes(line, "", 2500, file_frames, "2 3 -2 4 -4 5 ended ");
}

TEST_CASE("a marker at the start position fires, and a region that ends there does not") {
    check_notes(line, "", 3000, file_frames, "2 3 -2 4 -4 5 ended ");
    check_notes(line, "", 2000, file_frames, "2 3 -2 4 -4 5 ended ");
    check_notes(line, "", 5000, file_frames, "4 -4 5 ended ");
    check_notes(line, "", 24001, file_frames, "ended ");
}

TEST_CASE("the jump of a loop ends the region that it leaves and starts the one that it enters") {
    const std::string_view settings = "loop = true\nloop_start = 3000\nloop_end = 16000";
    check_notes(line, settings, 0, 16000 + 13000 + 100, "1 2 3 -2 4 -4 2 3 -2 4 -4 2 3 ");
    // A start inside the loop.
    check_notes(line, settings, 15000, 1000 + 13000 + 100, "4 -4 2 3 -2 4 -4 2 3 ");
}

TEST_CASE("a region around the whole loop starts once and does not end") {
    const std::vector<CuePoint> points{
        {.id = 6, .position = 1000, .name = "all", .length = 20000},
        {.id = 7, .position = 8000, .name = "beat"},
    };
    check_notes(points, "loop = true\nloop_start = 3000\nloop_end = 16000", 0, 45000, "6 7 7 7 ");
}

TEST_CASE("a marker at the loop end does not fire, and one at the loop start fires in each pass") {
    const std::vector<CuePoint> points{
        {.id = 1, .position = 3000, .name = "start"},
        {.id = 2, .position = 16000, .name = "end"},
        {.id = 3, .position = 12000, .name = "to the end", .length = 4000},
    };
    check_notes(points, "loop = true\nloop_start = 3000\nloop_end = 16000", 0, 29100,
                "1 3 -3 1 3 -3 1 ");
}

TEST_CASE("a marker at the end of the file fires when the loop ends there") {
    const std::vector<CuePoint> points{
        {.id = 1, .position = 30000, .name = "start"},
        {.id = 2, .position = 48000, .name = "end"},
    };
    check_notes(points, "loop = true\nloop_start = 30000", 0, 48000 + 18000 + 100, "1 2 1 2 1 ");
}

TEST_CASE("the markers of the ending fire once, before the end of the instance") {
    const std::string_view settings = "loop = true\nloop_start = 500\nloop_end = 13000";
    // In the first and in the second pass.
    check_ending_notes(line, settings, 6400, "1 2 3 -2 4 -4 5 ended ");
    check_ending_notes(line, settings, 16000, "1 2 3 -2 1 2 3 -2 4 -4 5 ended ");
}

TEST_CASE("a marker at the loop end fires in the last pass, and a region goes on into the ending") {
    const std::vector<CuePoint> points{
        {.id = 1, .position = 3000, .name = "start"},
        {.id = 2, .position = 16000, .name = "end"},
        {.id = 3, .position = 12000, .name = "over the end", .length = 8000},
    };
    check_ending_notes(points, "loop = true\nloop_start = 3000\nloop_end = 16000", 17000,
                       "1 3 -3 1 3 2 -3 ended ");
}

TEST_CASE("a loop with no marker before its end gives the markers of the ending") {
    const std::vector<CuePoint> points{{.id = 1, .position = 20000, .name = "ending"}};
    check_ending_notes(points, "loop = true\nloop_start = 3000\nloop_end = 16000", 45000,
                       "1 ended ");
}

TEST_CASE("markers that an exit at once skips do not fire") {
    const std::string_view settings =
        "loop = true\nloop_start = 3000\nloop_end = 16000\nloop_exit = 'now'";
    // It leaves the region 2 and skips the marker 6 and the region 7. It goes
    // into the region 4, and out of the region 8, which ends at the loop end.
    const std::vector<CuePoint> points{
        {.id = 2, .position = 2000, .name = "left", .length = 6000},
        {.id = 8, .position = 5000, .name = "to the end", .length = 11000},
        {.id = 6, .position = 9000, .name = "skipped"},
        {.id = 7, .position = 10000, .name = "skipped region", .length = 1000},
        {.id = 4, .position = 14000, .name = "entered", .length = 6000},
        {.id = 1, .position = 16000, .name = "loop end", .length = 5000},
        {.id = 5, .position = 24000, .name = "ending"},
    };
    check_ending_notes(points, settings, 6400, "2 8 -2 -8 4 1 -4 -1 5 ended ");
    // Inside a region that goes on in the ending.
    check_ending_notes(points, settings, 15000, "2 8 -2 6 7 -7 4 -8 1 -4 -1 5 ended ");
}

TEST_CASE("an exit at once before the first frame plays only the ending") {
    const std::vector<CuePoint> points{
        {.id = 1, .position = 0, .name = "start", .length = 2000},
        {.id = 4, .position = 14000, .name = "entered", .length = 6000},
        {.id = 5, .position = 24000, .name = "ending"},
    };
    // Also a virtual instance.
    for (const std::string_view mode : {
             "decoded'",
             "compressed'",
             "stream'",
             "decoded'\nvolume_db = -96",
             "compressed'\nvolume_db = -96",
         }) {
        std::string notes;
        const RangeContext range(
            "line.wav", with_chunks(adpcm_wav(file_frames), marker_chunks(points)),
            "loop = true\nloop_start = 3000\nloop_end = 16000\nloop_exit = 'now'\nload = '" +
                std::string(mode),
            [&notes](rkau_context_desc& desc) {
                desc.notifications =
                    rkau_notification_callback{.user_data = &notes, .notify = &note};
            },
            [](rkau_context*) {});
        REQUIRE(range.ok());
        const rkau_instance instance = range.play_at(0.0);
        REQUIRE(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
        range.update();
        static_cast<void>(range.render(file_frames));
        CHECK(notes == "4 -4 5 ended ");
    }
}
