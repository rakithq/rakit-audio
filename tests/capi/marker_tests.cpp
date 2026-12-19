// Tests of WAV markers and their notifications through the C API.
#include "golden_audio.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::append_u32;
using rakit::test::TestHost;

namespace {

// The markers that the full marker queue dropped, from the debug tools.
std::uint64_t dropped_markers(const rkau_context* context) {
    rkau_debug_counters counters{};
    counters.struct_size = sizeof(counters);
    CHECK(rkau_debug_get_counters(context, &counters) == RKAU_OK);
    return counters.dropped_markers;
}

struct CuePoint {
    std::uint32_t id = 0;
    std::uint32_t position = 0;
    std::string name;
    // The frames of a region, or 0 for a point.
    std::uint32_t length = 0;
};

std::string chunk(std::string_view chunk_id, std::string_view body) {
    std::string bytes(chunk_id);
    append_u32(bytes, static_cast<std::uint32_t>(body.size()));
    bytes += body;
    if (body.size() % 2 != 0) {
        bytes += '\0';
    }
    return bytes;
}

// The bytes of a "cue " chunk and a LIST "adtl" chunk with the names and the
// regions of `points`.
std::string marker_chunks(const std::vector<CuePoint>& points) {
    std::string cue;
    append_u32(cue, static_cast<std::uint32_t>(points.size()));
    std::string labels = "adtl";
    for (const CuePoint& point : points) {
        append_u32(cue, point.id);
        append_u32(cue, point.position);
        cue += "data";
        append_u32(cue, 0);
        append_u32(cue, 0);
        append_u32(cue, point.position);
        if (!point.name.empty()) {
            std::string body;
            append_u32(body, point.id);
            body += point.name;
            body += '\0';
            labels += chunk("labl", body);
        }
        if (point.length > 0) {
            std::string body;
            append_u32(body, point.id);
            append_u32(body, point.length);
            body += "rgn ";
            body += std::string(8, '\0');
            labels += chunk("ltxt", body);
        }
    }
    return chunk("cue ", cue) + chunk("LIST", labels);
}

// The "cue " chunk of `points` with no LIST chunk: marker_chunks() with no
// names and no regions, without its empty LIST "adtl" chunk (12 bytes).
std::string cue_only(const std::vector<CuePoint>& points) {
    const std::string chunks = marker_chunks(points);
    constexpr std::size_t empty_list_size = 12;
    return chunks.substr(0, chunks.size() - empty_list_size);
}

// A mono 16-bit WAV file of `frames` frames at `sample_rate` with the
// markers `points` after its samples.
std::string wav_with_markers(std::size_t frames, const std::vector<CuePoint>& points,
                             std::uint32_t sample_rate = 48000) {
    std::string bytes = rakit::test::make_wav(rakit::test::WavSpec{.sample_rate = sample_rate},
                                              std::vector<double>(frames, 0.25));
    bytes += marker_chunks(points);
    rakit::test::set_riff_size(bytes);
    return bytes;
}

// A notification, with a copy of its name.
struct Received {
    rkau_notification_type type = RKAU_NOTIFICATION_ENDED;
    rkau_instance instance = 0;
    rkau_event_id event = 0;
    std::uint32_t marker_id = 0;
    std::uint32_t marker_position = 0;
    std::uint32_t marker_length = 0;
    std::string marker_name;

    bool operator==(const Received&) const = default;
};

// A context for the event "line" of one sound file, with a notification
// recorder.
class MarkerHost {
  public:
    MarkerHost(const std::string& wav, std::string_view settings) {
        host.files.add("events.toml",
                       "[events.line]\nsounds = ['line.wav']\n" + std::string(settings) + "\n");
        host.files.add("line.wav", wav);
        host.streams.add("line.wav", wav);
        desc = host.context_desc();
        desc.notifications = rkau_notification_callback{.user_data = this, .notify = &notify};
    }
    MarkerHost(const MarkerHost&) = delete;
    MarkerHost& operator=(const MarkerHost&) = delete;
    MarkerHost(MarkerHost&&) = delete;
    MarkerHost& operator=(MarkerHost&&) = delete;
    ~MarkerHost() { rkau_context_destroy(context); }

    bool start() {
        return rkau_context_create(&desc, &context) == RKAU_OK &&
               rkau_event_file_load(context, "events.toml", 11) == RKAU_OK;
    }

    rkau_event_id event() const {
        rkau_event_id event_id = 0;
        rkau_event_find(context, "line", 4, &event_id);
        return event_id;
    }

    rkau_instance play() const {
        rkau_instance instance = 0;
        rkau_event_play(context, event(), &instance);
        return instance;
    }

    rkau_instance play(std::string_view name) const {
        rkau_event_id event_id = 0;
        rkau_event_find(context, name.data(), name.size(), &event_id);
        rkau_instance instance = 0;
        rkau_event_play(context, event_id, &instance);
        return instance;
    }

    // The notifications of one update.
    std::vector<Received> update() {
        received.clear();
        rkau_context_update(context, 0.0F);
        return received;
    }

    void render(std::uint32_t frames) const {
        std::vector<float> samples(std::size_t{frames} * 2);
        rkau_context_render(context, samples.data(), frames);
    }

    [[nodiscard]] Received marker(rkau_instance instance, std::uint32_t marker_id,
                                  std::uint32_t position, std::string_view name) const {
        return Received{
            .type = RKAU_NOTIFICATION_MARKER,
            .instance = instance,
            .event = event(),
            .marker_id = marker_id,
            .marker_position = position,
            .marker_length = 0,
            .marker_name = std::string(name),
        };
    }

    [[nodiscard]] Received ended(rkau_instance instance) const {
        return Received{
            .type = RKAU_NOTIFICATION_ENDED,
            .instance = instance,
            .event = event(),
            .marker_id = 0,
            .marker_position = 0,
            .marker_length = 0,
            .marker_name = "",
        };
    }

    TestHost host;
    rkau_context_desc desc{};
    rkau_context* context = nullptr;
    std::vector<Received> received;

  private:
    static void notify(void* user_data, const rkau_notification* notification) {
        auto& self = *static_cast<MarkerHost*>(user_data);
        CHECK(notification->struct_size == sizeof(rkau_notification));
        REQUIRE(notification->marker_name != nullptr);
        CHECK(notification->marker_name[notification->marker_name_length] == '\0');
        self.received.push_back(Received{
            .type = notification->type,
            .instance = notification->instance,
            .event = notification->event,
            .marker_id = notification->marker_id,
            .marker_position = notification->marker_position,
            .marker_length = notification->marker_length,
            .marker_name = std::string(notification->marker_name, notification->marker_name_length),
        });
    }
};

} // namespace

