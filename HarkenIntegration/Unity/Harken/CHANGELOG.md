# Changelog

All notable changes to Harken for Unity are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this package adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.11.0] - 2027-01-02

Paired with Harken Studio 0.11.0. Export Packs again with Studio 0.11.0 and ship them with this package. Both the Pack binary format and Pack metadata use generation 6.

### Added

- `ActionFiring.ControlMusic` queries, pauses, resumes and seeks the music of a playing Action. Positions count from Entry and are negative in the pickup.
- `Actions.PostAtPosition` starts an Action with a single immediate Play step at a given position.
- `HarkenAudioSystem.ActionCompleted` and `TryGetActionResult` report how each `PlayAction` request ended, including the first step that failed.
- `HarkenEngine.DrainVoiceLimitEvents` reports the sounds that a voice limit rejected or stopped.
- Packs can stream PCM and Vorbis from embedded ranges or external `Media/` files. Directory startup passes plain Packs by path and discovers the adjacent media directory.
- On Android, Harken reads Pack and media assets directly from uncompressed APK entries by offset. The Gradle build hook marks the discovered Harken asset paths for uncompressed delivery.

### Changed

- Unity startup uses automatic render capacity and ignores saved **Max Voices** values. When the selected platform Packs include a voice limit table, the engine applies its limits. Packs without this table keep their previous behavior. Code that passes an explicit capacity to the low-level engine API keeps its existing behavior.
- `HarkenEditorCatalog.RefreshPlatformDirectory(root, platformName, basePlatform, language)` refreshes a directory by platform name. `RefreshPlatform` still takes a platform ID as its second argument.
- `HarkenEditorCatalog.GetSourceWaveforms` lists only the waveforms that Studio exports with **Export Wave Buffer**. For a Pack exported without them it returns an empty list and `VN_CAPABILITY_UNAVAILABLE`. Selecting, previewing and playing Actions does not need them.

### Deprecated

- `HarkenEditorCatalog.GetDuration`, `GetActionPreview`, `GetActionWaveform` and `GetWaveform`, and `HarkenEditorPreview.Scope.GetPlayingWaveform`. Use `GetSourceWaveforms`; for a reference length, `Source.SourceDurationSeconds` is the trimmed length of each source file. With Packs exported by the matching Studio, the deprecated methods still answer for Actions that play a Sound directly, but no longer for Random Containers.
- `HarkenProjectSettings.MaxVoices` and `DefaultMaxVoices`. Voice limits come from the Packs of the selected platform.

### Removed

- Removed selected-Action resource copying and platform ZIP publication and loading. Publish and load the platform directory instead.
- Native ABI 2.0 removes standalone stream registration. Export a Sound with a streamed media reference and load its Pack.
- Removed the obsolete managed stream registration API (`StreamSources`, `StreamByteSource`, `StreamReadCancellation` and `StreamSourceRequest`).

## [0.10.2] - 2026-12-22

Paired with Harken Studio 0.10.2. Projects using 0.10.0 or 0.10.1 can keep their existing Packs and Action bindings.

### Fixed

- Shutting down the engine (`Vn_Term`) while variable-driven sounds are starting or in their initial audio blocks releases active voice variable-slice holds before closing pending variable groups, preventing an access-violation crash on exit or PlayMode stop.
- Activating multiple Action Packs in the same frame reuses accepted bus-only signal plans when bus routing is unchanged instead of exhausting plan slots and dropping subsequent `PlayAction` calls with `VN_BACKPRESSURE`.
- One-way sidechain ducking uses a cubic response relative to the unducked target peak, smooths sustained attenuation while preserving fast transient attacks, and applies a fixed 40 ms recovery time constant across receivers (including existing Packs), eliminating volume flutter when sustained skills overlap repeated impacts.
- Scheduled and immediate `Stop` Actions on shared emitters count public-root captures consistently and skip unrelated rows or retiring tails with released parents instead of falsely triggering `VN_RUNTIME_RECREATE_REQUIRED` or rejecting valid Stops with `VN_BACKPRESSURE`.
- `ActionCatalog.cs.meta` and `GameplayPublication.cs.meta` no longer share a script GUID, eliminating the Unity package import GUID conflict warning and automatic `.meta` rewrite.

## [0.10.1] - 2026-12-03

Paired with Harken Studio 0.10.1. Projects using 0.10.0 can keep their existing Packs and Action bindings.

