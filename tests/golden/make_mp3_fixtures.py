"""Makes the MP3 fixtures in this folder and their expected samples.

The script makes each signal in Python, or takes a WAV fixture of this folder,
and encodes it with LAME or with ffmpeg. The decoder of ffmpeg is the
independent reference: tests compare the decoder of the library with it, with a
tolerance for the small float differences of two decoders. Needs lame, and
ffmpeg with libmp3lame. A new version of an encoder can give other bytes. Run it
from any folder:

    python3 tests/golden/make_mp3_fixtures.py

Outputs, for each fixture NAME:

- input_NAME.mp3: the MP3 file that tests give to the library.
- NAME_decoded.wav: for some of them, its samples from ffmpeg, as a 32-bit float
  WAV file at the sample rate of the file.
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


def run_ffmpeg(arguments, stdin=None):
    return subprocess.run(["ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error", "-y"] + arguments,
                          input=stdin, stdout=subprocess.PIPE, check=True).stdout


def mp3_path(name):
    return FOLDER / ("input_" + name + ".mp3")


def encode_with_lame(name, wav, options):
    """Encodes the WAV file at the path `wav` to input_NAME.mp3."""
    # LAME multiplies the sound by 0.95 when all frames have one bit rate (-b), so
    # that no peak clips. This scale gives the level of the WAV file back.
    scale = ["--scale", str(1 / 0.95)] if "-b" in " ".join(options) else []
    subprocess.run(["lame", "--quiet", "--noreplaygain"] + scale + options +
                   [str(wav), str(mp3_path(name))], check=True)


def encode_samples_with_lame(name, channels, sample_rate, samples, options):
    with tempfile.TemporaryDirectory() as folder:
        wav = pathlib.Path(folder) / "in.wav"
        write_float_wav(wav, channels, sample_rate, samples)
        encode_with_lame(name, wav, options)


def encode_with_ffmpeg(name, channels, sample_rate, samples, options):
    """Encodes interleaved float samples to input_NAME.mp3. ffmpeg writes a tag
    in front of the audio, and its own header with the silence."""
    raw = struct.pack("<%df" % len(samples), *samples)
    layout = {1: "mono", 2: "stereo"}[channels]
    # bitexact keeps the version of ffmpeg out of the file.
    run_ffmpeg(["-f", "f32le", "-ar", str(sample_rate), "-ch_layout", layout, "-i", "pipe:0",
                "-c:a", "libmp3lame", "-metadata", "title=Test", "-fflags", "+bitexact",
                "-flags:a", "+bitexact"] + options + [str(mp3_path(name))], stdin=raw)


def decode(name, channels, sample_rate, frames):
    """Decodes input_NAME.mp3 with ffmpeg and writes NAME_decoded.wav."""
    raw = run_ffmpeg(["-c:a", "mp3float", "-i", str(mp3_path(name)), "-f", "f32le",
                      "-ac", str(channels), "-ar", str(sample_rate), "pipe:1"])
    samples = struct.unpack("<%df" % (len(raw) // 4), raw)
    assert len(samples) == frames * channels, "ffmpeg gave %d frames of %s" % (
        len(samples) // channels, name)
    write_float_wav(FOLDER / (name + "_decoded.wav"), channels, sample_rate, samples)


def tone(frequency, sample_rate, frame):
    return math.sin(2.0 * math.pi * frequency * frame / sample_rate)


# Music with an intro and a loop, from the WAV fixture of the loop points (see
# make_goldens.py): 36000 frames in stereo at 48,000 Hz. The tests play the WAV
# file and the MP3 files side by side, so there is no decoded file. The first
# one has the same bit rate in each frame, the second one a variable bit rate,
# and the third one a checksum in each frame.
MUSIC = FOLDER / "input_intro_loop_stereo.wav"
encode_with_lame("mp3_intro_loop_cbr", MUSIC, ["-b", "128", "-m", "j"])
encode_with_lame("mp3_intro_loop_vbr", MUSIC, ["-V", "2", "-m", "j"])
encode_with_lame("mp3_intro_loop_crc", MUSIC, ["-b", "160", "-m", "s", "-p"])

# The chord of vorbis_chord_stereo in stereo, 44,100 Hz, 0.25 seconds, from
# ffmpeg, with a short tag before the audio.
RATE = 44100
FRAMES = 11025
stereo = []
for i in range(FRAMES):
    envelope = min(1.0, i / 441.0, (FRAMES - 1 - i) / 441.0)
    left = 0.2 * (tone(261.63, RATE, i) + tone(329.63, RATE, i) + tone(392.0, RATE, i))
    right = 0.2 * (tone(220.0, RATE, i) + tone(261.63, RATE, i) + tone(329.63, RATE, i))
    stereo += [envelope * left, envelope * right]
encode_with_ffmpeg("mp3_chord_stereo", 2, RATE, stereo, ["-b:a", "128k"])
decode("mp3_chord_stereo", 2, RATE, FRAMES)

# A tone in mono at 22,050 Hz (MPEG 2), 0.3 seconds, with a variable bit rate.
RATE = 22050
FRAMES = 6615
mono = []
for i in range(FRAMES):
    envelope = min(1.0, i / 220.0, (FRAMES - 1 - i) / 220.0)
    mono.append(envelope * (0.4 * tone(440.0, RATE, i) + 0.15 * tone(880.0, RATE, i) +
                            0.05 * tone(1320.0, RATE, i)))
encode_samples_with_lame("mp3_tone_mono", 1, RATE, mono, ["-V", "4", "--resample", "22.05"])
decode("mp3_tone_mono", 1, RATE, FRAMES)

# A sweep with quiet noise in mono at 11,025 Hz (MPEG 2.5), 1.5 seconds, with no
# header that tells the silence of the encoder.
RATE = 11025
FRAMES = 16537
sweep = []
phase = 0.0
noise = 1
for i in range(FRAMES):
    phase += 2.0 * math.pi * (200.0 + 1800.0 * i / FRAMES) / RATE
    # A linear congruential generator, so that the noise is the same in each
    # run.
    noise = (noise * 1103515245 + 12345) % 2147483648
    sweep.append(0.4 * math.sin(phase) + 0.05 * (noise / 1073741824.0 - 1.0))
encode_samples_with_lame("mp3_sweep_mono", 1, RATE, sweep,
                         ["-b", "32", "-t", "--resample", "11.025"])

# Long sounds for the streams, whose blocks have only a part of the file: a tone
# whose loud and bright parts change with quiet ones, in mono at 44,100 Hz, 5
# seconds. With one bit rate, a frame has 208 or 209 bytes: the frames at this
# sample rate have no whole number of bytes. With a variable bit rate, the
# sizes of the frames change a lot.
RATE = 44100
FRAMES = 5 * RATE
long_sound = []
noise = 1
for i in range(FRAMES):
    noise = (noise * 1103515245 + 12345) % 2147483648
    bright = 0.5 - 0.5 * math.cos(2.0 * math.pi * i / (1.25 * RATE))
    slow = 300.0 + 40.0 * (i // 11025 % 7)
    long_sound.append(0.3 * tone(slow, RATE, i) +
                      bright * bright * 0.25 * (noise / 1073741824.0 - 1.0))
encode_samples_with_lame("mp3_long_cbr", 1, RATE, long_sound, ["-b", "64"])
encode_samples_with_lame("mp3_long_vbr", 1, RATE, long_sound, ["-V", "5"])
