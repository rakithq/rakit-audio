"""Makes the interactive music, the metronome and the card sounds of the sound
test room in samples/room/sounds. All of them are computed here: no recording
and no sound pack is used.

Run it from any folder (it needs NumPy, and ffmpeg with libvorbis):

    python3 samples/room/make_music.py

events.toml tells how the files play together. The calm and battle layers are
loops of 4 bars at 120 beats per minute, and the end of each loop rings into
its start. The victory plays once: its last echo is after its 2 bars.
"""

import pathlib
import subprocess

import numpy as np

FOLDER = pathlib.Path(__file__).resolve().parent / "sounds"
RATE = 48000
BEAT = 0.5
BAR = 4 * BEAT
LOOP_BARS = 4
# The tempo of the calibration: a slow beat, so that a long delay does not look
# like the next beat.
CLICK_BEAT = 60.0 / 75.0

# The chord of each bar as MIDI notes: A minor, F, C and G, and its bass note.
CHORDS = [(57, 60, 64), (53, 57, 60), (48, 55, 64), (55, 59, 62)]
ROOTS = [45, 41, 36, 43]

rng = np.random.default_rng(7)


def hertz(note):
    return 440.0 * 2.0 ** ((note - 69) / 12.0)


def times(seconds):
    return np.arange(int(seconds * RATE)) / RATE


def saw(note, seconds, cutoff):
    """A saw wave with soft highs: the harmonics above `cutoff` get weaker."""
    t = times(seconds)
    wave = np.zeros(len(t))
    for harmonic in range(1, 40):
        pitch = hertz(note) * harmonic
        if pitch > 3.0 * cutoff:
            break
        wave += np.sin(2 * np.pi * pitch * t + harmonic) / harmonic / (1 + (pitch / cutoff) ** 2)
    return wave


def bell(note, seconds, decay):
    t = times(seconds)
    pitch = 2 * np.pi * hertz(note) * t
    return (np.sin(pitch) * np.exp(-t / decay)
            + 0.3 * np.sin(2.76 * pitch) * np.exp(-t / (0.3 * decay)))


def envelope(seconds, attack, hold, release):
    t = times(seconds)
    return np.minimum(1, t / attack) * np.where(t < hold, 1, np.exp(-(t - hold) / release))


def smooth(samples, cutoff):
    """A simple low-pass filter."""
    window = np.hanning(int(RATE / cutoff) + 2)[1:-1]
    return np.convolve(samples, window / window.sum(), "same")


class SoundFile:
    """A file in the making. In a loop, all that is after the end goes to the
    start, as if the loop had played before."""

    def __init__(self, seconds, loop=True):
        self.samples = np.zeros(int(round(seconds * RATE)))
        self.loop = loop

    def add(self, seconds, sound, gain):
        first = int(round(seconds * RATE))
        places = np.arange(first, first + len(sound))
        if self.loop:
            np.add.at(self.samples, places % len(self.samples), sound * gain)
        else:
            inside = places < len(self.samples)
            self.samples[places[inside]] += sound[inside] * gain

    def add_room(self, gain):
        """Adds the echoes of a room."""
        t = times(1.8)
        echo = smooth(rng.standard_normal(len(t)) * np.exp(-t / 0.4), 5000)
        echo /= np.sqrt((echo ** 2).sum())
        length = len(self.samples)
        # A transform of the length of the loop wraps the echoes around too.
        size = length if self.loop else length + len(echo)
        wet = np.fft.irfft(np.fft.rfft(self.samples, size) * np.fft.rfft(echo, size), size)
        self.samples = self.samples + gain * wet[:length]


def loop_file():
    return SoundFile(LOOP_BARS * BAR)


def eighths():
    """The time and the bar of each half beat of a loop."""
    for index in range(LOOP_BARS * 8):
        yield index, index * BEAT / 2, index // 8


def calm_pads():
    file = loop_file()
    for bar, chord in enumerate(CHORDS):
        for note in chord:
            file.add(bar * BAR, saw(note, 3.6, 700) * envelope(3.6, 0.3, 1.6, 0.4), 0.13)
    file.add_room(0.35)
    return file


def calm_melody():
    file = loop_file()
    for index, start, bar in eighths():
        file.add(start, bell(CHORDS[bar][index % 3] + 12, 1.6, 0.35), 0.16)
    file.add_room(0.35)
    return file


def battle_drums():
    file = loop_file()
    t = times(0.4)
    kick = np.sin(2 * np.pi * (48 * t + 21.6 * (1 - np.exp(-t / 0.03)))) * np.exp(-t / 0.13)
    snare = (smooth(rng.standard_normal(len(t)), 9000) * np.exp(-t / 0.09) * 1.6
             + 0.5 * np.sin(2 * np.pi * 190 * t) * np.exp(-t / 0.06))
    for index, start, _ in eighths():
        if index % 8 in (0, 3, 4):
            file.add(start, kick, 0.6)
        if index % 4 == 2:
            file.add(start, snare, 0.28)
    file.add_room(0.08)
    return file


