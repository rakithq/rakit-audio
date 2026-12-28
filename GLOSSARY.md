# Rakit Audio

Rakit Audio plays and mixes game sound. Sound designers describe sound events and the mix in data files; game code plays events and sets parameters.

## Language

### Events

**Sound event**:
A named sound action that the game starts, for example "footstep". An event file says which sounds play and how.
_Avoid_: Cue, sound, effect

**Event file**:
A TOML file with sound events, each in a table `[events.NAME]`, and pieces of music, each in a table `[music.NAME]`. The paths of its sounds are relative to its folder.
_Avoid_: Sound bank, event bank

**Event instance**:
One playing copy of a sound event, or of a file by path.
_Avoid_: Sound instance, playback

**File by path**:
A sound file that the game plays by its path, with no sound event. The library keeps it only while an instance of it plays.
_Avoid_: Direct sound, one-shot file, external file

**Length**:
The time that the sound file of an instance lasts, in seconds of the file, with its kind: exact, estimate or not known. A pitch change and a loop do not change it.
_Avoid_: Duration, play time

**Handle**:
A small value that names one event instance and becomes harmless when the instance ends.
_Avoid_: Pointer, reference, id

**Variant**:
One of several sound files that a sound event can pick from. The pick is random, random with no repeat, or in sequence.
_Avoid_: Sample, clip

**Priority**:
A number from 0 to 255 of a sound event. When there are more instances than voices, the ones with the highest priority get a voice, and the others get a virtual voice.
_Avoid_: Importance, weight

**Instance limit**:
The most playing instances of one sound event (`max_instances`), and what a play does at it: skip the new one, or stop the oldest or the quietest.
_Avoid_: Max voices, polyphony, cap

**Instance pause**:
A pause of one event instance, apart from the pause of its bus. The instance plays only when neither of the two is paused.
_Avoid_: Mute, freeze

**Instance state**:
What the game thread knows of an event instance: playing, virtual, stopping or ended.
_Avoid_: Status, voice state

**Sound set**:
A group of variants that one value of a game parameter selects.
_Avoid_: Switch, bank

**Game parameter**:
A named value that the game sets on an event instance or a piece of music, either a number in a range or one of a list of names.
_Avoid_: RTPC, variable, property

**Curve**:
Points that map a game parameter value to a volume, pitch or filter value.
_Avoid_: Envelope, graph

**Marker**:
A cue point inside a sound file that gives a notification when playback reaches it. A marker with a length is a region: it gives one notification at its start and one at its end.
_Avoid_: Cue point, label

**Play position**:
The place in its sound file that a voice plays now, in seconds or frames of the file. A pitch change does not change its unit, and it goes back at each pass of a loop.
_Avoid_: Cursor, playhead

**Start position**:
The play position at which a play starts, when it is not the first frame.
_Avoid_: Offset, seek

**Loop points**:
The first frame of a loop, and the frame after its last one. The sound before the loop is the intro, which plays once, and the sound after it is the ending.
_Avoid_: Loop region, loop markers

**Ending**:
The part of a sound after its loop end. It plays once, after the game ends the loop, or when the music leaves its section at the end.
_Avoid_: Outro, tail, release

**Notification**:
A message from the library to the game, delivered on the game thread inside the update: "ended", "marker reached" or "marker end".
_Avoid_: Callback, event

### Music

**Piece of music**:
Music with one tempo and one or more sections, in a table `[music.NAME]` of an event file. A context plays one piece at a time.
_Avoid_: Song, track, score, playlist

**Section**:
A part of a piece of music with a length in bars, for example "calm" or "battle". It repeats until the game asks for another one, or plays once and goes on to its next section.
_Avoid_: Segment, music state, part

**Layer**:
One sound file of a section. All layers of a section start in the same frame and stay together, and each one has its own volume.
_Avoid_: Stem, track, channel

**Beat**:
The unit of time of a piece of music. The tempo gives the beats per minute.
_Avoid_: Tick, pulse

**Bar**:
A group of beats, 4 by default. The length of a section is a number of bars.
_Avoid_: Measure

**Line**:
A place in a section where something can start: a bar, a beat, a half beat or a quarter beat. The start of a section is a line of each kind.
_Avoid_: Grid point, sync point

**Accent sound**:
A sound of an event that waits for the next line of the music, and starts there.
_Avoid_: Stinger, quantized sound

**Output delay**:
The time from the render call that makes a frame to the moment when the player hears it. The beat that the player hears is the one of that much earlier.
_Avoid_: Latency, lag, offset

### Mix

**Voice**:
One sound file that the mixer plays now, for an event instance or for a layer of the music.
_Avoid_: Channel, source

**Virtual voice**:
A voice that moves its play position on but makes no sound, because it is too quiet or has a low priority. In a pause of its bus or its instance, its position waits for the resume.
_Avoid_: Muted voice, culled voice

**Bus**:
A mix channel that adds voices or other buses together and can have effects.
_Avoid_: Group, channel, mixer track

**Mix file**:
A TOML file with the bus tree of a game: one table `[bus.NAME]` for each bus, with its parent, volume, filters, reverb and sends, the limiter of the master bus, the ducking rules, and the snapshots.
_Avoid_: Mixer file, bus file

**Master bus**:
The root of the bus tree. Each other bus goes to it through its parents, and its output is the output of the context.
_Avoid_: Main bus, output bus

**Limiter**:
An effect on the master bus that keeps each sample of the output at or under a ceiling, with the same gain for all channels.
_Avoid_: Compressor, clipper

**Bus pause**:
A pause of a bus and all buses below it: their voices fade out, keep their play position, and play on from it after the resume.
_Avoid_: Mute, bus stop