### Added

- `PackBootstrapSession.SetActionLanguageAsync` selects the language of an individual Action within a running session, including when multiple Actions share the same Sound. Active firings finish in their original language and keep their Ducking send route; `SetLanguageAsync` returns all Actions to the session language.

### Fixed

- On Windows, `HarkenAudioSystem` reopens the audio output when the default playback device changes while the Editor or standalone Player is in the foreground, retrying if the endpoint is temporarily unavailable while preserving active sounds and gameplay Variables without raising `BecameReady` again.
- Exceptions thrown while reading `IHarkenRuntimeParticipant.ShutdownOrder` or calling `BeforeRuntimeShutdown` are logged without skipping remaining shutdown participants or session cleanup.
- `Sequence + Queue` containers start, advance, loop, reset and resume in the Child order authored in the Selection Editor.
- Quad mixes sent to a 7.1 playback device route the two rear channels to the rear speakers, and changing Feedback Delay time on a Voice or Bus during playback crossfades echoes smoothly.
- Under explicit processing limits, `StopAll` stops all affected voices in the same audio block, and active spatial voices continue updating their position after emitter churn.

## [0.10.0] - 2026-11-26

Paired with Harken Studio 0.10.0. Export Packs again with Studio 0.10.0 and ship them with this package. Both the Pack binary format and Pack metadata use generation 5.

### Added

- The package ships two native library editions: Release (`HarkenEngine`) and Development (`HarkenEngineDev`).
- **Project Settings > Harken > Project > Native Library** selects the edition. *Automatic* uses Development in the Editor and in Development Builds, and Release otherwise; *Release* and *Development* force one edition everywhere. Restart Unity after changing it.
- The Game view **Mute Audio** toggle now also mutes Harken output, with a short fade. `HarkenEngine.SetHostOutputMute` does the same from code.
- `PackBootstrapSession.SetLanguageAsync` switches the language of a running session. Loaded Actions switch together, or not at all.
- `PackBootstrap.StartLevelAsync` starts a session and prepares the Actions of the first level together. On Windows it opens the audio device while the Actions load. `VnDeviceMode.VN_DEVICE_REAL_BACKGROUND` selects this device mode for custom hosts.
- `PackBootstrap.StartArchive` starts a session from a ZIP archive of a platform directory.
- `HarkenSpatialSource.SetValue` sets a Variable, by number or by Label, for sounds played on that source.
- `HarkenAudioSystem.RuntimeRecreationRequired` and `HarkenEngine.QueryRuntimeFault` report the first fault after which the engine needs a new session (`RuntimeFaultInfo`, `VN_NOTIFY_RUNTIME_RECREATE_REQUIRED`).
- `VN_OUT_OF_MEMORY` reports a failed allocation that does not end the session.
- Startup refuses a native library whose ABI major version does not match the managed bindings.

### Changed

- Remote communication, snapshot and Monitor features are available only with the Development edition (`HARKEN_ENGINE_DEV`). With the Release edition, the public remote communication methods return `VN_CAPABILITY_UNAVAILABLE`.
- Packs, Actions, Action firings, emitters and Variables no longer have configurable limits; the engine grows its storage as needed. **Max Voices** is 0 in new projects, which lets the engine grow up to 16,384; a stored value is kept. **Max Packs**, **Max Actions**, **Max Simultaneous Playbacks**, **Max Emitters** and **Emitter Variable Slots** are removed from Project Settings.
- The native libraries are named `HarkenEngine` and `HarkenEngineDev` instead of `HarkenCore`.
- Posting an Action by name needs a session started through `PackBootstrap` or `HarkenAudioSystem`.
- The package declares its Unity built-in module dependencies (Audio, JSONSerialize, UnityWebRequest), so they cannot be disabled while the package is installed.
- New settings assets are created at `Assets/Resources/HarkenProjectSettings.asset` and `Assets/Editor/HarkenEditorProjectSettings.asset`. Existing settings assets keep working wherever they are.
- `HarkenAudioSystem.ConfigurePlatformBeforeStartup` has an overload that takes only the platform name.
- Renamed to match the current Pack metadata terms. The previous names remain as obsolete forwarding members:
  - `HarkenAudioSystem.ConfigureCompanionSourceBeforeStartup` is now `ConfigurePackSourceBeforeStartup`, and `HarkenPackSource.CaptureCompanion` is now `CapturePackSource`.
  - `HarkenStreamingPackSource` is now `HarkenStreamingAssetsPackSource`.
  - `ActionResolved.PublicationGeneration` is now `NameTableGeneration`.
  - `HarkenPreparedPacks` is now `HarkenPreviewContent`, and `HarkenEditorCatalog.PreparedPacks` is now `PreviewContent`.
  - `VN_ACTION_TARGET_PIECE` is now `VN_ACTION_TARGET_SEGMENT`.
