"""Makes the short sounds of the tiny sample in samples/tiny/sounds.

Each sound is a 16-bit mono WAV at 22,050 frames per second, with a peak of
about -15 dBFS, so that two sounds together stay near -12 dBFS. Run it from
any folder:

    python3 samples/tiny/make_sounds.py
"""

import math
import pathlib
import struct

SAMPLE_RATE = 22050
FOLDER = pathlib.Path(__file__).resolve().parent / "sounds"


def write_wav(name, samples):
    """Writes float samples from -1 to 1 to NAME.wav as 16-bit PCM."""
    data = b"".join(struct.pack("<h", round(max(-1.0, min(1.0, s)) * 32767)) for s in samples)
    fmt = struct.pack("<HHIIHH", 1, 1, SAMPLE_RATE, SAMPLE_RATE * 2, 2, 16)
    body = (b"WAVE" + b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" +
            struct.pack("<I", len(data)) + data)
    FOLDER.mkdir(exist_ok=True)
    (FOLDER / (name + ".wav")).write_bytes(b"RIFF" + struct.pack("<I", len(body)) + body)


def envelope(frame, frames, attack, release):
    """A gain from 0 to 1: a linear rise over `attack` seconds at the start and
    a linear fall over `release` seconds at the end, so that no sound clicks."""
    t = frame / SAMPLE_RATE
    end = frames / SAMPLE_RATE
    return max(0.0, min(1.0, t / attack, (end - t) / release))


def tones(seconds, peak, frequencies, attack, release, decay=0.0):
    """Sine tones added together and scaled to `peak`, with an envelope. A
    decay above 0 makes the sound become quieter with time, as a bell does."""
    frames = int(seconds * SAMPLE_RATE)
    samples = []
    for i in range(frames):
        t = i / SAMPLE_RATE
        value = sum(math.sin(2.0 * math.pi * f * t) for f in frequencies) / len(frequencies)
        gain = envelope(i, frames, attack, release) * math.exp(-decay * t)
        samples.append(value * gain)
    top = max(abs(s) for s in samples)
    return [s * peak / top for s in samples]


PEAK = 10.0 ** (-15.0 / 20.0)  # -15 dBFS

# Key 1: a low hum of 4 s. It is a replacement for a loop until event files
# can mark one; a second press of the key stops it with a fade.
write_wav("hum", tones(4.0, PEAK * 0.7, [110.0, 164.81, 220.0], 0.2, 0.3))
# Key 2: a short high beep.
write_wav("beep", tones(0.15, PEAK, [880.0], 0.005, 0.03))
# Key 3: the event has two sounds. Today only the first plays: a major chord.
write_wav("chord_major", tones(0.8, PEAK, [523.25, 659.25, 783.99], 0.005, 0.1, decay=3.0))
write_wav("chord_minor", tones(0.8, PEAK, [440.0, 523.25, 659.25], 0.005, 0.1, decay=3.0))
