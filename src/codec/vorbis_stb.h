/*
 * The interface of vorbis_stb.c, which builds the stb_vorbis decoder, for
 * the Vorbis code of the codec module.
 *
 * A decoder is a state of rakit_audio_vorbis_state_size() bytes, its setup
 * tables and its sample buffers. rakit_audio_vorbis_open() puts all three in
 * one work memory. The tables never change after it, so more states can use
 * them, each with its own buffers (rakit_audio_vorbis_attach).
 */
#ifndef RAKIT_AUDIO_CODEC_VORBIS_STB_H
#define RAKIT_AUDIO_CODEC_VORBIS_STB_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* An inverse MDCT in place of the one of stb_vorbis (codec/mdct.hpp). */
typedef struct RakitAudioVorbisMdct {
    /* Writes the tables for blocks of `size` samples: `size` / 2 floats to
       `rotations` and at most `size` / 2 floats to `turns`. */
    void (*make_tables)(int size, float* rotations, float* turns);
    /* Makes the `size` samples of a block from the `size` / 2 values of its
       spectrum at `samples`, in place. `size` is a power of two from 64 to
       8192, and `work` has `size` / 2 floats. */
    void (*transform)(const float* rotations, const float* turns, float* samples, int size,
                      float* work);
} RakitAudioVorbisMdct;

size_t rakit_audio_vorbis_state_size(void);

/* Opens a decoder in `memory` over the header packets at the start of
   `data`. It uses `mdct`, which must stay valid, or the transform of stb_vorbis
   when `mdct` is null. Gives null and an error code of stb_vorbis on failure. */
void* rakit_audio_vorbis_open(const unsigned char* data, int size, void* memory, int memory_size,
                              const RakitAudioVorbisMdct* mdct, int* out_used, int* out_error);

void rakit_audio_vorbis_info(void* decoder, int* out_channels, unsigned int* out_sample_rate);

/* Decodes the next packet and gives the bytes that it used: 0 with no
   frames when the packet is not complete. */
int rakit_audio_vorbis_decode(void* decoder, const unsigned char* data, int size,
                              float*** out_channels, int* out_frames, int* out_error);

/* Moves on over the next packet as rakit_audio_vorbis_decode() does, with
   the same result for the bytes and the frames, but does not decode its
   audio. The packet after it needs the audio of this packet, so decode the
   last packet before the one to play. `out_early` gets the frames after the
   middle of the packet: the position of an Ogg page is the middle of the last
   packet that ends in it. */
int rakit_audio_vorbis_skip(void* decoder, const unsigned char* data, int size, int* out_frames,
                            int* out_early);

void rakit_audio_vorbis_save(const void* decoder, void* state);
void rakit_audio_vorbis_restore(void* decoder, const void* state);

/* Makes `state` use the setup tables of `setup`, a decoder that opened with
   the same identification and setup headers. */
void rakit_audio_vorbis_share(void* state, const void* setup);

/* The bytes of the sample buffers of a decoder with the state `state`, in
   multiples of 16. */
size_t rakit_audio_vorbis_buffer_size(const void* state);

/* Makes `decoder` a copy of `state` with sample buffers of its own in
   `buffers`, which has rakit_audio_vorbis_buffer_size() bytes and an
   alignment of 16. */
void rakit_audio_vorbis_attach(void* decoder, const void* state, void* buffers);

/* Gives 1 and the place of `decoder` when its next packet starts a page and
   the decoder needs no more than its place to go on there, else 0. The place
   is the sample position and the length of the last packet. */
int rakit_audio_vorbis_get_place(const void* decoder, int64_t* out_sample,
                                 int32_t* out_previous_length);

/* Moves a decoder that decoded nothing to a place, so that it takes bytes
   from that page on. */
void rakit_audio_vorbis_set_place(void* decoder, int64_t sample, int32_t previous_length);

#ifdef __cplusplus
}
#endif

#endif