- The Editor catalog is rebuilt from the Pack metadata. `GameplayPublication` is replaced by `ActionCatalog` (`ProjectId`, `Language`, `InitPackStableId`, `Actions`, `TryFindAction`, `GetPreparationOrder`), and `GameplayAction` by `ActionCatalogEntry` (`Name`, `ActionId`, `PackStableId`). `HarkenEditorCatalog.Catalog` and `HarkenPreviewContent.Catalog` expose it. `GameplayPublication`, `GameplayAction`, `PackManifestEntry`, `PackIndexEntry`, `RetiredGameplayAction` and the `Publication` properties remain as obsolete views of the same catalog; fields that never carried data keep their empty values. `HarkenActionPreview.Action` and `HarkenActionWaveform.Action` return `ActionCatalogEntry`, which converts to `GameplayAction`.
- The Action inspector says Pack directory, Refresh, Save binding and Action instead of publication terms. Bindings saved by earlier versions are not read; save them again.
- Reading a Pack directory no longer compares file identities through platform system calls or rejects file names that differ only in letter case. It does not detect a Studio export in progress; a partially written Pack is rejected as invalid, so retry after the export finishes.

### Deprecated

- `StreamSources`, `StreamByteSource`, `StreamReadCancellation` and `StreamSourceRequest`, which are new in this version and deprecated from the start. Studio does not export streaming resources.
- `CurrentWorld` and `CurrentWorldLoadReport`. No product produces current-world envelopes; load Packs through `PackBootstrap`.
- The low-level Pack API: `Packs.LoadPack`, `LoadInitPack`, `InspectInitPack`, `ActivateCanonicalPackSet` and `UnloadCanonicalPackSet`, `CanonicalPackMember`, `PackByteProvider.LoadPack` and `PackByteProvider.InspectInitPack`. Use `PackBootstrap`.
- The renamed members listed above, `HarkenAudioSystem.ConfigurePlatformBeforeStartup(string, string)`, `HarkenEditorCatalog.RefreshPlatform`, `HarkenProjectSettings.PlatformId`, and the `HarkenProjectSettings` capacity properties and constants, which no longer have any effect.

### Removed

- The `Tests` folder. When you replace the package by hand, delete the old package folder first: tests left over from an earlier version cause compile errors.
- Offline documentation (`Documentation~`) and the suspended PlayableDemo sample. Documentation is now online; see `README.md`.
- The project-specific `HarkenActions.g.cs` and `HarkenVariables.g.cs` symbol files are no longer shipped with the package.
- The `harken-integration.json` manifest. The package is identified by `package.json` only.
- Generated Variable symbols: `HarkenVariableId`, the `HarkenVariableReference` asset, the `HarkenVariableId` overloads of `Values.SetValue` and `QueryVariable` and of `Emitter.QueryVariable`, and the Variable ID picker. `HarkenVariable` now identifies its Variable by name and project only; use Variable names or `VnObjectId` in code.
- Entry points of the retired Pack manifest workflow, which only returned an unsupported result: `GameplayPublication.Parse`, `Read` and `ValidateInit`; `Packs.ReplacePack`; `PackBootstrapSession.Publication`; `HarkenPackSource.Capture`; `HarkenPreparedPacks.Capture`, `Create`, `SupplyPack`, `SetDemandProvider` and `SelectedManifestPath`; `HarkenAudioSystem.ConfigurePreparedSourceBeforeStartup`, `ConfigurePreparedBytesBeforeStartup`, `StartRuntime(HarkenPreparedPacks)` and `StartRuntime(string, Func<string, byte[]>, string)`; `HarkenEditorPreview.Prepare(HarkenPackSource, ulong[], bool)`; `HarkenEditorCatalog.Refresh(string, Func<string, byte[]>, string)`; and `HarkenWaveformPublication`.
- The Platform Id project setting and the hidden Pack source and platform ID fields of `HarkenAudioSystem`. Select a platform directory by name.

### Fixed

