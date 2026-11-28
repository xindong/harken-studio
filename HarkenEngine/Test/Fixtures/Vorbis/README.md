These fixtures contain synthetic, project-generated signals, not recordings.
Run `generate.py` with ffmpeg and its libvorbis encoder to regenerate them.
Each signal-*.ogg file contains 144137 frames at 48 kHz, encoded at quality 3. Channels
carry distinct tones and short deterministic transients to detect ordering,
seek, loop and tail errors. The temporary packet container is generated in
memory by the tests; only the original Ogg inputs are stored here.

The Action language replacement tests use two additional stereo inputs from
the same synthetic signal generator (commit 39b2b48b1, generate.py with
--matrix-only). stereo-48000-q3.ogg has 48137 frames at 48 kHz and Vorbis
quality 3. stereo-32000-q4.ogg has 32137 frames at 32 kHz and quality 4.
