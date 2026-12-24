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
    // section that plays does nothing, and cancels the one of the last play
    // that waits. `state` is the music in the mixer. Gives the errors of
    // MusicStore::section(), and Error::pool_full when the pools have no room
    // for all of its layers, also not after the end of the music that fades
    // out.
    [[nodiscard]] std::expected<void, Error> play(const MusicStore& store, const MusicState& state,
                                                  std::uint32_t piece_id,
                                                  std::uint32_t section_id) noexcept;
    // The id of the section that waits for its start, or 0. `started` is the
    // group that came last in the output.
    [[nodiscard]] std::uint32_t waiting_section(std::uint32_t started) const noexcept;
    // Stops the music with a fade of `fade_frames` frames.
    void stop(std::uint32_t fade_frames) noexcept;
    // The game stops the buses that are true in `buses`, by bus index: forgets
    // a section on them that did not start.
    void stop_buses(const MusicStore& store, std::span<const bool> buses) noexcept;
    // Takes the new values of the event file with the index `file`, which loaded
    // again. The section that plays gets its fade out, its end and its next
    // section now, and the volumes of its layers in update(). A section that
    // waits for its start opens again.
    void reload(const MusicStore& store, const MusicState& state, std::uint32_t file) noexcept;
    // Follows the music in the mixer, before the update of the instances, and
    // opens the section that comes next. Moves the parameter values of the
    // pieces over `seconds`, and gives the layers their new volumes.
    void update(MusicStore& store, const MusicState& state, double seconds) noexcept;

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
        // It is the `next` section of the one that plays, not a wish of the
        // game.
        bool follows = false;
        // It waits with the values from before a reload: the update opens it
        // again.
        bool is_old = false;
    };

    // Whether `play` is one of `place` that plays or waits for its start.
    [[nodiscard]] bool plays(const Play& play, const Place& place) const noexcept {
        return play.group != 0 && play.place == place && instances_->plays_music(play.group);
    }
    // Takes the section back that waits for its start.
    void cancel_next() noexcept;
    [[nodiscard]] static InstancePool::MusicNeeds
    needs_of(std::span<const MusicLayer> layers) noexcept;
    // Whether the pools have room for the layers of `section` when the music
    // that fades out or waits is gone.
    [[nodiscard]] bool has_room(const MusicStore& store,
                                const MusicSection& section) const noexcept;
    // Takes the state of the music in the mixer, and the section that started.
    void follow(const MusicState& state) noexcept;
    // Gives the mixer the fade out and the end of the section that plays, when
    // they can be new.
    void send_leave(const MusicStore& store) noexcept;
    // Makes the instances of `place`, which wait for their start. With
    // `follows`, they start at the end of the section that plays.
    [[nodiscard]] std::expected<void, Error> open(const MusicStore& store, const Place& place,
                                                  bool follows) noexcept;
    // Opens the section that the game wants, in place of the one that waits.
    // Keeps the wish when that fails.
    [[nodiscard]] std::expected<void, Error> open_wanted(const MusicStore& store) noexcept;
    // Opens the `next` section of the one that plays, early enough for its
    // start.
    void open_following(const MusicStore& store) noexcept;
    // Whether the music leaves `section` for silence after one pass.
    [[nodiscard]] static bool plays_once(const MusicSection& section) noexcept {
        return !section.loop && section.next == 0;
    }
    // Moves the parameter values of the pieces, and changes the layers of each
    // piece that changed.
    void step_layers(MusicStore& store, const MusicState& state, double seconds) const noexcept;
    // Gives the instances of the pieces of the event file with the index `file`
    // the index of their layer after a reload.
    void move_layers(const MusicStore& store, std::uint32_t file) const noexcept;
    // Gives `instance`, a layer of the music, the volumes of its layer in
    // `store`, and the fade out of its section. A layer that the event file does
    // not have any more keeps its volumes.
    void take_layer(const MusicStore& store, Instance& instance) const noexcept;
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
    // No file of the `next` section of the current play can play.
    bool no_following_ = false;
    // The section that the game asked for last, until it opens. The pools can
    // have no room for it yet.
    Place wanted_;
    // The section that played when the game took another one back. That one can
    // start at the same time: then the music goes back.
    Place kept_;
    // The mixer does not have the values of the event file for the end of the
    // section that plays.
    bool leave_changed_ = false;
    std::uint32_t last_group_ = 0;
};

} // namespace rakit::audio
