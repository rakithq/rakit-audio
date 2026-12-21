# 11. WAV markers and their notifications

Status: accepted (2026-12-15)

## Context

A game shows subtitles and syncs gameplay with points in a sound, for
example the words of a dialog line (spec, user story 56). The points come
from the sound file: the cue points of a WAV file. The audio thread knows
when the play reaches them, but the game must get them on the game thread,
with no code of the game on the audio thread
(docs/adr/0005-two-thread-roles-and-lock-free-shared-state.md).

The choice is hard to change: the fields of `rkau_notification`, the time
when a marker fires and the order of the notifications are part of the C
API that hosts build on.

## Decision

1. A marker is a cue point of the "cue " chunk of a WAV file. Its position
   is the sample offset of the cue point: the frame in the data chunk. Its
   name comes from the "labl" sub-chunk of the LIST "adtl" chunk with the
   same cue id, and a region length from the "ltxt" sub-chunk. The library
   uses the first "cue " chunk and the first LIST "adtl" chunk of a file.
   "note" chunks are not used. A "smpl" chunk gives no marker; it can give
   the loop points of the sound
   ([ADR 0024](0024-start-position-and-loop-points.md)).
2. A marker after the last frame is not used. A region that goes past the
   last frame ends at the last frame. A name that is not UTF-8 becomes
   empty. A "cue " chunk or LIST "adtl" chunk that the end of the bytes cuts
   loses its markers, names and regions; when the bytes end in another
   chunk or at a chunk boundary and the file has room for more chunks after
   that place, those chunks are lost. Each of these gives a load warning; a
   chunk at the end of a file that goes past it (for example a tag with a
   cover image) and a few bytes of padding give none. Markers at one
   frame keep the order of the file.
3. A marker fires when the play position reaches its frame, counted in
   frames of the sound file, so a pitch change does not move it. A marker
   at frame 0 fires at the start, and one at the last frame plus one (the
   frame count) at the end. Each pass of a loop fires the markers in it
   again. [ADR 0024](0024-start-position-and-loop-points.md) has the rules for
   a play that starts in the middle and for a loop of a part of the sound, and
   [ADR 0025](0025-loop-ending.md) the ones for the end of a loop.
   A region fires once at its start (`RKAU_NOTIFICATION_MARKER`) and once
   at its end (`RKAU_NOTIFICATION_MARKER_END`); at one frame, the ends of
   regions come before the starts. A voice fires markers while it plays,
   also during a stop fade, and not while it waits on a paused bus.
4. The audio thread puts each marker that a voice reaches into a
   fixed-size queue from the audio thread to the game thread, after the
   render block of the voice and before the voice finishes. The queue
   room is `max_markers` of `rkau_context_desc`. When the queue is full,
   the audio thread drops the new marker and counts it; it never waits.
   A context with no notification callback makes no queue.
5. `rkau_context_update` gives the markers in queue order, after it reads
   which voices finished and before the "ended" notifications. So all
   markers of an instance come before its "ended" notification. A voice can
   play for a short time after its instance ended (a steal while the
   command queue is full); its markers then come after the "ended"
   notification, and the update does not give them. A voice that never
   mixed a frame (stopped while it waited on a paused bus, or before its
   first render) reached no marker.
6. A notification gives the instance handle, the event, the cue id, the
   position (the end frame for a region end), the region length and the
   name of the marker. The name stays in the memory of the sound, so the
   notification needs no copy.
7. A stream of a WAV file reads its markers when it opens: the marker
   chunks in the blocks of its header, and one more read of the chunks
   after its samples (at most one stream block). The stream starts when
   that read is done; a failed read only loses the markers. The markers go
   into fixed memory of the stream (`max_stream_markers`, two stream blocks
   and 256 bytes for each marker), because an update allocates no memory.
   Their warnings come in that update, through the diagnostics callback.

## Consequences

- The time of a marker has the precision of a render block, and the game
  gets it at the next update. A game that needs more can use the position.
- A host must make the queue large enough for the markers of all voices
  between two updates; the drop count shows when it is not.
- Markers of other formats (Ogg Vorbis) need their own reader, with the
  same notifications.
- A stream waits for one more read before it starts, and each stream has
  more fixed memory when the context gives notifications.
