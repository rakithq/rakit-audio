#include "core/music_player.hpp"

#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/event_store.hpp"
#include "core/instance_pool.hpp"
#include "core/loop_points.hpp"
#include "core/music_store.hpp"
#include "core/name_index.hpp"
#include "core/parameters.hpp"
#include "core/source_pool.hpp"
#include "core/voice_source.hpp"

#include <cstdint>
#include <expected>
#include <span>
#include <utility>

namespace rakit::audio {

std::expected<void, Error> MusicPlayer::play(const MusicStore& store, std::uint32_t piece_id,
                                             std::uint32_t section_id) noexcept {
    const std::expected<const Piece*, Error> piece = store.piece(piece_id);
    if (!piece) {
        return std::unexpected(piece.error());
    }
    const std::expected<const MusicSection*, Error> section = store.section(**piece, section_id);
    if (!section) {
        return std::unexpected(section.error());
    }
    take_started();
    // A stop can end a play before the next update sees it.
    const auto plays = [&](const Play& play) noexcept {
        return play.is(piece_id, (*section)->id) && instances_->plays_music(play.group);
    };
    if (plays(next_)) {
        return {};
    }
    // The last call wins, also when the pools have no room for its section.
    if (next_.group != 0) {
        instances_->stop_music(std::exchange(next_, Play()).group, 0);
    }
    if (plays(current_)) {
        return {};
    }
    // 0 is the group of an instance with no music.
    const std::uint32_t group = last_group_ + 1 == 0 ? 1 : last_group_ + 1;
    const Play play{.group = group, .piece = piece_id, .section = (*section)->id};
    if (const std::expected<void, Error> started = start_layers(store, **piece, **section, play);
        !started) {
        return started;
    }
    last_group_ = group;
    next_ = play;
    instances_->open_music(group);
    return {};
}

void MusicPlayer::stop(std::uint32_t fade_frames) noexcept {
    instances_->stop_music(0, fade_frames);
}

void MusicPlayer::take_started() noexcept {
    if (next_.group == 0 || instances_->opens_music(next_.group)) {
        return;
    }
    // A play whose files the host could not read never started.
    if (instances_->plays_music(next_.group)) {
        current_ = next_;
    }
    next_ = Play();
}

std::expected<void, Error> MusicPlayer::start_layers(const MusicStore& store, const Piece& piece,
                                                     const MusicSection& section,
                                                     const Play& play) noexcept {
    // All layers or none: a section with a part of its layers is not the
    // section that the composer made. An empty file plays nothing, and must
    // not tell the sample rate of the section.
    const std::span<const MusicLayer> layers = store.layers(section);
    std::uint32_t streams = 0;
    std::uint32_t decoders = 0;
    std::uint32_t count = 0;
    for (const MusicLayer& layer : layers) {
        if (is_empty(*layer.sound)) {
            continue;
        }
        ++count;
        const SourceKind kind = layer.sound->data.kind;
        streams += kind == SourceKind::stream ? 1U : 0U;
        decoders += needs_decoder(kind) ? 1U : 0U;
    }
    if (streams > sources_->free_streams() || !instances_->has_room_for_music(count, decoders)) {
        return std::unexpected(Error::pool_full);
    }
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
            .fade_out_frames = fade_out_frames_,
            .curve = CurveValues(),
            .music =
                MusicPlace{
                    .group = play.group,
                    .piece = play.piece,
                    .bus_name_hash = hash_name(piece.bus_name.view()),
                },
        };
        apply_curve_values(start.voice, start.curve);
        instances_->play(InstancePool::PlayPlan(), start, InstanceParams(), *source);
    }
    return {};
}

} // namespace rakit::audio
