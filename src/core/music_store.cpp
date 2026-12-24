#include "core/music_store.hpp"

#include "core/array.hpp"
#include "core/curves.hpp"
#include "core/error.hpp"
#include "core/event_store.hpp"
#include "core/host_allocator.hpp"
#include "core/music_settings.hpp"
#include "core/owned_text.hpp"
#include "core/param_values.hpp"
#include "core/parameters.hpp"
#include "data/music_reader.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

MusicStore::MusicStore(const HostAllocator& allocator) noexcept
    : allocator_(allocator), pieces_(allocator, RKAU_MEMORY_TAG_EVENT),
      sections_(allocator, RKAU_MEMORY_TAG_EVENT), layers_(allocator, RKAU_MEMORY_TAG_EVENT),
      params_(allocator, RKAU_MEMORY_TAG_EVENT), curves_(allocator, RKAU_MEMORY_TAG_EVENT),
      points_(allocator, RKAU_MEMORY_TAG_EVENT), section_names_(allocator, RKAU_MEMORY_TAG_EVENT),
      piece_index_(allocator, RKAU_MEMORY_TAG_EVENT, PieceName{.pieces = &pieces_}),
      section_index_(allocator, RKAU_MEMORY_TAG_EVENT, SectionName{.names = &section_names_}) {}

MusicStore::~MusicStore() {
    for (Piece& piece : pieces_.span()) {
        release_texts(piece);
    }
    for (OwnedText& name : section_names_.span()) {
        name.release(allocator_);
    }
}

void MusicStore::release_texts(Piece& piece) const noexcept {
    piece.name.release(allocator_);
    piece.bus_name.release(allocator_);
}

bool MusicStore::has_other_file(std::string_view name, std::uint32_t file) const noexcept {
    const std::uint32_t found = piece_index_.find(name);
    return found != decltype(piece_index_)::not_found && !pieces_[found].removed &&
           pieces_[found].file != file;
}

std::expected<void, Error> MusicStore::reserve_for(const data::MusicDefinitions& definitions,
                                                   Fresh& fresh) noexcept {
    std::expected<void, Error> result;
    const auto check = [&](const std::expected<void, Error>& reserved) noexcept {
        if (result) {
            result = reserved;
        }
    };
    const std::size_t piece_count = definitions.pieces.size();
    const std::size_t section_count = definitions.sections.size();
    check(fresh.pieces.reserve(piece_count));
    check(fresh.sections.reserve(sections_.size() + section_count));
    check(fresh.layers.reserve(layers_.size() + definitions.layers.size()));
    check(fresh.params.reserve(params_.size() + definitions.params.size()));
    check(fresh.curves.reserve(curves_.size() + definitions.curves.size()));
    check(fresh.points.reserve(points_.size() + definitions.points.size()));
    check(pieces_.reserve_more(piece_count));
    check(piece_index_.reserve(pieces_.size() + piece_count, pieces_.size()));
    check(section_names_.reserve_more(section_count));
    check(section_index_.reserve(section_names_.size() + section_count, section_names_.size()));
    return result;
}

std::expected<void, Error> MusicStore::make(std::uint32_t file,
                                            const data::MusicDefinitions& definitions,
                                            Fresh& fresh) noexcept {
    ++load_count_;
    if (const std::expected<void, Error> reserved = reserve_for(definitions, fresh); !reserved) {
        return reserved;
    }
    for (const data::PieceDefinition& definition : definitions.pieces.span()) {
        std::expected<Piece, Error> piece = make_piece(file, definition);
        if (!piece) {
            return std::unexpected(piece.error());
        }
        piece->first_section = static_cast<std::uint32_t>(fresh.sections.size());
        fresh.pieces.push_back_within_capacity(*piece);
        for (const data::SectionDefinition& section : definitions.sections.span().subspan(
                 definition.first_section, definition.section_count)) {
            const std::expected<std::uint32_t, Error> section_id = add_section_name(section.name);
            if (!section_id) {
                return std::unexpected(section_id.error());
            }
            // The name of a section of the same piece: the index has room.
            const std::expected<std::uint32_t, Error> next =
                section.next.empty() ? 0 : add_section_name(section.next);
            if (!next) {
                return std::unexpected(next.error());
            }
            fresh.sections.push_back_within_capacity(MusicSection{
                .id = *section_id,
                .bars = section.bars,
                .beats_per_bar = section.beats_per_bar,
                .bpm = section.bpm,
                .change_at = section.change_at,
                .fade_in_seconds = section.fade_in_seconds,
                .fade_out_seconds = section.fade_out_seconds,
                .next = *next,
                .loop = section.loop,
                .first_layer = 0,
                .layer_count = 0,
            });
        }
    }
    return {};
}

