"""Regenerate synthetic Ogg fixtures with ffmpeg/libvorbis."""
import argparse
import math
import pathlib
import struct
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--matrix-only", action="store_true")
args = parser.parse_args()
specs = []
if not args.matrix_only:
    specs.extend((f"signal-{channels}.ogg", channels, layout, 48000, 3, 144137)
                 for channels, layout in ((1, "mono"), (2, "stereo"), (4, "quad"), (6, "5.1"), (8, "7.1")))
specs.extend((f"stereo-48000-q{quality}.ogg", 2, "stereo", 48000, quality, 48137)
             for quality in range(11))
specs.extend((f"stereo-{rate}-q4.ogg", 2, "stereo", rate, 4, rate + 137)
             for rate in (22050, 32000, 44100))
with tempfile.TemporaryDirectory() as directory:
    for name, channels, layout, rate, quality, frames in specs:
        raw = pathlib.Path(directory) / "signal.f32"
        with raw.open("wb") as output:
            for frame in range(frames):
                for channel in range(channels):
                    value = 0.12 * math.sin(2 * math.pi * (213 + 97 * channel) * frame / rate)
                    if frame % (rate // 8) < 40:
                        value += 0.16 * ((frame * 73 + channel * 19) % 101 / 50 - 1)
                    output.write(struct.pack("<f", value))
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "f32le", "-ar", str(rate),
                        "-ac", str(channels), "-channel_layout", layout, "-i", str(raw),
                        "-c:a", "libvorbis", "-q:a", str(quality), str(root / name)],
                       check=True, timeout=30)
        print(f"{name}: {(root / name).stat().st_size} bytes")
