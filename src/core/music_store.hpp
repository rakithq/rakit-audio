// The pieces of music of the loaded event files
// (docs/adr/0027-interactive-music.md).
#pragma once

#include "core/array.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/loop_points.hpp"
#include "core/music_settings.hpp"
#include "core/name_index.hpp"
#include "core/owned_text.hpp"
#include "core/parameters.hpp"
#include "data/music_reader.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

struct Sound;

// One layer of a section, whose sound file loaded.
struct MusicLayer {
    Sound* sound = nullptr;
    double volume_db = 0.0;
    // The curves: `curve_count` items of the curve list of the store from
    // `first_curve`.
    std::uint32_t first_curve = 0;
    std::uint32_t curve_count = 0;
    // Its index in its section before the last load of the event file, or
    // `no_layer` for a new layer.
    std::uint32_t old_index = no_layer;
};

// One section of a piece of music.
struct MusicSection {
    // The id of its name, which is the same in all pieces.
    std::uint32_t id = 0;
    std::uint32_t bars = 0;
    std::uint32_t beats_per_bar = default_beats_per_bar;
    double bpm = 0.0;
    // How the music goes to the section and leaves it.
    ChangeAt change_at = ChangeAt::bar;
    double fade_in_seconds = 0.0;
    double fade_out_seconds = default_section_fade_seconds;
    // The id of the section that follows after one pass, or 0. With none, the
    // section loops, or the music ends after one pass.
    std::uint32_t next = 0;
    bool loop = true;
    // The layers: `layer_count` items of the layer list of the store from
    // `first_layer`. 0 when no sound file of the section loaded.
    std::uint32_t first_layer = 0;
    std::uint32_t layer_count = 0;

    // The time of one pass.
    [[nodiscard]] double seconds() const noexcept {
        return seconds_of_bars(bars, beats_per_bar, bpm);
    }
    // The loop of its layers in their sounds.
    [[nodiscard]] LoopKey loop_key() const noexcept {
        return {.points = {}, .section_seconds = seconds()};
    }
};

struct Piece {
    OwnedText name;
    // Its event file does not have the piece any more. It keeps its place, so
    // that its id is for the same name when it is back.
    bool removed = false;
    // The load that gave the piece (MusicStore::load_count_).
    std::uint32_t load_number = 0;
    double volume_db = 0.0;
    // The bus name from the event file, empty for the master bus, and where
    // the name is in that file.
    OwnedText bus_name;
    SourcePosition bus_position{};
    // The index of the event file in the files of the event store.
    std::uint32_t file = 0;
    // The index of the bus in the bus graph, which the context sets from the
    // bus name.
    std::uint32_t bus = 0;
    // The parameters: `param_count` items of the parameter list of the store
    // from `first_param`, in file order.
    std::uint32_t first_param = 0;
    std::uint32_t param_count = 0;
    // Their values, which all layers of the piece use. They stay when the
    // piece is removed, for its return.
    InstanceParams values;
    // The layers that play do not have the volumes of now yet: a value or the
    // event file changed.
    bool changed = false;
    // The sections: `section_count` items of the section list of the store
    // from `first_section`, in file order. The first one is the start section.
    std::uint32_t first_section = 0;
    std::uint32_t section_count = 0;
};

// Only the game thread uses it.
class MusicStore {
  public:
    explicit MusicStore(const HostAllocator& allocator) noexcept;
    ~MusicStore();
    MusicStore(const MusicStore&) = delete;
    MusicStore& operator=(const MusicStore&) = delete;
    MusicStore(MusicStore&&) = delete;
    MusicStore& operator=(MusicStore&&) = delete;

    // The music of an event file that loads, so that the store changes only
    // when all of it loaded. The lists have room for the items of the store
    // too: put() makes them the lists of the store.
    struct Fresh {
        explicit Fresh(const MusicStore& store) noexcept
            : pieces(store.allocator_, RKAU_MEMORY_TAG_TEMPORARY),
              sections(store.allocator_, RKAU_MEMORY_TAG_EVENT),
              layers(store.allocator_, RKAU_MEMORY_TAG_EVENT),
              params(store.allocator_, RKAU_MEMORY_TAG_EVENT),
              curves(store.allocator_, RKAU_MEMORY_TAG_EVENT),
              points(store.allocator_, RKAU_MEMORY_TAG_EVENT),
              old_section_names(store.section_names_.size()) {}

        Array<Piece> pieces;
        Array<MusicSection> sections;
        Array<MusicLayer> layers;
        Array<EventParam> params;
        Array<EventCurve> curves;
        Array<CurvePoint> points;
        // The section names of the store before the load.
        std::size_t old_section_names;
    };

    // True when another file than the one with the index `file` has the piece
    // `name`.
    [[nodiscard]] bool has_other_file(std::string_view name, std::uint32_t file) const noexcept;

