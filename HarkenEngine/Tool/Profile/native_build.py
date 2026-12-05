"""Build and train the shipping Windows x64 Runtime with native MSVC PGO."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess


def digest(path):
    with path.open("rb") as stream:
        sha = hashlib.sha256()
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            sha.update(chunk)
        return sha.hexdigest()


def workload(description, folder):
    packs, arguments = [], []
    for key in ("init", "content"):
        filename, stable_id = description[key]
        path = (folder / filename).resolve(strict=True)
        packs.append({"path": str(path), "sha256": digest(path)})
        arguments.extend([str(path), str(int(stable_id))])
    platform = Path(packs[0]["path"]).parent
    media = [{"path": path.relative_to(platform).as_posix(), "sha256": digest(path)}
             for path in sorted((platform / "Media").rglob("*.smf")) if path.is_file()]
    actions = [tuple(int(part) for part in pair) for pair in description["actions"]]
    if (len(actions) != 16 or len(set(actions)) != 16 or any(len(pair) != 2 for pair in actions)):
        raise ValueError("Each workload needs 16 distinct action ID pairs")
    for pair in actions:
        arguments.extend(map(str, pair))
    return packs, media, arguments


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="new directory for this build")
    parser.add_argument("workloads", type=Path, help="JSON describing PCM and Vorbis packs and actions")
    parser.add_argument("--parallel", type=int)
    parser.add_argument("--cmake-arg", action="append", default=[])
    parser.add_argument("--clang-vorbis-profile", type=Path,
                        help="use this matching LLVM profile to compile the Vorbis C objects with clang-cl")
    parser.add_argument("--clang-cl", default="clang-cl", help="path to the optional decoder compiler")
    args = parser.parse_args()
    source = Path(__file__).resolve().parents[3]
    output = args.output.resolve()
    spec = json.loads(args.workloads.read_text(encoding="utf-8"))
    folder = args.workloads.resolve().parent
    cases = {name: workload(spec[name], folder) for name in ("pcm", "vorbis")}
    tool_names = ("cl.exe", "link.exe", "pgomgr.exe", "cmake.exe")
    tools = {name: shutil.which(name) for name in tool_names}
    compiler = Path(tools["cl.exe"]) if tools["cl.exe"] else None
    runtime = compiler.with_name("pgort140.dll") if compiler else None
    if not all(tools.values()) or not runtime or not runtime.is_file():
        parser.error("Use an x64 MSVC Developer Command Prompt with CMake and Ninja")
    tools["pgort140.dll"] = str(runtime)
    c_compiler = "cl"
    codec_flags = []
    if args.clang_vorbis_profile:
        c_compiler = shutil.which(args.clang_cl)
        if not c_compiler:
            parser.error("--clang-vorbis-profile requires clang-cl")
        profile = args.clang_vorbis_profile.resolve(strict=True)
        codec_flags.extend(["-DHARKEN_CLANG_VORBIS_PROFILE=" + str(profile), "-DHARKEN_CLANG_CL=" + c_compiler])
        tools["clang-cl.exe"] = c_compiler
    output.mkdir(parents=True, exist_ok=False)
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=source, text=True).strip()
    # A reconfigure must not change the build timestamp between the two links.
    env = dict(os.environ, VSLANG="1033")
    env.setdefault("SOURCE_DATE_EPOCH", subprocess.check_output(
        ["git", "show", "-s", "--format=%ct", head], cwd=source, text=True).strip())
    diff = subprocess.check_output(["git", "diff", "--binary", "HEAD"], cwd=source)
    untracked = subprocess.check_output(
        ["git", "ls-files", "-z", "--others", "--exclude-standard", "--", "HarkenEngine", "cmake", "CMakeLists.txt"],
        cwd=source).split(b"\0")
    manifest = {"head": head, "diff_sha256": hashlib.sha256(diff).hexdigest(),
                "untracked_sources": {os.fsdecode(p): digest(source / os.fsdecode(p)) for p in untracked if p},
                "tools": {str(path): digest(Path(path)) for path in tools.values()},
                "cmake_args": args.cmake_arg, "workloads_sha256": digest(args.workloads), "training": {}}
    if args.clang_vorbis_profile:
        manifest["clang_vorbis_profile_sha256"] = digest(profile)
    build = output / "build"
    pgd = output / "shipping.pgd"
    dll = build / "bin/HarkenEngine.dll"
    host = build / "bin/harken_device_training.exe"

    def compile_phase(phase, target):
        subprocess.run([tools["cmake.exe"], "-S", source, "-B", build, "-G", "Ninja", *args.cmake_arg,
                        *codec_flags, "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=cl",
                        "-DCMAKE_CXX_COMPILER=cl",
                        "-DHARKEN_BUILD_ENGINE=ON", "-DHARKEN_MSVC_PGO_PHASE=" + phase,
                        "-DHARKEN_MSVC_PGO_DATABASE=" + str(pgd)], env=env, check=True)
        parallel = ["--parallel", str(args.parallel)] if args.parallel else []
        log = output / (phase.lower() + ".log")
        with log.open("wb") as stream:
            subprocess.run([tools["cmake.exe"], "--build", build, "--target", target, *parallel],
                           env=env, stdout=stream, stderr=subprocess.STDOUT, check=True)
        if phase == "USE" and b"C4961" in log.read_bytes():
            raise RuntimeError("MSVC rejected the merged training profile: " + str(log))

    compile_phase("BASELINE", "harken_engine_release")
    shutil.copy2(dll, output / "HarkenEngine-baseline.dll")
    manifest["baseline_sha256"] = digest(dll)
    compile_phase("GENERATE", "harken_device_training")
    manifest.update(instrument_sha256=digest(dll), host_sha256=digest(host))
    pgcs = []
    for name, (packs, media, arguments) in cases.items():
        run = output / name
        run.mkdir()
        for src in (host, dll, Path(tools["pgort140.dll"])):
            shutil.copy2(src, run / src.name)
        with (run / "training.log").open("wb") as log:
            subprocess.run([run / host.name, *arguments], cwd=run, stdout=log,
                           stderr=subprocess.STDOUT, timeout=60, check=True)
        if workload(spec[name], folder) != cases[name]:
            raise RuntimeError("Training inputs changed during the build: " + name)
        files = list(run.glob("*.pgc"))
        if len(files) != 1 or not files[0].stat().st_size:
            raise RuntimeError("Expected one fresh counter file for " + name)
        pgcs.extend(files)
        manifest["training"][name] = {"packs": packs, "media": media, "actions": spec[name]["actions"],
                                      "profile_sha256": digest(files[0])}
    subprocess.run([tools["pgomgr.exe"], "/merge", *pgcs, pgd], check=True)
    compile_phase("USE", "harken_engine_release")
    manifest.update(database_sha256=digest(pgd), dll_sha256=digest(dll),
                    cmake_cache_sha256=digest(build / "CMakeCache.txt"))
    (output / "identity.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(dll)


if __name__ == "__main__":
    main()