TEST_CASE("markers of a decoded sound come in the update after the play reaches them") {
    MarkerHost marked(wav_with_markers(1000,
                                       {
                                           {.id = 3, .position = 500, .name = "late"},
                                           {.id = 1, .position = 0, .name = "start"},
                                           {.id = 2, .position = 100, .name = "word"},
                                       }),
                      "load = 'decoded'");
    REQUIRE(marked.start());
    const rkau_instance instance = marked.play();
    CHECK(marked.update().empty());
    // A marker fires when the play position reaches its frame: the frames 0
    // to 255 reach the markers at 0 and 100.
    marked.render(256);
    const std::vector<Received> first{
        marked.marker(instance, 1, 0, "start"),
        marked.marker(instance, 2, 100, "word"),
    };
    CHECK(marked.update() == first);
    marked.render(243);
    CHECK(marked.update().empty());
    // After frame 499, the play position is at frame 500.
    marked.render(1);
    const std::vector<Received> late{marked.marker(instance, 3, 500, "late")};
    CHECK(marked.update() == late);
    marked.render(600);
    const std::vector<Received> ended{marked.ended(instance)};
    CHECK(marked.update() == ended);
}

TEST_CASE("markers fire again in each loop pass, at their frames of the file") {
    // The file has 24,000 frames per second and the output 48,000: each
    // frame of the file plays for two output frames.
    for (const std::string_view mode : {"decoded", "compressed"}) {
        MarkerHost marked(wav_with_markers(1000,
                                           {
                                               {.id = 1, .position = 0, .name = "a"},
                                               {.id = 2, .position = 400, .name = "b"},
                                               {.id = 3, .position = 1000, .name = "end"},
                                           },
                                           24000),
                          "loop = true\nload = '" + std::string(mode) + "'");
        REQUIRE(marked.start());
        const rkau_instance instance = marked.play();
        marked.update();
        marked.render(799);
        const std::vector<Received> start{marked.marker(instance, 1, 0, "a")};
        CHECK(marked.update() == start);
        marked.render(1);
        const std::vector<Received> middle{marked.marker(instance, 2, 400, "b")};
        CHECK(marked.update() == middle);
        marked.render(1199);
        CHECK(marked.update().empty());
        // The end of the first pass, and the start of the second one.
        marked.render(1);
        const std::vector<Received> pass{
            marked.marker(instance, 3, 1000, "end"),
            marked.marker(instance, 1, 0, "a"),
        };
        CHECK(marked.update() == pass);
        marked.render(2000);
        const std::vector<Received> second{
            marked.marker(instance, 2, 400, "b"),
            marked.marker(instance, 3, 1000, "end"),
            marked.marker(instance, 1, 0, "a"),
        };
        CHECK(marked.update() == second);
    }
}

namespace {

// The ADPCM fixture (6000 frames at 48,000 Hz) with the markers `points`
// after its samples.
std::string adpcm_with_markers(const std::vector<CuePoint>& points) {
    std::string bytes = rakit::test::golden_bytes("input_adpcm_loop_stereo.wav");
    bytes += marker_chunks(points);
    rakit::test::set_riff_size(bytes);
    return bytes;
}

} // namespace

TEST_CASE("markers of an adpcm sound fire in each load mode, also an octave up and looped") {
    for (const std::string_view mode : {"decoded", "compressed"}) {
        // An octave up: each output frame moves two frames of the file.
        MarkerHost marked(adpcm_with_markers({
                              {.id = 1, .position = 2525, .name = "block"},
                              {.id = 2, .position = 3001, .name = "odd"},
                              {.id = 3, .position = 6000, .name = "end"},
                          }),
                          "loop = true\npitch_semitones = 12\nload = '" + std::string(mode) + "'");
        REQUIRE(marked.start());
        const rkau_instance instance = marked.play();
        marked.update();
        marked.render(1262);
        CHECK(marked.update().empty());
        marked.render(1);
        const std::vector<Received> block{marked.marker(instance, 1, 2525, "block")};
        CHECK(marked.update() == block);
        // The play position goes from frame 3000 to 3002.
        marked.render(237);
        CHECK(marked.update().empty());
        marked.render(1);
        const std::vector<Received> odd{marked.marker(instance, 2, 3001, "odd")};
        CHECK(marked.update() == odd);
        marked.render(1500);
        const std::vector<Received> end{marked.marker(instance, 3, 6000, "end")};
        CHECK(marked.update() == end);
        marked.render(1263);
        CHECK(marked.update() == block);
    }
}

TEST_CASE("a marker at the end of a sound comes before the ended notification") {
    MarkerHost marked(wav_with_markers(300, {{.id = 4, .position = 300, .name = "end"}}), "");
    REQUIRE(marked.start());
    const rkau_instance instance = marked.play();
    marked.update();
    marked.render(299);
    CHECK(marked.update().empty());
    marked.render(1);
    const std::vector<Received> end{marked.marker(instance, 4, 300, "end"), marked.ended(instance)};
    CHECK(marked.update() == end);
}

TEST_CASE("a full marker queue drops the new markers and counts them, and ended still comes") {
    MarkerHost marked(wav_with_markers(100,
                                       {
                                           {.id = 1, .position = 10, .name = "a"},
                                           {.id = 2, .position = 20, .name = "b"},
                                           {.id = 3, .position = 30, .name = "c"},
                                           {.id = 4, .position = 40, .name = "d"},
                                           {.id = 5, .position = 50, .name = "e"},
                                       }),
                      "");
    // Room for 3 rounds up to 4.
    marked.desc.max_markers = 3;
    REQUIRE(marked.start());
    const rkau_instance instance = marked.play();
    marked.update();
    marked.render(200);
    const std::vector<Received> kept{
        marked.marker(instance, 1, 10, "a"),
        marked.marker(instance, 2, 20, "b"),
        marked.marker(instance, 3, 30, "c"),
        marked.marker(instance, 4, 40, "d"),
        marked.ended(instance),
    };
    CHECK(marked.update() == kept);
    CHECK(dropped_markers(marked.context) == 1);
    rkau_debug_pool_use queue{};
    queue.struct_size = sizeof(queue);
    CHECK(rkau_debug_get_pool(marked.context, RKAU_DEBUG_POOL_MARKERS, &queue) == RKAU_OK);
    CHECK(queue.size == 4);
    CHECK(queue.used == 4);
    CHECK(queue.peak_used == 4);
}

