#include "core/mp3_search.hpp"

#include "codec/mp3_dec.h"
#include "codec/mp3_frames.hpp"
#include "codec/mp3_stream.hpp"
#include "core/prepare.hpp"
#include "core/ring_cursor.hpp"
#include "core/stream_places.hpp"
#include "core/stream_ring.hpp"
#include "core/stream_window.hpp"
#include "core/voice_source.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

namespace {

// A calculated place can be this many bytes from the frame: only some of the
// frames of one bit rate have a padding byte.
constexpr std::uint64_t padding_bytes = 2;

} // namespace

void Mp3Search::start(const codec::Mp3Start& start, std::uint64_t data_end, StreamPlaces* places,
                      bool whole) noexcept {
    *this = Mp3Search();
    start_ = start;
    data_end_ = data_end;
    places_ = places;
    const codec::Mp3EncoderHeader& encoder = start_.encoder;
    const bool trusted = encoder.frame_count > 0 && start_.fits_end(data_end_);
    one_bit_rate_ =
        start_.one_bit_rate && start_.sounds && (!encoder.found || encoder.one_bit_rate);
    // The size of the file does not tell the count: the first frames can have one
    // bit rate, and the next ones another.
    if (whole) {
        packets_ = start_.packet_count;
    } else if (trusted) {
        packets_ = encoder.frame_count;
    }
}

void Mp3Search::start_loop() noexcept {
    // Without the count of an encoder, the frames after the first ones can have
    // another bit rate.
    one_bit_rate_ = one_bit_rate_ && packets_ > 0 && places_->packets() == 0;
}

std::uint64_t Mp3Search::total() const noexcept {
    return places_ != nullptr && places_->complete() ? places_->packets() : packets_;
}

codec::Mp3Silence Mp3Search::silence() const noexcept {
    const std::uint32_t told = start_.encoder.frame_count;
    const std::uint64_t count = total();
    // With no count, the sound is long enough for its silence.
    constexpr std::uint64_t long_sound = std::uint64_t{1} << 32U;
    return codec::mp3_stream_silence(start_,
                                     count > 0 ? count * start_.header.frame_count : long_sound,
                                     count > 0 && (told == 0 || told == count));
}

std::uint64_t Mp3Search::length() const noexcept {
    const std::uint64_t frames = total() * start_.header.frame_count;
    const codec::Mp3Silence silent = silence();
    return frames > 0 ? frames - silent.before - silent.after : 0;
}

FileLength Mp3Search::file_length() const noexcept {
    const std::uint32_t sample_rate = start_.header.sample_rate;
    if (const std::uint64_t frames = length(); frames > 0) {
        return FileLength::make(FileLength::Kind::exact, static_cast<double>(frames), sample_rate);
    }
    if (start_.mean_size <= 0.0) {
        return {};
    }
    const double packets = static_cast<double>(audio_size()) / start_.mean_size;
    const codec::Mp3Silence silent = silence();
    const double frames = (packets * static_cast<double>(start_.header.frame_count)) -
                          static_cast<double>(silent.before + silent.after);
    return FileLength::make(FileLength::Kind::estimate, std::max(frames, 0.0), sample_rate);
}

double Mp3Search::exact_size() const noexcept {
    constexpr double bits_per_byte = 8.0;
    const codec::Mp3Start& start = start_;
    return static_cast<double>(start.header.frame_count) *
           static_cast<double>(start.header.bits_per_second) / bits_per_byte /
           static_cast<double>(start.header.sample_rate);
}

std::expected<Mp3Search::Bytes, Prepare> Mp3Search::read(const StreamFile& file,
                                                         std::size_t size) noexcept {
    StreamFile audio = file;
    audio.size = data_end_;
    return window_.get(audio, offset_, size).and_then([&](std::string_view bytes) noexcept {
        using Result = std::expected<Bytes, Prepare>;
        return bytes.empty() ? Result(std::unexpected(Prepare::failed))
                             : Result(Bytes{
                                   .bytes = bytes,
                                   .last = offset_ + bytes.size() >= data_end_,
                               });
    });
}

