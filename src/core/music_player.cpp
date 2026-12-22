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
#include "core/parameters.hpp"
#include "core/source_pool.hpp"
#include "core/voice_source.hpp"

#include <cstdint>
#include <expected>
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

void MusicPlayer::update(const MusicStore& store, const MusicState& state) noexcept {
    follow(state);
    if (next_.group != 0 && !instances_->plays_music(next_.group)) {
        // No file of it can play, or its bus stopped.
        no_following_ = no_following_ || next_.follows;
        next_ = Play();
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
    if (next_.group == state.started) {
        next_ = Play();
        kept_ = Place();
    } else if (wanted_ == Place() && (next_.group == 0 || next_.follows)) {
        // The mixer started it before it could take it back.
        wanted_ = kept_;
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
        .bars = (*section)->bars,
        .beats_per_bar = (*section)->beats_per_bar,
        .bpm = (*section)->bpm,
        .change_at = follows ? ChangeAt::end : (*section)->change_at,
        .fade_out_frames = frames_of_seconds((*section)->fade_out_seconds, sample_rate_),
        .plays_once = !(*section)->loop && (*section)->next == 0,
    });
    return {};
}

std::expected<void, Error> MusicPlayer::start_layers(const MusicStore& store, const Piece& piece,
                                                     const MusicSection& section,
                                                     const Play& play) noexcept {
    for (const MusicLayer& layer : store.layers(section)) {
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
            .curve = CurveValues(),
            .music =
                MusicPlace{
                    .group = play.group,
                    .piece = play.place.piece,
                    .section = play.place.section,
                    .bus_name_hash = hash_name(piece.bus_name.view()),
                },
        };
        apply_curve_values(start.voice, start.curve);
        instances_->play(InstancePool::PlayPlan(), start, InstanceParams(), *source);
    }
    return {};
}

} // namespace rakit::audio
