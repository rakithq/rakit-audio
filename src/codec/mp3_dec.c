/*
 * Builds the minimp3 decoder (third_party/minimp3, ADR 0028) for the MP3 code
 * of the codec module (mp3_file.cpp), and gives it a small interface.
 *
 * minimp3 uses no heap, and the settings below leave out its static state that
 * changes. minimp3.h itself stays the same as upstream.
 */

#include "rkau_build_options.h"

#include "codec/mp3_dec.h"

#if RKAU_MP3

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Names with the prefix of the library, so that a game that links its own
   copy of minimp3 gets no duplicate symbols. */
#define mp3dec_init rakit_audio_mp3dec_init
#define mp3dec_decode_frame rakit_audio_mp3dec_decode_frame
#define mp3dec_f32_to_s16 rakit_audio_mp3dec_f32_to_s16

#define MINIMP3_ONLY_MP3
#define MINIMP3_FLOAT_OUTPUT
/* The SIMD instructions that each processor of the target has
   (docs/adr/0026-own-simd-layer.md). On other processors minimp3 looks for them
   at run time and keeps the result in static state. */
#if !RKAU_SIMD || !(defined(__x86_64__) || (defined(_M_X64) && !defined(_M_ARM64EC)) ||            \
                    defined(__aarch64__) || defined(_M_ARM64))
#define MINIMP3_NO_SIMD
#endif
#define MINIMP3_IMPLEMENTATION
#include "../../third_party/minimp3/minimp3.h"

/* The number of the bytes of the checksum after the header. */
static unsigned int rakit_audio_mp3_checksum_size(const unsigned char* header) {
    return HDR_IS_CRC(header) ? 2 : 0;
}

int rakit_audio_mp3_read_header(const unsigned char* bytes, RakitAudioMp3Header* out) {
    const int layer_3 = 1;
    unsigned int side_size;
    /* A frame in free format has no bit rate in its header. */
    if (!hdr_valid(bytes) || HDR_GET_LAYER(bytes) != layer_3 || HDR_IS_FREE_FORMAT(bytes)) {
        return 0;
    }
    if (HDR_TEST_MPEG1(bytes)) {
        side_size = HDR_IS_MONO(bytes) ? 17 : 32;
    } else {
        side_size = HDR_IS_MONO(bytes) ? 9 : 17;
    }
    out->size = (unsigned int)(hdr_frame_bytes(bytes, 0) + hdr_padding(bytes));
    out->frame_count = hdr_frame_samples(bytes);
    out->sample_rate = hdr_sample_rate_hz(bytes);
    out->channel_count = HDR_IS_MONO(bytes) ? 1 : 2;
    out->bits_per_second = hdr_bitrate_kbps(bytes) * 1000;
    out->side_end = RAKIT_AUDIO_MP3_HEADER_SIZE + rakit_audio_mp3_checksum_size(bytes) + side_size;
    return 1;
}

int rakit_audio_mp3_read_side(const unsigned char* frame, int size, RakitAudioMp3Side* out) {
    /* As mp3dec_decode_frame() reads it. */
    const int count = (HDR_IS_MONO(frame) ? 1 : 2) * (HDR_TEST_MPEG1(frame) ? 2 : 1);
    L3_gr_info_t granules[4];
    bs_t bits;
    int before;
    unsigned int used = 0;
    int i;
    bs_init(&bits, frame + RAKIT_AUDIO_MP3_HEADER_SIZE, size - RAKIT_AUDIO_MP3_HEADER_SIZE);
    bits.pos = (int)rakit_audio_mp3_checksum_size(frame) * 8;
    before = L3_read_side_info(&bits, granules, frame);
    if (before < 0 || bits.pos > bits.limit) {
        return 0;
    }
    for (i = 0; i < count; ++i) {
        used += granules[i].part_23_length;
    }
    out->bytes_before = (unsigned int)before;
    out->bytes_used = (used + 7) / 8;
    return 1;
}

