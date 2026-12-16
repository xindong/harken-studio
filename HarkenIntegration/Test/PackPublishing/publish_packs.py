import argparse
import json
from pathlib import Path
import subprocess
import tempfile


def publish(studio_cli, project, platform, output, release_format="directory"):
    if release_format not in ("directory", "windows-resident"):
        raise ValueError(f"Unsupported publication format: {release_format}")
    if output.exists():
        raise FileExistsError(f"Select a new release directory: {output}")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent, prefix=".harken-release-") as work:
        canonical = Path(work) / "canonical"
        command = [str(studio_cli), "build", "--project", str(project), "--all",
                   "--platform-id", platform, "--clean-redundant", "off", "--output", str(canonical), "--json"]
        built = subprocess.run(command, check=True, stdout=subprocess.PIPE)
        result = json.loads(built.stdout)["result"]
        if not result["success"] or not result["finalization"]["success"]:
            raise RuntimeError("Studio failed to finalize the Pack publication.")
        if release_format == "windows-resident":
            from windows_resident import write_release
            stored = Path(work) / "release"
            stored.mkdir()
            result = write_release(canonical, stored)
            stored.rename(output)
            return dict(destination=str(output), **result)
        if not any(p.is_file() for p in canonical.glob("*/Init.bytes")):
            raise ValueError("Studio publication contains no platform Init Pack.")
        binary_bytes = total_bytes = 0
        for source in canonical.rglob("*"):
            if source.is_symlink():
                raise ValueError(f"Unexpected link in fresh Studio publication: {source}")
            if source.is_file():
                size = source.stat().st_size
                total_bytes += size
                if source.suffix == ".bytes":
                    binary_bytes += size
        canonical.rename(output)
    return dict(destination=str(output), gzip_members=0,
                canonical_binary_bytes=binary_bytes, distribution_binary_bytes=binary_bytes,
                canonical_total_bytes=total_bytes, distribution_total_bytes=total_bytes)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Export one project platform with Studio and publish Unity Pack files.")
    parser.add_argument("--studio-cli", type=Path, required=True)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--platform-id", required=True)
    parser.add_argument("--output", type=Path, required=True, help="A new release directory")
    parser.add_argument("--format", choices=("directory", "windows-resident"), default="directory",
                        help="Publish independent Unity files (default) or Windows resident .hrp files")
    args = parser.parse_args()
    print(json.dumps(publish(args.studio_cli.resolve(), args.project.resolve(), args.platform_id, args.output.resolve(), args.format), indent=2))
