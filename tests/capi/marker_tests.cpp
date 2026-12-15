// Tests of WAV markers and their notifications through the C API.
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::append_u32;
using rakit::test::TestHost;

namespace {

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

// A mono 16-bit WAV file of `frames` frames at `sample_rate` with the
// markers `points` after its samples.
std::string wav_with_markers(std::size_t frames, const std::vector<CuePoint>& points,
                             std::uint32_t sample_rate = 48000) {
    std::string bytes = rakit::test::make_wav(rakit::test::WavSpec{.sample_rate = sample_rate},
                                              std::vector<double>(frames, 0.25));
    bytes += marker_chunks(points);
    const auto size = static_cast<std::uint32_t>(bytes.size() - 8);
    for (std::size_t index = 0; index < 4; ++index) {
        bytes[4 + index] = static_cast<char>((size >> (8U * index)) & 0xFFU);
    }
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
