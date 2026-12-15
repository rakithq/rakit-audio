"""Makes the IMA ADPCM fixtures in this folder and their expected samples.

The script makes each signal in Python, encodes it with the IMA ADPCM WAV
encoder of ffmpeg, and decodes the result again with the decoder of ffmpeg.
The decode is the independent reference: tests compare the decoder of the
library with it. Needs ffmpeg. Run it from any folder:

    python3 tests/golden/make_adpcm_fixtures.py

Outputs, for each fixture NAME:

- input_NAME.wav: the IMA ADPCM WAV file that tests give to the library.
- NAME_decoded.wav: its samples from ffmpeg, as a 32-bit float WAV file at
  the sample rate of the file, cut to the frame count of its "fact" chunk
  (ffmpeg gives all frames of the last block).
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


def fact_frames(data):
    """The frame count of the "fact" chunk of a WAV file."""
    offset = 12
    while offset + 8 <= len(data):
        chunk_id = data[offset:offset + 4]
        size = struct.unpack("<I", data[offset + 4:offset + 8])[0]
        if chunk_id == b"fact":
            return struct.unpack("<I", data[offset + 8:offset + 12])[0]
        offset += 8 + size + (size & 1)
    raise ValueError("no fact chunk")


def make(name, channels, sample_rate, samples, block_size):
    """Encodes interleaved float samples to input_NAME.wav and writes the
    decode of ffmpeg to NAME_decoded.wav."""
    raw = struct.pack("<%df" % len(samples), *samples)
    path = FOLDER / ("input_" + name + ".wav")
    with tempfile.TemporaryDirectory() as folder:
        out = pathlib.Path(folder) / "out.wav"
        # bitexact keeps the version of ffmpeg out of the file.
        run(["-f", "f32le", "-ar", str(sample_rate), "-ac", str(channels), "-i", "pipe:0",
             "-c:a", "adpcm_ima_wav", "-block_size", str(block_size), "-map_metadata", "-1",
             "-fflags", "+bitexact", "-flags:a", "+bitexact", str(out)], stdin=raw)
        path.write_bytes(out.read_bytes())
    decoded = run(["-i", str(path), "-f", "f32le", "-c:a", "pcm_f32le", "pipe:1"])
    frames = fact_frames(path.read_bytes())
    values = list(struct.unpack("<%df" % (len(decoded) // 4), decoded))[:frames * channels]
    assert len(values) == frames * channels, "ffmpeg gave fewer frames than the file has"
    write_float_wav(FOLDER / (name + "_decoded.wav"), channels, sample_rate, values)


def sine(amplitude, frequency, frame, sample_rate):
    return amplitude * math.sin(2.0 * math.pi * frequency * frame / sample_rate)


# Mono, 22,050 Hz: a 440 Hz tone that rises from silence and a jump to a
# loud chord, so that the step index goes up and down. Blocks of 256 bytes
# hold 505 frames; 3000 frames end in a part of the sixth block.
tone = []
for i in range(3000):
    level = min(1.0, i / 600.0)
    value = sine(0.6 * level, 440.0, i, 22050)
    if i >= 1800:
        value = sine(0.45, 523.25, i, 22050) + sine(0.45, 1318.5, i, 22050)
    tone.append(value)
make("adpcm_tone_mono", 1, 22050, tone, 256)

# Stereo, 44,100 Hz: 330 Hz left and 550 Hz right at other levels. Blocks
# of 1024 bytes hold 1017 frames; 5000 frames end in a part of the fifth
# block.
chord = []
for i in range(5000):
    chord.append(sine(0.5, 330.0, i, 44100))
    chord.append(sine(0.3, 550.0, i, 44100) + sine(0.1, 4400.0, i, 44100))
make("adpcm_chord_stereo", 2, 44100, chord, 1024)

# Stereo, 48,000 Hz, the rate of the test contexts, for the C API tests of
# the load modes: 480 Hz left and 720 Hz right, whole cycles in 6000 frames,
# so that a loop has no jump. Blocks of 512 bytes hold 505 frames; 6000
# frames end in a part of the twelfth block.
loop = []
for i in range(6000):
    loop.append(sine(0.5, 480.0, i, 48000))
    loop.append(sine(0.25, 720.0, i, 48000))
make("adpcm_loop_stereo", 2, 48000, loop, 512)
