/*
 * Builds the stb_vorbis decoder (third_party/stb_vorbis, ADR 0008) for the
 * Vorbis decoder of the codec module (vorbis.cpp), and gives vorbis.cpp a
 * small interface to it.
 *
 * The core must not use the C heap or static state that changes
 * (docs/coding-conventions.md, section 3). stb_vorbis gets all memory from
 * the work buffer that each decoder gets (stb_vorbis_alloc), but its code
 * still names malloc, free, alloca and qsort (and qsort of some C libraries
 * calls malloc). The macros below replace each of them before the include,
 * so that the object file has no reference to the C heap: the heap check
 * test proves it. stb_vorbis.c itself stays the same as upstream.
 *
 * A build with the build option RKAU_VORBIS at 0 (src/rkau_build_options.h) has
 * no stb_vorbis: see the end of the file.
 */

#include "rkau_build_options.h"

#include "codec/vorbis_stb.h"

#if RKAU_VORBIS

/* All C headers that stb_vorbis.c includes come first, so that the macros
   below do not change their declarations. */
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(_MSC_VER) || defined(__MINGW32__)
#include <malloc.h>
#endif
#if defined(__linux__) || defined(__linux) || defined(__sun__) || defined(__EMSCRIPTEN__) ||       \
    defined(__NEWLIB__)
#include <alloca.h>
#endif

/* Only the push API, which reads blocks from the caller. One decoder plays
   1 or 2 channels, and a file with more channels fails to open. */
#define STB_VORBIS_NO_PULLDATA_API
#define STB_VORBIS_NO_COMMENTS
#define STB_VORBIS_MAX_CHANNELS 2

/* Names with the prefix of the library, so that a game that links its own
   copy of stb_vorbis gets no duplicate symbols. */
#define stb_vorbis_close rakit_audio_stb_vorbis_close
#define stb_vorbis_decode_frame_pushdata rakit_audio_stb_vorbis_decode_frame_pushdata
#define stb_vorbis_flush_pushdata rakit_audio_stb_vorbis_flush_pushdata
#define stb_vorbis_get_error rakit_audio_stb_vorbis_get_error
#define stb_vorbis_get_file_offset rakit_audio_stb_vorbis_get_file_offset
#define stb_vorbis_get_info rakit_audio_stb_vorbis_get_info
#define stb_vorbis_get_playback_sample_offset rakit_audio_stb_vorbis_get_playback_sample_offset
#define stb_vorbis_get_playback_sample_offset64 rakit_audio_stb_vorbis_get_playback_sample_offset64
#define stb_vorbis_get_sample_offset rakit_audio_stb_vorbis_get_sample_offset
#define stb_vorbis_get_sample_offset64 rakit_audio_stb_vorbis_get_sample_offset64
#define stb_vorbis_open_pushdata rakit_audio_stb_vorbis_open_pushdata

/* Each decoder has a work buffer, so stb_vorbis never takes these paths. A
   null result makes it report VORBIS_outofmem. */
static void* rakit_audio_vorbis_no_memory(size_t size) {
    (void)size;
    return NULL;
}
#undef alloca
#define alloca(size) rakit_audio_vorbis_no_memory(size)
#define malloc(size) rakit_audio_vorbis_no_memory(size)
#define free(pointer) ((void)(pointer))

/* A heap sort in place, for the qsort calls of stb_vorbis: no memory, and
   O(n log n) also for the large code books of a broken file. */
static void rakit_audio_vorbis_swap(unsigned char* a, unsigned char* b, size_t size) {
    size_t i;
    for (i = 0; i < size; ++i) {
        const unsigned char byte = a[i];
        a[i] = b[i];
        b[i] = byte;
    }
}

