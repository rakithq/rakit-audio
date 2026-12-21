"""Makes the Ogg Vorbis fixtures in this folder and their expected samples.

The script makes each signal in Python, encodes it with the libvorbis encoder
of ffmpeg, and decodes the result again with the libvorbis decoder of ffmpeg.
The decode is the independent reference: tests compare the decoder of the
library with it, with a tolerance for the small float differences of two
decoders. Needs ffmpeg with libvorbis. Run it from any folder:

    python3 tests/golden/make_vorbis_fixtures.py

Outputs, for each fixture NAME:

- input_NAME.ogg: the Vorbis file that tests give to the library.
- NAME_decoded.wav: its samples from libvorbis, as a 32-bit float WAV file
  at the sample rate of the file.

It also makes event_vorbis_loop_point.wav and event_vorbis_intro_loop.wav: what
a looped event must play around its loop point. And it makes
event_vorbis_loop_ending.wav and event_vorbis_loop_ending_now.wav: what an event
must play when its loop ends.
"""

import math
import pathlib
import struct
import subprocess
import tempfile

FOLDER = pathlib.Path(__file__).resolve().parent


def write_float_wav(path, channels, sample_rate, samples):
    """Writes interleaved float samples (a flat list) to a WAV file."""
    data = struct.pack("<%df" % len(samples), *samples)
    block_align = 4 * channels
    fmt = struct.pack("<HHIIHHH", 3, channels, sample_rate, sample_rate * block_align,
                      block_align, 32, 0)
    fact = struct.pack("<I", len(samples) // channels)
    body = (b"WAVE" + b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"fact" +
            struct.pack("<I", len(fact)) + fact + b"data" + struct.pack("<I", len(data)) + data)
    path.write_bytes(b"RIFF" + struct.pack("<I", len(body)) + body)


def run(arguments, stdin=None):
    return subprocess.run(["ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error", "-y"] + arguments,
                          input=stdin, stdout=subprocess.PIPE, check=True).stdout


def encode(name, channels, sample_rate, samples, quality, comments=(), options=()):
    """Encodes interleaved float samples to input_NAME.ogg, with `comments`
    ("NAME=VALUE") and more `options` of ffmpeg."""
    raw = struct.pack("<%df" % len(samples), *samples)
    with tempfile.TemporaryDirectory() as folder:
        out = pathlib.Path(folder) / "out.ogg"
        # bitexact keeps the version of ffmpeg out of the file.
        layout = {1: "mono", 2: "stereo", 3: "3.0"}[channels]
        run(["-f", "f32le", "-ar", str(sample_rate), "-ch_layout", layout, "-i", "pipe:0",
             "-c:a", "libvorbis", "-q:a", str(quality), "-map_metadata", "-1",
             "-fflags", "+bitexact", "-flags:a", "+bitexact"] +
            [argument for comment in comments for argument in ("-metadata", comment)] +
            list(options) +
            [str(out)], stdin=raw)
        (FOLDER / ("input_" + name + ".ogg")).write_bytes(out.read_bytes())


def last_granule_position(data):
    """The granule position of the last Ogg page: the length of the stream
    in frames, when the stream starts at frame 0 (Vorbis I spec, A.2)."""
    position = data.rfind(b"OggS")
    return struct.unpack("<q", data[position + 6:position + 14])[0]


def decode(name, channels, sample_rate, write=True):
    """Decodes input_NAME.ogg with libvorbis and writes NAME_decoded.wav."""
    path = FOLDER / ("input_" + name + ".ogg")
    # ffmpeg cuts the last packet shorter than the granule position says, so
    # it gives the full packets, and the script cuts them at the granule
    # position of the last page.
    raw = run(["-c:a", "libvorbis", "-flags2", "skip_manual", "-i", str(path),
               "-f", "f32le", "-ac", str(channels), "-ar", str(sample_rate), "pipe:1"])
    frames = last_granule_position(path.read_bytes())
    samples = list(struct.unpack("<%df" % (len(raw) // 4), raw))[:frames * channels]
    assert len(samples) == frames * channels, "libvorbis gave fewer frames than the file has"
    if write:
        write_float_wav(FOLDER / (name + "_decoded.wav"), channels, sample_rate, samples)
    return samples


def tone(frequency, sample_rate, frame):
    return math.sin(2.0 * math.pi * frequency * frame / sample_rate)


# A 440 Hz tone with two quieter harmonics, mono, 22,050 Hz, 0.3 seconds,
# with short fades so that the encoder sees no click.
RATE = 22050
FRAMES = 6615
mono = []
for i in range(FRAMES):
    envelope = min(1.0, i / 220.0, (FRAMES - 1 - i) / 220.0)
    mono.append(envelope * (0.4 * tone(440.0, RATE, i) + 0.15 * tone(880.0, RATE, i) +
                            0.05 * tone(1320.0, RATE, i)))
encode("vorbis_tone_mono", 1, RATE, mono, 3)
decode("vorbis_tone_mono", 1, RATE)

# A chord in stereo, 44,100 Hz, 0.25 seconds: a C major triad on the left, an
# A minor triad on the right.
RATE = 44100
FRAMES = 11025
stereo = []
for i in range(FRAMES):
    envelope = min(1.0, i / 441.0, (FRAMES - 1 - i) / 441.0)
    left = 0.2 * (tone(261.63, RATE, i) + tone(329.63, RATE, i) + tone(392.0, RATE, i))
    right = 0.2 * (tone(220.0, RATE, i) + tone(261.63, RATE, i) + tone(329.63, RATE, i))
    stereo += [envelope * left, envelope * right]
encode("vorbis_chord_stereo", 2, RATE, stereo, 4)
decode("vorbis_chord_stereo", 2, RATE)

# A short loop in stereo at 48,000 Hz, the output rate of the tests, so that
# a looped play needs no resampler: four notes of 0.0625 seconds each, with
# no fade at the ends, so that the loop point has signal on both sides.
RATE = 48000
NOTE = 3000
NOTES = [523.25, 659.25, 783.99, 659.25]
loop = []
for index, frequency in enumerate(NOTES):
    for i in range(NOTE):
        frame = index * NOTE + i
        loop += [0.3 * tone(frequency, RATE, frame), 0.3 * tone(frequency * 1.5, RATE, frame)]
encode("vorbis_loop_stereo", 2, RATE, loop, 5)
looped = decode("vorbis_loop_stereo", 2, RATE)

# A looped play: the decoded file, then the file again from its first frame.
# The golden holds the 2400 frames before and after the first loop point.
loop_frames = len(looped) // 2
WINDOW = 2400
around = looped[2 * (loop_frames - WINDOW):] + looped[:2 * WINDOW]
write_float_wav(FOLDER / "event_vorbis_loop_point.wav", 2, RATE, around)

# Three channels, which the library does not play: 0.05 seconds of silence.
RATE = 22050
encode("vorbis_three_channels", 3, RATE, [0.0] * (3 * 1102), 0)

# A longer file for streams with small blocks, so that packets cross the
# blocks of a ring: a sweep with quiet noise in mono, 22,050 Hz, 2 seconds
# (the noise makes the file larger). Tests compare its stream with its
# compressed play, so it has no decoded WAV file.
RATE = 22050
FRAMES = 44100
sweep = []
phase = 0.0
noise = 1
for i in range(FRAMES):
    phase += 2.0 * math.pi * (200.0 + 1800.0 * i / FRAMES) / RATE
    # A linear congruential generator, so that the noise is the same in
    # each run.
    noise = (noise * 1103515245 + 12345) % 2147483648
    sweep.append(0.4 * math.sin(phase) + 0.05 * (noise / 1073741824.0 - 1.0))
encode("vorbis_sweep_mono", 1, RATE, sweep, 6)

# The sound of the render benchmark (benchmarks/capi/capi_benchmarks.cpp): the
# clicks and the ring of a machine over quiet noise, mono, 44,100 Hz, 2
# seconds, so that it has loud and quiet parts over the whole band, short and
# long blocks, as the sounds of a game. Only the benchmark reads it.
RATE = 44100
FRAMES = 88200
machine = []
noise = 1
for i in range(FRAMES):
    noise = (noise * 1103515245 + 12345) % 2147483648
    hiss = noise / 1073741824.0 - 1.0
    beat = (i % 11025) / RATE
    ring = sum(tone(frequency, RATE, i) for frequency in (180.0, 433.0, 1210.0, 2950.0))
    machine.append(0.4 * hiss * math.exp(-60.0 * beat) +
                   0.1 * ring * math.exp(-9.0 * beat) + 0.02 * hiss)
encode("vorbis_machine_mono", 1, RATE, machine, 5)

# Music with an intro, for loop points: 2.5 seconds in stereo at 48,000 Hz with
# quiet noise, so that the file has more pages than a small ring, and with
# short loud bursts, so that the encoder changes between long and short blocks.
# A page that ends between a long and a short block gives a position that is
# before the last frame that a decoder gives (448 frames here). The intro has
# 0.5 seconds, the loop has 1.5 seconds, and the last 0.5 seconds never play in
# a loop. The comments have the loop, as music tools write them.
RATE = 48000
INTRO = 24000
LOOP = 72000
music = []
noise = 1
for i in range(INTRO + LOOP + 24000):
    noise = (noise * 1103515245 + 12345) % 2147483648
    hiss = (0.3 if i % 3500 < 300 else 0.05) * (noise / 1073741824.0 - 1.0)
    # Whole periods in the loop, so that its end fits its start.
    base = 220.0 if i < INTRO else 330.0 if i < INTRO + LOOP else 550.0
    music += [0.3 * tone(base, RATE, i) + hiss, 0.3 * tone(base * 2.0, RATE, i) - hiss]
encode("vorbis_intro_loop", 2, RATE, music, 6,
       ["LOOPSTART=%d" % INTRO, "LOOPLENGTH=%d" % LOOP],
       # Pages of 0.1 seconds.
       ["-page_duration", "100000"])
played = decode("vorbis_intro_loop", 2, RATE, write=False)
# The golden holds the 2400 frames before and after the jump.
write_float_wav(FOLDER / "event_vorbis_intro_loop.wav", 2, RATE,
                played[2 * (INTRO + LOOP - WINDOW):2 * (INTRO + LOOP)] +
                played[2 * INTRO:2 * (INTRO + WINDOW)])


# The end of the loop (docs/adr/0025), which the game ends after 100000 frames,
# in the second pass. The goldens hold the 2400 frames before the change and the
# 2400 after it: with "pass_end" at the end of the pass, and with "now" at once,
# with a crossfade of 480 frames.
def frames_of(first, count):
    return played[2 * first:2 * (first + count)]


END = INTRO + LOOP
PLACE = 100000 - LOOP
FADE = 480
write_float_wav(FOLDER / "event_vorbis_loop_ending.wav", 2, RATE,
                frames_of(END - WINDOW, 2 * WINDOW))
crossed = []
for i in range(WINDOW):
    share = min((i + 1) / (FADE + 1), 1.0)
    crossed += [a * (1.0 - share) + b * share
                for a, b in zip(frames_of(PLACE + i, 1), frames_of(END + i, 1))]
write_float_wav(FOLDER / "event_vorbis_loop_ending_now.wav", 2, RATE,
                frames_of(PLACE - WINDOW, WINDOW) + crossed)
