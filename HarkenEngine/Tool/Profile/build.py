"""Build a profile-guided Windows x64 Release Engine from this checkout."""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET


SCENARIOS = (
    "RuntimeProfile.PcmStreaming",
    "RuntimeProfile.VorbisPlayback",
    "VariableControlWeightSegment.VoiceRenderAppliesAbsoluteSegmentAndRejectsStaleGeneration",
)


def run(arguments, **kwargs):
    subprocess.run([str(arg) for arg in arguments], check=True, **kwargs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="directory for the training and shipping builds")
    parser.add_argument("--parallel", type=int, help="number of concurrent build jobs")
    parser.add_argument("--cmake-arg", action="append", default=[],
                        help="extra configure argument, such as a dependency cache override")
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("Use a Windows x64 Developer Command Prompt with clang-cl.")
    source = Path(__file__).resolve().parents[3]
    output = args.output.resolve()
    learn, release = output / "learn", output / "release"
    flags = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             f"-DCMAKE_TOOLCHAIN_FILE={source / 'cmake/toolchains/windows-clang-cl.cmake'}",
             "-DHARKEN_BUILD_ENGINE=ON", *args.cmake_arg]
    parallel = ["--parallel", str(args.parallel)] if args.parallel else []
    run(["cmake", "-S", source, "-B", learn, *flags, "-DHARKEN_BUILD_RUNTIME_UNIT_TESTS=ON",
         "-DHARKEN_BUILD_TOOLS=ON", "-DHARKEN_PGO_TRAIN=ON"])
    run(["cmake", "--build", learn, "--target", "harken_pgo_training", *parallel])
    trainer = next(learn.rglob("harken_pgo_training.exe"))
    profdata = Path((learn / "HarkenEngine/pgo-profdata.txt").read_text())
    with tempfile.TemporaryDirectory(prefix="training-", dir=output) as temp:
        scratch = Path(temp)
        profile = scratch / "runtime.profraw"
        report = scratch / "executed.xml"
        run([trainer, "--gtest_filter=" + ":".join(SCENARIOS),
             f"--gtest_output=xml:{report}"], timeout=600, env={**os.environ, "LLVM_PROFILE_FILE": str(profile)})
        cases = {test.get("classname") + "." + test.get("name") for test in ET.parse(report).iter("testcase")
                 if test.get("result") == "completed"}
        if set(SCENARIOS) != cases:
            raise RuntimeError("The training binary did not execute every requested scenario.")
        merged = scratch / "runtime.profdata"
        run([profdata, "merge", profile, "-o", merged])
        digest = hashlib.sha256(merged.read_bytes()).hexdigest()
        # A changed profile changes the compilation command even in a reused output directory.
        destination = output / f"runtime-{digest[:16]}.profdata"
        if not destination.is_file():
            merged.replace(destination)
    run(["cmake", "-S", source, "-B", release, *flags, f"-DHARKEN_PGO_PROFILE={destination}"])
    run(["cmake", "--build", release, "--target", "harken_engine_release", *parallel])
    print(next(release.rglob("HarkenEngine.dll")))


if __name__ == "__main__":
    main()
