#include "core/music_player.hpp"

#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/event_store.hpp"
#include "core/instance_pool.hpp"
#include "core/loop_points.hpp"
#include "core/music_settings.hpp"
#include "core/music_store.hpp"
#include "core/music_timeline.hpp"
#include "core/name_index.hpp"
#include "core/param_values.hpp"
#include "core/parameters.hpp"
#include "core/source_pool.hpp"
#include "core/voice_source.hpp"

#include <algorithm>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <utility>

namespace rakit::audio {

std::expected<void, Error> MusicPlayer::play(const MusicStore& store, const MusicState& state,
                                             std::uint32_t piece_id,
                                             std::uint32_t section_id) noexcept {
    const std::expected<const Piece*, Error> piece = store.piece(piece_id);
    if (!piece) {
        return std::unexpected(piece.error());
    }
    const std::expected<const MusicSection*, Error> section = store.section(**piece, section_id);
    if (!section) {
        return std::unexpected(section.error());
    }
    // A section can have started since the last update.
    follow(state);
    const Place place{.piece = piece_id, .section = (*section)->id};
    if (plays(current_, place) && (next_.group == 0 || next_.follows)) {
        wanted_ = Place();
        return {};
    }
    if (plays(next_, place)) {
        // It can be the one that would start at the end.
        next_.follows = false;
        instances_->set_music_start(next_.group, (*section)->change_at);
        wanted_ = Place();
        return {};
    }
    wanted_ = place;
    if (next_.group != 0) {
        // The update takes it back, when no other call comes before: a game
        // that makes two calls in each frame would never get its files.
        if (plays(current_, place) || has_room(store, **section)) {
            return {};
        }
        if (!next_.follows) {
            cancel_next();
        }
        wanted_ = Place();
        return std::unexpected(Error::pool_full);
    }
    const std::expected<void, Error> opened = open_wanted(store);
    if (opened || (opened.error() == Error::pool_full && has_room(store, **section))) {
        return {};
    }
    wanted_ = Place();
    return opened;
}

bool MusicPlayer::has_room(const MusicStore& store, const MusicSection& section) const noexcept {
    return instances_->has_room_for_music(needs_of(store.layers(section)), true);
}

std::uint32_t MusicPlayer::waiting_section(std::uint32_t started) const noexcept {
    // The mixer started the section at the end of a render call: the output does
    // not have it yet.
    if (current_.group > started && plays(current_, current_.place)) {
        return current_.place.section;
    }
    if (wanted_ != Place()) {
        // The game took the section that waits back, or wants another one.
        return plays(current_, wanted_) ? 0 : wanted_.section;
    }
    return next_.group != started && plays(next_, next_.place) ? next_.place.section : 0;
}

void MusicPlayer::cancel_next() noexcept {
    if (next_.group != 0) {
        instances_->cancel_music(std::exchange(next_, Play()).group);
        kept_ = instances_->plays_music(current_.group) ? current_.place : Place();
    }
}

void MusicPlayer::stop(std::uint32_t fade_frames) noexcept {
    cancel_next();
    wanted_ = Place();
    kept_ = Place();
    instances_->stop_music(0, fade_frames);
}

void MusicPlayer::stop_buses(const MusicStore& store, std::span<const bool> buses) noexcept {
    const auto is_stopped = [&](const Place& place) noexcept {
        return place != Place() && buses[store.found_piece(place.piece).bus];
    };
    if (is_stopped(wanted_)) {
        // The call for it replaced the section that waits.
        if (!next_.follows) {
            cancel_next();
        }
        wanted_ = Place();
    }
    if (is_stopped(kept_)) {
        kept_ = Place();
    }
}

void MusicPlayer::reload(const MusicStore& store, const MusicState& state,
                         std::uint32_t file) noexcept {
    // The section that waits can have started since the last update.
    follow(state);
    move_layers(store, file);
    const auto is_changed = [&](const Place& place) noexcept {
        return place != Place() && store.found_piece(place.piece).file == file;
    };
    if (is_changed(current_.place)) {
        no_following_ = false;
        leave_changed_ = true;
    }
    if (!is_changed(next_.place)) {
        return;
    }
    if (!next_.follows) {
        next_.is_old = true;
        return;
    }
    // The section can have another `next` now.
    const Place following = next_.place;
    cancel_next();
    const std::expected<const MusicSection*, Error> section =
        store.section(store.found_piece(following.piece), current_.place.section);
    if (section && (*section)->next == following.section) {
        // When the mixer started it already, the music does not go back.
        kept_ = Place();
    }
}

void MusicPlayer::move_layers(const MusicStore& store, std::uint32_t file) const noexcept {
    // Gives `move` each instance of a section that the file has, and the layers
    // of the section. The instances of a section that is gone wait for its
    // return.
    const auto move_all = [&](const auto& move) noexcept {
        instances_->change_instances([&](Instance& instance) noexcept {
            MusicPlace& place = instance.start.music;
            if (place.piece == 0 || store.found_piece(place.piece).file != file) {
                return;
            }
            if (const std::expected<const MusicSection*, Error> section =
                    store.section(store.found_piece(place.piece), place.section);
                section) {
                const std::span<const MusicLayer> layers = store.layers(**section);
                const auto layer = move(place, layers);
                place.layer = layer == layers.end()
                                  ? no_layer
                                  : static_cast<std::uint32_t>(layer - layers.begin());
            }
        });
    };
    move_all([](const MusicPlace& place, std::span<const MusicLayer> layers) noexcept {
        return place.layer == no_layer
                   ? layers.end()
                   : std::ranges::find(layers, place.layer, &MusicLayer::old_index);
    });
    // A layer that was gone, alone or with its section, is back when a new layer
    // has its file.
    move_all([&](const MusicPlace& place, std::span<const MusicLayer> layers) noexcept {
        std::uint32_t index = 0;
        return std::ranges::find_if(layers, [&](const MusicLayer& layer) noexcept {
            const std::uint32_t here = index++;
            if (place.layer != no_layer) {
                return place.layer == here;
            }
            return layer.old_index == no_layer &&
                   hash_name(layer.sound->path()) == place.sound_hash &&
                   !instances_->plays_layer(place.group, here);
        });
    });
}

void MusicPlayer::step_layers(MusicStore& store, const MusicState& state,
                              double seconds) const noexcept {
    bool changed = false;
    std::uint32_t piece_id = 0;
    for (Piece& piece : store.pieces()) {
        ++piece_id;
        const std::span<const ParamState> states(piece.values.values);
        const bool moves = std::ranges::any_of(
            states.first(piece.values.count),
            [](const ParamState& param) noexcept { return param.value != param.target; });
        if (moves) {
            // With no music, nothing tells how far the value is.
            constexpr double all = std::numeric_limits<double>::infinity();
            // In the middle of a render call, the voices of a section can end
            // before the mixer tells that the next one started.
            const bool is_heard = (state.plays && current_.place.piece == piece_id) ||
                                  instances_->hears_piece(piece_id);
            step_values(piece.values, is_heard ? seconds : all);
            piece.changed = true;
        }
        changed = changed || piece.changed;
    }
    if (!changed) {
        return;
    }
    instances_->change_instances([&](Instance& instance) noexcept {
        const std::uint32_t piece = instance.start.music.piece;
        if (piece != 0 && store.found_piece(piece).changed) {
            take_layer(store, instance);
        }
    });
    for (Piece& piece : store.pieces()) {
        piece.changed = false;
    }
}

void MusicPlayer::take_layer(const MusicStore& store, Instance& instance) const noexcept {
    const MusicPlace& place = instance.start.music;
    const Piece& piece = store.found_piece(place.piece);
    const std::expected<const MusicSection*, Error> section = store.section(piece, place.section);
    if (!section) {
        return;
    }
    instance.start.fade_out_frames = frames_of_seconds((*section)->fade_out_seconds, sample_rate_);
    const std::span<const MusicLayer> layers = store.layers(**section);
    if (place.layer >= layers.size()) {
        return;
    }
    const MusicLayer& layer = layers[place.layer];
    instance.start.voice.volume_db = piece.volume_db + layer.volume_db;
    instance.curve = store.curve_values(piece, layer);
}

void MusicPlayer::update(MusicStore& store, const MusicState& state, double seconds) noexcept {
    follow(state);
    send_leave(store);
    step_layers(store, state, seconds);
    if (next_.group != 0 && !instances_->plays_music(next_.group)) {
        // No file of it can play, or its bus stopped.
        no_following_ = no_following_ || next_.follows;
        next_ = Play();
    }
    if (next_.is_old && wanted_ == Place()) {
        wanted_ = next_.place;
    }
    if (wanted_ != Place()) {
        if (const std::expected<void, Error> opened = open_wanted(store);
            !opened && opened.error() != Error::pool_full) {
            // A reload took the section away.
            wanted_ = Place();
        }
    }
    if (next_.group == 0 && wanted_ == Place() && !no_following_ &&
        instances_->plays_music(current_.group)) {
        open_following(store);
    }
}

void MusicPlayer::send_leave(const MusicStore& store) noexcept {
    if (!std::exchange(leave_changed_, false)) {
        return;
    }
    if (const std::expected<const MusicSection*, Error> section =
            store.section(store.found_piece(current_.place.piece), current_.place.section);
        section) {
        instances_->set_music_leave(current_.group,
                                    frames_of_seconds((*section)->fade_out_seconds, sample_rate_),
                                    plays_once(**section));
    }
}

void MusicPlayer::follow(const MusicState& state) noexcept {
    instances_->take_music_state(state);
    if (state.started == current_.group) {
        return;
    }
    const MusicPlace* const place = instances_->place_of_music(state.started);
    current_ = Play{
        .group = state.started,
        .place =
            place == nullptr ? Place() : Place{.piece = place->piece, .section = place->section},
        .follows = false,
    };
    no_following_ = false;
    // Its start can have the values from before a reload.
    leave_changed_ = current_.group != 0 && place != nullptr;
    if (next_.group == state.started) {
        next_ = Play();
        kept_ = Place();
        return;
    }
    // The mixer started a section before it could take it back.
    if (wanted_ == Place() && (next_.group == 0 || next_.follows)) {
        wanted_ = kept_;
    }
    if (next_.follows ||
        (next_.place == current_.place && instances_->plays_music(current_.group))) {
        // It comes after another section, or it is the one that started, with
        // its values from before a reload. After a stop, it has to start.
        cancel_next();
    }
}

std::expected<void, Error> MusicPlayer::open_wanted(const MusicStore& store) noexcept {
    cancel_next();
    if (!plays(current_, wanted_)) {
        if (const std::expected<void, Error> opened = open(store, wanted_, false); !opened) {
            return opened;
        }
    }
    wanted_ = Place();
    return {};
}

void MusicPlayer::open_following(const MusicStore& store) noexcept {
    const std::uint32_t piece = current_.place.piece;
    const std::expected<const MusicSection*, Error> section =
        store.section(store.found_piece(piece), current_.place.section);
    if (!section || (*section)->next == 0) {
        return;
    }
    const std::expected<void, Error> opened =
        open(store, Place{.piece = piece, .section = (*section)->next}, true);
    // With full pools, the section plays again up to the next end.
    no_following_ = !opened && opened.error() != Error::pool_full;
}

InstancePool::MusicNeeds MusicPlayer::needs_of(std::span<const MusicLayer> layers) noexcept {
    InstancePool::MusicNeeds needs;
    for (const MusicLayer& layer : layers) {
        // An empty file plays nothing, and must not tell the sample rate of the
        // section.
        if (!is_empty(*layer.sound)) {
            const SourceKind kind = layer.sound->data.kind;
            ++needs.layers;
            needs.streams += kind == SourceKind::stream ? 1U : 0U;
            needs.decoders += needs_decoder(kind) ? 1U : 0U;
        }
    }
    return needs;
}

std::expected<void, Error> MusicPlayer::open(const MusicStore& store, const Place& place,
                                             bool follows) noexcept {
    const Piece& piece = store.found_piece(place.piece);
    const std::expected<const MusicSection*, Error> section = store.section(piece, place.section);
    if (!section) {
        return std::unexpected(section.error());
    }
    // All layers or none: a section with a part of its layers is not the
    // section that the composer made.
    if (!instances_->has_room_for_music(needs_of(store.layers(**section)), false)) {
        return std::unexpected(Error::pool_full);
    }
    // 0 is the group of an instance with no music.
    last_group_ += last_group_ + 1 == 0 ? 2 : 1;
    next_ = Play{.group = last_group_, .place = place, .follows = follows};
    if (const std::expected<void, Error> started = start_layers(store, piece, **section, next_);
        !started) {
        return started;
    }
    instances_->open_music(SectionStart{
        .group = next_.group,
        .section = place.section,
        .bars = (*section)->bars,
        .beats_per_bar = (*section)->beats_per_bar,
        .bpm = (*section)->bpm,
        .change_at = follows ? ChangeAt::end : (*section)->change_at,
        .fade_out_frames = frames_of_seconds((*section)->fade_out_seconds, sample_rate_),
        .plays_once = plays_once(**section),
    });
    return {};
}

std::expected<void, Error> MusicPlayer::start_layers(const MusicStore& store, const Piece& piece,
                                                     const MusicSection& section,
                                                     const Play& play) noexcept {
    const std::span<const MusicLayer> layers = store.layers(section);
    for (const MusicLayer& layer : layers) {
        if (is_empty(*layer.sound)) {
            continue;
        }
        const std::expected<SourceTicket, Error> source = sources_->reserve(layer.sound->data);
        if (!source) {
            return std::unexpected(source.error());
        }
        InstanceStart start{
            .rules = PlayRules{.event = 0, .priority = max_priority},
            .voice =
                VoicePlan{
                    .sound = &layer.sound->data,
                    .markers = {},
                    .volume_db = piece.volume_db + layer.volume_db,
                    .fade_in_frames = frames_of_seconds(section.fade_in_seconds, sample_rate_),
                    .range =
                        PlayRange{
                            .start_seconds = 0.0,
                            .loop = true,
                            .points = {},
                            .section_seconds = section.seconds(),
                        },
                    .bus = piece.bus,
                    .place = SpatialValues(),
                },
            .fade_out_frames = frames_of_seconds(section.fade_out_seconds, sample_rate_),
            .curve = store.curve_values(piece, layer),
            .music =
                MusicPlace{
                    .group = play.group,
                    .piece = play.place.piece,
                    .section = play.place.section,
                    .bus_name_hash = hash_name(piece.bus_name.view()),
                    .layer = static_cast<std::uint32_t>(&layer - layers.data()),
                    .sound_hash = hash_name(layer.sound->path()),
                },
        };
        apply_curve_values(start.voice, start.curve);
        instances_->play(InstancePool::PlayPlan(), start, InstanceParams(), *source);
    }
    return {};
}

} // namespace rakit::audio
