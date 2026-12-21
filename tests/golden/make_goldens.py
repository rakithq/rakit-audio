"""Makes the hand-made golden WAV files in this folder.

The goldens come from this script, not from the code under test, so that a
test compares the library with an independent reference. Each golden is a
32-bit float WAV (format 3) at 48,000 frames per second. The input_*.wav
files are sound files that tests give to the library; this script also
computes what the library must play from them. Run it from any folder:

    python3 tests/golden/make_goldens.py [--picks]
"""

import math
import pathlib
import struct
import sys

SAMPLE_RATE = 48000
FOLDER = pathlib.Path(__file__).resolve().parent


def write_float_wav(name, channels, frames, sample_rate=SAMPLE_RATE):
    """Writes interleaved float frames (a list of tuples) to NAME.wav."""
    data = b"".join(struct.pack("<%df" % channels, *frame) for frame in frames)
    block_align = 4 * channels
    fmt = struct.pack("<HHIIHHH", 3, channels, sample_rate, sample_rate * block_align,
                      block_align, 32, 0)
    fact = struct.pack("<I", len(frames))
    body = (b"WAVE" + b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"fact" +
            struct.pack("<I", len(fact)) + fact + b"data" + struct.pack("<I", len(data)) + data)
    (FOLDER / (name + ".wav")).write_bytes(b"RIFF" + struct.pack("<I", len(body)) + body)


def sine(amplitude, frequency, frame):
    return amplitude * math.sin(2.0 * math.pi * frequency * frame / SAMPLE_RATE)


FRAMES = 4800  # 0.1 seconds

# Left: 440 Hz at amplitude 0.5. Right: 880 Hz at amplitude 0.25.
write_float_wav("sine_440_880_stereo", 2,
                [(sine(0.5, 440.0, i), sine(0.25, 880.0, i)) for i in range(FRAMES)])
# The offline render of a context with nothing playing.
write_float_wav("silence_stereo", 2, [(0.0, 0.0)] * FRAMES)


# ---------------------------------------------------------------------------
# Sound files for the C API tests, and what the library must play from them.


def round_half_away(value):
    return math.floor(abs(value) + 0.5) * (1 if value >= 0 else -1)


def quantize(value, bits):
    """The value of a sample after a PCM file of `bits` bits stores it."""
    scale = float(1 << (bits - 1))
    stored = max(-scale, min(scale - 1, round_half_away(value * scale)))
    return stored / scale


def as_float32(value):
    return struct.unpack("<f", struct.pack("<f", value))[0]


