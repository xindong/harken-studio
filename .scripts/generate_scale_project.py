#!/usr/bin/env python3
"""Deterministic scale project generator for Studio identity benchmarks and QA."""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import uuid
import wave
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_CLI = REPO_ROOT / "build-nc" / "bin" / "RelWithDebInfo" / "HarkenStudioCLI.exe"
DEFAULT_OUTPUT_DIR = REPO_ROOT / ".temp" / "scale-projects"
DEFAULT_SEED = 20261215
DEFAULT_SCALES = (10000, 100000, 300000)

UUID_RE = re.compile(
    r"[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}"
)

FIXED_CONVERSION_NAMES = {
    "Default Quality",
    "Medium Quality",
    "Multiple Quality",
}
FIXED_BUS_NAMES = {"Master Bus"}
GROUP_SIZE = 20
REPLICA_OBJECT_COUNT = 125
DETERMINISTIC_SOURCE_ID = 100001
NULL_UUID = "00000000-0000-0000-0000-000000000000"


def deterministic_uuid(rng: random.Random) -> str:
    raw = bytearray(rng.getrandbits(8) for _ in range(16))
    raw[6] = (raw[6] & 0x0F) | 0x40
    raw[8] = (raw[8] & 0x3F) | 0x80
    return str(uuid.UUID(bytes=bytes(raw)))


def qt_json_dumps(value, indent: int = 0) -> str:
    pad = " " * indent
    next_pad = " " * (indent + 4)
    if value is None:
        return "null"
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, float):
        if value.is_integer() and abs(value) < 1e15:
            return str(int(value))
        return repr(value)
    if isinstance(value, str):
        return json.dumps(value, ensure_ascii=False)
    if isinstance(value, list):
        if not value:
            return "[\n" + pad + "]"
        items = ",\n".join(next_pad + qt_json_dumps(v, indent + 4) for v in value)
        return "[\n" + items + "\n" + pad + "]"
    if isinstance(value, dict):
        if not value:
            return "{\n" + pad + "}"
        keys = sorted(value.keys())
        items = ",\n".join(
            f"{next_pad}{json.dumps(k, ensure_ascii=False)}: {qt_json_dumps(value[k], indent + 4)}"
            for k in keys
        )
        return "{\n" + items + "\n" + pad + "}"
    raise TypeError(f"Unsupported JSON type: {type(value)}")


def write_seed_wav(path: Path) -> None:
    sample_rate = 48000
    frames = 2400
    freq = 440.0
    samples = [
        int(8000.0 * math.sin(2.0 * math.pi * freq * i / sample_rate))
        for i in range(frames)
    ]
    with wave.open(str(path), "wb") as wf:
        wf.setparams((1, 2, sample_rate, 0, "NONE", "not compressed"))
        wf.writeframes(struct.pack(f"<{frames}h", *samples))