static void rakit_audio_vorbis_sift_down(unsigned char* items, size_t root, size_t count,
                                         size_t size, int (*compare)(const void*, const void*)) {
    for (;;) {
        size_t largest = root;
        const size_t left = (2 * root) + 1;
        const size_t right = left + 1;
        if (left < count && compare(items + (left * size), items + (largest * size)) > 0) {
            largest = left;
        }
        if (right < count && compare(items + (right * size), items + (largest * size)) > 0) {
            largest = right;
        }
        if (largest == root) {
            return;
        }
        rakit_audio_vorbis_swap(items + (root * size), items + (largest * size), size);
        root = largest;
    }
}

static void rakit_audio_vorbis_sort(void* base, size_t count, size_t size,
                                    int (*compare)(const void*, const void*)) {
    unsigned char* items = (unsigned char*)base;
    size_t index;
    if (count < 2) {
        return;
    }
    for (index = count / 2; index-- > 0;) {
        rakit_audio_vorbis_sift_down(items, index, count, size, compare);
    }
    for (index = count - 1; index > 0; --index) {
        rakit_audio_vorbis_swap(items, items + (index * size), size);
        rakit_audio_vorbis_sift_down(items, 0, index, size, compare);
    }
}
#define qsort rakit_audio_vorbis_sort

/* stb_vorbis fills a static CRC table at each open, which is static state
   that changes, and a data race when two contexts open decoders on two
   threads. This definition gives the table its values at compile time, and
   the declaration in stb_vorbis.c ("static uint32 crc_table[256];") is then
   only a tentative definition of the same table (C11 6.9.2). The macro
   renames the definition of crc32_init to an unused function and its call
   to a function that does nothing, so that nothing writes the table. */
