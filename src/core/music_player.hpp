// Plays the music of a context: one section of one piece at a time
// (docs/adr/0027-interactive-music.md).
#pragma once

#include "core/error.hpp"
#include "core/instance_pool.hpp"
#include "core/music_store.hpp"
#include "core/music_timeline.hpp"
#include "core/source_pool.hpp"

#include <cstdint>
#include <expected>
#include <span>

namespace rakit::audio {

// Opens the sections that the game asks for, and gives them to the mixer, which
// finds the frame of each change. Only the game thread uses it.
class MusicPlayer {
  public:
    MusicPlayer(InstancePool& instances, SourcePool& sources, std::uint32_t sample_rate) noexcept
        : instances_(&instances), sources_(&sources), sample_rate_(sample_rate) {}

    // Plays the section with `section_id` of the piece with `piece_id`, or its
    // start section for 0: when its files are ready, at the frame that its
    // change_at tells. The music before it plays up to then. A play of the
    // section that plays does nothing, and cancels the one that waits. Gives
    // the errors of MusicStore::section(), and Error::pool_full when the pools
    // have no room for all of its layers, also not when the music that fades
    // out has ended.
    [[nodiscard]] std::expected<void, Error> play(const MusicStore& store, std::uint32_t piece_id,
                                                  std::uint32_t section_id) noexcept;
    // Stops the music with a fade of `fade_frames` frames.
    void stop(std::uint32_t fade_frames) noexcept;
    // The game stops the buses that are true in `buses`, by bus index: forgets
    // a section on them that did not start.
    void stop_buses(const MusicStore& store, std::span<const bool> buses) noexcept;
    // Follows the music in the mixer, before the update of the instances. Opens
    // the section that the game wants when it could not open before.
    void update(const MusicStore& store, const MusicState& state) noexcept;

  private:
    // A section, by the ids of its piece and its name, or no section.
    struct Place {
        std::uint32_t piece = 0;
        std::uint32_t section = 0;

        bool operator==(const Place&) const = default;
    };
    // One play of a section.
    struct Play {
        std::uint32_t group = 0;
        Place place;
    };

    // Whether `play` is one of `place` that plays or waits for its start.
    [[nodiscard]] bool plays(const Play& play, const Place& place) const noexcept {
        return play.group != 0 && play.place == place && instances_->plays_music(play.group);
    }
    // Takes the section back that waits for its start.
    void cancel_next() noexcept;
    [[nodiscard]] static InstancePool::MusicNeeds
    needs_of(std::span<const MusicLayer> layers) noexcept;
    // Makes the instances of `wanted_`, which wait for their start.
    [[nodiscard]] std::expected<void, Error> open(const MusicStore& store) noexcept;
    // Makes the instances of the layers of `section`.
    [[nodiscard]] std::expected<void, Error> start_layers(const MusicStore& store,
                                                          const Piece& piece,
                                                          const MusicSection& section,
                                                          const Play& play) noexcept;

    InstancePool* instances_;
    SourcePool* sources_;
    std::uint32_t sample_rate_;
    // The play that the player hears, and the one that waits for its start.
    Play current_;
    Play next_;
    // The section that the game asked for last, until it starts or the player
    // hears it. The pools can have no room for it yet, and a section that the
    // game took back can start at that time.
    Place wanted_;
    // The last group that the game took back.
    std::uint32_t cancelled_group_ = 0;
    std::uint32_t last_group_ = 0;
};

} // namespace rakit::audio
