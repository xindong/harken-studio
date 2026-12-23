# Native Pack playback

Select the Init Pack and one content Pack explicitly and post the Action by ID:

```sh
harken_host pack-play --init-pack /path/to/Init.bytes --content-pack /path/to/Content.bytes --action-id <guid> --seconds 1 --repeats 2
```

The content Pack already contains its nested Action dependencies. The Host reads
only the two selected files; it does not read Studio metadata, require a
manifest or scan a directory. `--action-id` must name the authored root Action
of the content Pack. Use the Host, native runtime and Packs from the same release.

The attenuation probe uses the same selection:

```sh
harken_host att04-nearfar --init-pack /path/to/Init.bytes --content-pack /path/to/Content.bytes --action-id <guid> --distance 1 --null
```

The Host reports the selected Sound under the posted firing, including a Sound reached by nested
Actions. Concurrently starting several Sounds remains ambiguous for the
single-selection diagnostic. Recovery reuses the captured Pack bytes.

Add `--null` for an offline smoke run. It checks rendered PCM and playback
records; it does not validate a physical device or replace listening acceptance.

## Extract a standalone media file

Build the `harken_extract_media` target with `HARKEN_BUILD_TOOLS=ON`. Run it on a
Studio Content pack using the sound UUID and a new output path.

```text
harken_extract_media <content.pack> <sound-uuid> <output-path>
```

For an embedded runtime media reference the tool copies its exact bytes. For older Pack
media it converts the PCM or Vorbis payload to the runtime media format. In a Pack with an external
reference, publish the file under its media UUID in the platform Media directory.
The Sound reference selects resident or streamed playback. The output path must
be new.