size_t rakit_audio_mp3_state_size(void) {
    return sizeof(mp3dec_t);
}

void rakit_audio_mp3_reset(void* state) {
    memset(state, 0, sizeof(mp3dec_t));
}

void rakit_audio_mp3_feed(void* state, const unsigned char* frame, int size) {
    mp3dec_t* decoder = (mp3dec_t*)state;
    const int room = MAX_BITRESERVOIR_BYTES;
    RakitAudioMp3Header header;
    int count;
    int kept;
    if (!rakit_audio_mp3_read_header(frame, &header)) {
        return;
    }
    count = size - (int)header.side_end;
    if (count >= room) {
        memcpy(decoder->reserv_buf, frame + size - room, (size_t)room);
        decoder->reserv = room;
        return;
    }
    kept = MINIMP3_MIN(decoder->reserv, room - count);
    memmove(decoder->reserv_buf, decoder->reserv_buf + decoder->reserv - kept, (size_t)kept);
    memcpy(decoder->reserv_buf + kept, frame + header.side_end, (size_t)count);
    decoder->reserv = kept + count;
}

int rakit_audio_mp3_peek(const void* state, const unsigned char* frame, int size) {
    const mp3dec_t* decoder = (const mp3dec_t*)state;
    RakitAudioMp3Header header;
    RakitAudioMp3Side side;
    return rakit_audio_mp3_read_header(frame, &header) &&
                   rakit_audio_mp3_read_side(frame, size, &side) &&
                   (int)side.bytes_before <= decoder->reserv
               ? (int)header.frame_count
               : 0;
}

int rakit_audio_mp3_skip(void* state, const unsigned char* frame, int size) {
    mp3dec_t* decoder = (mp3dec_t*)state;
    RakitAudioMp3Header header;
    RakitAudioMp3Side side;
    int sounds;
    int before;
    int count;
    int rest;
    int kept;
    if (!rakit_audio_mp3_read_header(frame, &header) ||
        !rakit_audio_mp3_read_side(frame, size, &side)) {
        rakit_audio_mp3_reset(state);
        return 0;
    }
    /* The main data that the decoder reads for this frame, and what stays of it
       (L3_save_reservoir()). */
    sounds = (int)side.bytes_before <= decoder->reserv;
    before = sounds ? (int)side.bytes_before : decoder->reserv;
    count = size - (int)header.side_end;
    rest = before + count - (sounds ? (int)side.bytes_used : 0);
    rest = MINIMP3_MIN(MINIMP3_MAX(rest, 0), MAX_BITRESERVOIR_BYTES);
    count = MINIMP3_MIN(count, rest);
    kept = rest - count;
    memmove(decoder->reserv_buf, decoder->reserv_buf + decoder->reserv - kept, (size_t)kept);
    memcpy(decoder->reserv_buf + kept, frame + size - count, (size_t)count);
    decoder->reserv = rest;
    return sounds ? (int)header.frame_count : 0;
}

int rakit_audio_mp3_decode(void* state, const unsigned char* frame, int size, float* samples) {
    mp3dec_t* decoder = (mp3dec_t*)state;
    mp3dec_frame_info_t info;
    RakitAudioMp3Side side;
    int count;
    /* With the header of this frame as the last one, minimp3 takes the frame as
       it is: it does not search, and it does not clear its state. */
    memcpy(decoder->header, frame, RAKIT_AUDIO_MP3_HEADER_SIZE);
    count = mp3dec_decode_frame(decoder, frame, size, samples, &info);
    if (count == 0) {
        if (rakit_audio_mp3_read_side(frame, size, &side)) {
            memset(decoder->mdct_overlap, 0, sizeof(decoder->mdct_overlap));
            memset(decoder->qmf_state, 0, sizeof(decoder->qmf_state));
        } else {
            rakit_audio_mp3_reset(state);
        }
    }
    return count;
}

#endif