std::expected<void, Prepare> Mp3Search::sync(const StreamFile& file) noexcept {
    for (;;) {
        // More bytes than one frame needs, so that each turn moves on.
        const std::expected<Bytes, Prepare> bytes = read(file, 2 * codec::mp3_first_frame_bytes);
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        const std::size_t found = codec::find_mp3_frame(bytes->bytes, bytes->last, start_.header);
        if (found != codec::mp3_not_found) {
            offset_ += found;
            return {};
        }
        if (bytes->last) {
            return std::unexpected(Prepare::failed);
        }
        offset_ += bytes->bytes.size() - codec::mp3_first_frame_bytes;
    }
}

void Mp3Search::begin_at(std::uint64_t offset, std::uint64_t counted_from,
                         std::uint64_t packet) noexcept {
    step_ = Step::walk;
    exact_ = true;
    offset_ = offset;
    counted_from_ = counted_from;
    packet_ = packet;
    calculated_ = false;
}

std::uint64_t Mp3Search::frames_before(double size) const noexcept {
    const auto main_size =
        static_cast<std::uint64_t>(std::max(std::floor(size) - start_.header.side_end, 1.0));
    // One more for the first frame, whose start is not exact.
    return warm_up() + (RAKIT_AUDIO_MP3_RESERVOIR_SIZE / main_size) + 1;
}

bool Mp3Search::begin(std::uint64_t packet) noexcept {
    if (!one_bit_rate_) {
        if (!knows(packet) || places_->packets() == 0) {
            return false;
        }
        const StreamPlaces::Place place = places_->before(packet);
        begin_at(place.start, place.offset, place.packet);
        return true;
    }
    const std::uint64_t first = packet - std::min(packet, frames_before(exact_size()));
    const auto offset = static_cast<std::uint64_t>(static_cast<double>(first) * exact_size());
    begin_at(start_.audio + offset - std::min(offset, padding_bytes), 0, first);
    calculated_ = true;
    if (first > 0) {
        step_ = Step::sync;
    }
    return true;
}

bool Mp3Search::begin_near(std::uint64_t packet) noexcept {
    const auto before = static_cast<std::uint64_t>(
        static_cast<double>(frames_before(start_.mean_size)) * start_.mean_size);
    const std::uint64_t offset = near_offset(packet);
    const bool after_end = offset >= data_end_;
    if (after_end && total() > 0) {
        return false;
    }
    if (after_end || offset <= start_.audio + before) {
        // A walk from the first frame is exact. Near the start, it costs no more.
        // When the first frames are larger than the others, their mean tells a
        // place after the end: only the walk finds the frame then.
        begin_at(start_.audio, start_.audio, 0);
        return true;
    }
    begin_at(offset - before, 0, 0);
    main_bytes_ = 0;
    step_ = Step::sync;
    exact_ = false;
    return true;
}

std::unexpected<Prepare> Mp3Search::not_one_bit_rate() noexcept {
    one_bit_rate_ = false;
    return std::unexpected(Prepare::failed);
}

std::expected<void, Prepare> Mp3Search::sync_calculated(const StreamFile& file) noexcept {
    const std::expected<Bytes, Prepare> bytes = read(file, 2 * codec::mp3_first_frame_bytes);
    if (!bytes && bytes.error() == Prepare::wait) {
        return std::unexpected(Prepare::wait);
    }
    const std::size_t found = bytes
                                  ? codec::find_mp3_frame(bytes->bytes, bytes->last, start_.header)
                                  : codec::mp3_not_found;
    if (found > 2 * padding_bytes) {
        return not_one_bit_rate();
    }
    offset_ += found;
    return {};
}