std::expected<Piece, Error>
MusicStore::make_piece(std::uint32_t file, const data::PieceDefinition& definition) const noexcept {
    std::expected<OwnedText, Error> name = OwnedText::copy(allocator_, definition.name);
    if (!name) {
        return std::unexpected(name.error());
    }
    const std::expected<OwnedText, Error> bus_name = OwnedText::copy(allocator_, definition.bus);
    if (!bus_name) {
        name->release(allocator_);
        return std::unexpected(bus_name.error());
    }
    return Piece{
        .name = *name,
        .removed = false,
        .load_number = load_count_,
        .volume_db = definition.volume_db,
        .bus_name = *bus_name,
        .bus_position = definition.bus_position,
        .file = file,
        .bus = 0,
        .first_param = 0,
        .param_count = 0,
        .values = InstanceParams(),
        .changed = false,
        .first_section = 0,
        .section_count = definition.section_count,
    };
}

std::expected<std::uint32_t, Error> MusicStore::add_section_name(std::string_view name) noexcept {
    if (const std::uint32_t found = section_index_.find(name);
        found != decltype(section_index_)::not_found) {
        return found + 1;
    }
    const std::expected<OwnedText, Error> text = OwnedText::copy(allocator_, name);
    if (!text) {
        return std::unexpected(text.error());
    }
    const auto index = static_cast<std::uint32_t>(section_names_.size());
    section_names_.push_back_within_capacity(*text);
    section_index_.insert(index);
    return index + 1;
}

void MusicStore::make_values(Piece& piece, std::span<const EventParam> params,
                             const InstanceParams& old) noexcept {
    piece.values = InstanceParams();
    for (const EventParam& param : params.subspan(piece.first_param, piece.param_count)) {
        // The value moves on from where it was.
        std::span(piece.values.values)[piece.values.count++] =
            reloaded_param(param, std::span(old.values).first(old.count), true);
    }
    piece.changed = true;
}

namespace {

bool has_same_file(const MusicLayer& layer, const MusicLayer& other) noexcept {
    return layer.sound->path() == other.sound->path();
}

std::ptrdiff_t count_same_file(std::span<const MusicLayer> layers,
                               const MusicLayer& layer) noexcept {
    return std::ranges::count_if(
        layers, [&](const MusicLayer& item) noexcept { return has_same_file(layer, item); });
}

// Finds the layers of a section from before a load, `old_layers`, in its new
// list `layers`: first by their sound file, and then a layer whose file changed
// by its place in the list.
void find_old_layers(std::span<const MusicLayer> old_layers,
                     std::span<MusicLayer> layers) noexcept {
    const auto is_free = [&](std::size_t old_index) noexcept {
        return old_index < old_layers.size() &&
               std::ranges::none_of(
                   layers,
                   [&](const MusicLayer& layer) noexcept { return layer.old_index == old_index; });
    };
    // With more or fewer layers of one file than before, the ones at the same
    // place did not change.
    for (std::size_t index = 0; index < layers.size(); ++index) {
        MusicLayer& layer = layers[index];
        if (is_free(index) && has_same_file(old_layers[index], layer) &&
            count_same_file(old_layers, layer) != count_same_file(layers, layer)) {
            layer.old_index = static_cast<std::uint32_t>(index);
        }
    }
    // The other ones have the same order as before.
    for (MusicLayer& layer : layers) {
        for (std::size_t index = 0; index < old_layers.size() && layer.old_index == no_layer;
             ++index) {
            if (is_free(index) && has_same_file(old_layers[index], layer)) {
                layer.old_index = static_cast<std::uint32_t>(index);
            }
        }
    }
    for (std::size_t index = 0; index < layers.size(); ++index) {
        if (layers[index].old_index == no_layer && is_free(index)) {
            layers[index].old_index = static_cast<std::uint32_t>(index);
        }
    }
}

} // namespace

void MusicStore::find_old_sections(const Piece& old_piece, const Piece& piece,
                                   Fresh& fresh) const noexcept {
    const std::span<const MusicSection> old_sections = sections(old_piece);
    for (const MusicSection& section :
         fresh.sections.span().subspan(piece.first_section, piece.section_count)) {
        const std::span<MusicLayer> new_layers =
            fresh.layers.span().subspan(section.first_layer, section.layer_count);
        const auto old_section = std::ranges::find(old_sections, section.id, &MusicSection::id);
        if (old_section != old_sections.end()) {
            find_old_layers(layers(*old_section), new_layers);
        }
    }
}

