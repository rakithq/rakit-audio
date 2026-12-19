/* The example plug-ins of docs/plugins.md. The tests register them, so that
 * the code of the page compiles and works. */
#ifndef RAKIT_AUDIO_EXAMPLE_PLUGINS_H
#define RAKIT_AUDIO_EXAMPLE_PLUGINS_H

#include "rakit_audio.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the effect plug-in "bit_crusher". */
rkau_result example_bit_crusher_register(rkau_context* context);

/* Registers the decoder plug-in "raw_pcm", for files with the extension
 * "pcm". */
rkau_result example_raw_pcm_register(rkau_context* context);

#ifdef __cplusplus
}
#endif

#endif