std::expected<StreamPlace, Prepare>
Mp3Search::walk_to(const StreamFile& file, std::uint64_t packet,
                   const codec::Mp3StreamDecoder& decoder) noexcept {
    if (step_ == Step::sync) {
        if (const std::expected<void, Prepare> found = sync_calculated(file); !found) {
            return std::unexpected(found.error());
        }
        step_ = Step::walk;
    }
    for (;;) {
        const std::expected<Bytes, Prepare> bytes = read(file, codec::mp3_step_bytes);
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        if (offset_ >= counted_from_ && packet_ == packet) {
            const codec::Mp3StreamPacket next = decoder.peek(bytes->bytes, bytes->last);
            if (next.frame_count > 0) {
                return StreamPlace{.offset = offset_, .skip = 0, .end = offset_ + next.bytes_used};
            }
            if (calculated_) {
                return not_one_bit_rate();
            }
        }
        if (const std::expected<void, Prepare> moved = move_on(*bytes, packet, decoder); !moved) {
            return std::unexpected(moved.error());
        }
    }
}

std::expected<void, Prepare> Mp3Search::move_on(const Bytes& bytes, std::uint64_t packet,
                                                const codec::Mp3StreamDecoder& decoder) noexcept {
    // Only the last frames before the one need a decode.
    const codec::Mp3StreamPacket next = packet_ + warm_up() < packet
                                            ? decoder.skip(bytes.bytes, bytes.last)
                                            : decoder.next(bytes.bytes, bytes.last);
    if (next.bytes_used == 0) {
        return std::unexpected(Prepare::failed);
    }
    // Junk has no bit rate.
    if (calculated_ && next.bits_per_second != start_.header.bits_per_second) {
        return not_one_bit_rate();
    }
    // The first calculated frames can miss bytes, but they have a number.
    const bool counts = offset_ >= counted_from_ && next.frame_count > 0;
    packet_ += calculated_ || counts ? 1 : 0;
    offset_ += next.bytes_used;
    return {};
}

std::expected<StreamPlace, Prepare>
Mp3Search::walk(const StreamFile& file, std::uint64_t frame,
                const codec::Mp3StreamDecoder& decoder) noexcept {
    std::expected<StreamPlace, Prepare> place =
        exact_ ? walk_to(file, packet_of(frame), decoder) : walk_near(file, decoder);
    if (place && exact_) {
        place->skip = (frame + silence_before()) % start_.header.frame_count;
    }
    if (place || place.error() == Prepare::failed) {
        step_ = Step::begin;
    }
    return place;
}

std::expected<StreamPlace, Prepare>
Mp3Search::find(const StreamFile& file, std::uint64_t frame,
                const codec::Mp3StreamDecoder& decoder) noexcept {
    if (step_ == Step::begin) {
        if (!begin(packet_of(frame))) {
            return std::unexpected(Prepare::failed);
        }
        decoder.restart();
    }
    return walk(file, frame, decoder);
}

std::expected<StreamPlace, Prepare>
Mp3Search::find_start(const StreamFile& file, std::uint64_t frame,
                      const codec::Mp3StreamDecoder& decoder) noexcept {
    if (step_ == Step::begin) {
        if (!begin(packet_of(frame)) && !begin_near(packet_of(frame))) {
            return std::unexpected(Prepare::failed);
        }
        decoder.restart();
    }
    const std::expected<StreamPlace, Prepare> place = walk(file, frame, decoder);
    if (!place && place.error() == Prepare::failed && offset_ >= data_end_) {
        // All frames of the file are before the start.
        return std::unexpected(Prepare::ended);
    }
    return place;
}

std::uint64_t Mp3Search::near_offset(std::uint64_t packet) const noexcept {
    const codec::Mp3EncoderHeader& encoder = start_.encoder;
    const auto place = static_cast<double>(packet);
    double offset = static_cast<double>(start_.audio) + (place * start_.mean_size);
    if (encoder.has_seek_table && encoder.frame_count > 0 && encoder.byte_count > 0) {
        // The table has the bytes at each hundredth part of the time. In a file of
        // joined files, it is the one of the first part, and the next parts have
        // about the same bit rate.
        constexpr double parts = 100.0;
        constexpr double byte_parts = 256.0;
        const double time = place / encoder.frame_count;
        const double part = std::min(time, 1.0) * parts;
        const std::span<const std::uint8_t> places = encoder.seek_table;
        const auto index = std::min<std::size_t>(static_cast<std::size_t>(part), places.size() - 1);
        const double from = places[index];
        const double next = index + 1 < places.size() ? places[index + 1] : byte_parts;
        const double table = from + ((next - from) * (part - static_cast<double>(index)));
        offset = static_cast<double>(start_.first) +
                 (std::max(table / byte_parts, time > 1.0 ? time : 0.0) * encoder.byte_count);
    } else if (const std::uint64_t count = total(); count > 0) {
        offset = static_cast<double>(start_.audio) +
                 (place / static_cast<double>(count) * static_cast<double>(audio_size()));
    }
    return static_cast<std::uint64_t>(std::min(offset, static_cast<double>(data_end_)));
}

