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