def write_pcm_wav(name, channels, bits, frames, sample_rate=SAMPLE_RATE):
    """Writes interleaved PCM frames of values in [-1, 1] to NAME.wav."""
    scale = 1 << (bits - 1)
    data = bytearray()
    for frame in frames:
        for value in frame:
            stored = int(round(quantize(value, bits) * scale))
            data += stored.to_bytes(bits // 8, "little", signed=True)
    block_align = channels * bits // 8
    fmt = struct.pack("<HHIIHH", 1, channels, sample_rate, sample_rate * block_align,
                      block_align, bits)
    body = (b"WAVE" + b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" +
            struct.pack("<I", len(data)) + bytes(data))
    (FOLDER / (name + ".wav")).write_bytes(b"RIFF" + struct.pack("<I", len(body)) + body)


def mono_to_stereo(values, total):
    """A mono sound on front left and front right, then silence to `total`."""
    frames = [(value, value) for value in values]
    return frames + [(0.0, 0.0)] * (total - len(frames))


# A 440 Hz tone at amplitude 0.5, 16-bit mono, 0.25 seconds.
TONE_FRAMES = 12000
tone = [sine(0.5, 440.0, i) for i in range(TONE_FRAMES)]
write_pcm_wav("input_tone_16bit_mono", 1, 16, [(value,) for value in tone])
tone_played = [quantize(value, 16) for value in tone]

# The tone plays once, then the output is silent.
write_float_wav("event_tone_stereo", 2, mono_to_stereo(tone_played, 14400))


def write_raw_pcm(name, channels, values, sample_rate=SAMPLE_RATE):
    """Writes interleaved 16-bit samples in the raw PCM format of the example
    decoder plug-in of docs/plugins.md to NAME.pcm: the magic bytes
    "RAWPCM16", the sample rate, the channel count and 2 bytes of zero, then
    the samples."""
    data = bytearray(b"RAWPCM16" + struct.pack("<IHH", sample_rate, channels, 0))
    for value in values:
        data += int(round(quantize(value, 16) * 32768)).to_bytes(2, "little", signed=True)
    (FOLDER / (name + ".pcm")).write_bytes(bytes(data))


# The same tone in the raw PCM format: it plays as event_tone_stereo.
write_raw_pcm("input_tone_16bit_mono", 1, tone)

# A stop after 4800 frames with a fade of 0.05 seconds (2400 frames): the
# volume goes down in a straight line and is 0 at the last frame of the fade.
STOP_FRAME = 4800
FADE_FRAMES = 2400
faded = tone_played[:STOP_FRAME] + [
    tone_played[STOP_FRAME + k] * (FADE_FRAMES - 1 - k) / FADE_FRAMES for k in range(FADE_FRAMES)
]
write_float_wav("event_stop_fade_stereo", 2, mono_to_stereo(faded, 9600))


def bit_crush(values, bits, downsample):
    """The example bit-crusher of docs/plugins.md: it rounds each sample to
    2^(bits - 1) steps for one unit and keeps each value for `downsample`
    frames. The rounding is exact in 32-bit floats too, as the steps are a
    power of 2 and the samples have 16 bits."""
    steps = 2.0 ** (bits - 1)
    crushed = []
    held = 0.0
    for index, value in enumerate(values):
        if index % downsample == 0:
            held = math.floor(value * steps + 0.5) / steps
        crushed.append(held)
    return crushed


# The tone through the example bit-crusher on its bus, with 4 bits and each
# value kept for 6 frames. The effect also runs on the silence after the
# tone.
write_float_wav("plugin_bit_crusher_tone_stereo", 2,
                mono_to_stereo(bit_crush(tone_played + [0.0] * 2400, 4, 6), 14400))

# ---------------------------------------------------------------------------
# The resampler: 4-point, 3rd-order Hermite interpolation (the x-form of
# Olli Niemitalo, "Polynomial Interpolators for High-Quality Resampling of
# Oversampled Audio", 2001). The play position is a 32.32 fixed-point number
# of frames of the file, and the step for each output frame is the file rate
# over the output rate, times the pitch ratio, rounded down. Frames before
# the start and after the end of the file are 0. The sound ends when the
# position passes its last frame.

FRACTION = 1 << 32


def pitch_step(file_rate, semitones=0.0):
    return math.floor(math.ldexp(file_rate / SAMPLE_RATE * 2.0 ** (semitones / 12.0), 32))


def hermite(before, now, following, after, x):
    c1 = 0.5 * (following - before)
    c2 = before - 2.5 * now + 2.0 * following - 0.5 * after
    c3 = 0.5 * (after - before) + 1.5 * (now - following)
    return ((c3 * x + c2) * x + c1) * x + now


def resample(values, file_rate, semitones=0.0):
    """Plays mono `values` of a `file_rate` file at the output rate."""
    step = pitch_step(file_rate, semitones)

    def at(index):
        return values[index] if 0 <= index < len(values) else 0.0

    out = []
    position = 0
    while position // FRACTION < len(values):
        index = position // FRACTION
        x = (position % FRACTION) / FRACTION
        out.append(hermite(at(index - 1), at(index), at(index + 1), at(index + 2), x))
        position += step
    return out


# A 220 Hz tone in a 24,000 Hz float file, 0.25 seconds. The library plays it
# at 48,000 Hz: each second output frame is half way between two frames of
# the file.
LOW_RATE = 24000
LOW_FRAMES = 6000
low = [as_float32(0.5 * math.sin(2.0 * math.pi * 220.0 * i / LOW_RATE)) for i in range(LOW_FRAMES)]
write_float_wav("input_tone_24k_float_mono", 1, [(value,) for value in low], LOW_RATE)
write_float_wav("event_resample_stereo", 2, mono_to_stereo(resample(low, LOW_RATE), 12800))

# The same tone 5 semitones up. Its voice is virtual from frame 1000 to frame
# 4000: it fades out over 240 frames (5 ms), moves on in silence, then fades
# in at the position that it would have without the gap.
RAMP_FRAMES = 240
VIRTUAL_FRAME = 1000
REAL_FRAME = 4000


def real_voice_gain(frame):
    if frame < VIRTUAL_FRAME:
        return 1.0
    if frame < REAL_FRAME:
        return max(0.0, 1.0 - (frame - VIRTUAL_FRAME + 1) / RAMP_FRAMES)
    return min(1.0, (frame - REAL_FRAME + 1) / RAMP_FRAMES)


resumed = [value * real_voice_gain(i) for i, value in enumerate(resample(low, LOW_RATE, 5.0))]
write_float_wav("event_virtual_resume", 2, mono_to_stereo(resumed, 9600))

# A 1000 Hz tone in a 44,100 Hz float file, 0.1 seconds, played at its own
# pitch, an octave up (+12 semitones) and an octave down (-12 semitones).
# The step is rounded down, so each one plays one frame more than the exact
# length (4801, 2401 and 9601 frames); silence fills the rest.
CD_RATE = 44100
CD_FRAMES = 4410
cd_tone = [as_float32(0.5 * math.sin(2.0 * math.pi * 1000.0 * i / CD_RATE))
           for i in range(CD_FRAMES)]
write_float_wav("input_tone_44k_float_mono", 1, [(value,) for value in cd_tone], CD_RATE)
for golden, semitones, total in (("event_resample_44k", 0.0, 5280),
                                 ("event_pitch_up_44k", 12.0, 2880),
                                 ("event_pitch_down_44k", -12.0, 10080)):
    write_float_wav(golden, 2, mono_to_stereo(resample(cd_tone, CD_RATE, semitones), total))

# A 24-bit stereo file (440 Hz left, 660 Hz right) in a 5.1 output: only
# front left and front right get sound.
STEREO_FRAMES = 4800
stereo = [(sine(0.5, 440.0, i), sine(0.25, 660.0, i)) for i in range(STEREO_FRAMES)]
write_pcm_wav("input_stereo_24bit", 2, 24, stereo)
write_float_wav("event_stereo_in_5_1", 6,
                [(quantize(left, 24), quantize(right, 24), 0.0, 0.0, 0.0, 0.0)
                 for left, right in stereo])


# ---------------------------------------------------------------------------
# Random values: PCG32 (XSH RR) of Melissa O'Neill, seeded as pcg32_srandom_r
# with the stream of PCG32_INITIALIZER (docs/adr/0009).

MASK_64 = (1 << 64) - 1
DEFAULT_SEED = 0x853C49E6748FEA9B
STREAM = 0xDA3E39CB94B95BDB


class Pcg32:
    def __init__(self, seed):
        self.state = 0
        self.next()
        self.state = (self.state + (seed or DEFAULT_SEED)) & MASK_64
        self.next()

    def next(self):
        old = self.state
        self.state = (old * 6364136223846793005 + STREAM) & MASK_64
        shifted = (((old >> 18) ^ old) >> 27) & 0xFFFFFFFF
        rotation = old >> 59
        return ((shifted >> rotation) | (shifted << ((-rotation) & 31))) & 0xFFFFFFFF

    def below(self, count):
        threshold = ((1 << 32) - count) % count
        while True:
            value = self.next()
            if value >= threshold:
                return value % count

    def unit(self):
        return (self.next() >> 8) / float(1 << 24)

    def in_range(self, low, high):
        return low if low == high else min(high, max(low, low + (high - low) * self.unit()))


def pick(random, mode, count, last):
    """The next variant of `mode` ("random" or "random_no_repeat"), with
    `last` the variant before (None at the first pick)."""
    if mode == "random" or last is None:
        return random.below(count) if count > 1 else 0
    variant = random.below(count - 1) if count > 2 else 0
    return variant + 1 if variant >= last else variant


def pick_order(seed, mode, count, plays):
    random = Pcg32(seed)
    order, last = [], None
    for _ in range(plays):
        last = pick(random, mode, count, last)
        order.append(last)
    return order


def db_to_gain(db):
    return as_float32(10.0 ** (db / 20.0))


# Footstep-like variants: three 44,100 Hz float files of 0.05 seconds, each a
# tone that dies away. The event picks one at random for each play, with a
# random volume from -6 to 0 dB and a random pitch from -3 to +3 semitones.
# Seed 2024; the draws of each play come in this order: variant, volume,
# pitch. Eight plays, 2400 output frames apart.
STEP_FRAMES = 2205
steps = []
for index, frequency in enumerate((300.0, 450.0, 600.0)):
    values = [as_float32(0.6 * math.exp(-i / 500.0) *
                         math.sin(2.0 * math.pi * frequency * i / CD_RATE))
              for i in range(STEP_FRAMES)]
    write_float_wav("input_step_%d_44k" % index, 1, [(value,) for value in values], CD_RATE)
    steps.append(values)

PLAY_SPACING = 2400
random = Pcg32(2024)
mix = [0.0] * (8 * PLAY_SPACING + 1200)
for play in range(8):
    variant = random.below(3)
    gain = db_to_gain(random.in_range(-6.0, 0.0))
    semitones = random.in_range(-3.0, 3.0)
    for offset, value in enumerate(resample(steps[variant], CD_RATE, semitones)):
        mix[play * PLAY_SPACING + offset] += value * gain
write_float_wav("event_variants_seed_2024", 2, [(value, value) for value in mix])


# A loop of a 1 kHz tone (a sine of 0.5) whose event gets the volume -12 dB
# after 3000 frames: a straight ramp over 240 frames.
def reload_gain(frame):
    end = db_to_gain(-12.0)
    part = min(max((frame - 2999) / 240.0, 0.0), 1.0)
    return 1.0 + (end - 1.0) * part


write_float_wav("reload_event_volume", 2,
                [(sine(0.5, 1000.0, i) * reload_gain(i),) * 2 for i in range(4800)])


# ---------------------------------------------------------------------------
# Playback control (docs/adr/0022). The sound is a 1 kHz sine of 0.5.


# The player volume of its bus goes to 0.25 after 3000 frames and back to 1
# after 6000 frames, each time in a straight ramp over 20 ms (960 frames).
def player_gain(frame):
    down = min(max((frame - 2999) / 960.0, 0.0), 1.0)
    up = min(max((frame - 5999) / 960.0, 0.0), 1.0)
    return 1.0 - 0.75 * down + 0.75 * up


write_float_wav("control_player_volume", 2,
                [(sine(0.5, 1000.0, i) * player_gain(i),) * 2 for i in range(9600)])


# A stop of its bus after 3000 frames with a fade of 0.05 seconds (2400
# frames), as a stop of the instance: the volume is 0 at the last frame.
def stop_gain(frame):
    return min(max((5399 - frame) / 2400.0, 0.0), 1.0)


write_float_wav("control_bus_stop", 2,
                [(sine(0.5, 1000.0, i) * stop_gain(i),) * 2 for i in range(6000)])


# A pause of the instance after 3000 frames and a resume after 5000 frames,
# each with a straight ramp of 5 ms (240 frames). The sound plays on from the
# frame after the last one that it played: each frame has a volume above 0.
RAMP = 240
paused_tone = [sine(0.5, 1000.0, i) for i in range(3000)]
paused_tone += [sine(0.5, 1000.0, 3000 + k) * (RAMP - k) / RAMP for k in range(RAMP)]
paused_tone += [0.0] * (2000 - RAMP)
paused_tone += [
    sine(0.5, 1000.0, 3000 + RAMP + k) * min((k + 1) / RAMP, 1.0) for k in range(3000)
]
write_float_wav("control_instance_pause", 2, [(value, value) for value in paused_tone])


# ---------------------------------------------------------------------------
# The mono output (docs/adr/0023). A 1 kHz sine of 0.5 on the left only. The
# output goes to mono after 3000 frames and back after 6000 frames, each time
# in a straight line over 20 ms (960 frames). Mono is half of left plus right.
def mono_part(frame):
    on = min(max((frame - 2999) / 960.0, 0.0), 1.0)
    off = min(max((frame - 5999) / 960.0, 0.0), 1.0)
    return on - off


write_float_wav("mono_on_off", 2,
                [(sine(0.5, 1000.0, i) * (1.0 - 0.5 * mono_part(i)),
                  sine(0.5, 1000.0, i) * 0.5 * mono_part(i)) for i in range(9600)])

# ---------------------------------------------------------------------------
# The limiter of the master bus (docs/adr/0010). It delays the output by its
# look-ahead L = 1.5 ms (72 frames at 48 kHz). For each frame, the gain that
# the frame needs is ceiling / peak (1 when the peak is not above the
# ceiling); the window minimum is the lowest needed gain of the last L + 1
# frames; its average over the last L + 1 frames falls in a straight line
# before a peak. The gain follows the average down at once and back up with
# the release: gain = average + (gain - average) * exp(-1 / (release * rate)).
# The output is the frame of L frames before, times the gain, clipped at the
# ceiling. All windows start with gain 1.


def limit(frames, ceiling_db, release_ms):
    """Limits mono `frames` (the same in each channel)."""
    ceiling = as_float32(10.0 ** (ceiling_db / 20.0))
    lookahead = int(math.floor(0.0015 * SAMPLE_RATE + 0.5))
    window = lookahead + 1
    release = math.exp(-1.0 / (release_ms / 1000.0 * SAMPLE_RATE))
    needed = [1.0] * window
    minima = [1.0] * window
    gain = 1.0
    out = []
    for index, value in enumerate(frames):
        peak = abs(value)
        needed = needed[1:] + [ceiling / peak if peak > ceiling else 1.0]
        minima = minima[1:] + [min(needed)]
        average = sum(minima) / window
        gain = average if average < gain else average + (gain - average) * release
        delayed = frames[index - lookahead] if index >= lookahead else 0.0
        out.append(max(-ceiling, min(ceiling, as_float32(delayed * gain))))
    return out


# Eight tones at 0.8 (110, 220, ... 880 Hz), 0.25 seconds, all at once on
# the master bus with a limiter at -1 dB and a release of 50 ms. The mixer
# adds the voices in float precision, in play order.
LOUD_FRAMES = 12000
loud = [0.0] * 14400
for index in range(8):
    frequency = 110.0 * (index + 1)
    for frame in range(LOUD_FRAMES):
        value = as_float32(0.8 * math.sin(2.0 * math.pi * frequency * frame / SAMPLE_RATE))
        loud[frame] = as_float32(loud[frame] + value)
write_float_wav("mix_limiter_loud_voices", 2,
                [(value, value) for value in limit(loud, -1.0, 50.0)])

# A jump of a game parameter after 4800 frames of the tone: its volume curve
# goes from -12 dB to 0 dB, and the mixer moves the gain in a straight line
# over 5 ms (240 frames), from the first frame of the next render. The gain
# of a frame is the value after one more step of the ramp.
JUMP_FRAME = 4800
RAMP_FRAMES = 240
quiet = db_to_gain(-12.0)
jumped = [value * quiet for value in tone_played[:JUMP_FRAME]] + [
    tone_played[JUMP_FRAME + k] *
    (1.0 + (quiet - 1.0) * max(RAMP_FRAMES - 1 - k, 0) / RAMP_FRAMES)
    for k in range(TONE_FRAMES - JUMP_FRAME)
]
write_float_wav("param_jump_stereo", 2, mono_to_stereo(jumped, 14400))

# ---------------------------------------------------------------------------
# 3D events (docs/adr/0013): a looping tone circles the listener at distance
# 2 (inverse attenuation with min_distance 1: gain 0.5), 7.5 degrees to the
# right at each update, one update before each block of 256 frames. Stereo
# pans with the sine law: the left-right part s of the direction gives the
# angle (s + 1) * 45 degrees, left = cos, right = sin. 5.1 pans between the
# two nearest speakers (front 30, back 110 degrees on each side) with the
# angle part * 90 degrees. Each new set of shares moves in a straight line
# over 240 frames from the first frame of the next block; the share of a
# frame is the value after one more step of the ramp.

CIRCLE_BLOCKS = 48
CIRCLE_BLOCK = 256
CIRCLE_STEP = 7.5
SPEAKERS_5_1 = ((30.0, 1), (110.0, 5), (250.0, 4), (330.0, 0))


def circle_shares(degrees, channels):
    shares = [0.0] * channels
    if channels == 2:
        angle = (math.sin(math.radians(degrees)) + 1.0) * math.pi / 4.0
        shares[0] = math.cos(angle)
        shares[1] = math.sin(angle)
        return shares
    degrees %= 360.0
    after = next((i for i, (at, _) in enumerate(SPEAKERS_5_1) if at > degrees), 0)
    before_at, before = SPEAKERS_5_1[after - 1]
    after_at, after_channel = SPEAKERS_5_1[after]
    part = ((degrees - before_at) % 360.0) / ((after_at - before_at) % 360.0)
    shares[before] = math.cos(part * math.pi / 2.0)
    shares[after_channel] = math.sin(part * math.pi / 2.0)
    return shares


def circle(channels):
    frames = []
    shares = circle_shares(0.0, channels)
    for block in range(CIRCLE_BLOCKS):
        start = shares
        end = circle_shares(block * CIRCLE_STEP, channels)
        for k in range(CIRCLE_BLOCK):
            frame = block * CIRCLE_BLOCK + k
            left = max(RAMP_FRAMES - 1 - k, 0) if block > 0 else 0
            now = [e + (s - e) * left / RAMP_FRAMES for s, e in zip(start, end)]
            value = tone_played[frame % TONE_FRAMES] * 0.5
            frames.append(tuple(value * share for share in now))
        shares = end
    return frames


write_float_wav("spatial_circle_stereo", 2, circle(2))
write_float_wav("spatial_circle_5_1", 6, circle(6))

# The pick orders that tests/capi/variant_tests.cpp expects (4 variants, 12
# plays). Run the script with --picks to print them.
if "--picks" in sys.argv:
    for seed, mode in ((12345, "random"), (12345, "random_no_repeat"), (0, "random"),
                       (7, "random")):
        print(seed, mode, pick_order(seed, mode, 4, 12))


# ---------------------------------------------------------------------------
# Loop points (docs/adr/0024). Music with an intro, in stereo with 16 bits: the
# intro has 9000 frames, the loop has 24000 frames, and 3000 frames after the
# loop never play. The "smpl" chunk of the file has the loop. Each part has its
# own tone, and the loop has whole periods, so that its end fits its start.

LOOP_START = 9000
LOOP_END = 33000


def intro_loop_frame(i):
    frequency = 300.0 if i < LOOP_START else 440.0 if i < LOOP_END else 700.0
    phase = i if i < LOOP_START else i - LOOP_START
    return (sine(0.5, frequency, phase), sine(0.25, 2.0 * frequency, phase))


music = [intro_loop_frame(i) for i in range(36000)]
write_pcm_wav("input_intro_loop_stereo", 2, 16, music)
loop_path = FOLDER / "input_intro_loop_stereo.wav"
# 7 numbers before the loop count, and one forward loop with its last frame.
smpl = struct.pack("<9I", 0, 0, 0, 60, 0, 0, 0, 1, 0)
smpl += struct.pack("<6I", 0, 0, LOOP_START, LOOP_END - 1, 0, 0)
wav = loop_path.read_bytes() + b"smpl" + struct.pack("<I", len(smpl)) + smpl
loop_path.write_bytes(b"RIFF" + struct.pack("<I", len(wav) - 8) + wav[8:])
# The intro, the loop, and the start of the second pass.
write_float_wav("event_intro_loop", 2,
                [tuple(quantize(value, 16) for value in
                       music[i if i < LOOP_END else i - LOOP_END + LOOP_START])
                 for i in range(36000)])


# The end of a loop (docs/adr/0025). The same music, whose loop the game ends
# after 40000 frames, in the second pass. "pass_end" plays the last 3000 frames
# of the file after that pass. "now" crosses over to them at once in 480 frames.
# Each golden starts 2400 frames before the change and ends with silence.
WINDOW = 2400
ENDED = 40000
FADE = 480


def loop_ending(samples, start, end, ended, fade):
    """The two goldens for the frames `samples` of a file, as frame lists."""
    silence = [(0.0, 0.0)] * WINDOW
    last_pass = samples[end - WINDOW:end + 2 * WINDOW] + silence
    place = start + (ended - end) % (end - start)
    ending = samples[end:] + silence
    at_once = samples[place - WINDOW:place]
    for i in range(2 * WINDOW):
        share = min((i + 1) / (fade + 1), 1.0)
        loop = samples[place + i] if share < 1.0 else (0.0, 0.0)
        at_once.append(tuple(a * (1.0 - share) + b * share
                             for a, b in zip(loop, ending[i])))
    return last_pass[:3 * WINDOW], at_once


played = [tuple(quantize(value, 16) for value in frame) for frame in music]
last_pass, at_once = loop_ending(played, LOOP_START, LOOP_END, ENDED, FADE)
write_float_wav("event_loop_ending", 2, last_pass)
write_float_wav("event_loop_ending_now", 2, at_once)
