#include "rakit_audio_desktop.h"

#include "core/output_format.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <string_view>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace {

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

// The speaker positions of the channel order of rkau_context_desc, as a
// WAVE_FORMAT_EXTENSIBLE channel mask: front left, front right, front
// center, low frequency, back left, back right (5.1), then side left and
// side right (7.1).
constexpr std::uint32_t mask_stereo = 0x3;
constexpr std::uint32_t mask_5_1 = 0x3F;
constexpr std::uint32_t mask_7_1 = 0x63F;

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

// A path as the file functions of the operating system take it: UTF-16 on
// Windows, UTF-8 with a terminating zero elsewhere, with `suffix` (ASCII) at
// the end. result() tells why the path is empty.
class NativePath {
  public:
    NativePath(std::string_view path, std::string_view suffix) noexcept {
        // A zero byte in the path would end the name early, so another file
        // could open.
        if (path.empty() || path.contains('\0')) {
            result_ = RKAU_ERROR_INVALID_ARGUMENT;
            return;
        }
#ifdef _WIN32
        // The narrow C functions of Windows use the code page of the system,
        // not UTF-8, so change the path to UTF-16.
        const int path_size = static_cast<int>(path.size());
        const int wide_size =
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), path_size, nullptr, 0);
        if (wide_size <= 0) {
            result_ = RKAU_ERROR_INVALID_ARGUMENT;
            return;
        }
        const std::size_t size = static_cast<std::size_t>(wide_size) + suffix.size();
        name_ = static_cast<wchar_t*>(std::malloc((size + 1) * sizeof(wchar_t)));
        if (name_ == nullptr) {
            result_ = RKAU_ERROR_OUT_OF_MEMORY;
            return;
        }
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), path_size, name_,
                            wide_size);
        std::copy(suffix.begin(), suffix.end(), name_ + wide_size);
        name_[size] = L'\0';
#else
        const std::size_t size = path.size() + suffix.size();
        name_ = static_cast<char*>(std::malloc(size + 1));
        if (name_ == nullptr) {
            result_ = RKAU_ERROR_OUT_OF_MEMORY;
            return;
        }
        std::memcpy(name_, path.data(), path.size());
        std::memcpy(name_ + path.size(), suffix.data(), suffix.size());
        name_[size] = '\0';
#endif
    }
    ~NativePath() { std::free(name_); }
    NativePath(const NativePath&) = delete;
    NativePath& operator=(const NativePath&) = delete;
    NativePath(NativePath&&) = delete;
    NativePath& operator=(NativePath&&) = delete;

#ifdef _WIN32
    [[nodiscard]] const wchar_t* get() const noexcept { return name_; }
#else
    [[nodiscard]] const char* get() const noexcept { return name_; }
#endif
    // RKAU_OK, or why the path is empty.
    [[nodiscard]] rkau_result result() const noexcept { return result_; }

  private:
#ifdef _WIN32
    wchar_t* name_ = nullptr;
#else
    char* name_ = nullptr;
#endif
    rkau_result result_ = RKAU_OK;
};

// Opens a file for binary write. Gives null when the operating system cannot
// open it.
std::FILE* open_for_write(const NativePath& name) noexcept {
#ifdef _WIN32
    std::FILE* file = nullptr;
    if (_wfopen_s(&file, name.get(), L"wb") != 0) {
        file = nullptr;
    }
    return file;
#else
    return std::fopen(name.get(), "wb");
#endif
}

void remove_file(const NativePath& name) noexcept {
#ifdef _WIN32
    _wremove(name.get());
#else
    std::remove(name.get());
#endif
}

// Gives `source` the name `target`, in place of a file that has that name.
[[nodiscard]] bool replace_file(const NativePath& source, const NativePath& target) noexcept {
#ifdef _WIN32
    return MoveFileExW(source.get(), target.get(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
    return std::rename(source.get(), target.get()) == 0;
#endif
}

std::uint32_t channel_mask(std::uint32_t channel_count) noexcept {
    switch (channel_count) {
    case rakit::audio::surround_5_1_channels:
        return mask_5_1;
    case rakit::audio::surround_7_1_channels:
        return mask_7_1;
    default:
        return mask_stereo;
    }
}

// The open WAV file of one writer. It writes to a partial file next to the
// path, and gives it the name of the path only when the file is complete, so
// that a render that fails never replaces an earlier file.
class WavWriter {
  public:
    WavWriter(std::string_view path, std::uint32_t channel_count) noexcept
        : path_(path, ""), partial_path_(path, ".partial"), channel_count_(channel_count) {}
    ~WavWriter() {
        if (file_ != nullptr) {
            std::fclose(file_);
            remove_file(partial_path_);
        }
    }
    WavWriter(const WavWriter&) = delete;
    WavWriter& operator=(const WavWriter&) = delete;
    WavWriter(WavWriter&&) = delete;
    WavWriter& operator=(WavWriter&&) = delete;

    // Opens the partial file and writes the header. The C library keeps
    // small writes in a buffer, so the header is flushed: a path that cannot
    // take the bytes gives its error here, not later.
    [[nodiscard]] rkau_result open(std::uint32_t sample_rate) noexcept {
        if (path_.result() != RKAU_OK) {
            return path_.result();
        }
        if (partial_path_.result() != RKAU_OK) {
            return partial_path_.result();
        }
        file_ = open_for_write(partial_path_);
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
        const std::uint64_t samples = std::uint64_t{frame_count} * channel_count_;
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

    // Writes the sizes into the header, closes the file and gives it the name
    // of the path. On failure, removes the partial file.
    rkau_result close() noexcept {
        const auto data_size = static_cast<std::uint32_t>(data_bytes_);
        const auto frames = static_cast<std::uint32_t>(
            data_bytes_ / (std::uint64_t{channel_count_} * bytes_per_sample));
        // After a failed write, put() fails, so nothing more is written.
        bool complete = patch(riff_size_offset, riff_size_base + data_size) &&
                        patch(fact_frames_offset, frames) && patch(data_size_offset, data_size);
        complete = std::fclose(file_) == 0 && complete;
        file_ = nullptr;
        complete = complete && replace_file(partial_path_, path_);
        if (!complete) {
            remove_file(partial_path_);
            return RKAU_ERROR_FILE_WRITE;
        }
        return RKAU_OK;
    }

  private:
    // Writes the header, with sizes for no frames.
    [[nodiscard]] bool write_header(std::uint32_t sample_rate) noexcept {
        std::array<unsigned char, header_size> bytes{};
        ByteWriter out(bytes.data());
        const std::uint32_t block_align = channel_count_ * bytes_per_sample;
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
        out.u16(channel_count_);
        out.u32(sample_rate);
        out.u32(sample_rate * block_align);
        out.u16(block_align);
        out.u16(bits);
        out.u16(extension_size);
        out.u16(bits);
        out.u32(channel_mask(channel_count_));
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
    NativePath partial_path_;
    std::FILE* file_ = nullptr;
    std::uint32_t channel_count_;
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
    if (!rakit::audio::is_supported_sample_rate(sample_rate) ||
        !rakit::audio::is_supported_channel_count(channel_count)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    auto* writer = new (std::nothrow) WavWriter(std::string_view(path, path_length), channel_count);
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
