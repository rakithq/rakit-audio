// The places of the frames of a looped MP3 stream (docs/adr/0030-mp3-streams.md):
// an MP3 frame does not tell its place in the sound, so the first play of a file
// with a variable bit rate counts them, and the later plays use the result.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

struct StreamReader;

// All plays of a sound share one. Only the game thread uses it, before a voice
// starts.
class StreamPlaces {
  public:
    // The place of an MP3 frame that gives sound.
    struct Place {
        // The MP3 frame, counted from the start of the sound.
        std::uint64_t packet = 0;
        // Its byte in the file, and the byte where a decoder starts for it and
        // for the frames after it.
        std::uint64_t offset = 0;
        std::uint64_t start = 0;
    };

    // The places are for the file with these numbers.
    [[nodiscard]] bool has_file(std::uint64_t file_size, std::uint64_t audio) const noexcept {
        return file_size == file_size_ && audio == audio_;
    }
    // Makes the table ready for another file.
    void use_file(std::uint64_t file_size, std::uint64_t audio) noexcept {
        count_ = 0;
        step_ = 1;
        packets_ = 0;
        complete_ = false;
        file_size_ = file_size;
        audio_ = audio;
    }

    // Adds the next MP3 frame. A frame that the table knows changes nothing. A
    // full table keeps each second place.
    void add(const Place& place) noexcept {
        if (place.packet != packets_) {
            return;
        }
        packets_ = place.packet + 1;
        if (place.packet % step_ != 0) {
            return;
        }
        const std::span<Entry> entries = entries_;
        if (count_ == entries.size()) {
            count_ /= 2;
            step_ *= 2;
            for (std::size_t index = 0; index < count_; ++index) {
                entries[index] = entries[index * 2];
            }
        }
        constexpr std::uint64_t offset_mask = (std::uint64_t{1} << 48U) - 1;
        constexpr std::uint64_t lead_mask = 0xFFFF;
        Entry entry;
        entry.offset = place.offset & offset_mask;
        entry.lead = (place.offset - place.start) & lead_mask;
        entries[count_] = entry;
        ++count_;
    }
    // The file has no more MP3 frames.
    void finish() noexcept { complete_ = true; }

    // The MP3 frames from the start of the sound that the table knows. With
    // complete(), they are all.
    [[nodiscard]] std::uint64_t packets() const noexcept { return packets_; }
    [[nodiscard]] bool complete() const noexcept { return complete_; }
    // The last place at or before the MP3 frame `packet`. The table must have
    // at least one.
    [[nodiscard]] Place before(std::uint64_t packet) const noexcept {
        const auto index =
            static_cast<std::size_t>(std::min<std::uint64_t>(packet / step_, count_ - 1));
        const Entry entry = std::span(entries_)[index];
        const std::uint64_t offset = entry.offset;
        return {.packet = index * step_, .offset = offset, .start = offset - entry.lead};
    }

    // The stream whose play counts the frames now, or null.
    [[nodiscard]] const StreamReader* filler() const noexcept { return filler_; }
    void set_filler(const StreamReader* filler) noexcept { filler_ = filler; }

    // The plays that search in the file now. use_file() must wait until none
    // does.
    [[nodiscard]] bool has_users() const noexcept { return users_ > 0; }
    void add_user() noexcept { ++users_; }
    void remove_user() noexcept { --users_; }

  private:
    struct Entry {
        std::uint64_t offset : 48 = 0;
        std::uint64_t lead : 16 = 0;
    };
    static constexpr std::size_t capacity = 512;

    // The places of the MP3 frames 0, step_, 2 * step_ and so on.
    std::array<Entry, capacity> entries_{};
    std::size_t count_ = 0;
    std::uint64_t step_ = 1;
    std::uint64_t packets_ = 0;
    bool complete_ = false;
    std::uint64_t file_size_ = 0;
    std::uint64_t audio_ = 0;
    const StreamReader* filler_ = nullptr;
    std::uint32_t users_ = 0;
};

} // namespace rakit::audio
