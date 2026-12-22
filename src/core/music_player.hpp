// Plays the music of a context: one section of one piece at a time
// (docs/adr/0027-interactive-music.md).
#pragma once

#include "core/error.hpp"
#include "core/instance_pool.hpp"
#include "core/music_store.hpp"
#include "core/source_pool.hpp"

#include <cstdint>
#include <expected>

namespace rakit::audio {

// Only the game thread uses it.
class MusicPlayer {
  public:
    // `fade_out_frames` is the fade out of the music for a section that
    // follows it.
    MusicPlayer(InstancePool& instances, SourcePool& sources,
                std::uint32_t fade_out_frames) noexcept
        : instances_(&instances), sources_(&sources), fade_out_frames_(fade_out_frames) {}

    // Starts the section with `section_id` of the piece with `piece_id`, or its
    // start section for 0, when its files are ready. The music before it plays
    // up to then. A play of the section that plays does nothing, and cancels
    // the one that waits. Gives the errors of MusicStore::section(), and
    // Error::pool_full when the pools have no room for all of its layers.
    [[nodiscard]] std::expected<void, Error> play(const MusicStore& store, std::uint32_t piece_id,
                                                  std::uint32_t section_id) noexcept;
    // Stops the music with a fade of `fade_frames` frames.
    void stop(std::uint32_t fade_frames) noexcept;

  private:
    // One play of a section.
    struct Play {
        std::uint32_t group = 0;
        std::uint32_t piece = 0;
        std::uint32_t section = 0;

        [[nodiscard]] bool is(std::uint32_t piece_id, std::uint32_t section_id) const noexcept {
            return group != 0 && piece == piece_id && section == section_id;
        }
    };

    // Makes the play that waited the one that plays, when it started.
    void take_started() noexcept;
    // Makes the instances of the layers of `section`.
    [[nodiscard]] std::expected<void, Error> start_layers(const MusicStore& store,
                                                          const Piece& piece,
                                                          const MusicSection& section,
                                                          const Play& play) noexcept;

    InstancePool* instances_;
    SourcePool* sources_;
    std::uint32_t fade_out_frames_;
    // The play that the player hears, and the one that waits for its files.
    Play current_;
    Play next_;
    std::uint32_t last_group_ = 0;
};

} // namespace rakit::audio
