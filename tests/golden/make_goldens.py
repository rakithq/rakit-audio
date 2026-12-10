"""Makes the hand-made golden WAV files in this folder.

The goldens come from this script, not from the code under test, so that a
test compares the library with an independent reference. Each file is a
32-bit float WAV (format 3) at 48,000 frames per second. Run it from any
folder:

    python3 tests/golden/make_goldens.py
"""

import math
import pathlib
import struct

SAMPLE_RATE = 48000
FOLDER = pathlib.Path(__file__).resolve().parent


def write_float_wav(name, channels, frames):
    """Writes interleaved float frames (a list of tuples) to NAME.wav."""
    data = b"".join(struct.pack("<%df" % channels, *frame) for frame in frames)
    block_align = 4 * channels
    fmt = struct.pack("<HHIIHHH", 3, channels, SAMPLE_RATE, SAMPLE_RATE * block_align,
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
