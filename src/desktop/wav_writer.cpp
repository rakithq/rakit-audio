#include "rakit_audio_desktop.h"

#include "core/output_format.hpp"
#include "desktop/native_path.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>
#include <string_view>

namespace {

using rakit::audio::desktop::FileError;
using rakit::audio::desktop::NativePath;
using rakit::audio::desktop::open_for_write;

// The bytes of the WAV header in front of the samples: the RIFF header (12),
// the fmt chunk (8 + 40), the fact chunk (8 + 4) and the data chunk header
// (8).
constexpr std::size_t header_size = 80;
// Offsets of the sizes that close() writes.
constexpr long riff_size_offset = 4;
constexpr long fact_frames_offset = 68;
constexpr long data_size_offset = 76;
// The RIFF size counts the bytes after its own field.
constexpr std::uint32_t riff_size_base = header_size - 8;
// The largest data chunk, so that the RIFF size still fits in 32 bits.
constexpr std::uint64_t max_data_bytes = std::numeric_limits<std::uint32_t>::max() - riff_size_base;

constexpr std::uint32_t bytes_per_sample = 4;

constexpr std::uint32_t byte_mask = 0xFF;
constexpr std::uint32_t byte_bits = 8;
constexpr std::uint32_t u16_mask = 0xFFFF;
constexpr std::uint32_t u16_bits = 16;

// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT: the sub-format GUID of float samples.
constexpr std::string_view float_sub_format{
    "\x03\x00\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71", 16};

// Writes little-endian values into a byte buffer.
class ByteWriter {
  public:
    explicit ByteWriter(unsigned char* bytes) noexcept : bytes_(bytes) {}

    void text(std::string_view chars) noexcept {
        std::memcpy(bytes_ + size_, chars.data(), chars.size());
        size_ += chars.size();
    }
    void u16(std::uint32_t value) noexcept {
        bytes_[size_++] = static_cast<unsigned char>(value & byte_mask);
        bytes_[size_++] = static_cast<unsigned char>((value >> byte_bits) & byte_mask);
    }
    void u32(std::uint32_t value) noexcept {
        u16(value & u16_mask);
        u16(value >> u16_bits);
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }

  private:
    unsigned char* bytes_;
    std::size_t size_ = 0;
};

// The open WAV file of one writer.
class WavWriter {
  public:
    WavWriter(std::string_view path, const rakit::audio::OutputLayout& layout) noexcept
        : path_(path), layout_(layout) {}
    // Only a writer that open() did not open fully still has its file here.
    // The writer never removes a file, because the path can be a link or a
    // device: the host deletes a file that is not complete.
    ~WavWriter() {
        if (file_ != nullptr) {
            std::fclose(file_);
        }
    }
    WavWriter(const WavWriter&) = delete;
    WavWriter& operator=(const WavWriter&) = delete;
    WavWriter(WavWriter&&) = delete;
    WavWriter& operator=(WavWriter&&) = delete;

    // Opens the file, in place of an earlier file at the path, and writes the
    // header. The C library keeps small writes in a buffer, so the header is
    // flushed: a path that cannot take the bytes gives its error here, not
    // later.
    [[nodiscard]] rkau_result open(std::uint32_t sample_rate) noexcept {
        if (path_.get() == nullptr) {
            return path_.error() == FileError::out_of_memory ? RKAU_ERROR_OUT_OF_MEMORY
                                                             : RKAU_ERROR_INVALID_ARGUMENT;
        }
        file_ = open_for_write(path_);
        if (file_ == nullptr) {
            return RKAU_ERROR_FILE_WRITE;
        }
        return write_header(sample_rate) && std::fflush(file_) == 0 ? RKAU_OK
                                                                    : RKAU_ERROR_FILE_WRITE;
    }

    rkau_result write(const float* frames, std::uint32_t frame_count) noexcept {
        if (failed_) {
            return RKAU_ERROR_FILE_WRITE;
        }
        const std::uint64_t samples = std::uint64_t{frame_count} * layout_.channel_count;
        if (samples * bytes_per_sample > max_data_bytes - data_bytes_) {
            failed_ = true;
            return RKAU_ERROR_FILE_WRITE;
        }
        // Change the samples to little-endian bytes in blocks, so that the
        // file is the same on each platform.
        constexpr std::size_t block_samples = 1024;
        std::array<unsigned char, block_samples * bytes_per_sample> bytes{};
        std::uint64_t done = 0;
        while (done < samples) {
            const auto count =
                static_cast<std::size_t>(std::min<std::uint64_t>(block_samples, samples - done));
            ByteWriter out(bytes.data());
            for (std::size_t i = 0; i < count; ++i) {
                out.u32(std::bit_cast<std::uint32_t>(frames[static_cast<std::size_t>(done) + i]));
            }
            if (!put(bytes.data(), out.size())) {
                return RKAU_ERROR_FILE_WRITE;
            }
            done += count;
        }
        data_bytes_ += samples * bytes_per_sample;
        return RKAU_OK;
    }