def battle_bass():
    file = loop_file()
    for _, start, bar in eighths():
        file.add(start, saw(ROOTS[bar], 0.4, 420) * envelope(0.4, 0.005, 0.18, 0.05), 0.3)
    return file


def battle_strings():
    file = loop_file()
    for beat in range(LOOP_BARS * 4):
        chord = CHORDS[beat // 4]
        for note in (*chord, chord[0] + 12):
            sound = saw(note + 12, 0.8, 2600) * envelope(0.8, 0.02, 0.36, 0.12)
            file.add(beat * BEAT, sound, 0.085)
    file.add_room(0.25)
    return file


def battle_lead():
    """The fastest layer: a hi-hat and high notes on each quarter beat."""
    file = loop_file()
    t = times(0.2)
    noise = rng.standard_normal(len(t))
    hat = (noise - smooth(noise, 6000)) * np.exp(-t / 0.02)
    for index in range(LOOP_BARS * 16):
        start = index * BEAT / 4
        chord = CHORDS[index // 16]
        file.add(start, hat, 0.12 if index % 4 == 2 else 0.06)
        note = (*chord, chord[1] + 12)[(index * 3) % 4] + 24
        file.add(start, saw(note, 0.25, 3500) * envelope(0.25, 0.004, 0.05, 0.05), 0.1)
    file.add_room(0.2)
    return file


def victory():
    """A fanfare of 2 bars in C major. Its last chord rings on after them."""
    file = SoundFile(2 * BAR + 2.0, loop=False)
    notes = [(0.0, 0.25, (60, 64, 67)), (0.25, 0.25, (60, 64, 67)), (0.5, 0.5, (60, 64, 67)),
             (1.0, 0.5, (65, 69, 72)), (1.5, 0.5, (67, 71, 74)), (2.0, 1.6, (67, 72, 76, 84))]
    for start, length, chord in notes:
        for note in chord:
            sound = saw(note, length + 0.8, 2200) * envelope(length + 0.8, 0.015, length, 0.15)
            file.add(start, sound, 0.13)
        file.add(start, saw(chord[0] - 24, length + 0.5, 500)
                  * envelope(length + 0.5, 0.01, length, 0.1), 0.3)
    for index, note in enumerate((72, 76, 79, 84, 88, 91, 96)):
        file.add(2.0 + index * BEAT / 4, bell(note, 1.6, 0.4), 0.1)
    file.add_room(0.4)
    return file


def metronome():
    """One bar of the calibration: 4 clicks that sound the same."""
    file = SoundFile(4 * CLICK_BEAT)
    for beat in range(4):
        file.add(beat * CLICK_BEAT, bell(84, 0.12, 0.02), 0.7)
    return file


def card_play():
    """A short swish: the answer to each press, with no wait."""
    file = SoundFile(0.18, loop=False)
    t = times(0.18)
    noise = rng.standard_normal(len(t))
    file.add(0, (smooth(noise, 7000) - smooth(noise, 900)) * np.sin(np.pi * t / 0.18) ** 2, 0.5)
    return file


def card_note(notes, gap):
    file = SoundFile(1.4, loop=False)
    for index, note in enumerate(notes):
        file.add(index * gap, bell(note, 1.2, 0.28), 0.3)
    file.add_room(0.25)
    return file


def card_miss():
    file = SoundFile(0.3, loop=False)
    t = times(0.3)
    file.add(0, np.sin(2 * np.pi * (110 * t - 90 * t ** 2)) * np.exp(-t / 0.07), 0.5)
    return file


# The files, each with its highest sample. The layers of a section keep their
# levels to each other.
FILES = {
    "calm_pads": (calm_pads, 0.4),
    "calm_melody": (calm_melody, 0.35),
    "battle_drums": (battle_drums, 0.7),
    "battle_bass": (battle_bass, 0.4),
    "battle_strings": (battle_strings, 0.4),
    "battle_lead": (battle_lead, 0.3),
    "victory": (victory, 0.7),
    "metronome": (metronome, 0.7),
    "card_play": (card_play, 0.4),
    "card_good": (lambda: card_note((81,), 0), 0.5),
    "card_perfect": (lambda: card_note((81, 88, 93), BEAT / 8), 0.6),
    "card_miss": (card_miss, 0.5),
}


def main():
    FOLDER.mkdir(exist_ok=True)
    for name, (make, peak) in FILES.items():
        samples = make().samples
        samples = (samples * peak / np.abs(samples).max()).astype("<f4")
        subprocess.run(
            ["ffmpeg", "-nostdin", "-v", "error", "-y", "-f", "f32le", "-ar", str(RATE),
             "-ac", "1", "-i", "-", "-map_metadata", "-1", "-fflags", "+bitexact",
             "-flags:a", "+bitexact", "-c:a", "libvorbis", "-q:a", "4", str(FOLDER / f"{name}.ogg")],
            input=samples.tobytes(), check=True)


if __name__ == "__main__":
    main()
