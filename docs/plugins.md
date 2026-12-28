# Plug-ins

A plug-in adds own code to the library. Rakit Audio has two kinds:

- An **effect plug-in** changes the sound of a bus. The mix file puts it on a
  bus and gives its settings.
- A **decoder plug-in** reads an own sound file format. The event files use
  its files as any other sound file.

The host registers each plug-in after `rkau_context_create`, and before the
files that use it load: `rkau_effect_register` and `rkau_decoder_register` in
[include/rakit_audio.h](../include/rakit_audio.h). A plug-in stays until
`rkau_context_destroy`. Its callbacks and its user data must stay valid until
`rkau_context_destroy` returns, because the destroy of the context destroys
the effects that are left. The reasons for the shape of the interfaces are in
[adr/0018-decoder-and-effect-plug-ins.md](adr/0018-decoder-and-effect-plug-ins.md).

## Rules for all plug-ins

1. Each callback is for one thread role, the game thread or the audio thread
   ([adr/0005-two-thread-roles-and-lock-free-shared-state.md](adr/0005-two-thread-roles-and-lock-free-shared-state.md)).
   A callback on the audio thread must not wait, lock or allocate.
2. The callbacks get no context. A callback that calls a function of the
   context that loads, plays, stops, updates or destroys gets
   `RKAU_ERROR_INVALID_ARGUMENT`.
3. An effect plug-in gets its memory from the memory functions that its
   `create` and `destroy` calls get (`rkau_plugin_memory`). The memory comes
   from the host allocator with the tag `RKAU_MEMORY_TAG_PLUGIN`. At another
   time, the functions give no memory, and the next `rkau_context_update`
   gives a warning that names the plug-in.
4. A decoder plug-in gets no memory functions. The library gives each voice
   its voice memory in a decoder slot.
5. A sample that is not finite plays as 0.

## Effect plug-ins

A table `[[bus.NAME.effects]]` puts an effect on a bus. The key `type` is the
name of the effect plug-in, and the other keys are its settings:

```toml
[bus.sfx]
volume_db = -3

[[bus.sfx.effects]]
type = "bit_crusher"
bits = 4
downsample = 6
```

- A bus, also the master bus, has at most 8 effects. They play in file
  order, after the filters and the reverb of the bus and before its volume
  and its sends.
- A plug-in tells its settings: at most 16 numbers, each with a name, a
  range and a default. A key that the plug-in does not have is a warning. A
  value that is not a number in the range is an error, as is a type that no
  plug-in has. A snapshot cannot change the effects of a bus.
- `create` makes an effect on the game thread, at the load of the mix file.
  When it fails, the load fails and changes nothing.
- `process` changes the frames of one block in place, at most 256 frames,
  on the audio thread. The library calls it for each block, also when the
  bus is silent, so that a tail plays out.
- A hot reload of the mix file keeps the effect at the same place (the same
  bus, the same place in its list) when it has the same type. When the
  settings change, `set_settings` gives them to the effect on the audio
  thread, and the effect keeps its state. A plug-in with no `set_settings`
  gets a new effect.
- `destroy` runs on the game thread when the audio thread does not use the
  effect any more.

### Example: a bit-crusher

The bit-crusher rounds each sample to fewer bits and keeps each value for
more than one frame. It gets all its memory in `create`.

