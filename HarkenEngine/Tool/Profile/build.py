"""Build a profile-guided Windows x64 Release Engine from this checkout."""
import argparse
import hashlib
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile


SCENARIOS = (
    "RuntimeProfile.PcmStreaming",
    "RuntimeProfile.VorbisPlayback",
    "VariableControlWeightSegment.VoiceRenderAppliesAbsoluteSegmentAndRejectsStaleGeneration",
)


def run(arguments, **kwargs):
    subprocess.run([str(arg) for arg in arguments], check=True, **kwargs)


def layout_order(output, trainer, packs, map_file, profdata):
    text_symbols = set(re.findall(r"^ 0001:[0-9A-Fa-f]+\s+(\S+)\s+[0-9A-Fa-f]{16}\s",
                                  map_file.read_text(errors="replace"), re.MULTILINE))
    ordered = {}
    required = {"Vn_Init", "Vn_ActivateCanonicalPackSetV2", "Vn_PostAction",
                "Vn_StopActionFiring", "Vn_UnloadCanonicalPackSetV1", "Vn_Term"}
    with tempfile.TemporaryDirectory(prefix="layout-", dir=output) as temp:
        for index, pack in enumerate(packs):
            raw = Path(temp) / f"{index}.profraw"
            merged = raw.with_suffix(".profdata")
            # The trainer runs beside its counter file; Pack arguments still resolve at the caller.
            arguments = list(pack)
            for position in (0, 2):
                arguments[position] = Path(arguments[position]).resolve()
            run([trainer, *arguments], cwd=temp, timeout=120,
                env={**os.environ, "LLVM_PROFILE_FILE": raw.name})
            run([profdata, "merge", raw, "-o", merged])
            trace = subprocess.check_output([profdata, "show", "--temporal-profile-traces", merged],
                                            text=True, errors="replace")
            names = [line.strip().rsplit(";", 1)[-1] for line in trace.splitlines()
                     if line.startswith("    ")]
            if not required.issubset(names):
                raise RuntimeError("The training trace missed a public Pack or playback operation.")
            for name in names:
                if name in text_symbols:
                    ordered[name] = None
    if not required.issubset(ordered):
        raise RuntimeError("The shipping linker map did not resolve the training entry points.")
    data = ("\n".join(ordered) + "\n").encode()
    path = output / f"layout-{hashlib.sha256(data).hexdigest()[:16]}.order"
    path.write_bytes(data)
    return path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="directory for the training and shipping builds")
    parser.add_argument("--parallel", type=int, help="number of concurrent build jobs")
    parser.add_argument("--cmake-arg", action="append", default=[],
                        help="extra configure argument, such as a dependency cache override")
    parser.add_argument("--layout-pack", nargs=6, action="append", default=[],
                        metavar=("INIT", "INIT_ID", "CONTENT", "CONTENT_ID", "ACTION_HI", "ACTION_LO"),
                        help="trace a file-backed Pack and action to order the shipping DLL (repeatable)")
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
    profdata = Path((learn / "HarkenEngine/pgo-profdata.txt").read_text(encoding="utf-8"))
    with tempfile.TemporaryDirectory(prefix="training-", dir=output) as temp:
        scratch = Path(temp)
        profile = scratch / "runtime.profraw"
        # GoogleTest's narrow Windows XML filename loses the output directory's Unicode spelling.
        # Check each passing test on stdout and let the profiler open an ASCII name in the working directory.
        training = subprocess.run([trainer, "--gtest_filter=" + ":".join(SCENARIOS),
                                   "--gtest_color=no", "--gtest_brief=0", "--gtest_print_time=0"],
                                  cwd=scratch, timeout=600, stdout=subprocess.PIPE,
                                  env={**os.environ, "LLVM_PROFILE_FILE": profile.name})
        sys.stdout.buffer.write(training.stdout)
        sys.stdout.buffer.flush()
        training.check_returncode()
        passed = {line[len(b"[       OK ] "):].decode("ascii") for line in training.stdout.splitlines()
                  if line.startswith(b"[       OK ] ")}
        if set(SCENARIOS) != passed:
            raise RuntimeError("The training binary did not pass every requested scenario.")
        merged = scratch / "runtime.profdata"
        run([profdata, "merge", profile, "-o", merged])
        digest = hashlib.sha256(merged.read_bytes()).hexdigest()
        # A changed profile changes the compilation command even in a reused output directory.
        destination = output / f"runtime-{digest[:16]}.profdata"
        if not destination.is_file():
            merged.replace(destination)
    shipping_map = output / "shipping-layout.map"
    map_arg = str(shipping_map) if args.layout_pack else ""
    run(["cmake", "-S", source, "-B", release, *flags, f"-DHARKEN_PGO_PROFILE={destination}",
         f"-DHARKEN_PGO_LAYOUT_MAP={map_arg}", "-DHARKEN_PGO_ORDER="])
    run(["cmake", "--build", release, "--target", "harken_engine_release", *parallel])
    if args.layout_pack:
        learn = output / "layout-learn"
        run(["cmake", "-S", source, "-B", learn, *flags, "-DHARKEN_BUILD_RUNTIME_UNIT_TESTS=ON",
             "-DHARKEN_BUILD_TOOLS=ON", "-DHARKEN_PGO_TRAIN=ON", "-DHARKEN_PGO_LAYOUT_TRAIN=ON"])
        run(["cmake", "--build", learn, "--target", "harken_layout_training", *parallel])
        trainer = next(learn.rglob("harken_layout_training.exe"))
        order = layout_order(output, trainer, args.layout_pack, shipping_map, profdata)
        run(["cmake", "-S", source, "-B", release, f"-DHARKEN_PGO_ORDER={order}"])
        run(["cmake", "--build", release, "--target", "harken_engine_release", *parallel])
    print(next(release.rglob("HarkenEngine.dll")))


if __name__ == "__main__":
    main()