static unsigned int crc_table[256] = {
    0x00000000U, 0x04C11DB7U, 0x09823B6EU, 0x0D4326D9U, 0x130476DCU, 0x17C56B6BU, 0x1A864DB2U,
    0x1E475005U, 0x2608EDB8U, 0x22C9F00FU, 0x2F8AD6D6U, 0x2B4BCB61U, 0x350C9B64U, 0x31CD86D3U,
    0x3C8EA00AU, 0x384FBDBDU, 0x4C11DB70U, 0x48D0C6C7U, 0x4593E01EU, 0x4152FDA9U, 0x5F15ADACU,
    0x5BD4B01BU, 0x569796C2U, 0x52568B75U, 0x6A1936C8U, 0x6ED82B7FU, 0x639B0DA6U, 0x675A1011U,
    0x791D4014U, 0x7DDC5DA3U, 0x709F7B7AU, 0x745E66CDU, 0x9823B6E0U, 0x9CE2AB57U, 0x91A18D8EU,
    0x95609039U, 0x8B27C03CU, 0x8FE6DD8BU, 0x82A5FB52U, 0x8664E6E5U, 0xBE2B5B58U, 0xBAEA46EFU,
    0xB7A96036U, 0xB3687D81U, 0xAD2F2D84U, 0xA9EE3033U, 0xA4AD16EAU, 0xA06C0B5DU, 0xD4326D90U,
    0xD0F37027U, 0xDDB056FEU, 0xD9714B49U, 0xC7361B4CU, 0xC3F706FBU, 0xCEB42022U, 0xCA753D95U,
    0xF23A8028U, 0xF6FB9D9FU, 0xFBB8BB46U, 0xFF79A6F1U, 0xE13EF6F4U, 0xE5FFEB43U, 0xE8BCCD9AU,
    0xEC7DD02DU, 0x34867077U, 0x30476DC0U, 0x3D044B19U, 0x39C556AEU, 0x278206ABU, 0x23431B1CU,
    0x2E003DC5U, 0x2AC12072U, 0x128E9DCFU, 0x164F8078U, 0x1B0CA6A1U, 0x1FCDBB16U, 0x018AEB13U,
    0x054BF6A4U, 0x0808D07DU, 0x0CC9CDCAU, 0x7897AB07U, 0x7C56B6B0U, 0x71159069U, 0x75D48DDEU,
    0x6B93DDDBU, 0x6F52C06CU, 0x6211E6B5U, 0x66D0FB02U, 0x5E9F46BFU, 0x5A5E5B08U, 0x571D7DD1U,
    0x53DC6066U, 0x4D9B3063U, 0x495A2DD4U, 0x44190B0DU, 0x40D816BAU, 0xACA5C697U, 0xA864DB20U,
    0xA527FDF9U, 0xA1E6E04EU, 0xBFA1B04BU, 0xBB60ADFCU, 0xB6238B25U, 0xB2E29692U, 0x8AAD2B2FU,
    0x8E6C3698U, 0x832F1041U, 0x87EE0DF6U, 0x99A95DF3U, 0x9D684044U, 0x902B669DU, 0x94EA7B2AU,
    0xE0B41DE7U, 0xE4750050U, 0xE9362689U, 0xEDF73B3EU, 0xF3B06B3BU, 0xF771768CU, 0xFA325055U,
    0xFEF34DE2U, 0xC6BCF05FU, 0xC27DEDE8U, 0xCF3ECB31U, 0xCBFFD686U, 0xD5B88683U, 0xD1799B34U,
    0xDC3ABDEDU, 0xD8FBA05AU, 0x690CE0EEU, 0x6DCDFD59U, 0x608EDB80U, 0x644FC637U, 0x7A089632U,
    0x7EC98B85U, 0x738AAD5CU, 0x774BB0EBU, 0x4F040D56U, 0x4BC510E1U, 0x46863638U, 0x42472B8FU,
    0x5C007B8AU, 0x58C1663DU, 0x558240E4U, 0x51435D53U, 0x251D3B9EU, 0x21DC2629U, 0x2C9F00F0U,
    0x285E1D47U, 0x36194D42U, 0x32D850F5U, 0x3F9B762CU, 0x3B5A6B9BU, 0x0315D626U, 0x07D4CB91U,
    0x0A97ED48U, 0x0E56F0FFU, 0x1011A0FAU, 0x14D0BD4DU, 0x19939B94U, 0x1D528623U, 0xF12F560EU,
    0xF5EE4BB9U, 0xF8AD6D60U, 0xFC6C70D7U, 0xE22B20D2U, 0xE6EA3D65U, 0xEBA91BBCU, 0xEF68060BU,
    0xD727BBB6U, 0xD3E6A601U, 0xDEA580D8U, 0xDA649D6FU, 0xC423CD6AU, 0xC0E2D0DDU, 0xCDA1F604U,
    0xC960EBB3U, 0xBD3E8D7EU, 0xB9FF90C9U, 0xB4BCB610U, 0xB07DABA7U, 0xAE3AFBA2U, 0xAAFBE615U,
    0xA7B8C0CCU, 0xA379DD7BU, 0x9B3660C6U, 0x9FF77D71U, 0x92B45BA8U, 0x9675461FU, 0x8832161AU,
    0x8CF30BADU, 0x81B02D74U, 0x857130C3U, 0x5D8A9099U, 0x594B8D2EU, 0x5408ABF7U, 0x50C9B640U,
    0x4E8EE645U, 0x4A4FFBF2U, 0x470CDD2BU, 0x43CDC09CU, 0x7B827D21U, 0x7F436096U, 0x7200464FU,
    0x76C15BF8U, 0x68860BFDU, 0x6C47164AU, 0x61043093U, 0x65C52D24U, 0x119B4BE9U, 0x155A565EU,
    0x18197087U, 0x1CD86D30U, 0x029F3D35U, 0x065E2082U, 0x0B1D065BU, 0x0FDC1BECU, 0x3793A651U,
    0x3352BBE6U, 0x3E119D3FU, 0x3AD08088U, 0x2497D08DU, 0x2056CD3AU, 0x2D15EBE3U, 0x29D4F654U,
    0xC5A92679U, 0xC1683BCEU, 0xCC2B1D17U, 0xC8EA00A0U, 0xD6AD50A5U, 0xD26C4D12U, 0xDF2F6BCBU,
    0xDBEE767CU, 0xE3A1CBC1U, 0xE760D676U, 0xEA23F0AFU, 0xEEE2ED18U, 0xF0A5BD1DU, 0xF464A0AAU,
    0xF9278673U, 0xFDE69BC4U, 0x89B8FD09U, 0x8D79E0BEU, 0x803AC667U, 0x84FBDBD0U, 0x9ABC8BD5U,
    0x9E7D9662U, 0x933EB0BBU, 0x97FFAD0CU, 0xAFB010B1U, 0xAB710D06U, 0xA6322BDFU, 0xA2F33668U,
    0xBCB4666DU, 0xB8757BDAU, 0xB5365D03U, 0xB1F740B4U,
};
static void rakit_audio_vorbis_crc_(void) {}
#define crc32_init(...) rakit_audio_vorbis_crc_##__VA_ARGS__()