std::expected<StreamPlace, Prepare>
Mp3Search::walk_near(const StreamFile& file, const codec::Mp3StreamDecoder& decoder) noexcept {
    if (step_ == Step::sync) {
        if (const std::expected<void, Prepare> found = sync(file); !found) {
            return std::unexpected(found.error());
        }
        step_ = Step::walk;
    }
    for (;;) {
        const std::expected<Bytes, Prepare> bytes = read(file, codec::mp3_step_bytes);
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        // The decoder has all bytes that the next frame and the ones after it can
        // need, and the sound of the frames before it: packet_ counts them.
        const bool ready = packet_ >= warm_up() && main_bytes_ >= RAKIT_AUDIO_MP3_RESERVOIR_SIZE;
        const codec::Mp3StreamPacket next = ready ? decoder.peek(bytes->bytes, bytes->last)
                                                  : decoder.next(bytes->bytes, bytes->last);
        if (ready && next.frame_count > 0) {
            return StreamPlace{.offset = offset_, .skip = 0, .end = offset_ + next.bytes_used};
        }
        if (next.bytes_used == 0) {
            return std::unexpected(Prepare::failed);
        }
        offset_ += next.bytes_used;
        // A frame that has all bytes and gives no sound is broken.
        if (next.junk || (next.frame_count == 0 && main_bytes_ >= RAKIT_AUDIO_MP3_RESERVOIR_SIZE)) {
            decoder.restart();
            packet_ = 0;
            main_bytes_ = 0;
            continue;
        }
        packet_ = next.frame_count > 0 ? packet_ + 1 : 0;
        main_bytes_ += next.bytes_used - start_.header.side_end;
    }
}

void Mp3Count::start(StreamSlot& slot, const Mp3Search& search,
                     std::span<std::byte> memory) noexcept {
    places_ = search.places();
    data_end_ = search.data_end();
    StreamPlaces::Place last{
        .packet = 0,
        .offset = search.audio().audio,
        .start = search.audio().audio,
    };
    if (places_->packets() > 0) {
        last = places_->before(places_->packets() - 1);
    }
    packet_ = last.packet;
    counted_from_ = last.offset;
    first_byte_ = last.start;
    counter_.start(memory, search.audio().header);
    cursor_.start(slot, 0, 0);
}

Mp3Count::Result Mp3Count::run(std::uint64_t packet) noexcept {
    while (!places_->complete() && packet >= places_->packets()) {
        if (cursor_.at_pass_end()) {
            places_->finish();
            break;
        }
        RingCursor::View view;
        const RingCursor::Bytes bytes = cursor_.view(view);
        if (bytes == RingCursor::Bytes::failed) {
            return Result::failed;
        }
        if (bytes == RingCursor::Bytes::late) {
            return Result::wait;
        }
        const std::uint64_t offset = cursor_.file_offset();
        const codec::Mp3PacketCounter::Step step =
            counter_.next(view.bytes, offset + view.bytes.size() >= data_end_, offset);
        if (step.bytes_used == 0) {
            return Result::wait;
        }
        if (step.sounds && offset >= counted_from_) {
            places_->add({.packet = packet_, .offset = offset, .start = offset - step.lead});
            ++packet_;
        }
        cursor_.consume(step.bytes_used);
    }
    return Result::done;
}

} // namespace rakit::audio
