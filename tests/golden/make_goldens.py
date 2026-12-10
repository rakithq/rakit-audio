"""Makes the hand-made golden WAV files in this folder.

The goldens come from this script, not from the code under test, so that a
test compares the library with an independent reference. Each golden is a
32-bit float WAV (format 3) at 48,000 frames per second. The input_*.wav
files are sound files that tests give to the library; this script also
computes what the library must play from them. Run it from any folder:

    python3 tests/golden/make_goldens.py
"""

import math
import pathlib
import struct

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

# A stop after 4800 frames with a fade of 0.05 seconds (2400 frames): the
# volume goes down in a straight line and is 0 at the last frame of the fade.
STOP_FRAME = 4800
FADE_FRAMES = 2400
faded = tone_played[:STOP_FRAME] + [
    tone_played[STOP_FRAME + k] * (FADE_FRAMES - 1 - k) / FADE_FRAMES for k in range(FADE_FRAMES)
]
write_float_wav("event_stop_fade_stereo", 2, mono_to_stereo(faded, 9600))

# A 220 Hz tone in a 24,000 Hz float file, 0.25 seconds. The library plays it
# at 48,000 Hz with linear interpolation: each second output frame is half
# way between two frames of the file, and after the last one the sound goes
# to 0.
LOW_RATE = 24000
LOW_FRAMES = 6000
low = [as_float32(0.5 * math.sin(2.0 * math.pi * 220.0 * i / LOW_RATE)) for i in range(LOW_FRAMES)]
write_float_wav("input_tone_24k_float_mono", 1, [(value,) for value in low], LOW_RATE)
resampled = []
for out_frame in range(2 * LOW_FRAMES):
    index, half = divmod(out_frame, 2)
    now = low[index]
    following = low[index + 1] if index + 1 < LOW_FRAMES else 0.0
    resampled.append(now + (following - now) * 0.5 * half)
write_float_wav("event_resample_stereo", 2, mono_to_stereo(resampled, 12800))

# A 24-bit stereo file (440 Hz left, 660 Hz right) in a 5.1 output: only
# front left and front right get sound.
STEREO_FRAMES = 4800
stereo = [(sine(0.5, 440.0, i), sine(0.25, 660.0, i)) for i in range(STEREO_FRAMES)]
write_pcm_wav("input_stereo_24bit", 2, 24, stereo)
write_float_wav("event_stereo_in_5_1", 6,
                [(quantize(left, 24), quantize(right, 24), 0.0, 0.0, 0.0, 0.0)
                 for left, right in stereo])