TEST_CASE("a context with no notification callback makes no marker queue") {
    const std::string wav = wav_with_markers(100, {{.id = 1, .position = 10, .name = "a"}});
    std::size_t with_queue = 0;
    std::size_t without_queue = 0;
    for (const bool notify : {true, false}) {
        MarkerHost marked(wav, "");
        if (!notify) {
            marked.desc.notifications = rkau_notification_callback{};
        }
        REQUIRE(marked.start());
        marked.play();
        marked.update();
        marked.render(200);
        marked.update();
        (notify ? with_queue : without_queue) =
            marked.host.allocator.live_bytes(RKAU_MEMORY_TAG_POOL);
        CHECK(dropped_markers(marked.context) == 0);
    }
    CHECK(with_queue > without_queue);
}

TEST_CASE("max markers above the pool limit is an invalid argument") {
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    desc.max_markers = RKAU_MAX_POOL_SIZE + 1;
    rkau_context* context = nullptr;
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(context == nullptr);
    desc.max_markers = RKAU_MAX_POOL_SIZE;
    CHECK(rkau_context_create(&desc, &context) == RKAU_OK);
    rkau_context_destroy(context);
}

TEST_CASE("markers do not fire while the voice waits on a paused bus") {
    MarkerHost marked(wav_with_markers(1000, {{.id = 1, .position = 0, .name = "start"}}), "");
    REQUIRE(marked.start());
    REQUIRE(rkau_bus_set_paused(marked.context, 1, 1) == RKAU_OK);
    const rkau_instance instance = marked.play();
    marked.update();
    marked.render(2000);
    CHECK(marked.update().empty());
    REQUIRE(rkau_bus_set_paused(marked.context, 1, 0) == RKAU_OK);
    marked.update();
    marked.render(1);
    const std::vector<Received> start{marked.marker(instance, 1, 0, "start")};
    CHECK(marked.update() == start);
}

TEST_CASE("markers fire during a stop fade, and not after the voice ends") {
    MarkerHost marked(wav_with_markers(48000,
                                       {
                                           {.id = 1, .position = 1000, .name = "fade"},
                                           {.id = 2, .position = 30000, .name = "never"},
                                       }),
                      "");
    REQUIRE(marked.start());
    const rkau_instance instance = marked.play();
    marked.update();
    marked.render(500);
    // A fade of 0.1 seconds: 4800 frames.
    REQUIRE(rkau_instance_stop(marked.context, instance, 0.1F) == RKAU_OK);
    marked.update();
    marked.render(1000);
    const std::vector<Received> fade{marked.marker(instance, 1, 1000, "fade")};
    CHECK(marked.update() == fade);
    marked.render(40000);
    const std::vector<Received> ended{marked.ended(instance)};
    CHECK(marked.update() == ended);
}

TEST_CASE("an instance that the limit stops gives no more markers") {
    MarkerHost marked(wav_with_markers(1000,
                                       {
                                           {.id = 1, .position = 0, .name = "start"},
                                           {.id = 2, .position = 500, .name = "middle"},
                                       }),
                      "max_instances = 1\nat_limit = 'stop_oldest'");
    marked.desc.max_voices = 1;
    REQUIRE(marked.start());
    const rkau_instance first = marked.play();
    marked.update();
    marked.render(100);
    const std::vector<Received> start{marked.marker(first, 1, 0, "start")};
    CHECK(marked.update() == start);
    // The second play stops the first one. The marker
    // at 500 of the first one never comes.
    const rkau_instance second = marked.play();
    REQUIRE(second != 0);
    std::vector<Received> got = marked.update();
    marked.render(600);
    const std::vector<Received> later = marked.update();
    got.insert(got.end(), later.begin(), later.end());
    const std::vector<Received> wanted{
        marked.marker(second, 1, 0, "start"),
        marked.marker(second, 2, 500, "middle"),
        marked.ended(first),
    };
    CHECK(got == wanted);
}

TEST_CASE("marker problems of a sound file are load warnings") {
    MarkerHost marked(wav_with_markers(100,
                                       {
                                           {.id = 1, .position = 101, .name = "after"},
                                           {.id = 2, .position = 200, .name = "after"},
                                           {.id = 3, .position = 50, .name = "bad\xFF"},
                                           {.id = 4, .position = 60, .name = "", .length = 50},
                                       }),
                      "");
    REQUIRE(marked.start());
    CHECK(marked.host.diagnostics.text() ==
          "warning events.toml:2:11 the sound file 'line.wav' has markers after its last "
          "frame; they are not used\n"
          "warning events.toml:2:11 the sound file 'line.wav' has marker names that are not "
          "UTF-8; the names are empty\n"
          "warning events.toml:2:11 the sound file 'line.wav' has regions that go past its "
          "last frame; they end at the last frame\n");
}

TEST_CASE("a region gives a marker notification at its start and a marker end at its end") {
    MarkerHost marked(
        wav_with_markers(1000,
                         {
                             {.id = 1, .position = 100, .name = "line", .length = 300},
                             {.id = 2, .position = 400, .name = "next", .length = 600},
                         }),
        "");
    REQUIRE(marked.start());
    const rkau_instance instance = marked.play();
    marked.update();
    marked.render(101);
    Received start = marked.marker(instance, 1, 100, "line");
    start.marker_length = 300;
    const std::vector<Received> first{start};
    CHECK(marked.update() == first);
    // At frame 400 the first region ends and the second one starts.
    marked.render(300);
    Received end = start;
    end.type = RKAU_NOTIFICATION_MARKER_END;
    end.marker_position = 400;
    Received next = marked.marker(instance, 2, 400, "next");
    next.marker_length = 600;
    const std::vector<Received> switched{end, next};
    CHECK(marked.update() == switched);
    // The second region ends at the end of the sound, before the ended
    // notification.
    marked.render(600);
    Received last = next;
    last.type = RKAU_NOTIFICATION_MARKER_END;
    last.marker_position = 1000;
    const std::vector<Received> ended{last, marked.ended(instance)};
    CHECK(marked.update() == ended);
}

TEST_CASE("markers of a compressed adpcm sound fire at the start, at the end and at a loop point") {
    // An octave down: two output frames for each frame of the file. The
    // marker at frame 0 fires before the play position moves.
    MarkerHost slow(adpcm_with_markers({
                        {.id = 1, .position = 0, .name = "zero"},
                        {.id = 2, .position = 6000, .name = "end"},
                    }),
                    "pitch_semitones = -12");
    REQUIRE(slow.start());
    const rkau_instance instance = slow.play();
    slow.update();
    slow.render(1);
    const std::vector<Received> zero{slow.marker(instance, 1, 0, "zero")};
    CHECK(slow.update() == zero);
    slow.render(11999);
    const std::vector<Received> end{slow.marker(instance, 2, 6000, "end"), slow.ended(instance)};
    CHECK(slow.update() == end);

    // An octave up and looped: the play position reaches frame 6000 at
    // output frame 3000, and the next pass starts at once.
    MarkerHost fast(adpcm_with_markers({
                        {.id = 1, .position = 0, .name = "zero"},
                        {.id = 2, .position = 6000, .name = "end"},
                    }),
                    "pitch_semitones = 12\nloop = true");
    REQUIRE(fast.start());
    const rkau_instance looped = fast.play();
    fast.update();
    fast.render(2999);
    const std::vector<Received> first{fast.marker(looped, 1, 0, "zero")};
    CHECK(fast.update() == first);
    fast.render(1);
    const std::vector<Received> pass{
        fast.marker(looped, 2, 6000, "end"),
        fast.marker(looped, 1, 0, "zero"),
    };
    CHECK(fast.update() == pass);
}