    // Makes the pieces and the sections of `definitions`, the music of the
    // file with the index `file`, in `fresh`, in the order of the definitions.
    // The caller adds the parameters of each piece, and the layers of each
    // section with their curves. After it, call put() or
    // undo(), also when it fails.
    [[nodiscard]] std::expected<void, Error>
    make(std::uint32_t file, const data::MusicDefinitions& definitions, Fresh& fresh) noexcept;
    // Puts the music of `fresh` in the store, in place of the music of the
    // file with the index `file`. A parameter value that the game set stays,
    // inside the new range. It cannot fail.
    void put(std::uint32_t file, Fresh& fresh) noexcept;
    void undo(Fresh& fresh) noexcept;

    // The id of the piece with `name`: its index plus 1, so that 0 is never an
    // id. Gives Error::not_found for a name that no event file has (any more).
    [[nodiscard]] std::expected<std::uint32_t, Error> find(std::string_view name) const noexcept;
    // The id of the section `name` of the piece with `piece_id`. Gives
    // Error::not_found when the piece has no such section, and
    // Error::invalid_argument for a piece id that find() never gave.
    [[nodiscard]] std::expected<std::uint32_t, Error>
    find_section(std::uint32_t piece_id, std::string_view name) const noexcept;

    // The piece with `piece_id`, also when it is removed, or
    // Error::invalid_argument for an id that find() never gave.
    [[nodiscard]] std::expected<const Piece*, Error> piece(std::uint32_t piece_id) const noexcept;
    // The piece with `piece_id`, an id that find() gave.
    [[nodiscard]] const Piece& found_piece(std::uint32_t piece_id) const noexcept {
        return pieces_[piece_id - 1];
    }
    [[nodiscard]] Piece& found_piece(std::uint32_t piece_id) noexcept {
        return pieces_[piece_id - 1];
    }
    // The section of `piece` with `section_id`, or its start section for 0.
    // Gives Error::not_found when the piece does not have it, and
    // Error::invalid_argument for an id that find_section() never gave.
    [[nodiscard]] std::expected<const MusicSection*, Error>
    section(const Piece& piece, std::uint32_t section_id) const noexcept;

    // All pieces, in load order.
    [[nodiscard]] std::span<Piece> pieces() noexcept { return pieces_.span(); }
    [[nodiscard]] std::span<const Piece> pieces() const noexcept { return pieces_.span(); }
    [[nodiscard]] std::span<const MusicSection> sections(const Piece& piece) const noexcept {
        return sections_.span().subspan(piece.first_section, piece.section_count);
    }
    [[nodiscard]] std::span<const MusicLayer> layers(const MusicSection& section) const noexcept {
        return layers_.span().subspan(section.first_layer, section.layer_count);
    }
    [[nodiscard]] std::span<const EventParam> params(const Piece& piece) const noexcept {
        return params_.span().subspan(piece.first_param, piece.param_count);
    }
    // What the curves of `layer`, a layer of `piece`, give for the parameter
    // values of now.
    [[nodiscard]] CurveValues curve_values(const Piece& piece,
                                           const MusicLayer& layer) const noexcept;
    // Sets the target of the parameter with the index `param` of `piece`. The
    // value moves to it over its smoothing time while the player hears the piece,
    // and else it is there at the next update.
    static void set_value(Piece& piece, std::uint32_t param, double value) noexcept;

    // The layers of all pieces.
    [[nodiscard]] std::span<MusicLayer> layers() noexcept { return layers_.span(); }

  private:
    [[nodiscard]] std::expected<void, Error> reserve_for(const data::MusicDefinitions& definitions,
                                                         Fresh& fresh) noexcept;
    [[nodiscard]] std::expected<Piece, Error>
    make_piece(std::uint32_t file, const data::PieceDefinition& definition) const noexcept;
    // The id of the section name `name`, which is added when it is new.
    [[nodiscard]] std::expected<std::uint32_t, Error>
    add_section_name(std::string_view name) noexcept;
    void release_texts(Piece& piece) const noexcept;
    // Gives `piece`, whose parameters are in `params`, its values after a load.
    // `old` are the values before it.
    static void make_values(Piece& piece, std::span<const EventParam> params,
                            const InstanceParams& old) noexcept;
    // Tells the layers of `piece`, a piece of `fresh`, their index in
    // `old_piece`, the piece with the same name in the store.
    void find_old_sections(const Piece& old_piece, const Piece& piece, Fresh& fresh) const noexcept;

    struct PieceName {
        const Array<Piece>* pieces;
        std::string_view operator()(std::uint32_t position) const noexcept {
            return (*pieces)[position].name.view();
        }
    };
    struct SectionName {
        const Array<OwnedText>* names;
        std::string_view operator()(std::uint32_t position) const noexcept {
            return (*names)[position].view();
        }
    };

    HostAllocator allocator_;
    // A piece never leaves the list, so that its id stays (Piece::removed).
    Array<Piece> pieces_;
    Array<MusicSection> sections_;
    Array<MusicLayer> layers_;
    Array<EventParam> params_;
    Array<EventCurve> curves_;
    Array<CurvePoint> points_;
    // The names of the sections of all pieces so far. One name has one id, so
    // that the id stays over the reloads.
    Array<OwnedText> section_names_;
    NameIndex<PieceName> piece_index_;
    NameIndex<SectionName> section_index_;
    // Counts the loads, for Piece::load_number.
    std::uint32_t load_count_ = 0;
};

} // namespace rakit::audio
