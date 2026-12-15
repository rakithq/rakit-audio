#include "codec/wav_markers.hpp"

#include "codec/riff.hpp"
#include "core/array.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/utf8.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <string_view>
#include <utility>

namespace rakit::audio::codec {
namespace {

// The bytes of one cue point, and the offset of its sample offset.
constexpr std::size_t cue_point_size = 24;
// The point count before the points of a "cue " chunk.
constexpr std::size_t cue_header_size = 4;
constexpr std::size_t sample_offset_offset = 20;
// The cue id before the text of a "labl" sub-chunk.
constexpr std::size_t label_text_offset = 4;
// The end of the region length in an "ltxt" sub-chunk.
constexpr std::size_t region_length_end = 8;
// The list type of the LIST chunk with the names and the regions.
constexpr std::string_view list_type = "adtl";

// Where a walk over chunks ended.
struct WalkEnd {
    // The walk stopped before the end of its bytes: at a chunk that goes past
    // that end, or at a chunk header that the end cuts.
    bool stopped = false;
    // The id and the bytes of the body of that chunk (empty for a cut
    // header).
    std::string_view chunk_id;
    std::string_view body;
    // The offset where the next chunk starts: after that chunk and its
    // padding byte as its size gives them, after the last chunk when the
    // walk did not stop, or at the cut header itself.
    std::uint64_t next_chunk = 0;
};

// Calls `visit(id, body)` for each chunk of `chunks` that is complete, and
// gives where the walk ended.
template <class Visit> WalkEnd for_each_chunk(std::string_view chunks, Visit visit) noexcept {
    std::size_t offset = 0;
    while (offset < chunks.size()) {
        if (chunks.size() - offset < chunk_header_size) {
            return WalkEnd{
                .stopped = true,
                .chunk_id = {},
                .body = {},
                .next_chunk = offset,
            };
        }
        const std::string_view chunk_id = chunks.substr(offset, 4);
        const std::size_t size = read_u32(chunks, offset + 4);
        offset += chunk_header_size;
        if (size > chunks.size() - offset) {
            return WalkEnd{
                .stopped = true,
                .chunk_id = chunk_id,
                .body = chunks.substr(offset),
                .next_chunk = std::uint64_t{offset} + size + (size % 2),
            };
        }
        visit(chunk_id, chunks.substr(offset, size));
        // Chunks have an even size: an odd chunk has one byte of padding.
        offset += size + (size % 2);
    }
    return WalkEnd{.stopped = false, .chunk_id = {}, .body = {}, .next_chunk = offset};
}

// What a "labl" or an "ltxt" sub-chunk gives to a cue point: a name, or
// the length of a region.
struct Label {
    std::uint32_t id = 0;
    std::string_view name;
    std::uint32_t length = 0;
};

// The place of a cue point in play order: its position, then its index in
// the file.
struct Order {
    std::uint32_t position = 0;
    std::uint32_t index = 0;
};

// Reads the sub-chunks with `kind` ("labl" or "ltxt") of `sub_chunks` for
// the cue ids in `ids` (sorted) into `out`, sorted by cue id, so that
// find_label() can do a binary search. The memory grows with the labels
// of the markers that are used, not with all sub-chunks of the file. A name ends at its
// first null character.
std::expected<void, Error> read_labels(std::string_view sub_chunks, std::string_view kind,
                                       std::span<const std::uint32_t> ids,
                                       Array<Label>& out) noexcept {
    std::expected<void, Error> result = out.reserve(ids.size());
    for_each_chunk(sub_chunks, [&](std::string_view chunk_id, std::string_view body) noexcept {
        if (!result || chunk_id != kind || body.size() < label_text_offset ||
            !std::ranges::binary_search(ids, read_u32(body, 0))) {
            return;
        }
        if (kind == "labl") {
            const std::string_view text = body.substr(label_text_offset);
            result = out.push_back(
                Label{.id = read_u32(body, 0), .name = text.substr(0, text.find('\0'))});
        } else if (kind == "ltxt" && body.size() >= region_length_end) {
            result = out.push_back(Label{
                .id = read_u32(body, 0),
                .name = body,
                .length = read_u32(body, label_text_offset),
            });
        }
    });
    // Equal ids keep the first label of the file.
    std::ranges::sort(out.span(), [](const Label& left, const Label& right) noexcept {
        return left.id != right.id ? left.id < right.id : left.name.data() < right.name.data();
    });
    return result;
}

// The name of a marker: `text` when it is UTF-8, else empty.
std::string_view utf8_name(std::string_view text) noexcept {
    return first_invalid_utf8(text) == std::string_view::npos ? text : std::string_view();
}

// The label of the cue point `cue_id`, or an empty label.
Label find_label(std::span<const Label> labels, std::uint32_t cue_id) noexcept {
    const auto found = std::ranges::lower_bound(labels, cue_id, {}, &Label::id);
    return found != labels.end() && found->id == cue_id ? *found : Label();
}

// Puts the first points of `points` (cue points) in play order into
// `order`, as many as its capacity holds, sorted: by position, and by file
// order at the same position. A heap with the last kept point on top keeps
// the memory at that capacity. Counts the points after `frame_count` in
// `after_end`, and gives the count of the other points.
std::size_t first_points(std::string_view points, std::uint64_t frame_count, Array<Order>& order,
                         std::uint32_t& after_end) noexcept {
    const auto before = [](const Order& left, const Order& right) noexcept {
        return left.position != right.position ? left.position < right.position
                                               : left.index < right.index;
    };
    std::size_t valid = 0;
    for (std::size_t index = 0; index < points.size() / cue_point_size; ++index) {
        const std::string_view point = points.substr(index * cue_point_size, cue_point_size);
        const Order place{
            .position = read_u32(point, sample_offset_offset),
            .index = static_cast<std::uint32_t>(index),
        };
        if (place.position > frame_count) {
            ++after_end;
            continue;
        }
        ++valid;
        if (order.size() < order.capacity()) {
            order.push_back_within_capacity(place);
            std::ranges::push_heap(order.span(), before);
        } else if (order.size() > 0 && before(place, order.span().front())) {
            std::ranges::pop_heap(order.span(), before);
            order.span().back() = place;
            std::ranges::push_heap(order.span(), before);
        }
    }
    std::ranges::sort_heap(order.span(), before);
    return valid;
}

} // namespace

WavMarkers::WavMarkers(WavMarkers&& other) noexcept
    : allocator_(other.allocator_), tag_(other.tag_),
      markers_(std::exchange(other.markers_, nullptr)), count_(std::exchange(other.count_, 0)),
      names_(std::exchange(other.names_, nullptr)),
      names_size_(std::exchange(other.names_size_, 0)),
      problems_(std::exchange(other.problems_, {})) {}

WavMarkers& WavMarkers::operator=(WavMarkers&& other) noexcept {
    if (this != &other) {
        release();
        allocator_ = other.allocator_;
        tag_ = other.tag_;
        markers_ = std::exchange(other.markers_, nullptr);
        count_ = std::exchange(other.count_, 0);
        names_ = std::exchange(other.names_, nullptr);
        names_size_ = std::exchange(other.names_size_, 0);
        problems_ = std::exchange(other.problems_, {});
    }
    return *this;
}

void WavMarkers::release() noexcept {
    if (markers_ != nullptr) {
        allocator_.deallocate_array(markers_, count_, tag_);
        markers_ = nullptr;
    }
    if (names_ != nullptr) {
        allocator_.deallocate_array(names_, names_size_, tag_);
        names_ = nullptr;
    }
}

void find_wav_marker_chunks(std::string_view chunks, WavMarkerChunks& out,
                            std::uint64_t bytes_after) noexcept {
    const WalkEnd end =
        for_each_chunk(chunks, [&out](std::string_view chunk_id, std::string_view body) noexcept {
            if (chunk_id == "cue " && out.cue.empty()) {
                out.cue = body;
            } else if (chunk_id == "LIST" && body.starts_with(list_type) && out.labels.empty()) {
                out.labels = body.substr(list_type.size());
            }
        });
    if (end.chunk_id == "data" || (!out.cue.empty() && !out.labels.empty())) {
        // The data chunk can claim more bytes than a file has, and the
        // marker chunks are complete.
        return;
    }
    // A cue chunk or an adtl list that the end cuts loses its markers. Else
    // the file can have marker chunks at the next chunk start, when it has a
    // chunk there that the walk did not read: a tag (for example with a
    // cover image) or padding at the end of a file does not.
    const bool marker_chunk =
        end.stopped &&
        (end.chunk_id == "cue " || (end.chunk_id == "LIST" && (end.body.size() < list_type.size() ||
                                                               end.body.starts_with(list_type))));
    // A file has more chunks only when a whole chunk header fits after the
    // next chunk start.
    out.cut = out.cut || marker_chunk ||
              end.next_chunk + chunk_header_size <= chunks.size() + bytes_after;
}

void find_wav_file_marker_chunks(std::string_view file_start, WavMarkerChunks& out) noexcept {
    if (file_start.size() > riff_header_size) {
        find_wav_marker_chunks(file_start.substr(riff_header_size), out);
    }
}

std::expected<WavMarkers, Error> make_wav_markers(const WavMarkerChunks& chunks,
                                                  std::uint64_t frame_count,
                                                  const HostAllocator& allocator,
                                                  rkau_memory_tag tag,
                                                  std::size_t max_count) noexcept {
    WavMarkers result;
    result.allocator_ = allocator;
    result.tag_ = tag;
    result.problems_.cut_chunks = chunks.cut ? 1 : 0;
    const std::string_view points = chunks.cue.size() >= cue_header_size
                                        ? chunks.cue.substr(cue_header_size)
                                        : std::string_view();
    const std::size_t count = std::min<std::size_t>(points.empty() ? 0 : read_u32(chunks.cue, 0),
                                                    points.size() / cue_point_size);
    if (count == 0) {
        return result;
    }
    Array<Order> order(allocator, RKAU_MEMORY_TAG_TEMPORARY);
    if (const std::expected<void, Error> reserved = order.reserve(std::min(count, max_count));
        !reserved) {
        return std::unexpected(reserved.error());
    }
    const std::size_t valid = first_points(points.substr(0, count * cue_point_size), frame_count,
                                           order, result.problems_.after_end);
    // The markers above the limit are the last ones in play order.
    const std::size_t kept = order.size();
    result.problems_.over_limit = static_cast<std::uint32_t>(valid - kept);
    if (kept == 0) {
        return result;
    }
    // The names and the regions of the markers that are used.
    Array<std::uint32_t> ids(allocator, RKAU_MEMORY_TAG_TEMPORARY);
    if (const std::expected<void, Error> reserved = ids.reserve(kept); !reserved) {
        return std::unexpected(reserved.error());
    }
    for (const Order& place : order.span()) {
        ids.push_back_within_capacity(
            read_u32(points.substr(std::size_t{place.index} * cue_point_size, cue_point_size), 0));
    }
    std::ranges::sort(ids.span());
    Array<Label> labels(allocator, RKAU_MEMORY_TAG_TEMPORARY);
    Array<Label> regions(allocator, RKAU_MEMORY_TAG_TEMPORARY);
    if (const std::expected<void, Error> read =
            read_labels(chunks.labels, "labl", ids.span(), labels);
        !read) {
        return std::unexpected(read.error());
    }
    if (const std::expected<void, Error> read =
            read_labels(chunks.labels, "ltxt", ids.span(), regions);
        !read) {
        return std::unexpected(read.error());
    }
    std::size_t names_size = 0;
    for (const Order& place : order.span()) {
        const std::string_view point =
            points.substr(std::size_t{place.index} * cue_point_size, cue_point_size);
        const std::string_view name = find_label(labels.span(), read_u32(point, 0)).name;
        if (first_invalid_utf8(name) != std::string_view::npos) {
            ++result.problems_.bad_names;
        }
        names_size += utf8_name(name).size() + 1;
    }

    const std::expected<WavMarker*, Error> markers = allocator.allocate_array<WavMarker>(kept, tag);
    if (!markers) {
        return std::unexpected(markers.error());
    }
    result.markers_ = *markers;
    result.count_ = kept;
    const std::expected<char*, Error> names = allocator.allocate_array<char>(names_size, tag);
    if (!names) {
        return std::unexpected(names.error());
    }
    result.names_ = *names;
    result.names_size_ = names_size;
    const std::span<WavMarker> marker_list(*markers, kept);
    std::size_t name_offset = 0;
    for (std::size_t index = 0; index < kept; ++index) {
        const std::string_view point =
            points.substr(std::size_t{order.span()[index].index} * cue_point_size, cue_point_size);
        const std::uint32_t cue_id = read_u32(point, 0);
        const std::string_view name = utf8_name(find_label(labels.span(), cue_id).name);
        const std::uint32_t position = read_u32(point, sample_offset_offset);
        // The frames from the position to the end, at most to the largest
        // frame of 32 bits, so that the end of a region has 32 bits too.
        const auto rest = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(frame_count, std::numeric_limits<std::uint32_t>::max()) -
            position);
        std::uint32_t length = find_label(regions.span(), cue_id).length;
        if (length > rest) {
            ++result.problems_.cut_regions;
            length = rest;
        }
        char* const name_out = result.names_ + name_offset;
        std::ranges::copy(name, name_out);
        name_out[name.size()] = '\0';
        name_offset += name.size() + 1;
        marker_list[index] = WavMarker{
            .id = cue_id,
            .position = position,
            .length = length,
            .name = std::string_view(name_out, name.size()),
        };
    }
    return result;
}

std::expected<WavMarkers, Error> read_wav_markers(std::string_view bytes, std::uint64_t frame_count,
                                                  const HostAllocator& allocator,
                                                  rkau_memory_tag tag) noexcept {
    WavMarkerChunks chunks;
    find_wav_file_marker_chunks(bytes, chunks);
    return make_wav_markers(chunks, frame_count, allocator, tag, SIZE_MAX);
}

} // namespace rakit::audio::codec
