"""Makes the short sounds of the examples of the user docs in tests/docs/data.

Each sound is a 16-bit WAV with a peak of about -12 dBFS, mono except
music.wav, at 22,050 frames per second, or 8000 for the layers of the fight
music. The sounds are small, because the
examples only need to show the calls. The random values have a fixed seed,
so each run makes the same files. Run it from any folder:

    python3 tests/docs/data/make_sounds.py
"""

import math
import pathlib
import random
import struct

SAMPLE_RATE = 22050
PEAK = 0.25
# The fight music: two bars of four beats at 120 beats per minute.
MUSIC_RATE = 8000
BEAT_FRAMES = MUSIC_RATE // 2
FIGHT_BEATS = 8
FOLDER = pathlib.Path(__file__).resolve().parent


def riff_chunk(name, data):
    """A RIFF chunk, with a pad byte after data of an odd size."""
    return name + struct.pack("<I", len(data)) + data + (b"\0" if len(data) % 2 else b"")


def marker_chunks(markers):
    """The "cue " chunk and the LIST "adtl" chunk of point markers: (frame,
    name) for each one."""
    cue = struct.pack("<I", len(markers))
    adtl = b"adtl"
    for number, (frame, name) in enumerate(markers, start=1):
        cue += struct.pack("<II4sIII", number, frame, b"data", 0, 0, frame)
        adtl += riff_chunk(b"labl", struct.pack("<I", number) + name.encode() + b"\0")
    return riff_chunk(b"cue ", cue) + riff_chunk(b"LIST", adtl)


def write_wav(path, channels, markers=(), sample_rate=SAMPLE_RATE):
    """Writes channels of float samples from -1 to 1 (a list of lists of the
    same length) to PATH as 16-bit PCM, with point markers after the
    samples."""
    count = len(channels)
    frames = zip(*channels)
    data = b"".join(
        struct.pack("<h", round(max(-1.0, min(1.0, s)) * 32767)) for frame in frames for s in frame)
    fmt = struct.pack("<HHIIHH", 1, count, sample_rate, sample_rate * 2 * count, 2 * count, 16)
    body = b"WAVE" + riff_chunk(b"fmt ", fmt) + riff_chunk(b"data", data)
    if markers:
        body += marker_chunks(markers)
    target = FOLDER / path
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(b"RIFF" + struct.pack("<I", len(body)) + body)


def envelope(frame, frames, attack, release):
    """A gain from 0 to 1 with a linear rise and fall, so that no sound
    clicks."""
    t = frame / SAMPLE_RATE
    end = frames / SAMPLE_RATE
    return max(0.0, min(1.0, t / attack, (end - t) / release))


def tone(seconds, frequencies, attack=0.005, release=0.02):
    """Sine tones added together, scaled to PEAK, with an envelope."""
    frames = int(seconds * SAMPLE_RATE)
    scale = PEAK / len(frequencies)
    return [
        scale * envelope(i, frames, attack, release) *
        sum(math.sin(2 * math.pi * f * i / SAMPLE_RATE) for f in frequencies)
        for i in range(frames)
    ]


def step(rng, seconds, brightness):
    """A footstep: a short noise burst that falls away. A brightness near 1
    keeps the high frequencies (stone), a low one removes them (grass)."""
    frames = int(seconds * SAMPLE_RATE)
    samples = []
    last = 0.0
    for i in range(frames):
        noise = rng.uniform(-1.0, 1.0)
        last += brightness * (noise - last)
        fall = math.exp(-i / (0.03 * SAMPLE_RATE))
        samples.append(PEAK * 2.0 * last * fall * envelope(i, frames, 0.002, 0.01))
    return samples


def engine(seconds, frequency):
    """A loop of a low buzz with whole periods, so that the loop has no
    click at its end."""
    periods = round(seconds * frequency)
    frames = round(periods * SAMPLE_RATE / frequency)
    return [
        PEAK * (0.6 * math.sin(2 * math.pi * frequency * i / SAMPLE_RATE) +
                0.4 * math.sin(2 * math.pi * 2 * frequency * i / SAMPLE_RATE))
        for i in range(frames)
    ]


def notes(steps, step_frames, fall):
    """One note for each frequency of STEPS, 0 for a rest. Each note falls
    away with the speed FALL, and ends before the next one starts."""
    samples = []
    for frequency in steps:
        for i in range(step_frames):
            gain = min(1.0, i / 40, (step_frames - i) / 80) * math.exp(-fall * i / step_frames)
            samples.append(PEAK * gain * math.sin(2 * math.pi * frequency * i / MUSIC_RATE))
    return samples


def drums(rng):
    """A low drum on the beats 1 and 3, and noise on the beats 2 and 4."""
    samples = []
    for beat in range(FIGHT_BEATS):
        for i in range(BEAT_FRAMES):
            fall = math.exp(-i / (0.06 * MUSIC_RATE)) * min(1.0, i / 16)
            low = math.sin(2 * math.pi * 70.0 * i / MUSIC_RATE)
            samples.append(PEAK * fall * (low if beat % 2 == 0 else rng.uniform(-0.6, 0.6)))
    return samples


def main():
    rng = random.Random(1)
    write_wav("sounds/beep.wav", [tone(0.3, [880.0])])
    for number in (1, 2):
        write_wav(f"sounds/step_stone_{number}.wav", [step(rng, 0.15, 0.9)])
        write_wav(f"sounds/step_grass_{number}.wav", [step(rng, 0.15, 0.15)])
    write_wav("sounds/engine.wav", [engine(0.5, 55.0)])
    left = tone(1.0, [220.0, 330.0], attack=0.05, release=0.05)
    right = tone(1.0, [277.0, 415.0], attack=0.05, release=0.05)
    write_wav("sounds/music.wav", [left, right])
    # Two words with a marker at the start of each, for subtitles.
    line = tone(0.25, [300.0, 450.0]) + [0.0] * int(0.1 * SAMPLE_RATE) + tone(0.25, [250.0, 375.0])
    write_wav("sounds/line.wav", [line], markers=[(0, "hello"), (int(0.35 * SAMPLE_RATE), "there")])
    half_bar = 2 * BEAT_FRAMES
    write_wav("sounds/fight_strings.wav", [notes([440.0, 523.25, 587.33, 523.25], half_bar, 0.5)],
              sample_rate=MUSIC_RATE)
    write_wav("sounds/fight_bass.wav", [notes([110.0, 0.0, 110.0, 130.81] * 4, BEAT_FRAMES // 2, 2.0)],
              sample_rate=MUSIC_RATE)
    write_wav("sounds/fight_drums.wav", [drums(rng)], sample_rate=MUSIC_RATE)
    # Two lines in English and German: a higher voice in English, a lower
    # one in German, so that a listener hears the change. French has only the
    # second line, so that the example shows a missing file.
    write_wav("voice/en/hello.wav", [tone(0.4, [440.0, 660.0])])
    write_wav("voice/de/hello.wav", [tone(0.4, [330.0, 495.0])])
    write_wav("voice/en/bye.wav", [tone(0.3, [494.0, 741.0])])
    write_wav("voice/de/bye.wav", [tone(0.3, [370.0, 555.0])])
    write_wav("voice/fr/bye.wav", [tone(0.3, [415.0, 622.0])])


if __name__ == "__main__":
    main()