    // Writes the sizes into the header and closes the file.
    rkau_result close() noexcept {
        const auto data_size = static_cast<std::uint32_t>(data_bytes_);
        const auto frames = static_cast<std::uint32_t>(
            data_bytes_ / (std::uint64_t{layout_.channel_count} * bytes_per_sample));
        // After a failed write, put() fails, so the header keeps the sizes for
        // no data. Some readers (ffmpeg) then read to the end of the file, so
        // only the result code tells the host that the file is not complete.
        bool complete = patch(riff_size_offset, riff_size_base + data_size) &&
                        patch(fact_frames_offset, frames) && patch(data_size_offset, data_size);
        complete = std::fclose(file_) == 0 && complete;
        file_ = nullptr;
        return complete ? RKAU_OK : RKAU_ERROR_FILE_WRITE;
    }

  private:
    // Writes the header, with sizes for no frames.
    [[nodiscard]] bool write_header(std::uint32_t sample_rate) noexcept {
        std::array<unsigned char, header_size> bytes{};
        ByteWriter out(bytes.data());
        const std::uint32_t block_align = layout_.channel_count * bytes_per_sample;
        constexpr std::uint32_t format_size = 40;
        constexpr std::uint32_t format_extensible = 0xFFFE;
        constexpr std::uint32_t extension_size = 22;
        constexpr std::uint32_t bits = bytes_per_sample * 8;
        constexpr std::uint32_t fact_size = 4;
        out.text("RIFF");
        out.u32(riff_size_base);
        out.text("WAVEfmt ");
        out.u32(format_size);
        out.u16(format_extensible);
        out.u16(layout_.channel_count);
        out.u32(sample_rate);
        out.u32(sample_rate * block_align);
        out.u16(block_align);
        out.u16(bits);
        out.u16(extension_size);
        out.u16(bits);
        out.u32(layout_.channel_mask);
        out.text(float_sub_format);
        out.text("fact");
        out.u32(fact_size);
        out.u32(0);
        out.text("data");
        out.u32(0);
        return put(bytes.data(), out.size());
    }

    [[nodiscard]] bool put(const unsigned char* bytes, std::size_t size) noexcept {
        // After one failed write, write nothing more: the file is not
        // complete anyway.
        if (failed_ || std::fwrite(bytes, 1, size, file_) != size) {
            failed_ = true;
        }
        return !failed_;
    }

    [[nodiscard]] bool patch(long offset, std::uint32_t value) noexcept {
        std::array<unsigned char, 4> bytes{};
        ByteWriter out(bytes.data());
        out.u32(value);
        return std::fseek(file_, offset, SEEK_SET) == 0 && put(bytes.data(), out.size());
    }

    NativePath path_;
    std::FILE* file_ = nullptr;
    rakit::audio::OutputLayout layout_;
    std::uint64_t data_bytes_ = 0;
    bool failed_ = false;
};

rkau_desktop_wav_writer* to_handle(WavWriter* writer) noexcept {
    return reinterpret_cast<rkau_desktop_wav_writer*>(writer);
}

WavWriter* from_handle(rkau_desktop_wav_writer* writer) noexcept {
    return reinterpret_cast<WavWriter*>(writer);
}

} // namespace

extern "C" rkau_result rkau_desktop_wav_writer_create(const char* path, std::size_t path_length,
                                                      std::uint32_t sample_rate,
                                                      std::uint32_t channel_count,
                                                      rkau_desktop_wav_writer** out_writer) {
    if (out_writer == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_writer = nullptr;
    if (path == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const rakit::audio::OutputLayout* layout = rakit::audio::find_output_layout(channel_count);
    if (!rakit::audio::is_supported_sample_rate(sample_rate) || layout == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    auto* writer = new (std::nothrow) WavWriter(std::string_view(path, path_length), *layout);
    if (writer == nullptr) {
        return RKAU_ERROR_OUT_OF_MEMORY;
    }
    const rkau_result result = writer->open(sample_rate);
    if (result != RKAU_OK) {
        delete writer;
        return result;
    }
    *out_writer = to_handle(writer);
    return RKAU_OK;
}

extern "C" rkau_result rkau_desktop_wav_writer_write(rkau_desktop_wav_writer* writer,
                                                     const float* frames,
                                                     std::uint32_t frame_count) {
    if (writer == nullptr || (frames == nullptr && frame_count > 0)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    return from_handle(writer)->write(frames, frame_count);
}

extern "C" rkau_result rkau_desktop_wav_writer_close(rkau_desktop_wav_writer* writer) {
    if (writer == nullptr) {
        return RKAU_OK;
    }
    WavWriter* self = from_handle(writer);
    const rkau_result result = self->close();
    delete self;
    return result;
}