- Remote communication failed to start when the project settings asset contained a legacy bind address.
- `HarkenPack` could act on a runtime Ready notification after it was disabled, or after its runtime stopped, during the same notification.
- A failed spatial source creation could leave a partially registered source behind.
- An inactive startup session kept its captured Pack bytes and sources alive.

## [0.9.4] - 2026-11-02

Paired with Harken Studio 0.9.4. These changes come mainly from the included audio runtime.

### Changed

- Sound playback preparation data is reused and variable lookups are faster, reducing repeated preparation work.
- Playback progress tracking and storage for voices awaiting playback need less traversal and allocation.

### Fixed

- Stopping at the natural end, the end of the current loop or an exit marker after a seek now uses the actual playback progress, including seeks performed while paused.
- Exit-marker stops were delayed or missed when source and output sample rates differed and pitch adjustment was applied.
- Seek result queries were inaccurate, seeks could change the duration of finite loops, and seeks could reactivate sounds in their effect tail.
- Pack updates and unloading could release audio data still needed by playing sounds or by other Packs, and failed loading or activation did not clean up prepared resources.
- Content updates did not retain compatible global and emitter variables, and emitter reuse could restore stale values.
- Send gains that overflow are now rejected, and invalid output from bypassed effects no longer contaminates the original signal.
- A failed nested playback could leave content partially started, leave inconsistent state, or report an inaccurate failure reason.

## [0.9.3] - 2026-10-29

Paired with Harken Studio 0.9.3. The package version now follows the Studio version.

### Added

- Action catalog browsing, selection, project binding and playback preview in the Unity Editor are restored, including preview outside Play Mode.
- Action duration queries report an exact duration, a bounded range or an unknown duration, and do not require waveform files.
- Source waveforms are displayed when waveform resources are available. Direct Sounds and single-layer Random Sounds show the waveform of the actual playback selection.

### Changed

- Display-only refreshes keep the current preview session instead of interrupting playback.
- Replaced TextAsset resources can be read again after a refresh.
- Copying Packs and waveform resources keeps the required companion files and their relative directory structure.

### Fixed

- Waveforms of trimmed audio and partial final waveform buckets lost their range or trailing data.
- Stale error messages remained visible on waveform cache hits after resources recovered.
- Startup with an explicit `PackSource` was blocked by a leftover `Init.pack` path setting. Synchronous and asynchronous startup now use the supplied source.

## [0.3.7] - 2026-10-28

First public release, paired with Harken Studio 0.9.2.

### Added

- Unity components: `HarkenAudioSystem`, `HarkenAction`, `HarkenVariable`, `HarkenEmitter` and `HarkenListener`.
- Action playback through components or C# APIs: global, on a specified emitter, or following a game object; state queries, stop with fades, and Seek for supported content.
- Variable writes through `HarkenVariable` or the `Values` API, using numeric values, Label names or Label IDs, globally or per emitter.
- 3D positioning through emitters and the listener, plus Voice controls (volume, pitch, pan, width, spatialization mix, distance scale, filters and sends) and Bus volume, output volume and mute.
- Loading of Init and Action Packs exported by Studio as paired `.bytes` and `.json` files, from directories, TextAssets or custom synchronous and asynchronous readers, with explicit preparation, preload and release.
- Operation results, playback state, notifications and logging. With communication enabled, Studio on the same computer can connect through Remote Connect and Monitor.

### Known issues

- Editor Action browsing, selection and preview are unavailable; enter Action Name and Project Id manually in the Inspector.

[Unreleased]: https://github.com/xindong/harken-studio/compare/HarkenStudio-0.11.0...HEAD
[0.11.0]: https://github.com/xindong/harken-studio/releases/tag/HarkenStudio-0.11.0
[0.10.2]: https://github.com/xindong/harken-studio/releases/tag/HarkenStudio-0.10.2
[0.10.1]: https://github.com/xindong/harken-studio/releases/tag/HarkenStudio-0.10.1
[0.10.0]: https://github.com/xindong/harken-studio/releases/tag/HarkenStudio-0.10.0
[0.9.4]: https://github.com/xindong/harken-studio/releases/tag/HarkenStudio-0.9.4
[0.9.3]: https://github.com/xindong/harken-studio/releases/tag/HarkenStudio-0.9.3
[0.3.7]: https://github.com/xindong/harken-studio/releases/tag/HarkenStudio-0.9.2