/* The decode calls the inverse MDCT of the library, which goes on to the one of
   stb_vorbis for a decoder without tables of its own. stb_vorbis.c has one
   definition and one call of inverse_mdct(). The macro tells them apart by the
   second argument: "int n" in the definition and "n" in the call. */
struct stb_vorbis;
static void rakit_audio_vorbis_inverse_mdct(float* samples, int size, struct stb_vorbis* f,
                                            int block);
#define RAKIT_AUDIO_VORBIS_MDCT_int rakit_audio_vorbis_stb_mdct,
#define RAKIT_AUDIO_VORBIS_MDCT_n rakit_audio_vorbis_inverse_mdct,
#define RAKIT_AUDIO_VORBIS_EXPAND(x) x
#define RAKIT_AUDIO_VORBIS_FIRST(first, ...) first
#define RAKIT_AUDIO_VORBIS_PICK(...)                                                               \
    RAKIT_AUDIO_VORBIS_EXPAND(RAKIT_AUDIO_VORBIS_FIRST(__VA_ARGS__))
#define inverse_mdct(buffer, size, f, block)                                                       \
    RAKIT_AUDIO_VORBIS_PICK(RAKIT_AUDIO_VORBIS_MDCT_##size, 0)(buffer, size, f, block)

#include "../../third_party/stb_vorbis/stb_vorbis.c"

/* Puts the tables of `mdct` in the place of the ones of stb_vorbis, which are
   as large or larger. A decoder with them has no bit_reverse table, and its
   table C keeps the address of `mdct`. */
static void rakit_audio_vorbis_use_mdct(stb_vorbis* f, const RakitAudioVorbisMdct* mdct) {
    int i;
    for (i = 0; i < 2; ++i) {
        mdct->make_tables(f->blocksize[i], f->A[i], f->B[i]);
        memcpy(f->C[i], &mdct, sizeof(mdct));
        f->bit_reverse[i] = NULL;
    }
}

static void rakit_audio_vorbis_inverse_mdct(float* samples, int size, stb_vorbis* f, int block) {
    if (f->bit_reverse[block] != NULL) {
        rakit_audio_vorbis_stb_mdct(samples, size, f, block);
    } else {
        /* The same temporary memory as the transform of stb_vorbis takes. */
        const int place = temp_alloc_save(f);
        float* work = (float*)temp_alloc(f, (size >> 1) * (int)sizeof(float));
        const RakitAudioVorbisMdct* mdct;
        memcpy(&mdct, f->C[block], sizeof(mdct));
        mdct->transform(f->A[block], f->B[block], samples, size, work);
        temp_alloc_restore(f, place);
    }
}

/* The interface of vorbis_stb.h. */

size_t rakit_audio_vorbis_state_size(void) {
    return sizeof(stb_vorbis);
}

void* rakit_audio_vorbis_open(const unsigned char* data, int size, void* memory, int memory_size,
                              const RakitAudioVorbisMdct* mdct, int* out_used, int* out_error) {
    stb_vorbis* decoder;
    stb_vorbis_alloc buffer;
    buffer.alloc_buffer = (char*)memory;
    buffer.alloc_buffer_length_in_bytes = memory_size;
    *out_used = 0;
    *out_error = 0;
    decoder = stb_vorbis_open_pushdata(data, size, out_used, out_error, &buffer);
    if (decoder != NULL && mdct != NULL) {
        rakit_audio_vorbis_use_mdct(decoder, mdct);
    }
    return decoder;
}

void rakit_audio_vorbis_info(void* decoder, int* out_channels, unsigned int* out_sample_rate) {
    const stb_vorbis_info info = stb_vorbis_get_info((stb_vorbis*)decoder);
    *out_channels = info.channels;
    *out_sample_rate = info.sample_rate;
}

int rakit_audio_vorbis_decode(void* decoder, const unsigned char* data, int size,
                              float*** out_channels, int* out_frames, int* out_error) {
    int channels = 0;
    int used;
    *out_frames = 0;
    *out_channels = NULL;
    used = stb_vorbis_decode_frame_pushdata((stb_vorbis*)decoder, data, size, &channels,
                                            out_channels, out_frames);
    *out_error = stb_vorbis_get_error((stb_vorbis*)decoder);
    return used;
}

void rakit_audio_vorbis_save(const void* decoder, void* state) {
    memcpy(state, decoder, sizeof(stb_vorbis));
}

void rakit_audio_vorbis_restore(void* decoder, const void* state) {
    memcpy(decoder, state, sizeof(stb_vorbis));
}

/* The part of vorbis_decode_packet_rest() and vorbis_finish_frame() that
   counts samples: the same steps without the audio. Gives the frames that
   the packet gives. */
static int rakit_audio_vorbis_count(stb_vorbis* f, int blockflag, int left_start, int right_start,
                                    int right_end) {
    const int size = f->blocksize[blockflag];
    const int half = size >> 1;
    int length = right_end;
    int cut = 0;
    int previous;
    if (f->first_decode) {
        f->current_loc = -half;
        f->discard_samples_deferred = size - right_end;
        f->current_loc_valid = TRUE;
        f->first_decode = FALSE;
    } else if (f->discard_samples_deferred) {
        if (f->discard_samples_deferred >= right_start - left_start) {
            f->discard_samples_deferred -= right_start - left_start;
            left_start = right_start;
        } else {
            left_start += f->discard_samples_deferred;
            f->discard_samples_deferred = 0;
        }
    }
    if (f->last_seg_which == f->end_seg_with_known_loc) {
        if (f->current_loc_valid && (f->page_flag & PAGEFLAG_last_page)) {
            /* The last page says where the sound ends. */
            const int64 end = (int64)f->known_loc_for_packet;
            if (end < f->current_loc + (right_end - left_start)) {
                cut = 1;
                length = 0;
                if (f->previous_length >= 0) {
                    if (end >= f->current_loc) {
                        length = (int)(end - f->current_loc);
                    }
                    length += left_start;
                    if (length > right_end) {
                        length = right_end;
                    }
                    f->current_loc += length;
                }
            }
        }
        if (!cut) {
            f->current_loc = (int64)f->known_loc_for_packet - (half - left_start);
            f->current_loc_valid = TRUE;
        }
    }
    if (!cut && f->current_loc_valid) {
        f->current_loc += right_start - left_start;
    }
    previous = f->previous_length;
    if (previous < 0 || (previous > 0 && get_window(f, previous) == NULL)) {
        return 0;
    }
    f->previous_length = length - right_start;
    if (f->previous_length <= 0) {
        f->previous_length = -1;
    }
    if (previous == 0) {
        return 0;
    }
    if (length < right_start) {
        right_start = length;
    }
    f->samples_output += right_start - left_start;
    return right_start - left_start;
}

int rakit_audio_vorbis_skip(void* decoder, const unsigned char* data, int size, int* out_frames,
                            int* out_early) {
    stb_vorbis* f = (stb_vorbis*)decoder;
    stb_vorbis before;
    int left_start;
    int left_end;
    int right_start;
    int right_end;
    int mode;
    float** channels;
    int error;
    *out_frames = 0;
    *out_early = 0;
    if (f->page_crc_tests >= 0) {
        /* The search for the next page after an error decodes no audio. */
        return rakit_audio_vorbis_decode(decoder, data, size, &channels, out_frames, &error);
    }
    f->stream = (uint8*)data;
    f->stream_end = (uint8*)data + size;
    f->error = VORBIS__no_error;
    if (!is_whole_packet_present(f)) {
        f->error = VORBIS__no_error;
        return 0;
    }
    before = *f;
    if (!vorbis_decode_initial(f, &left_start, &left_end, &right_start, &right_end, &mode)) {
        /* Not an audio packet, or a broken one: the decoder finds the same
           and knows how to go on. */
        *f = before;
        return rakit_audio_vorbis_decode(decoder, data, size, &channels, out_frames, &error);
    }
    /* flush_packet() reads each byte; a step over whole segments gives the
       same state. */
    do {
        f->stream += f->bytes_in_seg;
        f->bytes_in_seg = 0;
    } while (next_segment(f));
    *out_frames = rakit_audio_vorbis_count(f, f->mode_config[mode].blockflag, left_start,
                                           right_start, right_end);
    *out_early = right_start - (f->blocksize[f->mode_config[mode].blockflag] >> 1);
    f->error = VORBIS__no_error;
    return (int)(f->stream - data);
}

void rakit_audio_vorbis_share(void* state, const void* setup) {
    stb_vorbis* to = (stb_vorbis*)state;
    const stb_vorbis* from = (const stb_vorbis*)setup;
    int i;
    to->codebooks = from->codebooks;
    to->floor_config = from->floor_config;
    to->residue_config = from->residue_config;
    to->mapping = from->mapping;
    for (i = 0; i < 2; ++i) {
        to->A[i] = from->A[i];
        to->B[i] = from->B[i];
        to->C[i] = from->C[i];
        to->window[i] = from->window[i];
        to->bit_reverse[i] = from->bit_reverse[i];
    }
}

/* The bytes of the values of the longest floor, in multiples of 16. */
static size_t rakit_audio_vorbis_floor_size(const stb_vorbis* f) {
    int longest = 0;
    int i;
    for (i = 0; i < f->floor_count; ++i) {
        if (f->floor_config[i].floor1.values > longest) {
            longest = f->floor_config[i].floor1.values;
        }
    }
    return (((size_t)longest * sizeof(int16)) + 15) & ~(size_t)15;
}

/* The buffers of each channel, before the temporary memory of the decode:
   the samples of a block (blocksize_1), the half block that overlaps with
   the next packet, and the floor. A block has 64 samples or more, so each
   part has a multiple of 16 bytes. */
static size_t rakit_audio_vorbis_channel_size(const stb_vorbis* f) {
    return ((size_t)f->blocksize_1 * sizeof(float)) + ((size_t)f->blocksize_1 / 2 * sizeof(float)) +
           rakit_audio_vorbis_floor_size(f);
}

size_t rakit_audio_vorbis_buffer_size(const void* state) {
    const stb_vorbis* f = (const stb_vorbis*)state;
    /* stb_vorbis rounds each of the few temporary blocks up to 8 bytes. */
    const size_t temporary = (((size_t)f->temp_memory_required + 64) + 15) & ~(size_t)15;
    return ((size_t)f->channels * rakit_audio_vorbis_channel_size(f)) + temporary;
}

void rakit_audio_vorbis_attach(void* decoder, const void* state, void* buffers) {
    stb_vorbis* f = (stb_vorbis*)decoder;
    char* next = (char*)buffers;
    int i;
    memcpy(decoder, state, sizeof(stb_vorbis));
    for (i = 0; i < f->channels; ++i) {
        const size_t block = (size_t)f->blocksize_1 * sizeof(float);
        f->channel_buffers[i] = (float*)(void*)next;
        f->previous_window[i] = (float*)(void*)(next + block);
        f->finalY[i] = (int16*)(void*)(next + block + (block / 2));
        next += rakit_audio_vorbis_channel_size(f);
    }
    /* A broken packet can mix samples that no packet wrote. */
    memset(buffers, 0, (size_t)(next - (char*)buffers));
    f->alloc.alloc_buffer = (char*)buffers;
    f->alloc.alloc_buffer_length_in_bytes = (int)rakit_audio_vorbis_buffer_size(state);
    f->setup_offset = (int)(next - (char*)buffers);
    f->temp_offset = f->alloc.alloc_buffer_length_in_bytes;
}

int rakit_audio_vorbis_get_place(const void* decoder, int64_t* out_sample,
                                 int32_t* out_previous_length) {
    const stb_vorbis* f = (const stb_vorbis*)decoder;
    if (f->next_seg != -1 || f->page_crc_tests >= 0 || f->first_decode || !f->current_loc_valid ||
        f->discard_samples_deferred != 0 || f->previous_length <= 0) {
        return 0;
    }
    *out_sample = f->current_loc;
    *out_previous_length = f->previous_length;
    return 1;
}

void rakit_audio_vorbis_set_place(void* decoder, int64_t sample, int32_t previous_length) {
    stb_vorbis* f = (stb_vorbis*)decoder;
    f->next_seg = -1;
    f->first_decode = FALSE;
    f->discard_samples_deferred = 0;
    f->current_loc = sample;
    f->current_loc_valid = TRUE;
    f->previous_length = previous_length;
}

#else

/*
 * A build without the Ogg Vorbis decoder. The load and the streams take an
 * Ogg file as a file of no known format (codec::is_vorbis_file), so they
 * never open a decoder. These functions keep the code of vorbis.cpp, and
 * each one fails or does nothing.
 */

/* Any size: no decoder state is ever made. */
size_t rakit_audio_vorbis_state_size(void) {
    return 16;
}

void* rakit_audio_vorbis_open(const unsigned char* data, int size, void* memory, int memory_size,
                              const RakitAudioVorbisMdct* mdct, int* out_used, int* out_error) {
    (void)mdct;
    (void)data;
    (void)size;
    (void)memory;
    (void)memory_size;
    *out_used = 0;
    /* Not an error code of stb_vorbis: vorbis.cpp tells that the file is
       not a valid Ogg Vorbis file. */
    *out_error = -1;
    return NULL;
}

void rakit_audio_vorbis_info(void* decoder, int* out_channels, unsigned int* out_sample_rate) {
    (void)decoder;
    *out_channels = 0;
    *out_sample_rate = 0;
}

int rakit_audio_vorbis_decode(void* decoder, const unsigned char* data, int size,
                              float*** out_channels, int* out_frames, int* out_error) {
    (void)decoder;
    (void)data;
    (void)size;
    *out_channels = NULL;
    *out_frames = 0;
    *out_error = -1;
    return 0;
}

int rakit_audio_vorbis_skip(void* decoder, const unsigned char* data, int size, int* out_frames,
                            int* out_early) {
    (void)decoder;
    (void)data;
    (void)size;
    *out_frames = 0;
    *out_early = 0;
    return 0;
}

void rakit_audio_vorbis_save(const void* decoder, void* state) {
    (void)decoder;
    (void)state;
}

void rakit_audio_vorbis_restore(void* decoder, const void* state) {
    (void)decoder;
    (void)state;
}

void rakit_audio_vorbis_share(void* state, const void* setup) {
    (void)state;
    (void)setup;
}

size_t rakit_audio_vorbis_buffer_size(const void* state) {
    (void)state;
    return 0;
}

void rakit_audio_vorbis_attach(void* decoder, const void* state, void* buffers) {
    (void)decoder;
    (void)state;
    (void)buffers;
}

int rakit_audio_vorbis_get_place(const void* decoder, int64_t* out_sample,
                                 int32_t* out_previous_length) {
    (void)decoder;
    (void)out_sample;
    (void)out_previous_length;
    return 0;
}

void rakit_audio_vorbis_set_place(void* decoder, int64_t sample, int32_t previous_length) {
    (void)decoder;
    (void)sample;
    (void)previous_length;
}

#endif
