// The helpers of the tests of files that play by their path: a context with no
// event file, and the notifications that it gave.
#pragma once

#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace rakit::test {

// A description with only the path. `path` must stay valid.
inline rkau_file_play_desc file_desc(std::string_view path) {
    rkau_file_play_desc desc{};
    desc.struct_size = sizeof(desc);
    desc.path = path.data();
    desc.path_length = path.size();
    return desc;
}
inline rkau_file_play_desc file_desc(std::string_view path, rkau_load_mode mode) {
    rkau_file_play_desc desc = file_desc(path);
    desc.load_mode = mode;
    return desc;
}

// All load modes.
constexpr std::array<rkau_load_mode, 3> load_modes = {
    RKAU_LOAD_MODE_STREAM,
    RKAU_LOAD_MODE_COMPRESSED,
    RKAU_LOAD_MODE_DECODED,
};

// A context in stereo at 48 kHz, whose host has files for both interfaces.
// A context whose streams read small blocks, so that the ring has only a part
// of a long file.
inline void smallest_blocks(rkau_context_desc& desc) {
    desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    desc.stream_blocks_ahead = RKAU_MIN_STREAM_BLOCKS_AHEAD;
}

class FileContext {
  public:
    struct Notified {
        rkau_notification_type type = RKAU_NOTIFICATION_ENDED;
        rkau_instance instance = 0;
        rkau_event_id event = 0;
        std::string marker;
    };

    // `prepare(desc)` can change the description of the context.
    explicit FileContext(const std::function<void(rkau_context_desc&)>& prepare = {}) {
        rkau_context_desc desc = host.context_desc();
        desc.notifications = rkau_notification_callback{.user_data = this, .notify = &notify};
        if (prepare) {
            prepare(desc);
        }
        rkau_context_create(&desc, &context);
        CHECK(context != nullptr);
    }
    ~FileContext() {
        finish_reads();
        rkau_context_destroy(context);
        CHECK(host.allocator.live_allocations() == 0);
        CHECK(host.files.live_files() == 0);
        CHECK(host.streams.open_streams() == 0);
        CHECK(host.allocator.errors() + host.files.errors() + host.streams.errors() == 0);
    }
    FileContext(const FileContext&) = delete;
    FileContext& operator=(const FileContext&) = delete;
    FileContext(FileContext&&) = delete;
    FileContext& operator=(FileContext&&) = delete;

    [[nodiscard]] rkau_context* get() const noexcept { return context; }

    void add(const std::string& path, const std::string& bytes) {
        host.files.add(path, bytes);
        host.streams.add(path, bytes);
    }

    // The handle of a play that must succeed.
    rkau_instance play(const rkau_file_play_desc& desc) const {
        rkau_instance instance = 0;
        CHECK(rkau_file_play(context, &desc, &instance) == RKAU_OK);
        CHECK(instance != 0);
        return instance;
    }
    // The result of a play that must fail, and gives the handle 0.
    [[nodiscard]] rkau_result fail(const rkau_file_play_desc& desc) const {
        rkau_instance instance = 99;
        const rkau_result result = rkau_file_play(context, &desc, &instance);
        CHECK(result != RKAU_OK);
        CHECK(instance == 0);
        return result;
    }

    // One update, after the reads of the last one are done.
    void update(float seconds = 0.0F) {
        if (host.streams.pending_reads() > 0) {
            host.streams.complete_reads();
        }
        CHECK(rkau_context_update(context, seconds) == RKAU_OK);
    }
    // The updates that a stream needs for its first reads.
    void settle() {
        constexpr int updates = 64;
        for (int count = 0; count < updates; ++count) {
            update();
        }
    }

    // Renders `frames` stereo frames, with an update after each block.
    [[nodiscard]] std::vector<float> render(std::size_t frames) {
        constexpr std::size_t block = 256;
        std::vector<float> samples(frames * 2, 99.0F);
        for (std::size_t first = 0; first < frames; first += block) {
            rkau_context_render(context, samples.data() + (first * 2),
                                static_cast<std::uint32_t>(std::min(block, frames - first)));
            update();
        }
        return samples;
    }
    // Renders with no update, and gives the left channel.
    [[nodiscard]] std::vector<float> render_left(std::size_t frames) const {
        std::vector<float> samples(frames * 2, 99.0F);
        rkau_context_render(context, samples.data(), static_cast<std::uint32_t>(frames));
        std::vector<float> left;
        left.reserve(frames);
        for (std::size_t frame = 0; frame < frames; ++frame) {
            left.push_back(samples[frame * 2]);
        }
        return left;
    }

    [[nodiscard]] rkau_instance_state state(rkau_instance instance) const {
        rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
        CHECK(rkau_instance_get_state(context, instance, &state) == RKAU_OK);
        return state;
    }
    [[nodiscard]] double position(rkau_instance instance) const {
        double seconds = -1.0;
        CHECK(rkau_instance_get_play_position(context, instance, &seconds) == RKAU_OK);
        return seconds;
    }
    struct Length {
        double seconds = -1.0;
        rkau_length_kind kind = 99;
        [[nodiscard]] bool operator==(const Length&) const = default;
    };
    [[nodiscard]] Length length(rkau_instance instance) const {
        Length length;
        CHECK(rkau_instance_get_length(context, instance, &length.seconds, &length.kind) ==
              RKAU_OK);
        return length;
    }
    // The instances whose "ended" notification came.
    [[nodiscard]] std::vector<rkau_instance> ended() const {
        std::vector<rkau_instance> instances;
        for (const Notified& item : notified) {
            if (item.type == RKAU_NOTIFICATION_ENDED) {
                CHECK(item.event == 0);
                instances.push_back(item.instance);
            }
        }
        return instances;
    }
    [[nodiscard]] rkau_bus_id bus(std::string_view name) const {
        rkau_bus_id found = 0;
        CHECK(rkau_bus_find(context, name.data(), name.size(), &found) == RKAU_OK);
        return found;
    }

    // Completes all reads, also the ones that a completed read brings.
    void finish_reads() {
        host.streams.set_mode(MemoryStreams::Mode::synchronous);
        host.streams.hold(false);
        while (host.streams.pending_reads() > 0) {
            host.streams.complete_reads();
        }
    }

    TestHost host;
    rkau_context* context = nullptr;
    std::vector<Notified> notified;
    // Runs in each notification.
    std::function<void(const Notified&)> on_notify;

  private:
    static void notify(void* user_data, const rkau_notification* notification) noexcept {
        auto& self = *static_cast<FileContext*>(user_data);
        self.notified.push_back(Notified{
            .type = notification->type,
            .instance = notification->instance,
            .event = notification->event,
            .marker = std::string(notification->marker_name, notification->marker_name_length),
        });
        if (self.on_notify) {
            self.on_notify(Notified(self.notified.back()));
        }
    }
};

// The length of a file in memory, which is always exact.
inline FileContext::Length length_in_memory(const std::string& bytes) {
    FileContext files;
    files.add("sound", bytes);
    return files.length(files.play(file_desc("sound", RKAU_LOAD_MODE_COMPRESSED)));
}

} // namespace rakit::test
