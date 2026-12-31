"""Check that the Studio formats load and, for a formal release, that current is archived."""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path
from typing import Any

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from CD.schema_lock import (
    PACK_BINARY, PACK_BINARY_ROOT, REPO_ROOT, SCHEMA_ROOT, TREE_NAMES, load_pack_binary, schema_archive,
)


def run_git(args: list[str], check: bool = True) -> subprocess.CompletedProcess[str]:
    return subprocess.run(["git", *args], cwd=REPO_ROOT, text=True, encoding="utf-8",
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=check)


def verify_current_release() -> None:
    formats = {tree: schema_archive.load_tree(tree, SCHEMA_ROOT) for tree in TREE_NAMES}
    formats[PACK_BINARY] = load_pack_binary(PACK_BINARY_ROOT)
    stale = [name for name, data in formats.items()
             if data["published"][data["currentVersion"]] != data["current"]]
    if stale:
        raise ValueError(f"current has not been synchronized to its release generation: {', '.join(stale)}")


def require_current_reader(reader: dict[str, Any]) -> None:
    if reader["gitDirty"] or reader["gitCommit"] != run_git(["rev-parse", "HEAD"]).stdout.strip():
        raise ValueError("Formal release verification requires a clean reader built from HEAD")
    if run_git(["diff", "--quiet", "HEAD", "--"], check=False).returncode != 0:
        raise ValueError("Commit source changes before verifying a formal release build")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--verify-current", action="store_true",
                        help="also require current to match its archived generation")
    args = parser.parse_args()
    try:
        schema_archive.build_bundle(SCHEMA_ROOT)
        if args.verify_current:
            verify_current_release()
    except (OSError, ValueError) as error:
        print(f"Studio Schema check failed: {error}", file=sys.stderr)
        return 1
    print("Studio Schema check passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