class CliShell:
    def __init__(self, cli: Path, project_file: Path, env: dict[str, str]):
        self._stderr_file = tempfile.TemporaryFile(mode="w+b")
        self._proc = subprocess.Popen(
            [str(cli), "shell", "--project", str(project_file), "--json"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=self._stderr_file,
            text=True,
            encoding="utf-8",
            env=env,
        )

    def _read_stderr(self) -> str:
        self._stderr_file.flush()
        self._stderr_file.seek(0)
        return self._stderr_file.read().decode("utf-8", errors="replace")

    def call(self, command: str, args: dict | None = None) -> dict:
        line = (
            f"{command} {json.dumps(args, separators=(',', ':'))}\n"
            if args is not None
            else f"{command}\n"
        )
        assert self._proc.stdin is not None and self._proc.stdout is not None
        self._proc.stdin.write(line)
        self._proc.stdin.flush()
        raw = self._proc.stdout.readline()
        if not raw:
            stderr = self._read_stderr()
            raise RuntimeError(f"CLI shell EOF on {command!r}: {stderr}")
        resp = json.loads(raw)
        if resp.get("status") != "ok":
            raise RuntimeError(f"CLI command {command} failed: {resp}")
        return resp.get("result", {})

    def close(self, discard: bool = False) -> None:
        try:
            self.call("exit --discard" if discard else "exit")
        finally:
            if self._proc.stdin:
                self._proc.stdin.close()
            self._proc.wait(timeout=3600)
            stderr = self._read_stderr()
            self._stderr_file.close()
            if self._proc.returncode != 0 and not discard:
                raise RuntimeError(
                    f"CLI shell exited with {self._proc.returncode}: {stderr}"
                )


def create_seed_project(cli: Path, work_dir: Path, project_name: str) -> Path:
    proj_dir = work_dir / project_name
    wav_path = work_dir / "SeedTone.wav"
    write_seed_wav(wav_path)

    env = dict(os.environ)
    env["QT_QPA_PLATFORM"] = "offscreen"

    init_res = subprocess.run(
        [str(cli), "init", str(proj_dir), "--json"],
        capture_output=True,
        text=True,
        encoding="utf-8",
        env=env,
        timeout=120,
    )
    if init_res.returncode != 0:
        raise RuntimeError(f"CLI init failed: {init_res.stdout}\n{init_res.stderr}")

    project_file = proj_dir / f"{project_name}.hsp"
    shell = CliShell(cli, project_file, env)
    succeeded = False
    try:
        imported = shell.call("import_audio_resources", {"files": [str(wav_path)]})
        source_id = imported["source_ids"][0]

        mix_bus = shell.call("create_bus", {"name": "MixBus"})
        mix_bus_id = mix_bus["bus_id"]
        aux_bus = shell.call("create_bus", {"name": "AuxBus"})
        aux_bus_id = aux_bus["bus_id"]
        buses_list = shell.call("list_buses", {})["buses"]
        mix_bus_guid = next(
            b["bus_id"] for b in buses_list if b["id"] == mix_bus_id
        )

        shell.call(
            "set_send",
            {
                "src_bus": "MixBus",
                "target_bus_id": aux_bus_id,
                "level": 0.5,
                "type": "Send",
            },
        )

        atten = shell.call(
            "create_attenuation", {"name": "SeedAtten", "max_distance": 100.0}
        )
        atten_guid = atten["guid"]
        shell.call(
            "set_attenuation_curve",
            {
                "guid": atten_guid,
                "curve": "volume",
                "points": [
                    {"distance": 0.0, "value": 0.0},
                    {"distance": 100.0, "value": -96.0},
                ],
            },
        )

        effect = shell.call("create_item", {"type": "Effect", "name": "SeedEffect"})
        effect_guid = effect["guid"]

        var_smooth = shell.call(
            "create_item",
            {"type": "Variable", "name": "VarSmooth", "kind": "Smooth"},
        )
        var_smooth_guid = var_smooth["guid"]
        shell.call(
            "create_item",
            {"type": "Variable", "name": "VarStep", "kind": "Step"},
        )

        conv = shell.call("create_item", {"type": "Conversion", "name": "SeedConv"})
        conv_guid = conv["guid"]

        shell.call(
            "set_binding",
            {
                "guid": mix_bus_guid,
                "binding": {
                    "address": {
                        "hostClass": "bus",
                        "targetFamily": "playable",
                        "slotId": 1,
                    },
                    "variable": var_smooth_guid,
                    "range": [0.0, 1.0],
                    "curve": {
                        "points": [[0.0, 0.0], [1.0, -6.0]],
                        "handles": [[0.3, 0.0, 0.7, -6.0]],
                    },
                },
            },
        )

        unit_layer = shell.call("create_item", {"type": "Layer", "name": "UnitLayer"})
        unit_layer_guid = unit_layer["guid"]
        shell.call(
            "set_field_group_field",
            {
                "definition_guid": unit_layer_guid,
                "group": "output",
                "scope": "Shared",
                "field": "outputBusRef",
                "value": mix_bus_guid,
            },
        )
        shell.call(
            "set_field_group_field",
            {
                "definition_guid": unit_layer_guid,
                "group": "conversion",
                "scope": "Shared",
                "field": "settingsRef",
                "value": conv_guid,
            },
        )
        shell.call(
            "replace_field_group_effects",
            {
                "definition_guid": unit_layer_guid,
                "group": "effect",
                "scope": "Shared",
                "effects": [
                    {
                        "guid": str(uuid.uuid4()),
                        "mode": "preset",
                        "effectGuid": effect_guid,
                        "bypass": False,
                    }
                ],
            },
        )

        layer_specs = [
            ("CombatLayer", ["FootstepContainer", "WeaponContainer"]),
            ("AmbientLayer", ["EnvContainer", "WeatherContainer"]),
            ("DialogueLayer", ["VoiceContainer", "RadioContainer"]),
        ]
        container_guids: dict[str, str] = {}
        container_ids: dict[str, int] = {}
        sound_guids: list[tuple[str, str, int]] = []
        bus_ref_sound_budget = 11

        for child_layer_name, containers in layer_specs:
            cl = shell.call(
                "create_item",
                {
                    "type": "Layer",
                    "name": child_layer_name,
                    "parent": "Layers/UnitLayer",
                },
            )
            cl_guid = cl["guid"]
            shell.call(
                "set_field_group_mode",
                {
                    "definition_guid": cl_guid,
                    "group": "output",
                    "scope": "Shared",
                    "mode": "Local",
                },
            )
            shell.call(
                "set_field_group_field",
                {
                    "definition_guid": cl_guid,
                    "group": "output",
                    "scope": "Shared",
                    "field": "outputBusRef",
                    "value": mix_bus_guid,
                },
            )

            for container_name in containers:
                c_path = f"Layers/UnitLayer/{child_layer_name}"
                cont = shell.call(
                    "create_item",
                    {
                        "type": "Container",
                        "name": container_name,
                        "parent": c_path,
                    },
                )
                cont_guid = cont["guid"]
                container_guids[container_name] = cont_guid
                container_ids[container_name] = cont["authoring_handle"]
                shell.call(
                    "set_field_group_mode",
                    {
                        "definition_guid": cont_guid,
                        "group": "output",
                        "scope": "Shared",
                        "mode": "Local",
                    },
                )
                shell.call(
                    "set_field_group_field",
                    {
                        "definition_guid": cont_guid,
                        "group": "output",
                        "scope": "Shared",
                        "field": "outputBusRef",
                        "value": mix_bus_guid,
                    },
                )

                stem = container_name.replace("Container", "")
                sound_parent = f"{c_path}/{container_name}"
                for idx in range(1, 16):
                    s_name = f"{stem}_{idx:02d}"
                    snd = shell.call(
                        "create_item",
                        {
                            "type": "Sound",
                            "name": s_name,
                            "parent": sound_parent,
                        },
                    )
                    s_guid = snd["guid"]
                    s_oid = snd["authoring_handle"]
                    sound_guids.append((s_name, s_guid, s_oid))

                    entry_id = str(uuid.uuid4())
                    shell.call(
                        "set_item_property",
                        {
                            "path": s_guid,
                            "property": "sources",
                            "value": {
                                "plain": {
                                    "active": entry_id,
                                    "entries": [
                                        {
                                            "entryId": entry_id,
                                            "sourceId": source_id,
                                        }
                                    ],
                                    "platforms": {},
                                },
                                "localized": {},
                            },
                        },
                    )
                    shell.call(
                        "set_item_property",
                        {
                            "path": s_guid,
                            "property": "volume",
                            "value": -1.5 if idx % 2 == 0 else -3.0,
                        },
                    )
                    if idx <= 3:
                        shell.call(
                            "set_item_property",
                            {
                                "path": s_guid,
                                "property": "notes",
                                "value": f"Scale seed {stem} variation {idx:02d}",
                            },
                        )

                    if idx <= 2 and bus_ref_sound_budget > 0:
                        bus_ref_sound_budget -= 1
                        shell.call(
                            "set_field_group_mode",
                            {
                                "definition_guid": s_guid,
                                "group": "output",
                                "scope": "Shared",
                                "mode": "Local",
                            },
                        )
                        shell.call(
                            "set_field_group_field",
                            {
                                "definition_guid": s_guid,
                                "group": "output",
                                "scope": "Shared",
                                "field": "outputBusRef",
                                "value": mix_bus_guid,
                            },
                        )

                    if idx <= 2:
                        shell.call(
                            "set_field_group_mode",
                            {
                                "definition_guid": s_guid,
                                "group": "spatialRating",
                                "scope": "Shared",
                                "mode": "Local",
                            },
                        )
                        shell.call(
                            "set_field_group_field",
                            {
                                "definition_guid": s_guid,
                                "group": "spatialRating",
                                "scope": "Shared",
                                "field": "spatial.is3DEnabled",
                                "value": True,
                            },
                        )
                        shell.call(
                            "set_field_group_field",
                            {
                                "definition_guid": s_guid,
                                "group": "spatialRating",
                                "scope": "Shared",
                                "field": "spatial.attenuationRef",
                                "value": atten_guid,
                            },
                        )

                    if s_name == "Footstep_01":
                        shell.call(
                            "set_binding",
                            {
                                "guid": s_guid,
                                "binding": {
                                    "address": {
                                        "hostClass": "voice",
                                        "targetFamily": "playable",
                                        "slotId": 1,
                                    },
                                    "variable": var_smooth_guid,
                                    "range": [0.0, 1.0],
                                    "curve": {
                                        "points": [[0.0, 0.0], [1.0, -12.0]],
                                        "handles": [[0.25, 0.0, 0.75, -12.0]],
                                    },
                                },
                            },
                        )

        for container_name, cont_oid in container_ids.items():
            stem = container_name.replace("Container", "")
            act_play = shell.call("create_action", {"name": f"Play_{stem}"})
            shell.call(
                "set_item_property",
                {
                    "path": act_play["guid"],
                    "property": "steps",
                    "value": [{"type": "Play", "targetObjectID": cont_oid}],
                },
            )
            act_stop = shell.call("create_action", {"name": f"Stop_{stem}"})
            shell.call(
                "set_item_property",
                {
                    "path": act_stop["guid"],
                    "property": "steps",
                    "value": [
                        {
                            "type": "Stop",
                            "targetObjectID": cont_oid,
                            "fadeTime": 120.0,
                        }
                    ],
                },
            )

        for idx in range(4):
            _, _, s_oid = sound_guids[idx * 15]
            act = shell.call("create_action", {"name": f"Play_Direct_{idx + 1:02d}"})
            shell.call(
                "set_item_property",
                {
                    "path": act["guid"],
                    "property": "steps",
                    "value": [{"type": "Play", "targetObjectID": s_oid}],
                },
            )

        for label, val in (("Set_State_A", 0.0), ("Set_State_B", 1.0)):
            act = shell.call("create_action", {"name": label})
            shell.call(
                "set_item_property",
                {
                    "path": act["guid"],
                    "property": "steps",
                    "value": [
                        {
                            "type": "SetVariable",
                            "targetName": "VarStep",
                            "value": val,
                            "scope": "Global",
                        }
                    ],
                },
            )

        shell.call("save_project")
        succeeded = True
    finally:
        shell.close(discard=not succeeded)

    return proj_dir


def collect_ordered_uuids(text: str) -> list[str]:
    seen: set[str] = set()
    ordered: list[str] = []
    for match in UUID_RE.finditer(text):
        u = match.group(0)
        if u not in seen:
            seen.add(u)
            ordered.append(u)
    return ordered


def replace_uuids(text: str, mapping: dict[str, str]) -> str:
    return UUID_RE.sub(lambda m: mapping.get(m.group(0), m.group(0)), text)


def load_seed_templates(seed_dir: Path, project_name: str):
    hsp_path = seed_dir / f"{project_name}.hsp"
    hsp_text = hsp_path.read_text(encoding="utf-8")
    hsp_json = json.loads(hsp_text)

    source_assets = hsp_json["content"]["sourceAssets"]
    assert len(source_assets) == 1, source_assets
    orig_source_id = next(iter(source_assets.keys()))

    fixed_files: list[tuple[str, str, str]] = []
    replica_files: list[tuple[str, str, str, str, bool]] = []

    for vp in sorted(seed_dir.rglob("*.vp")):
        rel = vp.relative_to(seed_dir).as_posix()
        bucket = rel.split("/")[0]
        raw = vp.read_text(encoding="utf-8")
        doc = json.loads(raw)
        name = doc["content"]["name"]
        guid = doc["content"]["guid"]
        parent_kind = doc["content"].get("parentRef", {}).get("kind")

        is_fixed = (bucket == "Busses" and name in FIXED_BUS_NAMES) or (
            bucket == "Conversions" and name in FIXED_CONVERSION_NAMES
        )
        if is_fixed:
            fixed_files.append((bucket, name, raw))
        else:
            rename_on_replica = (
                bucket != "Layers" or parent_kind == "root"
            )
            replica_files.append((bucket, name, guid, raw, rename_on_replica))

    fixed_files.sort(key=lambda item: (item[0], item[1]))
    replica_files.sort(key=lambda item: (item[0], item[1]))

    assert len(replica_files) == REPLICA_OBJECT_COUNT, (
        len(replica_files),
        REPLICA_OBJECT_COUNT,
    )

    return hsp_json, orig_source_id, fixed_files, replica_files


def generate_scale_project(
    seed_dir: Path,
    seed_name: str,
    target_objects: int,
    output_dir: Path,
    seed_value: int,
) -> tuple[Path, int]:
    replicas = max(1, target_objects // REPLICA_OBJECT_COUNT)
    project_name = f"scale_{target_objects // 1000}k" if target_objects >= 1000 else f"scale_{target_objects}"
    out_dir = output_dir / project_name
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True)

    for sub in (
        "Actions",
        "Attenuations",
        "AudioSources",
        "Busses",
        "Conversions",
        "Effects",
        "Layers",
        "Variables",
    ):
        (out_dir / sub).mkdir(parents=True, exist_ok=True)

    shutil.copy2(
        seed_dir / "AudioSources" / "SeedTone.wav",
        out_dir / "AudioSources" / "SeedTone.wav",
    )

    hsp_json, orig_source_id, fixed_files, replica_files = load_seed_templates(
        seed_dir, seed_name
    )

    rng = random.Random(seed_value ^ target_objects)
    fixed_map: dict[str, str] = {NULL_UUID: NULL_UUID}

    orig_project_id = hsp_json["harkenDocument"]["projectId"]
    fixed_map[orig_project_id] = deterministic_uuid(rng)

    for plat in sorted(
        hsp_json["content"]["deployPlatforms"], key=lambda p: p["name"]
    ):
        fixed_map[plat["id"]] = deterministic_uuid(rng)

    for _bucket, _name, raw in fixed_files:
        for u in collect_ordered_uuids(raw):
            if u not in fixed_map:
                fixed_map[u] = deterministic_uuid(rng)

    hsp_copy = json.loads(
        replace_uuids(json.dumps(hsp_json, ensure_ascii=False), fixed_map)
    )
    hsp_copy["content"]["metadata"]["name"] = project_name
    hsp_copy["content"]["sourceAssets"] = {str(DETERMINISTIC_SOURCE_ID): "SeedTone.wav"}
    hsp_out = out_dir / f"{project_name}.hsp"
    hsp_out.write_text(qt_json_dumps(hsp_copy) + "\n", encoding="utf-8", newline="\n")

    source_id_old = f'"sourceId": {orig_source_id}'
    source_id_new = f'"sourceId": {DETERMINISTIC_SOURCE_ID}'

    for bucket, name, raw in fixed_files:
        mapped = replace_uuids(raw, fixed_map).replace(source_id_old, source_id_new)
        new_guid = json.loads(mapped)["content"]["guid"]
        vp_out = out_dir / bucket / f"{name}__{new_guid}.vp"
        vp_out.write_text(mapped, encoding="utf-8", newline="\n")

    fixed_all = set(fixed_map.keys()) | set(fixed_map.values())
    replica_uuids: list[str] = []
    seen_replica_uuids: set[str] = set()
    prepared_templates: list[tuple[str, str, str, str, bool]] = []
    for bucket, name, guid, raw, rename_on_replica in replica_files:
        cleaned = raw.replace(source_id_old, source_id_new)
        if '"platforms": {' in cleaned:
            parsed = json.loads(replace_uuids(cleaned, fixed_map))
            cleaned = qt_json_dumps(parsed) + "\n"
        for u in collect_ordered_uuids(cleaned):
            if u not in fixed_all and u not in seen_replica_uuids:
                seen_replica_uuids.add(u)
                replica_uuids.append(u)
        prepared_templates.append((bucket, name, guid, cleaned, rename_on_replica))

    num_groups = (replicas + GROUP_SIZE - 1) // GROUP_SIZE
    for bucket in (
        "Actions",
        "Attenuations",
        "Conversions",
        "Effects",
        "Layers",
        "Variables",
    ):
        for g in range(num_groups):
            (out_dir / bucket / f"Group_{g:03d}").mkdir(parents=True, exist_ok=True)

    for r in range(replicas):
        suffix = f"_{r:04d}"
        group_name = f"Group_{r // GROUP_SIZE:03d}"
        replica_map = dict(fixed_map)
        for u in replica_uuids:
            replica_map[u] = deterministic_uuid(rng)

        for bucket, name, orig_guid, cleaned, rename_on_replica in prepared_templates:
            text = replace_uuids(cleaned, replica_map)
            new_guid = replica_map[orig_guid]
            new_name = f"{name}{suffix}" if rename_on_replica else name
            if rename_on_replica:
                text = text.replace(f'"name": "{name}"', f'"name": "{new_name}"', 1)
            if bucket == "Actions":
                text = text.replace(
                    '"targetName": "VarStep"', f'"targetName": "VarStep{suffix}"'
                )
            if bucket == "Layers" and rename_on_replica:
                text = text.replace('"order": 0,', f'"order": {r},', 1)

            if bucket == "Busses":
                dest_dir = out_dir / bucket
            else:
                dest_dir = out_dir / bucket / group_name
            (dest_dir / f"{new_name}__{new_guid}.vp").write_text(
                text, encoding="utf-8", newline="\n"
            )

    total_objects = len(fixed_files) + replicas * REPLICA_OBJECT_COUNT
    return out_dir, total_objects


def snapshot_project_documents(project_dir: Path) -> dict[str, str]:
    digests: dict[str, str] = {}
    for p in sorted(project_dir.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(project_dir).as_posix()
        if rel.startswith(".cache/") or rel.startswith(".user/"):
            continue
        digests[rel] = hashlib.sha256(p.read_bytes()).hexdigest()
    return digests


def verify_roundtrip_with_cli(cli: Path, project_dir: Path) -> None:
    project_file = project_dir / f"{project_dir.name}.hsp"
    before = snapshot_project_documents(project_dir)

    env = dict(os.environ)
    env["QT_QPA_PLATFORM"] = "offscreen"

    shell = CliShell(cli, project_file, env)
    succeeded = False
    try:
        shell.call("get_project_info")
        state_before = shell.call("get_project_state")
        if state_before.get("is_dirty") is not False:
            raise RuntimeError(f"Expected clean state after open: {state_before}")
        shell.call("save_project")
        state_after = shell.call("get_project_state")
        if state_after.get("is_dirty") is not False:
            raise RuntimeError(f"Expected clean state after save: {state_after}")
        succeeded = True
    finally:
        shell.close(discard=not succeeded)

    after = snapshot_project_documents(project_dir)
    if before != after:
        before_keys = set(before.keys())
        after_keys = set(after.keys())
        added = sorted(after_keys - before_keys)[:10]
        removed = sorted(before_keys - after_keys)[:10]
        changed = sorted(
            k for k in (before_keys & after_keys) if before[k] != after[k]
        )[:10]
        raise RuntimeError(
            f"Round-trip byte mismatch in {project_dir}: "
            f"added={added}, removed={removed}, changed={changed}"
        )

    for transient in (".cache", ".user"):
        t_path = project_dir / transient
        if t_path.exists():
            shutil.rmtree(t_path)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Generate deterministic scale projects via HarkenStudioCLI."
    )
    parser.add_argument("--cli", type=Path, default=DEFAULT_CLI)
    parser.add_argument("--output-dir", type=Path, default=DEFAULT_OUTPUT_DIR)
    parser.add_argument(
        "--scales",
        type=int,
        nargs="+",
        default=list(DEFAULT_SCALES),
        help="Target object counts (default: 10000 100000 300000).",
    )
    parser.add_argument("--seed", type=int, default=DEFAULT_SEED)
    parser.add_argument("--skip-verify", action="store_true")
    args = parser.parse_args()

    cli = args.cli.resolve()
    if not cli.is_file():
        raise FileNotFoundError(f"HarkenStudioCLI not found: {cli}")

    output_dir = args.output_dir.resolve()
    output_dir.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="scale_seed_", dir=output_dir) as tmp:
        seed_start = time.perf_counter()
        seed_dir = create_seed_project(cli, Path(tmp), "ScaleSeed")
        print(
            f"[seed] created {seed_dir} in {time.perf_counter() - seed_start:.2f}s",
            flush=True,
        )

        for target in args.scales:
            t0 = time.perf_counter()
            proj_dir, total = generate_scale_project(
                seed_dir, "ScaleSeed", target, output_dir, args.seed
            )
            gen_s = time.perf_counter() - t0
            print(
                f"[gen] {proj_dir.name}: {total} objects generated in {gen_s:.2f}s",
                flush=True,
            )
            if not args.skip_verify:
                v0 = time.perf_counter()
                verify_roundtrip_with_cli(cli, proj_dir)
                ver_s = time.perf_counter() - v0
                print(
                    f"[verify] {proj_dir.name}: CLI open+save byte-identical in {ver_s:.2f}s",
                    flush=True,
                )

    return 0


if __name__ == "__main__":
    sys.exit(main())
