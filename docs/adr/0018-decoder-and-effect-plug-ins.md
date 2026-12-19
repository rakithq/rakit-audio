# 18. Decoder and effect plug-ins: C callbacks with the rules of the built-in code

Status: accepted (2026-12-19)

## Context

An engine developer wants to add a codec, for example a console hardware
codec, and own DSP (spec, user stories 61 and 62). The interfaces are part of
the public C API, so they must follow c-api-rules.md and stay stable.

The library has rules that a plug-in must not break. The audio thread never
waits and never allocates (ADR 0005). All memory comes from the host
allocator, with a tag (ADR 0002). The core changes the bus graph and the
sounds only when nothing can fail any more (ADR 0017). A hot reload keeps the
sounds and the reverb tails that play (ADR 0014, ADR 0017).

The built-in decoders are C++ classes of the core. A Vorbis file in memory
has a setup for the file and a reader for each voice; a stream decodes the
bytes of its blocks; IMA ADPCM decodes whole blocks.

## Decision

1. The host registers a plug-in after `rkau_context_create`, with
   `rkau_effect_register` or `rkau_decoder_register`. The library copies the
   desc, its names, its settings, its extensions and its magic bytes. A
   context has at most 32 effect plug-ins and 16 decoder plug-ins. A plug-in
   applies to the loads after its register call, and stays until the context
   is destroyed. There is no unregister: a sound or an effect could use it.
2. Each callback has one thread role. Game thread: `create` and `destroy` of
   an effect, `open` of a decoder. Audio thread: `process` and `set_settings`
   of an effect, `seek` and `decode` of a decoder (the decoded load mode also
   calls these two on the game thread, at the load). The callbacks get no
   context. A game thread callback that calls back into the context to load,
   play, stop, update or destroy gets `RKAU_ERROR_INVALID_ARGUMENT`, as a
   stream callback does.
3. An effect plug-in gets memory only through `rkau_plugin_memory` in its
   `create` and `destroy` calls, with the tag `RKAU_MEMORY_TAG_PLUGIN`. At
   another time the functions give null and mark the plug-in, and the next
   update gives a warning. So a plug-in that allocates in `process` gets no
   memory and a clear message, not a lock in the allocator of the host. The
   tests also count the host allocations and the global `operator new` while
   they render, which sees a plug-in that allocates on its own.
4. A decoder plug-in gets no memory functions. Each voice that decodes while
   it plays uses a decoder slot of the context, and a stream uses the decoder
   memory of its stream, as the built-in decoders do. The slot holds the
   voice memory of the plug-in and 64 frames. A plug-in whose voice memory
   does not fit gives a load warning, and the variant does not load. So a
   voice without a slot becomes virtual, and comes back with a `seek` to its
   exact frame.
5. A decoder plug-in has one shape for all load modes: `open` reads the start
   of the file (the whole file in memory, or the first blocks of a stream)
   and tells the format, the range of the encoded audio and the frame count;
   `seek` makes the voice ready for a frame and tells the byte and the frames
   to drop; `decode` turns the next encoded bytes into at most 64 frames and
   tells the bytes that it used. One unit of the format must fit in one
   stream block, as one Vorbis packet must. The library owns all buffers, so
   a plug-in does not read files and does not know if its bytes come from
   memory or from a stream.
6. The built-in decoders keep their C++ classes. Their shapes map to the
   plug-in shape: the Vorbis setup and the WAV layout are `open`, a reader
   start and seek are `seek`, and a packet or a block decode is `decode`. A
   later change can move a built-in decoder behind the plug-in interface with
   no change of the API.
7. A sound file uses the first decoder plug-in, in register order, whose
   extensions have the extension of the path and whose magic bytes (at most
   16) start the file. Then the built-in decoders try it. Sounds of decoder
   plug-ins have no markers.
8. A table `[[bus.NAME.effects]]` puts an effect on a bus, at most 8 for each
   bus. The key `type` names the plug-in, and the other keys are its
   settings: at most 16 numbers with a name, a range and a default, which the
   mix reader checks. The effects play after the filters and the reverb of
   the bus and before its volume and its sends. `process` runs for each block,
   also when the bus is silent, so the bus is never idle.
9. The load of a mix file makes each effect with `create` before it changes
   anything. A hot reload keeps an effect at the same place with the same
   type, and gives it new settings on the audio thread with `set_settings`
   when the bus graph changes, so its tail plays on. With no `set_settings`,
   the reload makes a new effect. `destroy` runs on the game thread when the
   audio thread gave the last graph with the effect back. Snapshots do not
   change effect settings.

## Consequences

- A plug-in follows the same rules as the code of the library, and the tests
  can check them. A plug-in that breaks them gets no memory and a warning,
  not a crash or a glitch that is hard to find.
- A decoder plug-in cannot keep a setup for each file, as Vorbis does. A
  format that needs one must make it again in `seek`, or keep it in the voice
  memory. A later version can add an optional file state with a new field of
  the desc.
- The memory functions of an effect plug-in work while a `create` or a
  `destroy` call of that plug-in runs on the game thread. A `process` call
  that uses them at the same time on the audio thread gets memory and no
  warning: the core has no global state, so it cannot tell the threads
  apart. The rule stays that `process` must not allocate, and a test that
  counts the allocations of a render sees a plug-in that breaks it.
- The decoded load mode decodes a sound two times: the first time counts its
  frames, so that a broken file that tells a very large frame count asks for
  no more memory than its audio needs. Vorbis files load the same way.
- An effect setting is a number. A plug-in that needs a file, for example an
  impulse response, must load it itself before it registers.
- The bus of an effect is never idle, so it costs the effect for each block
  also in silence.
- The library and the plug-in agree on the frames with no copy: an effect
  changes the bus buffer in place, and a decoder writes into the slot.