<!-- example: tests/plugins/bit_crusher.c -->
```c
/* A bit-crusher: an effect plug-in that makes a sound rough. It rounds each
 * sample to fewer bits, and it keeps each value for more than one frame. */
#include "example_plugins.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>

/* The places of the settings in the settings array. */
enum { setting_bits, setting_downsample };

typedef struct crusher {
    uint32_t channel_count;
    /* The steps of the rounding for one unit: 2 to the power bits - 1. */
    float steps;
    /* The number of frames that keep one value. */
    uint32_t downsample;
    /* The frames since the last new value. */
    uint32_t counter;
    /* The kept value of each channel. */
    float* held;
} crusher;

static void crusher_set(crusher* effect, const float* settings) {
    const uint32_t bits = (uint32_t)(settings[setting_bits] + 0.5f);
    effect->steps = ldexpf(1.0f, (int)bits - 1);
    effect->downsample = (uint32_t)(settings[setting_downsample] + 0.5f);
    if (effect->counter >= effect->downsample) {
        effect->counter = 0;
    }
}

static size_t crusher_size(uint32_t channel_count) {
    return sizeof(crusher) + (sizeof(float) * channel_count);
}

/* Game thread: gets memory for the effect and its channels. */
static rkau_result crusher_create(void* user_data, uint32_t sample_rate, uint32_t channel_count,
                                  const float* settings, const rkau_plugin_memory* memory,
                                  void** out_effect) {
    crusher* effect;
    uint32_t channel;
    (void)user_data;
    (void)sample_rate;
    effect =
        (crusher*)memory->allocate(memory->user_data, crusher_size(channel_count), sizeof(void*));
    if (effect == NULL) {
        return RKAU_ERROR_OUT_OF_MEMORY;
    }
    effect->channel_count = channel_count;
    effect->counter = 0;
    effect->held = (float*)(effect + 1);
    for (channel = 0; channel < channel_count; ++channel) {
        effect->held[channel] = 0.0f;
    }
    crusher_set(effect, settings);
    *out_effect = effect;
    return RKAU_OK;
}

/* Audio thread: changes the frames in place. It asks for no memory. */
static void crusher_process(void* user_data, void* effect_memory, float* frames,
                            uint32_t frame_count) {
    crusher* effect = (crusher*)effect_memory;
    uint32_t frame;
    uint32_t channel;
    (void)user_data;
    for (frame = 0; frame < frame_count; ++frame) {
        float* samples = frames + ((size_t)frame * effect->channel_count);
        for (channel = 0; channel < effect->channel_count; ++channel) {
            if (effect->counter == 0) {
                effect->held[channel] =
                    floorf((samples[channel] * effect->steps) + 0.5f) / effect->steps;
            }
            samples[channel] = effect->held[channel];
        }
        effect->counter = (effect->counter + 1) % effect->downsample;
    }
}

/* Audio thread: a hot reload of the mix file changed the settings. */
static void crusher_set_settings(void* user_data, void* effect, const float* settings) {
    (void)user_data;
    crusher_set((crusher*)effect, settings);
}

/* Game thread: gives the memory back. */
static void crusher_destroy(void* user_data, void* effect, const rkau_plugin_memory* memory) {
    (void)user_data;
    memory->deallocate(memory->user_data, effect,
                       crusher_size(((const crusher*)effect)->channel_count), sizeof(void*));
}

rkau_result example_bit_crusher_register(rkau_context* context) {
    static const rkau_effect_setting settings[] = {
        {"bits", 4, 1.0f, 16.0f, 8.0f},
        {"downsample", 10, 1.0f, 32.0f, 1.0f},
    };
    rkau_effect_desc desc = {0};
    desc.struct_size = sizeof(desc);
    desc.name = "bit_crusher";
    desc.name_length = 11;
    desc.settings = settings;
    desc.setting_count = 2;
    desc.user_data = NULL;
    desc.create = crusher_create;
    desc.process = crusher_process;
    desc.set_settings = crusher_set_settings;
    desc.destroy = crusher_destroy;
    return rkau_effect_register(context, &desc);
}
```

## Decoder plug-ins

A sound file uses the first decoder plug-in, in register order, whose
extensions have the extension of the path (with no regard to the case of
ASCII letters) and whose magic bytes are the first bytes of the file. When no
plug-in fits, the built-in decoders (WAV, Ogg Vorbis and MP3) try the file.

A decoder plug-in has three callbacks, and one shape for all load modes:

- `open`, on the game thread, reads the start of the file. It tells the
  sample rate, the channels (1 or 2), the place of the encoded audio in the
  file, and the frame count. A stream can give 0 frames when only its end
  tells the length; the decoded and the compressed load modes need the frame
  count.
- `seek` makes the memory of a voice ready for a frame, and tells the byte
  where the decode goes on and the frames to drop after it. The library calls
  it at the start of each pass, with frame 0 or with the start of the loop, and
  when the sound leaves its loop. A
  play with a start position and a voice that comes back from a virtual voice
  get the frame before the one that plays first, because the resampler also
  reads that one. For a stream, the library also calls it on the game thread
  before the start, to find the bytes to read: for the same frame, it must
  always give the same byte.
- `decode` turns the next encoded bytes into frames: at most 64 for each
  call. A call that gives no frames and uses no bytes asks for more bytes. For
  a stream with a part after its loop, the library also calls it on the game
  thread, before the first play starts, to keep the start of that part in
  memory. The audio thread can decode other voices at the same time, so a
  plug-in keeps the state of a voice in the voice memory only.

The load modes work as for the built-in formats:

| Load mode | What happens |
| --- | --- |
| `decoded` | The load decodes the whole sound, on the game thread. |
| `compressed` | The file bytes stay in memory. Each real voice decodes while it plays, in a decoder slot. |
| `stream` | The stream reads the file in blocks. `open` gets the first blocks, as many as the stream memory holds, and the encoded audio must start in them. One unit of the format must fit in one block. |

