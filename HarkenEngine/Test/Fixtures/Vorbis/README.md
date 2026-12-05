These fixtures contain synthetic, project-generated signals, not recordings.
Run `generate.py` with ffmpeg and its libvorbis encoder to regenerate them;
`--matrix-only` preserves the original five channel-layout inputs.

The original `signal-N.ogg` files contain 144137 frames at 48 kHz, quality 3.
Channels carry distinct tones and deterministic transients to detect ordering,
seek, loop and tail errors. Tests build the temporary packet container in
memory; only original Ogg inputs are stored here.

The stereo rate/quality matrix adds 14 representative inputs:

- `stereo-48000-q0.ogg` through `stereo-48000-q10.ogg`: 48137 frames each,
  every integer quality from 0 through 10 at 48 kHz.
- `stereo-22050-q4.ogg`, `stereo-32000-q4.ogg`, and `stereo-44100-q4.ogg`:
  sample-rate + 137 frames each, quality 4.

This covers representative rates and every integer quality, not the full
sample-rate by quality Cartesian product. The checked-in matrix was generated
with ffmpeg 8.1.1 essentials (gcc 15.2.0), using libvorbis. Files range from
8880 to 20663 bytes. Tests use independent linear vorbisfile decoding as the
sample reference for full decoding, seeks and loops, and compare non-mix-rate
compressed playback with PCM playback through the same engine resampler.

Action language replacement tests encode 48 kHz and 32 kHz stereo signals in memory
with the test reference encoder, then compare Runtime output to reference PCM.