TEST_CASE("markers at one frame fire in the order of the file") {
    MarkerHost marked(wav_with_markers(100,
                                       {
                                           {.id = 7, .position = 60, .name = "seven"},
                                           {.id = 2, .position = 10, .name = "two"},
                                           {.id = 9, .position = 60, .name = "nine"},
                                       }),
                      "");
    REQUIRE(marked.start());
    const rkau_instance instance = marked.play();
    marked.update();
    marked.render(61);
    const std::vector<Received> all{
        marked.marker(instance, 2, 10, "two"),
        marked.marker(instance, 7, 60, "seven"),
        marked.marker(instance, 9, 60, "nine"),
    };
    CHECK(marked.update() == all);
}

namespace {

// Plays the stream of `marked` and gives the notifications of `steps`
// updates, with renders of 512 frames between them.
std::vector<Received> play_steps(MarkerHost& marked, int steps) {
    marked.play();
    std::vector<Received> all;
    for (int step = 0; step < steps; ++step) {
        const std::vector<Received> some = marked.update();
        all.insert(all.end(), some.begin(), some.end());
        marked.render(512);
    }
    return all;
}

std::vector<std::uint32_t> marker_ids(const std::vector<Received>& received) {
    std::vector<std::uint32_t> ids;
    for (const Received& item : received) {
        if (item.type == RKAU_NOTIFICATION_MARKER) {
            ids.push_back(item.marker_id);
        }
    }
    return ids;
}

// A mono 16-bit WAV file of `frames` frames with the marker chunks of
// `points` before its data chunk.
std::string wav_with_markers_first(std::size_t frames, const std::vector<CuePoint>& points) {
    std::string bytes =
        rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(frames, 0.25));
    bytes.insert(bytes.find("data"), marker_chunks(points));
    rakit::test::set_riff_size(bytes);
    return bytes;
}

} // namespace

TEST_CASE("a stream reads markers before its samples with no read of the file end") {
    MarkerHost marked(wav_with_markers_first(2000, {{.id = 5, .position = 100, .name = "first"}}),
                      "load = 'stream'");
    REQUIRE(marked.start());
    const std::vector<std::uint32_t> five{5};
    CHECK(marker_ids(play_steps(marked, 10)) == five);
    // The same reads as for a file with no markers.
    MarkerHost plain(rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(2000, 0.25)),
                     "load = 'stream'");
    REQUIRE(plain.start());
    play_steps(plain, 10);
    CHECK(marked.host.streams.total_reads() == plain.host.streams.total_reads());
    CHECK(marked.host.streams.errors() == 0);
}

TEST_CASE("stream marker problems are warnings when the stream opens") {
    std::vector<CuePoint> points;
    for (std::uint32_t id = 1; id <= 4; ++id) {
        points.push_back(CuePoint{.id = id, .position = id * 100, .name = "m", .length = 0});
    }
    points.push_back(CuePoint{.id = 9, .position = 5000, .name = "after", .length = 0});
    points.push_back(CuePoint{.id = 10, .position = 150, .name = "bad\xFF", .length = 0});
    MarkerHost marked(wav_with_markers(2000, points), "load = 'stream'");
    // One marker more than the limit.
    marked.desc.max_stream_markers = 4;
    REQUIRE(marked.start());
    CHECK(marked.host.diagnostics.text().empty());
    // The first four in play order: 100, 150, 200 and 300.
    const std::vector<std::uint32_t> first_four{1, 10, 2, 3};
    CHECK(marker_ids(play_steps(marked, 10)) == first_four);
    CHECK(marked.host.diagnostics.text() ==
          "warning line.wav:0:0 the stream has more markers than max_stream_markers; the later "
          "ones are not used\n"
          "warning line.wav:0:0 the stream has markers after its last frame; they are not used\n"
          "warning line.wav:0:0 the stream has marker names that are not UTF-8; the names are "
          "empty\n");
}

TEST_CASE("a failed read of the file end plays the stream with no markers") {
    MarkerHost marked(wav_with_markers(20000, {{.id = 1, .position = 100, .name = "lost"}}),
                      "load = 'stream'");
    marked.host.streams.set_mode(rakit::test::MemoryStreams::Mode::deferred);
    REQUIRE(marked.start());
    const rkau_instance instance = marked.play();
    marked.update();
    marked.host.streams.complete_reads();
    // The header is read: the read of the file end is the last one.
    marked.update();
    const std::size_t pending = marked.host.streams.pending_reads();
    REQUIRE(pending >= 1);
    marked.host.streams.complete_reads(pending - 1);
    marked.host.streams.fail_reads(true);
    marked.host.streams.complete_reads(1);
    marked.host.streams.fail_reads(false);
    std::vector<Received> all;
    for (int step = 0; step < 60; ++step) {
        const std::vector<Received> some = marked.update();
        all.insert(all.end(), some.begin(), some.end());
        marked.host.streams.complete_reads();
        marked.render(512);
    }
    CHECK(marker_ids(all).empty());
    const std::vector<Received> ended{marked.ended(instance)};
    CHECK(all == ended);
    CHECK(marked.host.diagnostics.text().empty());
}

TEST_CASE("a context with no notification callback makes no marker memory for streams") {
    const std::string wav = wav_with_markers(100, {{.id = 1, .position = 10, .name = "a"}});
    std::size_t with_markers = 0;
    std::size_t without_markers = 0;
    for (const bool notify : {true, false}) {
        MarkerHost marked(wav, "load = 'stream'");
        if (!notify) {
            marked.desc.notifications = rkau_notification_callback{};
        }
        REQUIRE(marked.start());
        (notify ? with_markers : without_markers) =
            marked.host.allocator.live_bytes(RKAU_MEMORY_TAG_STREAM);
    }
    // 16 streams with 2 blocks of 32 KiB and 64 markers of 256 bytes.
    CHECK(with_markers - without_markers == std::size_t{16} * ((2 * 32768) + (64 * 256)));
}

