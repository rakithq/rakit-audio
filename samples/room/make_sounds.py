"""Makes the sounds of the sound test room in samples/room/sounds from CC0
packs. sounds/CREDITS.txt names each source file, its author, its page and
its licence.

Download and unpack the packs into one folder first:

    PACKS/Fantozzi-footsteps/ogg/...   Fantozzi-footsteps.7z
    PACKS/sci-fi-sounds/Audio/...      kenney_sci-fi-sounds.zip
    PACKS/voiceover-pack/Male/...      kenney_voiceover-pack.zip
    PACKS/voiceover-pack/Female/...
    PACKS/interface-sounds/Audio/...   kenney_interfaceSounds.zip
    PACKS/synthwavehouse_0.ogg         the music loop

then run it from any folder (it needs ffmpeg with libvorbis):

    python3 samples/room/make_sounds.py PACKS

The music, the footsteps and the sounds of the controls are copies of the
files of the packs. The drone is a Kenney engine sound, cut so that it loops
with no click. The dialog line joins six Kenney voice lines into one IMA
ADPCM WAV file, with a region marker for each line: the name of the region is
the subtitle.
"""

import array
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile

FOLDER = pathlib.Path(__file__).resolve().parent / "sounds"

# The footsteps: the left and the right foot of each pack file, in turn.
STEPS = {
    "stone": ["StoneL1", "StoneR1", "StoneL2", "StoneR2", "StoneL3", "StoneR3"],
    "grass": ["SandL1", "SandR1", "SandL2", "SandR2", "SandL3", "SandR3"],
}

# The sounds of the controls: the pack file of each one.
CONTROLS = {
    "ui_hover": "tick_002",
    "ui_move": "select_001",
    "ui_press": "click_002",
    "ui_tick": "tick_004",
    "ui_toggle": "toggle_001",
}

# The drone, and the time in seconds over which its end fades into its start.
DRONE = "sci-fi-sounds/Audio/spaceEngineSmall_002.ogg"
DRONE_CROSSFADE = 0.25

# The dialog: the voice, the file and the subtitle of each line.
LINES = [
    ("Female", "war_look_out", "Look out!"),
    ("Male", "war_cover_me", "Cover me!"),
    ("Female", "war_target_engaged", "Target engaged."),
    ("Male", "war_watch_my_back", "Watch my back."),
    ("Female", "objective_achieved", "Objective achieved."),
    ("Male", "mission_completed", "Mission completed."),
]
DIALOG_RATE = 22050
# Silence before the first line and between two lines, and the time that a
# subtitle stays after its line, in seconds.
LEAD = 0.25
GAP = 0.45
HOLD = 0.35
# The level below which the start and the end of a line count as silence.
SILENCE = 0.01


def decode(path, rate, channels=1):
    """Decodes a sound file with ffmpeg to float samples."""
    raw = subprocess.run(
        ["ffmpeg", "-nostdin", "-v", "error", "-i", str(path), "-ac", str(channels),
         "-ar", str(rate), "-f", "f32le", "-"],
        check=True, capture_output=True).stdout
    samples = array.array("f")
    samples.frombytes(raw)
    return samples


def encode(samples, rate, path, codec_arguments):
    """Encodes mono float samples with ffmpeg."""
    with tempfile.TemporaryDirectory() as folder:
        raw = pathlib.Path(folder) / "in.f32"
        raw.write_bytes(samples.tobytes())
        subprocess.run(
            ["ffmpeg", "-nostdin", "-v", "error", "-y", "-f", "f32le", "-ar", str(rate),
             "-ac", "1", "-i", str(raw), "-map_metadata", "-1", "-fflags", "+bitexact",
             "-flags:a", "+bitexact", *codec_arguments, str(path)],
            check=True)


def make_drone(packs):
    """Cuts the drone so that it loops: its last DRONE_CROSSFADE seconds fade
    into its first ones, and the file ends where the fade starts."""
    samples = decode(packs / DRONE, 44100)
    fade = int(DRONE_CROSSFADE * 44100)
    body = len(samples) - fade
    loop = array.array("f", samples[:body])
    for index in range(fade):
        weight = index / fade
        loop[index] = samples[index] * weight + samples[body + index] * (1.0 - weight)
    encode(loop, 44100, FOLDER / "drone.ogg", ["-c:a", "libvorbis", "-q:a", "3"])


def trim(samples):
    """Removes the silence at the start and at the end of a line."""
    loud = [index for index, value in enumerate(samples) if abs(value) >= SILENCE]
    return samples[loud[0]:loud[-1] + 1] if loud else samples


def riff_chunk(name, data):
    """A RIFF chunk, with a pad byte after data of an odd size."""
    return name + struct.pack("<I", len(data)) + data + (b"\0" if len(data) % 2 else b"")


def marker_chunks(regions):
    """The "cue " chunk and the LIST "adtl" chunk of the regions: (first
    frame, frames, name) for each one. Each cue point has its first frame in
    dwSampleOffset; a "labl" chunk gives its name and an "ltxt" chunk its
    length."""
    cue = struct.pack("<I", len(regions))
    adtl = b"adtl"
    for number, (first, frames, name) in enumerate(regions, start=1):
        cue += struct.pack("<II4sIII", number, first, b"data", 0, 0, first)
        adtl += riff_chunk(b"labl", struct.pack("<I", number) + name.encode() + b"\0")
        adtl += riff_chunk(b"ltxt", struct.pack("<II4sHHHH", number, frames, b"rgn ", 0, 0, 0, 0))
    return riff_chunk(b"cue ", cue) + riff_chunk(b"LIST", adtl)


def make_dialog(packs):
    """Joins the lines into dialog.wav, with a region for each subtitle."""
    dialog = array.array("f", [0.0] * int(LEAD * DIALOG_RATE))
    starts = []
    for voice, name, text in LINES:
        line = trim(decode(packs / "voiceover-pack" / voice / (name + ".ogg"), DIALOG_RATE))
        starts.append((len(dialog), len(line), text))
        dialog.extend(line)
        dialog.extend([0.0] * int(GAP * DIALOG_RATE))
    regions = []
    for index, (first, frames, text) in enumerate(starts):
        end = first + frames + int(HOLD * DIALOG_RATE)
        if index + 1 < len(starts):
            end = min(end, starts[index + 1][0])
        regions.append((first, end - first, text))
    path = FOLDER / "dialog.wav"
    encode(dialog, DIALOG_RATE, path, ["-c:a", "adpcm_ima_wav"])
    # Puts the markers after the chunks of ffmpeg and sets the new RIFF size.
    data = path.read_bytes() + marker_chunks(regions)
    path.write_bytes(data[:4] + struct.pack("<I", len(data) - 8) + data[8:])


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: make_sounds.py PACKS")
    packs = pathlib.Path(sys.argv[1])
    FOLDER.mkdir(exist_ok=True)
    shutil.copyfile(packs / "synthwavehouse_0.ogg", FOLDER / "music.ogg")
    for surface, names in STEPS.items():
        for number, name in enumerate(names, start=1):
            shutil.copyfile(packs / "Fantozzi-footsteps" / "ogg" / f"Fantozzi-{name}.ogg",
                            FOLDER / f"{surface}_{number}.ogg")
    for control, name in CONTROLS.items():
        shutil.copyfile(packs / "interface-sounds" / "Audio" / f"{name}.ogg",
                        FOLDER / f"{control}.ogg")
    make_drone(packs)
    make_dialog(packs)


if __name__ == "__main__":
    main()
