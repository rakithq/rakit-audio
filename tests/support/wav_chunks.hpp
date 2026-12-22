// The chunks of WAV files for markers and loop points.
#pragma once

#include "wav_bytes.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rakit::test {

struct CuePoint {
    std::uint32_t id = 0;
    std::uint32_t position = 0;
    std::string name;
    // The frames of a region, or 0 for a point.
    std::uint32_t length = 0;
};

inline std::string wav_chunk(std::string_view chunk_id, std::string_view body) {
    std::string bytes(chunk_id);
    append_u32(bytes, static_cast<std::uint32_t>(body.size()));
    bytes += body;
    if (body.size() % 2 != 0) {
        bytes += '\0';
    }
    return bytes;
}

// The bytes of a "cue " chunk and a LIST "adtl" chunk with the names and the
// regions of `points`.
inline std::string marker_chunks(const std::vector<CuePoint>& points) {
    std::string cue;
    append_u32(cue, static_cast<std::uint32_t>(points.size()));
    std::string labels = "adtl";
    for (const CuePoint& point : points) {
        append_u32(cue, point.id);
        append_u32(cue, point.position);
        cue += "data";
        append_u32(cue, 0);
        append_u32(cue, 0);
        append_u32(cue, point.position);
        if (!point.name.empty()) {
            std::string body;
            append_u32(body, point.id);
            body += point.name;
            body += '\0';
            labels += wav_chunk("labl", body);
        }
        if (point.length > 0) {
            std::string body;
            append_u32(body, point.id);
            append_u32(body, point.length);
            body += "rgn ";
            body += std::string(8, '\0');
            labels += wav_chunk("ltxt", body);
        }
    }
    return wav_chunk("cue ", cue) + wav_chunk("LIST", labels);
}

// One loop of a "smpl" chunk. The file gives the last frame of the loop.
struct SampleLoop {
    std::uint32_t type = 0;
    std::uint32_t start = 0;
    std::uint32_t last = 0;
};

// The bytes of a "smpl" chunk with `loops`.
inline std::string loop_chunk(const std::vector<SampleLoop>& loops) {
    // The numbers before the loop count do not matter: product, period, note.
    std::string body(28, '\0');
    append_u32(body, static_cast<std::uint32_t>(loops.size()));
    append_u32(body, 0);
    for (const SampleLoop& loop : loops) {
        append_u32(body, 1);
        append_u32(body, loop.type);
        append_u32(body, loop.start);
        append_u32(body, loop.last);
        append_u32(body, 0);
        append_u32(body, 0);
    }
    return wav_chunk("smpl", body);
}

// A mono IMA ADPCM WAV file at 48 kHz with `frames` frames of noise, in blocks
// of 1024 bytes (2041 frames).
inline std::string adpcm_wav(std::uint32_t frames) {
    constexpr std::uint32_t block_align = 1024;
    constexpr std::uint32_t block_frames = 2041;
    std::string format;
    append_u16(format, 0x11);
    append_u16(format, 1);
    append_u32(format, 48000);
    append_u32(format, 48000 * block_align / block_frames);
    append_u16(format, block_align);
    append_u16(format, 4);
    append_u16(format, 2);
    append_u16(format, block_frames);
    std::string fact;
    append_u32(fact, frames);
    std::string samples;
    std::uint32_t noise = 1;
    for (std::uint32_t block = 0; block * block_frames < frames; ++block) {
        // The first sample, and the step index.
        append_u16(samples, block * 100);
        append_u16(samples, 40);
        for (std::uint32_t byte = 4; byte < block_align; ++byte) {
            noise = (noise * 1103515245U) + 12345U;
            samples += static_cast<char>((noise >> 16U) & 0xFFU);
        }
    }
    std::string bytes = "RIFF";
    append_u32(bytes, 0);
    bytes +=
        "WAVE" + wav_chunk("fmt ", format) + wav_chunk("fact", fact) + wav_chunk("data", samples);
    set_riff_size(bytes);
    return bytes;
}

// The WAV file `wav` with `chunks` after its samples.
inline std::string with_chunks(std::string wav, const std::string& chunks) {
    wav += chunks;
    set_riff_size(wav);
    return wav;
}

} // namespace rakit::test