TEST_CASE("max stream markers above the pool limit is an invalid argument") {
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    desc.max_stream_markers = RKAU_MAX_POOL_SIZE + 1;
    rkau_context* context = nullptr;
    CHECK(rkau_context_create(&desc, &context) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(context == nullptr);
}

namespace {

// The notifications of `wav` played with `settings` in the load mode
// `mode`, in small stream blocks, with no instance handles: the handles of
// two contexts can differ.
std::vector<Received> notifications_of(const std::string& wav, std::string_view settings,
                                       std::string_view mode) {
    MarkerHost marked(wav, std::string(settings) + "\nload = '" + std::string(mode) + "'");
    marked.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    marked.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    if (!marked.start()) {
        return {};
    }
    std::vector<Received> all = play_steps(marked, 40);
    for (Received& received : all) {
        received.instance = 0;
    }
    return all;
}

} // namespace

TEST_CASE("markers of a streamed sound fire as the markers of the compressed sound") {
    const std::vector<CuePoint> points{
        {.id = 1, .position = 0, .name = "zero"},
        {.id = 2, .position = 2525, .name = "line", .length = 1000},
        {.id = 3, .position = 6000, .name = "end"},
    };
    for (const std::string& wav : {wav_with_markers(6000, points), adpcm_with_markers(points)}) {
        for (const std::string_view settings : {"", "loop = true"}) {
            const std::vector<Received> compressed = notifications_of(wav, settings, "compressed");
            CHECK(compressed.size() >= 4);
            CHECK(notifications_of(wav, settings, "stream") == compressed);
        }
    }
}

namespace {

// The update after which the stream of `marked` first plays sound.
int first_sound_step(MarkerHost& marked) {
    marked.play();
    for (int step = 0; step < 20; ++step) {
        marked.update();
        std::vector<float> samples(std::size_t{256} * 2);
        rkau_context_render(marked.context, samples.data(), 256);
        if (std::ranges::any_of(samples, [](float sample) { return sample != 0.0F; })) {
            return step;
        }
    }
    return -1;
}

} // namespace

TEST_CASE("a read of the file end that the host completes at once does not delay the stream") {
    MarkerHost plain(rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(4000, 0.25)),
                     "load = 'stream'");
    REQUIRE(plain.start());
    MarkerHost marked(wav_with_markers(4000, {{.id = 1, .position = 10, .name = "a"}}),
                      "load = 'stream'");
    REQUIRE(marked.start());
    const int plain_step = first_sound_step(plain);
    CHECK(plain_step >= 0);
    CHECK(first_sound_step(marked) == plain_step);
}

TEST_CASE("a read of the file end that the host refuses is asked again at a later update") {
    MarkerHost marked(wav_with_markers(4000, {{.id = 1, .position = 10, .name = "a"}}),
                      "load = 'stream'");
    marked.host.streams.set_mode(rakit::test::MemoryStreams::Mode::deferred);
    REQUIRE(marked.start());
    marked.play();
    // The ring reads are taken at the first update; then the host refuses
    // the read of the file end.
    marked.update();
    marked.host.streams.complete_reads();
    marked.host.streams.refuse_reads(true);
    std::vector<Received> all;
    for (int step = 0; step < 3; ++step) {
        const std::vector<Received> some = marked.update();
        all.insert(all.end(), some.begin(), some.end());
        marked.render(256);
    }
    CHECK(all.empty());
    marked.host.streams.refuse_reads(false);
    for (int step = 0; step < 4; ++step) {
        const std::vector<Received> some = marked.update();
        all.insert(all.end(), some.begin(), some.end());
        marked.host.streams.complete_reads();
        marked.render(256);
    }
    const std::vector<std::uint32_t> one{1};
    CHECK(marker_ids(all) == one);
}

TEST_CASE("a stop of a voice that never played a frame gives no markers") {
    const std::string wav = wav_with_markers(4000, {{.id = 1, .position = 0, .name = "start"}});
    // The voice waits on a paused bus, then stops.
    MarkerHost paused(wav, "");
    REQUIRE(paused.start());
    REQUIRE(rkau_bus_set_paused(paused.context, 1, 1) == RKAU_OK);
    const rkau_instance waiting = paused.play();
    paused.update();
    paused.render(512);
    REQUIRE(rkau_instance_stop(paused.context, waiting, 0.0F) == RKAU_OK);
    std::vector<Received> got = paused.update();
    paused.render(512);
    const std::vector<Received> later = paused.update();
    got.insert(got.end(), later.begin(), later.end());
    const std::vector<Received> only_ended{paused.ended(waiting)};
    CHECK(got == only_ended);

    // The stop comes in the same render as the start.
    MarkerHost at_once(wav, "");
    REQUIRE(at_once.start());
    const rkau_instance instance = at_once.play();
    at_once.update();
    REQUIRE(rkau_instance_stop(at_once.context, instance, 0.0F) == RKAU_OK);
    at_once.update();
    at_once.render(512);
    const std::vector<Received> ended{at_once.ended(instance)};
    CHECK(at_once.update() == ended);
}