**Player volume**:
The volume that the game sets on a bus for the player, from 0 (silence) to 1 (the volume of the mix). It multiplies the volume of the mix file, the snapshots and the ducking, and stays over a reload.
_Avoid_: User volume, bus gain, volume setting

**Mono output**:
The output with one signal, half of the sum of all speakers but the low frequency channel, on front left and front right. A player who hears with one ear turns it on.
_Avoid_: Downmix, mono mode

**Bus stop**:
A stop of all event instances on a bus and the buses below it at one time, with a fade out. The effects of the bus play on.
_Avoid_: Kill, flush

**Send**:
A part of a bus signal that also goes to another bus, for example to a bus with a reverb. It takes the signal after the filters and the volume of its bus.
_Avoid_: Aux

**Reverb**:
An effect of a bus that plays the echoes of a room for the sound of the bus, and not the sound itself. Other buses reach it with sends.
_Avoid_: Echo, hall effect

**Ducking**:
A rule that makes one bus quieter while a sound plays on another bus or on a bus below it. It goes quieter over the attack time and back over the release time.
_Avoid_: Sidechain

**Snapshot**:
A named mix state, with a fade time and a priority, that sets bus volumes and effect values.
_Avoid_: Mix state, preset

**Listener**:
The point and direction from which the player hears the 3D world.
_Avoid_: Ear, camera

**3D event**:
A sound event with a `spatial` table: it pans to the direction of its place from the listener, and its distance, cone and velocity change its volume and pitch. Other events are 2D.
_Avoid_: Positional sound, spatial sound

**Panner**:
The part of the library that gives the share of each output channel for the direction of a 3D event.
_Avoid_: Spatializer

**Attenuation**:
How the volume of a 3D event goes down with its distance from the listener.
_Avoid_: Rolloff, falloff

**Cone**:
The angles around the forward direction of a 3D event inside which it plays at full volume, and outside which it plays at a lower volume.
_Avoid_: Directivity

**Doppler pitch**:
The pitch change of a 3D event from the speeds of the sound and of the listener along the line between them.
_Avoid_: Doppler effect, Doppler shift

**Load mode**:
How a sound file is kept: compressed (decode while it plays), decoded (decode at load) or stream (read from disk while it plays).
_Avoid_: Load type, storage mode

**Stream**:
A sound file that the host reads in blocks while it plays, through asynchronous reads into a ring of blocks that the library owns.
_Avoid_: Streaming sound, music file

**Underrun**:
A moment when a stream block is not read in time: the stream plays silence until the block is there, and the library counts it.
_Avoid_: Starvation, dropout

### Integration

**Host**:
The game or engine that uses Rakit Audio and gives memory, files and the audio device.
_Avoid_: Client, application, user

**Game thread**:
The thread of the host that calls all functions of a context except the render call and the stream read completion, one call at a time.
_Avoid_: Main thread, update thread

**Audio thread**:
The thread of the host that calls the render call of a context, for example the callback thread of the audio device.
_Avoid_: Mixer thread, render thread

**Frame**:
One sample for each output channel, at one point in time. A render call fills a number of frames.
_Avoid_: Sample (for all channels together)

**Backend adapter**:
A small separate library that connects the mixer output to one audio device API, for example SDL3.
_Avoid_: Driver, device backend

**Hot reload**:
A load of a changed event, mix or sound file while the game runs. The sounds that play go on with the new values, and a file with an error changes nothing.
_Avoid_: Live edit, refresh

**Watch**:
An optional desktop helper that tells the game which of its files changed on the disk.
_Avoid_: File monitor, file listener

**Desktop streams**:
An optional desktop helper that reads the streams from the disk, on one thread of its own: the read thread.
_Avoid_: Streaming thread, I/O thread, loader

**Effect plug-in**:
Own sound processing of the host that the mix file puts on a bus, with number settings. It changes the frames of the bus in place.
_Avoid_: Insert, DSP unit, filter plug-in

**Decoder plug-in**:
Own code of the host that reads a sound file format. The sound files of its extension and magic bytes use it in each load mode.
_Avoid_: Codec plug-in, importer

**Debug data**:
The values of the debug tools: the voice list, the bus levels, the render times, the memory of each memory tag, the use of each pool and the counters of underruns and dropped markers.
_Avoid_: Stats, profiler data, telemetry

**Debug window**:
The 100 ms of output in which the audio thread collects the render times and the bus levels. The game thread reads the last complete window.
_Avoid_: Frame (of the debug data), sample period

**Bus level**:
The peak and the RMS of each output channel at the output of a bus in the last debug window, as linear amplitudes.
_Avoid_: Meter value, VU

**Render load**:
The time of the render calls divided by the time of the output that they made. A load of 1 uses all of the real time.
_Avoid_: CPU percent, DSP usage

## Relationships

- A **Sound event** has one or more **Variants**, grouped in **Sound sets** when a **Game parameter** picks them
- An **Event instance** belongs to one **Sound event** or to one **File by path**, and plays one or more **Voices**
- A **Sound event** has a **Priority** and an **Instance limit**; each **Event instance** has an **Instance state** and gives one "ended" **Notification**
- A **Piece of music** can have **Game parameters**, and each **Layer** can follow them with **Curves**
- A **Piece of music** has one or more **Sections**, and a **Section** has one to eight **Layers**; each **Layer** that plays has one **Voice**
- A **Voice** goes to one **Bus**; a **Bus** goes to one parent **Bus** and can have **Sends**
- A **Mix file** gives the **Buses** of a context; the **Master bus** has no parent and can have the **Limiter**
- A **Snapshot** and a **Ducking** rule change **Bus** values over time; active **Snapshots** apply in priority order
- A **Bus** can have up to 8 **Effect plug-in** effects; a **Variant** whose file a **Decoder plug-in** reads plays as any other
