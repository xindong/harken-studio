"""Export the five ManagedActionCompletionTests Packs into a blank Unity project.

From the repository root, with Python 3.10+ and a matching Studio CLI build:
    python -B HarkenIntegration/Test/UnityPlayMode/prepare_fixture.py --studio-cli <HarkenStudioCLI> --project <UnityProject>

Install the Harken Unity package with its development native library and the Unity
Test Framework. Copy the .cs and .asmdef files next to this script to Assets/Tests.
Run Harken.ManagedAction.PlayModeTests in Play Mode. With HARKEN_NATIVE_RELEASE
only the settings test runs and no D1 fixture is required.
"""

import argparse
import shutil
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / ".scripts/CI/crossproduct-test"))
from drivers.studio_cli import StudioCli
from scenarios.authoring import write_tone
from scenarios import integration_content as content


def export_fixture(cli: Path, work: Path) -> Path:
    studio = StudioCli(cli, work)
    project = studio.create_project(work / "Game")
    layer = content._create(studio, project, None, "Content", "Layer")

    def play(name: str, seconds: float) -> dict:
        tone = write_tone(work / f"{name}.wav", 440, seconds)
        sound = content._sound(studio, project, layer, name, tone)
        return {"type": "Play", "target_id": content._id(studio, project, sound)}

    short = play("Short", 0.04)
    long = play("Long", 12.0)
    delayed = {**short, "delay": 500}
    actions = {
        "PlayShort": [short],
        "PlayDelayed": [delayed],
        "PlayPartial": [short, delayed],
        "PlayLong": [long],
        "PlayFailedThenStop": [delayed, long],
    }
    commands = []
    for name, steps in actions.items():
        commands.append({"cmd": "create_action", "args": {"name": name}})
        commands.append({"cmd": "set_item_property",
                         "args": {"id": f"Action:{name}", "property": "steps", "value": steps}})
    for setting in ("set_build_project_data_export", "set_build_pack_metadata_export"):
        commands.append({"cmd": setting, "args": {"enabled": True}})
    studio.run(project, commands, save=True)
    platform = studio.call(project, "list_project_platforms")["platforms"][0]["id"]
    exported = content._export(studio, project, platform, work / "Export")
    for name in ("Init", *actions):
        for suffix in (".bytes", ".json"):
            if not (exported / (name + suffix)).is_file():
                raise FileNotFoundError(f"Studio did not export {name}{suffix}")
    return exported


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--studio-cli", type=Path, required=True)
    parser.add_argument("--project", type=Path, required=True, help="Blank Unity project directory")
    args = parser.parse_args()
    assets = args.project.resolve() / "Assets"
    target = assets / "StreamingAssets" / "D1"
    if not assets.is_dir() or target.exists():
        parser.error(f"Expected an Assets directory with no existing D1 fixture at {target}")
    with TemporaryDirectory(prefix="harken-playmode-") as work:
        shutil.copytree(export_fixture(args.studio_cli.resolve(strict=True), Path(work)), target)
    print(f"Exported managed Action fixture to {target}")


if __name__ == "__main__":
    main()