TEST_CASE("a virtual instance gives its markers in time, before its ended notification") {
    MarkerHost marked(wav_with_markers(2000,
                                       {
                                           {.id = 1, .position = 0, .name = "start"},
                                           {.id = 2, .position = 600, .name = "six", .length = 900},
                                       }),
                      "priority = 10\n[events.high]\nsounds = ['line.wav']\npriority = 200\n"
                      "loop = true");
    marked.desc.max_voices = 1;
    REQUIRE(marked.start());
    REQUIRE(marked.play("high") != 0);
    const rkau_instance low = marked.play();
    std::vector<std::vector<Received>> of_low;
    marked.update();
    rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
    CHECK(rkau_instance_get_state(marked.context, low, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_VIRTUAL);
    for (int step = 0; step < 5; ++step) {
        marked.render(512);
        std::vector<Received> all = marked.update();
        std::erase_if(all, [&](const Received& received) { return received.instance != low; });
        of_low.push_back(all);
    }
    Received six = marked.marker(low, 2, 600, "six");
    six.marker_length = 900;
    Received six_end = six;
    six_end.type = RKAU_NOTIFICATION_MARKER_END;
    six_end.marker_position = 1500;
    const std::vector<std::vector<Received>> wanted{
        {marked.marker(low, 1, 0, "start")}, {six}, {six_end}, {marked.ended(low)}, {},
    };
    CHECK(of_low == wanted);
}

TEST_CASE("a stream waits for the read of the file end before it starts") {
    MarkerHost marked(wav_with_markers(20000, {{.id = 1, .position = 0, .name = "start"}}),
                      "load = 'stream'");
    marked.host.streams.set_mode(rakit::test::MemoryStreams::Mode::deferred);
    REQUIRE(marked.start());
    marked.play();
    marked.update();
    marked.host.streams.complete_reads();
    // The header is read: the read of the file end waits, so does the
    // stream.
    for (int step = 0; step < 3; ++step) {
        CHECK(marked.update().empty());
        std::vector<float> samples(std::size_t{256} * 2);
        rkau_context_render(marked.context, samples.data(), 256);
        CHECK(std::ranges::all_of(samples, [](float sample) { return sample == 0.0F; }));
    }
    marked.host.streams.complete_reads();
    marked.update();
    marked.render(256);
    const std::vector<std::uint32_t> start{1};
    CHECK(marker_ids(marked.update()) == start);
}

TEST_CASE("a short read of the file end plays the stream with no markers from it") {
    MarkerHost marked(wav_with_markers(20000, {{.id = 1, .position = 0, .name = "lost"}}),
                      "load = 'stream'");
    marked.host.streams.set_mode(rakit::test::MemoryStreams::Mode::deferred);
    REQUIRE(marked.start());
    marked.play();
    marked.update();
    marked.host.streams.complete_reads();
    marked.update();
    const std::size_t pending = marked.host.streams.pending_reads();
    REQUIRE(pending >= 1);
    marked.host.streams.complete_reads(pending - 1);
    marked.host.streams.short_reads(true);
    marked.host.streams.complete_reads(1);
    marked.host.streams.short_reads(false);
    std::vector<Received> all;
    for (int step = 0; step < 10; ++step) {
        const std::vector<Received> some = marked.update();
        all.insert(all.end(), some.begin(), some.end());
        marked.host.streams.complete_reads();
        marked.render(512);
    }
    CHECK(marker_ids(all).empty());
}

TEST_CASE("stream markers that do not fit in the marker memory are a warning") {
    // One cue point with 1000 labels: the work memory for the labels is
    // more than the marker memory of one block of 16 KiB and 256 bytes.
    std::string bytes =
        rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(2000, 0.25));
    // The cue chunk, without the empty LIST chunk of marker_chunks().
    bytes += cue_only({{.id = 1, .position = 10, .name = ""}});
    std::string labels = "adtl";
    for (int copy = 0; copy < 1000; ++copy) {
        std::string body;
        append_u32(body, 1);
        body += 'x';
        body += '\0';
        labels += chunk("labl", body);
    }
    bytes += chunk("LIST", labels);
    rakit::test::set_riff_size(bytes);
    MarkerHost marked(bytes, "load = 'stream'");
    marked.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE * 4;
    marked.desc.max_stream_markers = 1;
    REQUIRE(marked.start());
    CHECK(marker_ids(play_steps(marked, 10)).empty());
    CHECK(marked.host.diagnostics.text() ==
          "warning line.wav:0:0 the markers of the stream do not fit in its marker memory; it "
          "plays with no markers\n");
}

TEST_CASE("a stream slot that opens another file reads the markers of that file") {
    MarkerHost marked(wav_with_markers(1000, {{.id = 1, .position = 10, .name = "first"}}),
                      "load = 'stream'\n[events.other]\nsounds = ['other.wav']\nload = 'stream'");
    marked.host.streams.add("other.wav",
                            wav_with_markers(1000, {{.id = 7, .position = 20, .name = "other"}}));
    marked.desc.max_streams = 1;
    REQUIRE(marked.start());
    const std::vector<std::uint32_t> first{1};
    CHECK(marker_ids(play_steps(marked, 6)) == first);
    rkau_event_id other = 0;
    REQUIRE(rkau_event_find(marked.context, "other", 5, &other) == RKAU_OK);
    REQUIRE(rkau_event_play(marked.context, other, nullptr) == RKAU_OK);
    std::vector<Received> all;
    for (int step = 0; step < 6; ++step) {
        const std::vector<Received> some = marked.update();
        all.insert(all.end(), some.begin(), some.end());
        marked.render(512);
    }
    const std::vector<std::uint32_t> seven{7};
    CHECK(marker_ids(all) == seven);
}

TEST_CASE("a stream of a WAV file with an odd data size reads the markers after it") {
    // 24-bit mono: 3 bytes for each frame, so 1001 frames have an odd size
    // and a padding byte.
    std::string bytes =
        rakit::test::make_wav(rakit::test::WavSpec{.encoding = rakit::test::WavEncoding::pcm24},
                              std::vector<double>(1001, 0.25));
    bytes += '\0';
    bytes += marker_chunks({{.id = 3, .position = 30, .name = "odd"}});
    rakit::test::set_riff_size(bytes);
    MarkerHost marked(bytes, "load = 'stream'");
    REQUIRE(marked.start());
    const std::vector<std::uint32_t> three{3};
    CHECK(marker_ids(play_steps(marked, 6)) == three);
}

TEST_CASE("a stream stopped while the read of the file end is pending closes after the read") {
    MarkerHost marked(wav_with_markers(20000, {{.id = 1, .position = 0, .name = "a"}}),
                      "load = 'stream'");
    marked.host.streams.set_mode(rakit::test::MemoryStreams::Mode::deferred);
    REQUIRE(marked.start());
    const rkau_instance instance = marked.play();
    marked.update();
    marked.host.streams.complete_reads();
    marked.update();
    REQUIRE(marked.host.streams.pending_reads() >= 1);
    REQUIRE(rkau_instance_stop(marked.context, instance, 0.0F) == RKAU_OK);
    marked.update();
    marked.update();
    CHECK(marked.host.streams.open_streams() == 1);
    marked.host.streams.complete_reads();
    marked.update();
    CHECK(marked.host.streams.open_streams() == 0);
    CHECK(marked.host.streams.errors() == 0);
}

TEST_CASE("a stream with many more named markers than its limit uses the first ones") {
    std::vector<CuePoint> points;
    // 600 points with names fit in one stream block after the samples.
    for (std::uint32_t id = 1; id <= 600; ++id) {
        points.push_back(CuePoint{.id = id, .position = id * 3, .name = "w", .length = 0});
    }
    MarkerHost marked(wav_with_markers(2000, points), "load = 'stream'");
    REQUIRE(marked.start());
    const std::vector<std::uint32_t> ids = marker_ids(play_steps(marked, 10));
    REQUIRE(ids.size() == RKAU_DEFAULT_MAX_STREAM_MARKERS);
    CHECK(ids.front() == 1);
    CHECK(ids.back() == RKAU_DEFAULT_MAX_STREAM_MARKERS);
    CHECK(marked.host.diagnostics.text() ==
          "warning line.wav:0:0 the stream has more markers than max_stream_markers; the later "
          "ones are not used\n");
}