void MusicStore::put(std::uint32_t file, Fresh& fresh) noexcept {
    for (Piece& piece : fresh.pieces.span()) {
        if (const std::uint32_t found = piece_index_.find(piece.name.view());
            found != decltype(piece_index_)::not_found) {
            make_values(piece, fresh.params.span(), pieces_[found].values);
            find_old_sections(pieces_[found], piece, fresh);
            release_texts(pieces_[found]);
            pieces_[found] = piece;
        } else {
            make_values(piece, fresh.params.span(), InstanceParams());
            pieces_.push_back_within_capacity(piece);
            piece_index_.insert(static_cast<std::uint32_t>(pieces_.size() - 1));
        }
    }
    for (Piece& piece : pieces_.span()) {
        if (piece.load_number == load_count_) {
            continue;
        }
        if (piece.file == file) {
            piece.removed = true;
            piece.section_count = 0;
            piece.param_count = 0;
        }
        copy_items(params_, piece.first_param, piece.param_count, fresh.params);
        const std::span<const MusicSection> old = sections(piece);
        piece.first_section = static_cast<std::uint32_t>(fresh.sections.size());
        for (MusicSection section : old) {
            const std::span<const MusicLayer> old_layers = layers(section);
            section.first_layer = static_cast<std::uint32_t>(fresh.layers.size());
            for (MusicLayer layer : old_layers) {
                copy_curves(curves_, points_, layer.first_curve, layer.curve_count, fresh.curves,
                            fresh.points);
                fresh.layers.push_back_within_capacity(layer);
            }
            fresh.sections.push_back_within_capacity(section);
        }
    }
    sections_.swap(fresh.sections);
    layers_.swap(fresh.layers);
    params_.swap(fresh.params);
    curves_.swap(fresh.curves);
    points_.swap(fresh.points);
}

CurveValues MusicStore::curve_values(const Piece& piece, const MusicLayer& layer) const noexcept {
    return evaluate_curves(
        curves_.span().subspan(layer.first_curve, layer.curve_count),
        [this](const EventCurve& curve) noexcept {
            return points_.span().subspan(curve.first_point, curve.point_count);
        },
        piece.values);
}

void MusicStore::set_value(Piece& piece, std::uint32_t param, double value) noexcept {
    ParamState& state = std::span(piece.values.values)[param];
    state.target = value;
    state.set = true;
}

void MusicStore::undo(Fresh& fresh) noexcept {
    for (Piece& piece : fresh.pieces.span()) {
        release_texts(piece);
    }
    if (section_names_.size() > fresh.old_section_names) {
        for (OwnedText& name : section_names_.span().subspan(fresh.old_section_names)) {
            name.release(allocator_);
        }
        section_names_.truncate(fresh.old_section_names);
        section_index_.keep_first(fresh.old_section_names);
    }
}

std::expected<std::uint32_t, Error> MusicStore::find(std::string_view name) const noexcept {
    const std::uint32_t found = piece_index_.find(name);
    if (found == decltype(piece_index_)::not_found || pieces_[found].removed) {
        return std::unexpected(Error::not_found);
    }
    return found + 1;
}

std::expected<std::uint32_t, Error> MusicStore::find_section(std::uint32_t piece_id,
                                                             std::string_view name) const noexcept {
    const std::expected<const Piece*, Error> found = piece(piece_id);
    if (!found) {
        return std::unexpected(found.error());
    }
    const std::uint32_t index = section_index_.find(name);
    if (index == decltype(section_index_)::not_found) {
        return std::unexpected(Error::not_found);
    }
    return section(**found, index + 1).transform([](const MusicSection* section) noexcept {
        return section->id;
    });
}

std::expected<const Piece*, Error> MusicStore::piece(std::uint32_t piece_id) const noexcept {
    if (piece_id == 0 || piece_id > pieces_.size()) {
        return std::unexpected(Error::invalid_argument);
    }
    return &pieces_[piece_id - 1];
}

std::expected<const MusicSection*, Error>
MusicStore::section(const Piece& piece, std::uint32_t section_id) const noexcept {
    if (section_id > section_names_.size()) {
        return std::unexpected(Error::invalid_argument);
    }
    const std::span<const MusicSection> found = sections(piece);
    const auto place =
        section_id == 0 ? found.begin() : std::ranges::find(found, section_id, &MusicSection::id);
    if (place == found.end()) {
        return std::unexpected(Error::not_found);
    }
    return &*place;
}

} // namespace rakit::audio
