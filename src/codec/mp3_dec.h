/*
 * The interface of mp3_dec.c, which builds the minimp3 decoder, for the MP3
 * code of the codec module. A build with the build option RKAU_MP3 at 0
 * (src/rkau_build_options.h) has none of these functions.
 *
 * Each function takes one whole frame, whose size its header gives. The caller
 * finds the frames, so the decoder never searches for one.
 */
#ifndef RAKIT_AUDIO_CODEC_MP3_DEC_H
#define RAKIT_AUDIO_CODEC_MP3_DEC_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* NOLINTBEGIN(cppcoreguidelines-macro-usage): C has no constexpr. */
/* The bytes of a frame header. */
#define RAKIT_AUDIO_MP3_HEADER_SIZE 4
/* The most samples that a frame gives: 1152 for each of 2 channels. */
#define RAKIT_AUDIO_MP3_MAX_SAMPLES 2304
/* The most bytes that a frame can use from the frames before it. */
#define RAKIT_AUDIO_MP3_RESERVOIR_SIZE 511
/* NOLINTEND(cppcoreguidelines-macro-usage) */

/* What the header of a frame tells. */
typedef struct RakitAudioMp3Header {
    /* The bytes of the frame, with its header. */
    unsigned int size;
    /* The samples of one channel: 1152 for MPEG 1, else 576. */
    unsigned int frame_count;
    unsigned int sample_rate;
    unsigned int channel_count;
    unsigned int bits_per_second;
    /* The bytes of the header, its checksum and the side information. The rest
       of the frame is main data. A frame is always larger than this. */
    unsigned int side_end;
} RakitAudioMp3Header;

/* What the side information of a frame tells. */
typedef struct RakitAudioMp3Side {
    /* The frame uses the last bytes of the main data before it: so many. */
    unsigned int bytes_before;
    /* The bytes of main data that the frame uses, with the ones before it. */
    unsigned int bytes_used;
} RakitAudioMp3Side;

/* Reads the RAKIT_AUDIO_MP3_HEADER_SIZE bytes at `bytes`. Gives 0 when they are
   no header of an MPEG 1, 2 or 2.5 Layer III frame with a bit rate. */
int rakit_audio_mp3_read_header(const unsigned char* bytes, RakitAudioMp3Header* out);

/* Reads the side information of a frame. Gives 0 when it is broken: the frame
   does not decode. */
int rakit_audio_mp3_read_side(const unsigned char* frame, int size, RakitAudioMp3Side* out);

/* The bytes of a decoder. It needs the alignment of a float. */
size_t rakit_audio_mp3_state_size(void);

/* Makes a decoder that knows no frame before the next one. */
void rakit_audio_mp3_reset(void* state);

/* Gives the main data of a frame to the frames after it, with no decode. */
void rakit_audio_mp3_feed(void* state, const unsigned char* frame, int size);

/* The count of the samples that rakit_audio_mp3_decode() would give now. */
int rakit_audio_mp3_peek(const void* state, const unsigned char* frame, int size);

/* Moves on over a frame as rakit_audio_mp3_decode() does, with the same result
   but no samples: the frames right after it give wrong ones. */
int rakit_audio_mp3_skip(void* state, const unsigned char* frame, int size);

/* Decodes a frame to interleaved samples and gives their count for one channel.
   Gives 0 when the frame is broken or needs main data that the decoder does not
   have. The frame after it then starts as after rakit_audio_mp3_reset(), but the
   decoder keeps the main data of a frame that is not broken. `samples` has room
   for RAKIT_AUDIO_MP3_MAX_SAMPLES. */
int rakit_audio_mp3_decode(void* state, const unsigned char* frame, int size, float* samples);

#ifdef __cplusplus
}
#endif

#endif