The voice memory of the plug-in and 64 frames must fit in a decoder slot
(`rkau_context_desc.decoder_memory_size`). When they do not fit, the load
gives a warning and the variant does not load. For a stream, the load checks
the plug-ins with the extension of the path, because the first play reads
the file. Sounds of decoder plug-ins
have no markers.

### Example: raw PCM

The raw PCM format has a header of 16 bytes and then 16-bit samples. Each
frame has the same size, so a seek is a product, and the voice needs no
memory.

<!-- example: tests/plugins/raw_pcm.c -->
```c
/* A decoder plug-in for a small raw PCM format: the 8 bytes "RAWPCM16",
 * the sample rate (32 bits) and the channel count (16 bits, then 16 bits of
 * zero), all little-endian, then 16-bit little-endian samples, interleaved.
 * The files have the extension "pcm". */
#include "example_plugins.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define RAW_PCM_HEADER_SIZE 16u

static uint32_t read_u32(const unsigned char* bytes) {
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

/* Game thread: reads the header. The library checked the magic bytes. */
static rkau_result raw_pcm_open(void* user_data, const void* bytes, size_t size, uint64_t file_size,
                                rkau_decoder_info* out_info) {
    const unsigned char* header = (const unsigned char*)bytes;
    uint32_t channel_count;
    (void)user_data;
    if (size < RAW_PCM_HEADER_SIZE) {
        return RKAU_ERROR_INVALID_FILE;
    }
    channel_count = (uint32_t)header[12] | ((uint32_t)header[13] << 8);
    if (channel_count != 1 && channel_count != 2) {
        return RKAU_ERROR_INVALID_FILE;
    }
    out_info->sample_rate = read_u32(header + 8);
    out_info->channel_count = channel_count;
    out_info->data_offset = RAW_PCM_HEADER_SIZE;
    out_info->frame_count = (file_size - RAW_PCM_HEADER_SIZE) / (2u * channel_count);
    out_info->data_size = out_info->frame_count * 2u * channel_count;
    return RKAU_OK;
}

/* Audio thread: each frame has a fixed size, so a seek is a product. The
 * format keeps no state in the voice. */
static void raw_pcm_seek(void* user_data, void* voice, const rkau_decoder_info* info,
                         uint64_t frame, uint64_t* out_byte, uint64_t* out_skip_frames) {
    (void)user_data;
    (void)voice;
    *out_byte = frame * 2u * info->channel_count;
    *out_skip_frames = 0;
}

/* Audio thread: converts whole frames. */
static uint32_t raw_pcm_decode(void* user_data, void* voice, const rkau_decoder_info* info,
                               const void* bytes, size_t size, float* frames, uint32_t max_frames,
                               size_t* out_used) {
    const unsigned char* samples = (const unsigned char*)bytes;
    const size_t frame_size = 2u * info->channel_count;
    size_t count = size / frame_size;
    size_t index;
    (void)user_data;
    (void)voice;
    if (count > max_frames) {
        count = max_frames;
    }
    for (index = 0; index < count * info->channel_count; ++index) {
        const int16_t value =
            (int16_t)(uint16_t)((uint16_t)samples[2 * index] |
                                (uint16_t)((uint16_t)samples[(2 * index) + 1] << 8));
        frames[index] = (float)value / 32768.0f;
    }
    *out_used = count * frame_size;
    return (uint32_t)count;
}

rkau_result example_raw_pcm_register(rkau_context* context) {
    static const rkau_file_extension extensions[] = {{"pcm", 3}};
    rkau_decoder_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.name = "raw_pcm";
    desc.name_length = 7;
    desc.extensions = extensions;
    desc.extension_count = 1;
    desc.magic = "RAWPCM16";
    desc.magic_size = 8;
    desc.voice_memory_size = 0;
    desc.user_data = NULL;
    desc.open = raw_pcm_open;
    desc.seek = raw_pcm_seek;
    desc.decode = raw_pcm_decode;
    return rkau_decoder_register(context, &desc);
}
```

## Tests

The tests of the library register the two examples above, so CI compiles
them and checks what they play against golden files
(`tests/capi/plugin_golden_tests.cpp`). `scripts/check-doc-examples.sh`
checks that the code on this page is the same as the files.

Use the same checks for your own plug-ins:

- Render with the plug-in and compare with a golden file.
- Count the host allocations and the calls of the global `operator new`
  while you render. Both counts must not change. The test
  `tests/capi/effect_plugin_tests.cpp` shows how; the same check sees a
  plug-in that allocates in `process`.
