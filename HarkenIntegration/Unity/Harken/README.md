# Harken for Unity

**English** | [简体中文](README.zh-CN.md)

`com.harken.core` integrates the Harken game-audio engine into Unity.

Documentation: https://harkenstudio.xd.com/document/0.10.1/en/unity-integration.html

## What It Is

Harken is a game-audio middleware. Sound designers author sounds and playback logic in Harken Studio and export them as Packs; this package loads those Packs in a Unity game and plays them through the Harken engine, so game code triggers sounds by name instead of handling audio files directly.

## Prepare first-level audio on Windows

Games that own the audio session can call `await PackBootstrap.StartLevelAsync(source, config, actionNames, cancellation)` on the Unity main thread. Create the source from the platform Pack directory and pass the Action names needed for the first level. Supported Windows runtimes open the output while preparing these sounds. To play an opening cue immediately, create its emitter and post the Action in `onPrepared`, returning the post result. Playback starts at the beginning of the cue on the real output. On `VN_OK` both the level and the device are ready. Call `Preparation.Release()` when leaving the level and `Session.Shutdown()` when ending the session. Scenes using the default audio component let that component own startup and shutdown.

## Read the final result of PlayAction

`HarkenAudioSystem.PlayAction` returns the submission result. On `VN_OK`, keep both `system.PlaybackSessionId` and the returned `ActionFiring`. The system owns its release. Subscribe to `system.ActionCompleted` before posting, or call `system.TryGetActionResult(sessionId, firing, out var result)` on the Unity main thread. Collection runs during a frame or the next PlayAction call. A callback can run inside that next call.

`result.Info` contains the Action ID, outcome and terminal reason. `FirstFailedStep` identifies the first failed direct step in authored order and its error, even if a later stop cancelled the Action. A failed step lookup leaves this field empty and sets `StepQueryResult`. Query and release errors are reported separately through `OperationCompleted`. A release retry never repeats the completion.

Each component retains the last 64 observed completions across session restarts. `EvictedActionResultCount` counts overwritten entries. Lookup returns false for pending, unknown or evicted requests. Shutdown does not synthesize an outcome for requests whose terminal state was never observed.

## Control a playing music Action

Call `firing.ControlMusic(VnMusicActionCommand.VN_MUSIC_ACTION_QUERY, out var status)` on the Unity main thread. Pause and resume apply to every music root of that firing, including pending transitions and envelopes. Seek with `firing.ControlMusic(VnMusicActionCommand.VN_MUSIC_ACTION_SEEK, out status, positionFrame)`. The position is an absolute frame offset at `status.mixRate`. Use zero for all other commands.

`VN_OK` accepts a command. Query again to check `status.state` and `(VnResult)status.result`. During preparation, `effectiveMixFrame` is `ulong.MaxValue`. A successful seek switches every prepared root at one mix frame. A failed seek keeps the previous playback. Position and generation describe the first music root in Action order. The existing `firing.Seek` and its ticket still apply to independent Sounds.

## Features

- Start the engine from Project Settings with a selected Pack directory, or from code with directory, byte or custom sources.
- Post Actions by name, stop them, and follow their playback state.
- Write Variables by name to drive authored parameters.
- Position sounds in 3D with emitter and listener components that follow Unity transforms.
- Load and release Packs explicitly, with per-language and per-platform Pack directories.
- Preview Actions in the Unity Editor.
- Connect Harken Studio to a running game for live inspection.

## Requirements

| Item | Requirement |
| --- | --- |
| Unity | 2022.3 or later |
| Platforms | Windows x64, macOS, Linux x64, Android arm64-v8a, iOS |
| Unity built-in modules | Audio, JSONSerialize, UnityWebRequest (declared as package dependencies) |
| Content | Packs exported by Harken Studio |

## Versions and Compatibility

- The package version is the `version` field of `package.json`. It follows the Harken Studio version.
- The package ships two native library editions: Release (`HarkenEngine`) and Development (`HarkenEngineDev`). **Project Settings > Harken > Project > Native Library** selects the edition: *Automatic* uses Development in the Editor and in Development Builds and Release otherwise; *Release* and *Development* force one edition everywhere. Restart Unity after changing it.
- Remote communication works only with the Development edition; with the Release edition its methods return `VN_CAPABILITY_UNAVAILABLE`.
- Startup refuses a native library whose ABI major version differs from the managed bindings.
- Each package version reads one Pack metadata version (currently 5). Export Packs with a Harken Studio release that writes that version. The engine checks the Pack binary version itself.

## Runtime Faults

If an operation returns `VN_RUNTIME_RECREATE_REQUIRED`, subscribe to `HarkenAudioSystem.RuntimeRecreationRequired` or call `HarkenEngine.QueryRuntimeFault(out RuntimeFaultInfo info)` for the first fault. Stop posting work and shut down and initialize a new session. A `VN_OUT_OF_MEMORY` result alone permits the current session to continue.

## License

See [LICENSE.md](LICENSE.md) and [NOTICE.md](NOTICE.md).
