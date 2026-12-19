# Managed PlayAction completion tests

Use a fresh Windows Unity project with the Test Framework, the Unity package under test and its matching x64 development library. Keep the default mixer settings. Copy the `.asmdef` and `.cs` files in this folder to `Assets/Tests`. The test assembly alone uses the development null mixer to advance audio without a device.

Create a temporary Studio project with two non-looping sounds named `Pulse` (24 ms) and `Long` (4 s). Use 48 kHz WAV files. Create these Actions with Play steps in the listed order. Delays are measured from the start of the Action.

| Action | First step | Second step |
| --- | --- | --- |
| PlayShort | Pulse at 0 ms | |
| PlayLong | Long at 0 ms | |
| PlayDelayed | Pulse at 1200 ms | |
| PlayPartial | Pulse at 0 ms | Pulse at 1200 ms |
| PlayFailedThenStop | Pulse at 1200 ms | Pulse at 12000 ms |

Export Windows Packs and copy the **contents** of the Windows folder, including Init and all metadata, to `Assets/StreamingAssets/D1`. Keep generated media and exports outside this repository.

Run the PlayMode tests in the Editor or pass `-batchmode -nographics -projectPath <project> -runTests -testPlatform PlayMode -testFilter ManagedActionCompletionTests -testResults <results.xml>` to Unity. The tests deliberately withhold updates to miss the first delayed deadline. They verify both collection paths without polling the firing in advance, cancellation after a failed step, callback reentry, session restart, bounded history and warmed lookup allocations.
