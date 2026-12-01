# Profile-guided Windows x64 Release Engine

From a Windows x64 Developer Command Prompt with CMake, Python 3, and the
Visual Studio Clang tools installed, run this command from the checkout:

    python HarkenEngine/Tool/Profile/build.py build/runtime-profile --parallel 8

The script builds an instrumented Runtime, plays mono and stereo Vorbis
streams at 1, 4 and 16 voices, starts 16 PCM streams over time, and runs
the voice weight segment regression. The workload uses the checked-in
fixtures and the Runtime test dependencies. Each run generates its own
LLVM profile and rebuilds the shipping DLL at
`build/runtime-profile/release/bin/HarkenEngine.dll`. The training and
shipping binaries use separate build directories. Use a separate output
directory for each concurrent build. For an offline dependency cache,
pass the usual CMake cache overrides with repeated `--cmake-arg=-D...`.

To also lay out shipping code in first-use order, append
`--layout-pack INIT INIT_ID CONTENT CONTENT_ID ACTION_HI ACTION_LO`. Pass paths
to a matching Init and Content Pack, their decimal stable IDs, and the two
decimal halves of a looping or long audible Action ID. Repeat the option to
include more workloads, such as PCM and Vorbis. Each workload runs in a new
process, activates the files through the public API, plays 96 null-device
blocks, stops the Action, and unloads the Pack. The builder orders only
symbols present in the shipping linker map and relinks the release DLL.

For native MSVC basic-block placement, run this from an x64 MSVC Developer
Command Prompt on a machine with a default playback device:

    python HarkenEngine/Tool/Profile/native_build.py build/native-pgo workloads.json

The new output directory holds the baseline DLL, instrumented device runs,
merged profile database, logs, and file hashes. The optimized shipping DLL
is in `build/native-pgo/build/bin/HarkenEngine.dll`. The build needs Ninja,
CMake, Git, Python, and the x64 MSVC profiling tools (`pgomgr`, `pgort140`).

Supply two workloads in the JSON file under the keys `pcm` and `vorbis`.
Each workload has `init` and `content` fields containing `["path", stableId]`,
and an `actions` array containing sixteen distinct `[high64, low64]` ID pairs.
Pack paths are relative to the JSON file or absolute. Use decimal integer
strings for 64-bit IDs when producing the JSON from a tool with limited
integer precision. Supply sixteen different streaming sounds per encoding,
each with an initial Play step and at least six seconds of playable audio.

The client opens the shipping DLL, activates the two files, posts all sixteen
Actions, and runs 320 updates at 60 Hz. It checks that its process has an
active Windows render session and that each Play step remains active, then
stops and releases each firing, unloads the Pack, and checks for starvation.
Each codec runs in a fresh directory and contributes one counter file.

To compile the Vorbis C decoder with clang-cl, pass
`--clang-vorbis-profile path/to/runtime.profdata`. Supply the LLVM profile
from this checkout's Clang streaming training build, and use
`--clang-cl path/to/clang-cl.exe` if needed. The decoder emits AMD64 COFF
objects. The Runtime C++ sources still use MSVC device training and LTCG.