TEST_CASE("a stream whose read fails in the middle gives no markers after the place it played") {
    MarkerHost marked(
        wav_with_markers(20000,
                         {
                             {.id = 1, .position = 100, .name = "early"},
                             {.id = 2, .position = 17000, .name = "region", .length = 500},
                             {.id = 3, .position = 18000, .name = "late"},
                         }),
        "load = 'stream'");
    marked.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    marked.desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
    marked.host.streams.set_mode(rakit::test::MemoryStreams::Mode::deferred);
    REQUIRE(marked.start());
    const rkau_instance instance = marked.play();
    std::vector<Received> all;
    for (int step = 0; step < 60; ++step) {
        const std::vector<Received> some = marked.update();
        all.insert(all.end(), some.begin(), some.end());
        // The reads fail from step 4 on.
        marked.host.streams.fail_reads(step >= 4);
        marked.host.streams.complete_reads();
        marked.render(512);
    }
    const std::vector<std::uint32_t> early{1};
    CHECK(marker_ids(all) == early);
    CHECK(all.back() == marked.ended(instance));
    CHECK(std::ranges::none_of(all, [](const Received& received) {
        return received.type == RKAU_NOTIFICATION_MARKER_END;
    }));
}

TEST_CASE("a large tag after the samples gives no marker warning") {
    // An ID3 tag with a cover image, larger than one stream block, after
    // the marker chunks, and in a file with no markers.
    std::string with_markers =
        rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(2000, 0.25));
    with_markers += marker_chunks({{.id = 1, .position = 10, .name = "a"}});
    with_markers += chunk("id3 ", std::string(100000, 'x'));
    rakit::test::set_riff_size(with_markers);
    std::string no_markers =
        rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(2000, 0.25));
    no_markers += chunk("id3 ", std::string(100000, 'x'));
    rakit::test::set_riff_size(no_markers);
    for (const std::string_view mode : {"stream", "compressed"}) {
        const std::string settings = "load = '" + std::string(mode) + "'";
        MarkerHost marked(with_markers, settings);
        REQUIRE(marked.start());
        const std::vector<std::uint32_t> one{1};
        CHECK(marker_ids(play_steps(marked, 6)) == one);
        CHECK(marked.host.diagnostics.text().empty());
        MarkerHost plain(no_markers, settings);
        REQUIRE(plain.start());
        play_steps(plain, 6);
        CHECK(plain.host.diagnostics.text().empty());
    }
}

namespace {

// A diagnostics callback that stops the instance `stop` and plays the
// event `play` at its first warning, and keeps the results.
struct PlayingDiagnostics {
    rkau_context* context = nullptr;
    rkau_instance stop = 0;
    rkau_event_id play = 0;
    std::vector<rkau_result> results;

    static void report(void* user_data, const rkau_diagnostic* /*diagnostic*/) {
        auto& self = *static_cast<PlayingDiagnostics*>(user_data);
        if (!self.results.empty()) {
            self.results.push_back(RKAU_OK);
            return;
        }
        self.results.push_back(rkau_instance_stop(self.context, self.stop, 0.0F));
        self.results.push_back(rkau_event_play(self.context, self.play, nullptr));
        self.results.push_back(rkau_context_update(self.context, 0.0F));
    }
};

} // namespace

TEST_CASE("a stream marker warning can stop and play events, but not update") {
    MarkerHost marked(wav_with_markers(2000, {{.id = 1, .position = 3000, .name = "after"}}),
                      "load = 'stream'");
    PlayingDiagnostics diagnostics;
    marked.desc.diagnostics =
        rkau_diagnostic_callback{.user_data = &diagnostics, .report = &PlayingDiagnostics::report};
    REQUIRE(marked.start());
    diagnostics.context = marked.context;
    diagnostics.play = marked.event();
    diagnostics.stop = marked.play();
    std::vector<Received> all;
    for (int step = 0; step < 10; ++step) {
        const std::vector<Received> some = marked.update();
        all.insert(all.end(), some.begin(), some.end());
        marked.render(512);
    }
    // One warning when the first stream opens, and one when the stream of
    // the play in the callback opens.
    const std::vector<rkau_result> wanted{RKAU_OK, RKAU_OK, RKAU_ERROR_INVALID_ARGUMENT, RKAU_OK};
    CHECK(diagnostics.results == wanted);
    CHECK(std::ranges::count(all, marked.ended(diagnostics.stop)) == 1);
    CHECK(marked.host.streams.errors() == 0);
}

TEST_CASE("a cue chunk that goes past the bytes that the library reads is a warning") {
    // In a stream, a chunk ends 100 bytes before the end of the one block
    // that the stream reads after its samples, so the cue chunk goes past it.
    std::string streamed_bytes =
        rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(2000, 0.25));
    streamed_bytes += chunk("JUNK", std::string(32768 - 8 - 100, 'x'));
    std::vector<CuePoint> points;
    for (std::uint32_t id = 1; id <= 20; ++id) {
        points.push_back(CuePoint{.id = id, .position = id * 10, .name = "", .length = 0});
    }
    streamed_bytes += marker_chunks(points);
    rakit::test::set_riff_size(streamed_bytes);
    MarkerHost streamed(streamed_bytes, "load = 'stream'");
    REQUIRE(streamed.start());
    CHECK(marker_ids(play_steps(streamed, 6)).empty());
    CHECK(streamed.host.diagnostics.text() ==
          "warning line.wav:0:0 the stream has a chunk that goes past the bytes that the library "
          "reads; the markers, names and regions in it and after it are not used\n");
    // In the memory modes, a file that ends in its cue chunk.
    std::string cut = wav_with_markers(2000, {{.id = 1, .position = 10, .name = "a"}});
    cut.resize(cut.find("LIST") - 4);
    rakit::test::set_riff_size(cut);
    MarkerHost memory(cut, "");
    REQUIRE(memory.start());
    CHECK(memory.host.diagnostics.text() ==
          "warning events.toml:2:11 the sound file 'line.wav' has a chunk that goes past the "
          "bytes that the library reads; the markers, names and regions in it and after it "
          "are not used\n");
}

TEST_CASE("a stream with thousands of cue points before its samples uses the first ones") {
    // 6000 cue points (144 KB) fit in the default ring, but are much more
    // than the marker memory holds for each point.
    std::vector<CuePoint> points;
    for (std::uint32_t id = 6000; id >= 1; --id) {
        points.push_back(CuePoint{.id = id, .position = id * 3, .name = "", .length = 0});
    }
    MarkerHost marked(wav_with_markers_first(20000, points), "load = 'stream'");
    REQUIRE(marked.start());
    const std::vector<std::uint32_t> ids = marker_ids(play_steps(marked, 10));
    REQUIRE(ids.size() == RKAU_DEFAULT_MAX_STREAM_MARKERS);
    CHECK(ids.front() == 1);
    CHECK(ids.back() == RKAU_DEFAULT_MAX_STREAM_MARKERS);
    CHECK(marked.host.diagnostics.text() ==
          "warning line.wav:0:0 the stream has more markers than max_stream_markers; the later "
          "ones are not used\n");
}

TEST_CASE("chunks after the stream samples that hide marker chunks from its read are a warning") {
    const std::string warning =
        "warning line.wav:0:0 the stream has a chunk that goes past the bytes that the library "
        "reads; the markers, names and regions in it and after it are not used\n";
    const std::string samples =
        rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(2000, 0.25));
    const std::string markers = marker_chunks({{.id = 1, .position = 10, .name = "a"}});
    // A large chunk before the marker chunks: the read of one block ends in
    // it, and the file has more chunks after it.
    std::string large = samples + chunk("iXML", std::string(40000, 'x')) + markers;
    rakit::test::set_riff_size(large);
    // A chunk that ends 4 bytes before the end of the block: the next chunk
    // header does not fit in it.
    std::string split = samples + chunk("JUNK", std::string(32768 - 4 - 8, 'x')) + markers;
    rakit::test::set_riff_size(split);
    for (const std::string* bytes : {&large, &split}) {
        MarkerHost streamed(*bytes, "load = 'stream'");
        REQUIRE(streamed.start());
        CHECK(marker_ids(play_steps(streamed, 6)).empty());
        CHECK(streamed.host.diagnostics.text() == warning);
        // The memory modes read the whole file.
        MarkerHost memory(*bytes, "");
        REQUIRE(memory.start());
        const std::vector<std::uint32_t> one{1};
        CHECK(marker_ids(play_steps(memory, 6)) == one);
        CHECK(memory.host.diagnostics.text().empty());
    }
}

TEST_CASE("a large LIST INFO chunk after the stream markers gives no warning") {
    std::string info = "INFO";
    info += chunk("ICMT", std::string(40000, 'x'));
    std::string bytes =
        rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(2000, 0.25));
    // A cue chunk with no adtl list, so that the walk does not end early.
    bytes += cue_only({{.id = 1, .position = 10, .name = ""}});
    bytes += chunk("LIST", info);
    rakit::test::set_riff_size(bytes);
    MarkerHost streamed(bytes, "load = 'stream'");
    REQUIRE(streamed.start());
    const std::vector<std::uint32_t> one{1};
    CHECK(marker_ids(play_steps(streamed, 6)) == one);
    CHECK(streamed.host.diagnostics.text().empty());
}

TEST_CASE("a cut adtl list is a warning, and its markers fire with no names") {
    // The file ends 2 bytes into its LIST "adtl" chunk.
    std::string cut = wav_with_markers(2000, {{.id = 1, .position = 10, .name = "named"}});
    cut.resize(cut.find("LIST") + 8 + 4 + 2);
    rakit::test::set_riff_size(cut);
    MarkerHost memory(cut, "");
    REQUIRE(memory.start());
    const rkau_instance instance = memory.play();
    memory.update();
    memory.render(64);
    const std::vector<Received> unnamed{memory.marker(instance, 1, 10, "")};
    CHECK(memory.update() == unnamed);
    CHECK(memory.host.diagnostics.text() ==
          "warning events.toml:2:11 the sound file 'line.wav' has a chunk that goes past the "
          "bytes that the library reads; the markers, names and regions in it and after it "
          "are not used\n");
}

TEST_CASE(
    "a few bytes after the last chunk give no warning, a chunk that ends at the read end does") {
    // 3 bytes of padding after the last chunk of a file with no markers.
    std::string padded =
        rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(2000, 0.25));
    padded += std::string(3, '\0');
    rakit::test::set_riff_size(padded);
    for (const std::string_view mode : {"stream", "compressed"}) {
        MarkerHost plain(padded, "load = '" + std::string(mode) + "'");
        REQUIRE(plain.start());
        play_steps(plain, 4);
        CHECK(plain.host.diagnostics.text().empty());
    }
    // A chunk that ends at the end of the one block that the stream reads,
    // then the marker chunks.
    std::string bytes =
        rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(2000, 0.25));
    bytes += chunk("JUNK", std::string(32768 - 8, 'x'));
    bytes += marker_chunks({{.id = 1, .position = 10, .name = "a"}});
    rakit::test::set_riff_size(bytes);
    MarkerHost streamed(bytes, "load = 'stream'");
    REQUIRE(streamed.start());
    CHECK(marker_ids(play_steps(streamed, 6)).empty());
    CHECK(streamed.host.diagnostics.text() ==
          "warning line.wav:0:0 the stream has a chunk that goes past the bytes that the library "
          "reads; the markers, names and regions in it and after it are not used\n");
}

TEST_CASE("a file that ends in the list type of a LIST chunk is a warning") {
    // The file ends 0 to 3 bytes into the body of its LIST chunk: it can be
    // the adtl list of the cue points.
    for (const std::size_t body : {0U, 2U}) {
        std::string bytes =
            rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(2000, 0.25));
        bytes += cue_only({{.id = 1, .position = 10, .name = ""}});
        bytes += "LIST";
        append_u32(bytes, 100);
        bytes += std::string("adtl").substr(0, body);
        rakit::test::set_riff_size(bytes);
        MarkerHost memory(bytes, "");
        REQUIRE(memory.start());
        CHECK(memory.host.diagnostics.text() ==
              "warning events.toml:2:11 the sound file 'line.wav' has a chunk that goes past the "
              "bytes that the library reads; the markers, names and regions in it and after it "
              "are not used\n");
    }
}

TEST_CASE("an odd tag or a few bytes at the end of a stream file give no warning") {
    const std::string samples =
        rakit::test::make_wav(rakit::test::WavSpec(), std::vector<double>(2000, 0.25));
    // An odd tag larger than one block, with its padding byte.
    std::string odd = samples + chunk("id3 ", std::string(100001, 'x'));
    rakit::test::set_riff_size(odd);
    // A chunk that ends at the end of the read, then 3 bytes.
    std::string tail = samples + chunk("JUNK", std::string(32768 - 8, 'x')) + std::string(3, '\0');
    rakit::test::set_riff_size(tail);
    for (const std::string* bytes : {&odd, &tail}) {
        MarkerHost streamed(*bytes, "load = 'stream'");
        REQUIRE(streamed.start());
        play_steps(streamed, 4);
        CHECK(streamed.host.diagnostics.text().empty());
    }
}
