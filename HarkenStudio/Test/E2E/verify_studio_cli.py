from __future__ import annotations

import argparse
import json
import math
import os
import queue
import struct
import subprocess
import tempfile
import threading
import time
import wave
from pathlib import Path


def run(binary: Path, arguments: list[str], environment: dict, data: bytes | None = None):
    return subprocess.run([str(binary), *arguments], input=data, capture_output=True,
                          env=environment, timeout=180)


def verify_shell_help(send, commands) -> None:
    def request(line, error=None):
        response = send(line, error)
        assert response["protocolVersion"] == 1, response
        assert response["status"] == ("error" if error else "ok"), (line, response)
        if error:
            assert response["code"] == error, (line, response)
        return response

    def directory(response):
        return {entry["command"]: entry for entry in response["result"]["commands"]}

    before = request("get_project_state")["result"]["is_dirty"]
    catalog = directory(commands())
    assert directory(request("help")) == catalog
    assert directory(request("commands")) == catalog
    selected = ["create_action", "save_project"]
    if "list_ui_windows" in catalog:
        selected.append("list_ui_windows")
    for name in selected:
        expected = commands(name)["result"]
        for line in ("help " + name, "commands " + name, name + " --help"):
            assert request(line)["result"] == expected, line
    category = next(entry["category"] for entry in catalog.values() if entry["readOnly"])
    for options in (("--search", "project"), ("--search", "current project"),
                    ("--search", "__no_matching_help_command__"),
                    ("--category", category), ("--read-only",),
                    ("--category", category, "--read-only", "--search", "get")):
        expected = directory(commands(*options))
        arguments = " ".join(option if option.startswith("--") else json.dumps(option) for option in options)
        for prefix in ("help ", "commands "):
            assert directory(request(prefix + arguments)) == expected, (prefix, options)
    for name in ("help", "commands", "exit"):
        builtin = request("help " + name)["result"]
        assert builtin.get("help"), (name, builtin)
        assert request(name + " --help")["result"] == builtin
    for line in ("help --unknown-option", "commands --search", "help --category",
                 "help --search --read-only", "commands --category --read-only",
                 "help create_action --read-only", "help --search project --search audio",
                 'help --search ""', 'commands --category ""', 'help --search "unterminated'):
        request(line, "USAGE")
    request("help __missing_command__", "UNKNOWN_COMMAND")
    assert request("get_project_state")["result"]["is_dirty"] == before


def verify_shell(cli: Path, environment: dict, root: Path, audio_output: bool) -> None:
    directory = root / "ShellAudio"
    project = directory / "ShellAudio.hsp"
    created = run(cli, ["init", str(directory), "--json"], environment)
    assert created.returncode == 0, created.stderr

    def shell(lines, exit_code=0, json_output=True, project_path: Path | None = project):
        arguments = ["shell"] + (["--project", str(project_path)] if project_path else [])
        arguments += ["--json"] if json_output else []
        completed = run(cli, arguments, environment,
                        ("\n".join(lines) + ("\n" if lines else "")).encode("utf-8"))
        assert completed.returncode == exit_code, (completed.stdout, completed.stderr)
        responses = [json.loads(line) for line in completed.stdout.splitlines()]
        assert all(response["protocolVersion"] == 1 for response in responses), responses
        return responses

    for _ in range(2):
        unchanged = shell(["get_project_state", "exit"])
        assert len(unchanged) == 2 and all(response["status"] == "ok" for response in unchanged), unchanged
        assert unchanged[0]["result"]["is_dirty"] is False, unchanged
    created_in_shell = shell([
        "create_project " + json.dumps({"name": "ShellCreated", "location": str(root)}),
        "get_project_state", "exit"], project_path=None)
    assert len(created_in_shell) == 3 and all(response["status"] == "ok" for response in created_in_shell), created_in_shell
    assert created_in_shell[1]["result"]["is_dirty"] is False, created_in_shell
    reopened = shell(["get_project_state", "exit"], project_path=root / "ShellCreated" / "ShellCreated.hsp")
    assert len(reopened) == 2 and all(response["status"] == "ok" for response in reopened), reopened
    assert reopened[0]["result"]["is_dirty"] is False, reopened

    responses = shell([
        "help", "commands create_action", "create_action [", "create_action []",
        "not_a_registered_command", 'create_action {"name":"SessionAction"}',
        'get_item_info {"id":"Action:SessionAction"}', "exit", "close_project",
        "open_project " + json.dumps({"path": str(project)}), "save_project", "exit"])
    assert responses[0]["status"] == "ok" and responses[1]["result"]["command"] == "create_action"
    assert [response.get("code") for response in responses[2:5]] == [
        "INVALID_JSON", "INVALID_ARGUMENTS", "UNKNOWN_COMMAND"], responses
    assert responses[6]["result"]["name"] == "SessionAction", responses
    assert all(response["code"] == "UNSAVED_CHANGES" for response in responses[7:10]), responses
    assert all(response["status"] == "ok" for response in responses[10:]), responses
    persisted = shell(['get_item_info {"id":"Action:SessionAction"}'])
    assert persisted[0]["result"]["name"] == "SessionAction", persisted
    assert shell([]) == []
    piped = shell(["get_project_state", "commands save_project", "exit"], json_output=False)
    assert len(piped) == 3 and all(response["status"] == "ok" for response in piped), piped
    refused = shell(['create_action {"name":"UnsavedEof"}'], exit_code=1)
    assert refused[-1]["code"] == "UNSAVED_CHANGES", refused
    discarded = shell(['create_action {"name":"Discarded"}', "exit --discard"])
    assert discarded[-1]["result"]["discarded"] is True, discarded
    absent = shell(['get_item_info {"id":"Action:UnsavedEof"}', 'get_item_info {"id":"Action:Discarded"}'])
    assert all(response["status"] == "error" for response in absent), absent

    seeded = shell(['create_folder {"path":"Layers/Destination"}', "save_project", "exit"])
    assert all(response["status"] == "ok" for response in seeded), seeded
    expected_folders = {"Layers/Destination"}
    for mutation, saved_folders in (
        ('create_folder {"path":"Layers/Source"}', {"Layers/Destination", "Layers/Source"}),
        ('rename_folder {"path":"Layers/Source","new_name":"Renamed"}',
         {"Layers/Destination", "Layers/Renamed"}),
        ('move_folder {"path":"Layers/Renamed","new_parent":"Layers/Destination"}',
         {"Layers/Destination", "Layers/Destination/Renamed"}),
        ('delete_folder {"path":"Layers/Destination/Renamed"}', {"Layers/Destination"}),
    ):
        edited = shell([
            "get_project_state", mutation, "get_project_state", "exit", "undo",
            "get_project_state", 'list_folders {"path":"Layers"}',
            'list_folders {"path":"Layers/Destination"}', "redo", "get_project_state",
            "save_project", "get_project_state", "exit"])
        assert len(edited) == 13, (mutation, edited)
        assert edited[3]["code"] == "UNSAVED_CHANGES", (mutation, edited)
        assert all(response["status"] == "ok" for index, response in enumerate(edited)
                   if index != 3), (mutation, edited)
        assert [edited[index]["result"]["is_dirty"] for index in (0, 2, 5, 9, 11)] == [
            False, True, False, True, False], (mutation, edited)
        restored = {folder["path"] for index in (6, 7)
                    for folder in edited[index]["result"]["items"]}
        assert restored == expected_folders, (mutation, restored, expected_folders)
        reopened = shell(["get_project_state", 'list_folders {"path":"Layers"}',
                          'list_folders {"path":"Layers/Destination"}'])
        assert all(response["status"] == "ok" for response in reopened), reopened
        assert reopened[0]["result"]["is_dirty"] is False, (mutation, reopened)
        persisted = {folder["path"] for response in reopened[1:]
                     for folder in response["result"]["items"]}
        assert persisted == saved_folders, (mutation, persisted, saved_folders)
        expected_folders = saved_folders

    process = subprocess.Popen([str(cli), "shell", "--project", str(project), "--json"],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                               stderr=subprocess.DEVNULL, env=environment)
    responses = queue.Queue()

    def read_responses():
        for line in process.stdout:
            responses.put(json.loads(line))

    reader = threading.Thread(target=read_responses, daemon=True)
    reader.start()
    try:
        def send(line, error=None):
            process.stdin.write((line + "\n").encode("utf-8"))
            process.stdin.flush()
            return responses.get(timeout=30)

        def commands(*arguments):
            completed = run(cli, ["commands", *arguments, "--json"], environment)
            assert completed.returncode == 0, (completed.stdout, completed.stderr)
            return json.loads(completed.stdout)

        verify_shell_help(send, commands)

        def request(command, **args):
            result = send(command + " " + json.dumps(args))
            assert result["status"] == "ok", result
            return result["result"]

        blocked = run(cli, ["exec", "get_project_info", "--project", str(project), "--json"], environment)
        error = json.loads(blocked.stdout)
        assert error["code"] == "PROJECT_IN_USE" and error["occupant"] == {"role": "cli", "pid": process.pid}, error

        previous = request("get_project_info")["revision"]
        request("close_project")
        current = request("open_project", path=str(project))["revision"]
        assert current != previous
        assert request("get_changes", revision=previous)["complete"] is False
        for command, args in (("query_objects", {}), ("batch", {"commands": [{"cmd": "get_project_info"}]})):
            rejected = send(command + " " + json.dumps(dict(args, revision=previous)))
            assert rejected["code"] == "REVISION_CHANGED", rejected

        first = request("get_item_info", id="Action:SessionAction")["id"]
        second = request("create_action", name="SecondAction")["id"]
        revision = request("get_project_info")["revision"]
        request("rename_item", id=first, new_name="EditedAction")
        changes = request("get_changes", revision=revision)
        assert changes["complete"] and first in changes["renamed"], changes
        assert changes["revision"] == request("get_project_info")["revision"]
        independent = [{"cmd": "rename_item", "args": {"id": second, "new_name": name}}
                       for name in ("Intermediate", "Committed")]
        request("batch", revision=revision, commands=independent)
        for steps, conflict in ((independent, second), (
                [{"cmd": "create_action", "args": {"name": "RolledBack"}},
                 {"cmd": "rename_item", "args": {"id": first, "new_name": "Overwrite"}}], first)):
            rejected = send("batch " + json.dumps({"revision": revision, "commands": steps}))
            assert rejected["code"] == "REVISION_CHANGED" and rejected["conflicts"] == [conflict], rejected
            assert rejected["revision"] == request("get_project_info")["revision"]
            assert request("get_item_info", id=first)["name"] == "EditedAction"
            assert request("get_item_info", id=second)["name"] == "Committed"
            assert send('get_item_info {"id":"Action:RolledBack"}')["code"] == "OBJECT_NOT_FOUND"
        request("undo")
        assert request("get_item_info", id=second)["name"] == "SecondAction"
        request("undo")
        request("undo")
        assert not request("get_project_state")["is_dirty"]

        def import_resource(name, sample):
            path = root / name
            with wave.open(str(path), "wb") as stream:
                stream.setparams((1, 2, 48000, 0, "NONE", "not compressed"))
                stream.writeframes(struct.pack("<h", sample) * 2400)
            return request("import_audio_resources", files=[str(path)])["source_ids"][0]

        replay = root / "Replay" / "Replay.hsp"
        replay.parent.mkdir()
        source_id = import_resource("missing.wav", 1000)
        request("undo")
        request("save_project_as", path=str(replay))
        directory = directory.rename(root / "MovedShellAudio")
        project = directory / project.name
        request("redo")
        restored = Path(request("get_asset_info", source_id=source_id)["absolute_path"])
        assert restored == replay.parent / "AudioSources" / "missing.wav" and restored.is_file()
        assert not (directory / "AudioSources" / restored.name).exists()
        replacement_id = import_resource("replacement.wav", 2000)
        request("save_project")
        restored.unlink()
        request("relink_audio_resource", source_id=replacement_id, file=str(root / "missing.wav"))
        copied = root / "WithMissing" / "WithMissing.hsp"
        collision = copied.parent / "AudioSources" / restored.name
        collision.parent.mkdir(parents=True)
        original = (root / "replacement.wav").read_bytes()
        collision.write_bytes(original)
        refused = send("save_project_as " + json.dumps({"path": str(copied)}))
        assert refused.get("code") == "SAVE_PROJECT_FAILED", refused
        state = request("get_project_state")
        assert Path(state["project_path"]) == replay and state["is_dirty"], state
        assert collision.read_bytes() == original and not copied.exists()
        collision.unlink()
        request("save_project_as", path=str(copied))
        replay.parent.rename(root / "MovedReplay")
        assert not collision.exists()
        replaced = Path(request("get_asset_info", source_id=replacement_id)["absolute_path"])
        request("undo")
        assert replaced.read_bytes() == original
        request("redo")
        assert replaced.read_bytes() == (root / "missing.wav").read_bytes()
        request("restore_audio_resource", source_id=replacement_id, missing_id=source_id)
        fork = root / "Restored" / "Restored.hsp"
        fork.parent.mkdir()
        request("save_project_as", path=str(fork))
        request("undo")
        missing = Path(request("get_asset_info", source_id=source_id)["absolute_path"])
        assert missing == fork.parent / "AudioSources" / "missing.wav" and not missing.exists()
        request("redo")
        repaired = Path(request("get_asset_info", source_id=replacement_id)["absolute_path"])
        assert repaired == missing and repaired.is_file()
        request("save_project")

        initialize = "init_engine " + json.dumps({"device_mode": "real" if audio_output else "null"})
        for line in ['get_item_info {"id":"Action:SessionAction"}', "commands save_project", initialize,
                     *(["start_output"] if audio_output else []), "close_project"]:
            response = send(line)
            assert response["status"] == "ok", response
        released = run(cli, ["list-targets", "--project", str(project), "--json"], environment)
        assert released.returncode == 0, (released.stdout, released.stderr)
        for line in ("open_project " + json.dumps({"path": str(project)}),
                     'get_item_info {"id":"Action:SessionAction"}', "exit"):
            response = send(line)
            assert response["status"] == "ok", response
        assert process.wait(timeout=30) == 0
    finally:
        if process.poll() is None:
            process.kill()
            process.wait(timeout=30)
        process.stdin.close()
        reader.join(timeout=30)
        process.stdout.close()
    assert not reader.is_alive()


def verify_bus_inputs(call, project, child_name, child_id, parent_id) -> None:
    platforms = call("exec", "list_project_platforms", "--project", project)["result"]["platforms"]
    alternate = call("exec", "create_project_platform", "--project", project, "--input", "-", "--save",
                     data={"name": "Alternate", "base_platform": "Windows"})["result"]["platform_id"]
    gain = {"id": child_id, "property": "outputBusVolume"}
    scoped = {**gain, "platform_ids": [alternate]}
    inputs = {"cmd": "get_bus_properties", "args": {"id": parent_id}}
    alternate_preview = {"cmd": "set_preview_context", "args": {"platform_id": alternate}}
    main_preview = {"cmd": "set_preview_context", "args": {"platform_id": platforms[0]["id"]}}
    edits = [
        {"cmd": "set_output_bus_gain", "args": {"id": child_id, "db": -3}},
        {"cmd": "set_item_property", "args": {**scoped, "value": -12}},
        {"cmd": "set_item_property", "args": {**gain, "value": -6}},
        main_preview, inputs, alternate_preview, inputs,
        {"cmd": "set_item_property", "args": {**scoped, "override_operation": "clear_platform_override"}},
        inputs, {"cmd": "undo"}, inputs, {"cmd": "redo"}, inputs, {"cmd": "undo"}]
    for commands, expected in ((edits, [-6, -12, -6, -12, -6]),
                               ([main_preview, inputs, alternate_preview, inputs], [-6, -12])):
        results = call("run", "--project", project, "--input", "-", "--save", data=commands)["results"]
        levels = [row["level_db"] for result in results for row in result["result"].get("inputs", [])
                  if row.get("id") == child_id]
        assert levels == expected, levels


def verify(cli: Path, work: Path, audio_output: bool = True) -> None:
    environment = {**os.environ, "QT_QPA_PLATFORM": "harken-cli-must-not-load-a-display"}

    def call(*arguments, data=None, exit_code=0):
        completed = run(cli, [*arguments, "--json"], environment,
                        None if data is None else json.dumps(data).encode("utf-8"))
        assert completed.returncode == exit_code, (
            arguments, completed.returncode, completed.stdout.decode("utf-8", "replace"),
            completed.stderr.decode("utf-8", "replace"))
        response = json.loads(completed.stdout)
        assert response["protocolVersion"] == 1
        assert response["status"] == ("ok" if exit_code == 0 else "error"), response
        return response

    help_result = run(cli, ["--help"], environment)
    assert help_result.returncode == 0 and b"--input" in help_result.stdout
    assert call("--help")["result"]["help"]
    for command in ("commands", "init", "exec", "run", "shell", "list-targets", "build"):
        help_result = run(cli, [command, "--help"], environment)
        assert help_result.returncode == 0 and f"Usage: HarkenStudioCLI {command}".encode() in help_result.stdout
        assert call(command, "--help")["result"]["help"]
    call("not_a_subcommand", "--help", exit_code=2)
    assert call("--version")["result"]["version"]
    catalog = call("commands")["result"]["commands"]
    assert call("exec", "list_commands")["result"]["commands"] == catalog
    schema = call("exec", "get_command_schema", "--input", "-", data={"command": "save_project"})
    assert call("commands", "save_project")["result"] == schema["result"]
    assert call("exec", "save_project", "--help")["result"] == schema["result"]
    human_schema = run(cli, ["commands", "save_project"], environment)
    assert human_schema.returncode == 0 and b"Arguments: none." in human_schema.stdout, human_schema.stdout
    assert not human_schema.stderr, human_schema.stderr
    human_schema = run(cli, ["exec", "open_project", "--help", "--project", "missing.hsp"], environment)
    assert human_schema.returncode == 0 and b"path" in human_schema.stdout and b"[required]" in human_schema.stdout
    names = {entry["command"] for entry in catalog}
    assert len(names) == len(catalog) and {"create_project", "set_item_property", "export_pack",
        "create_conversion", "set_conversion_fields", "set_object_conversion", "set_default_conversion",
        "get_effective_conversion", "get_conversion_results", "convert",
        "query_objects", "search_objects", "get_references"} <= names
    assert not ({"query", "search_fulltext", "search_status", "run_search_benchmark",
        "get_referencing_actions"} & names), names
    for entry in catalog:
        assert entry["registered"] and entry["inputSchema"]["type"] == "object", entry
        assert entry["schemaSource"] == "declared" and entry["inputSchema"]["additionalProperties"] is False, entry
        assert not entry["requiresDesktop"], entry
        assert "hostRestriction" not in entry, entry
    for search in ("audio", "PROJECT", "no_such_command_987654321"):
        expected = [entry for entry in catalog if search.lower() in
                    " ".join(entry.get(key, "") for key in ("command", "description", "category")).lower()]
        assert call("commands", "--search", search)["result"]["commands"] == expected
    for category in {entry["category"] for entry in catalog}:
        expected = [entry for entry in catalog if entry["category"] == category and entry["readOnly"]]
        assert call("commands", "--category", category, "--read-only")["result"]["commands"] == expected
    call("commands", "save_project", "--search", "project", exit_code=2)
    for option in ("--search", "--category"):
        for value in ("", " ", "--read-only"):
            rejected = call("commands", option, value, exit_code=2)
            assert rejected["code"] == "USAGE", rejected
    literal = call("commands", "--search=--read-only")["result"]["commands"]
    assert literal == [entry for entry in catalog if "--read-only" in
                       " ".join(entry.get(key, "") for key in ("command", "description", "category")).lower()]
    invalid_lines = [entry["command"] + ' {"__unsupported_argument__":true}' for entry in catalog] + ["exit"]
    invalid = run(cli, ["shell", "--json"], environment, ("\n".join(invalid_lines) + "\n").encode())
    assert invalid.returncode == 0, invalid.stderr
    invalid_responses = [json.loads(line) for line in invalid.stdout.splitlines()]
    assert len(invalid_responses) == len(invalid_lines), invalid_responses
    assert all(response.get("code") == "INVALID_ARGUMENTS" for response in invalid_responses[:-1]), invalid_responses
    for arguments in ({}, {"path": 42}, {"path": "test.hsp", "typo": True}):
        rejected = call("exec", "open_project", "--input", "-", data=arguments, exit_code=2)
        assert rejected["code"] == "INVALID_ARGUMENTS" and rejected["suggestion"], rejected
    rejected = call("exec", "save_project", "--project", "missing.hsp", "--input", "-",
                    data={"typo": True}, exit_code=2)
    assert rejected["code"] == "INVALID_ARGUMENTS" and "typo" in rejected["message"], rejected
    for excluded in ("get_theme", "click_widget", "add_listener", "audition_get_speed",
                     "transcode_asset", "batch_convert_media", "get_transcode_status", "cancel_transcode",
                     "get_conversion_settings", "set_conversion_settings", "get_platform_profile",
                     "set_project_platform_profile"):
        assert excluded not in names
        assert call("commands", excluded, exit_code=1)["code"] == "UNKNOWN_COMMAND"
        assert call("exec", excluded, exit_code=1)["code"] == "UNKNOWN_COMMAND"
    for shared in ("audition_get_state", "get_inspector_schema"):
        assert shared in names
    call("exec", "not_a_registered_command", exit_code=1)
    call("not_a_subcommand", exit_code=2)
    call("exec", "list_items", "--args", "[", exit_code=2)
    call("run", "--input", "-", data=[{"cmd": "create_project"}, 1], exit_code=2)
    call("run", exit_code=2)
    call("--save", exit_code=2)
    call("exec", "ping", "--project", "", exit_code=2)
    for command in (["commands"], ["commands", "save_project"], ["init", "unused"], ["shell"]):
        for option in (["--args", "{}"], ["--input", "-"], ["--save"]):
            call(*command, *option, exit_code=2)
    call("commands", "--project", "missing.hsp", exit_code=2)
    for option, value in (("--project", "missing.hsp"), ("--args", "{}"), ("--input", "-"), ("--timeout", "1")):
        call("exec", "ping", option, value, option, value, exit_code=2)

    work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="studio cli \u00e9-\u5de5\u7a0b-", dir=work) as temporary:
        root = Path(temporary).resolve()
        assert root.is_relative_to(work.resolve())
        template = {"displayName": "Mixer", "description": "Two-bus hierarchy",
                    "bus": {"name": "Master Bus", "children": [{"name": "Ambience"}]}}
        created = call("exec", "create_project", "--input", "-", data={
            "name": "FromTemplate", "location": str(root), "template_id": "Mixer", "template_data": template})["result"]
        buses = call("exec", "list_buses", "--project", created["path"])["result"]["items"]
        by_name = {bus["name"]: bus for bus in buses}
        assert by_name["Ambience"]["path"] == by_name["Master Bus"]["path"] + "/Ambience", buses
        verify_bus_inputs(call, created["path"], "Ambience", by_name["Ambience"]["id"], by_name["Master Bus"]["id"])
        for invalid_request in ({"cmd": "not_a_registered_command"},
                                {"cmd": "save_project", "args": {"typo": True}}):
            rejected = call("run", "--input", "-", data=[
                {"cmd": "create_project", "args": {"name": "Preflight", "location": str(root)}},
                invalid_request], exit_code=1 if invalid_request["cmd"].startswith("not_") else 2)
            assert rejected["index"] == 1 and rejected["results"] == [], rejected
            assert not (root / "Preflight").exists()
        reference_file = root / "reference.bin"
        candidate_file = root / "candidate.bin"
        reference_file.write_bytes(b"\x00\x01\x02")
        candidate_file.write_bytes(b"\x00\x01\x03\x04")
        compared = call("exec", "compare_files", "--input", "-", data={
            "reference_path": str(reference_file), "candidate_path": str(candidate_file)})["result"]
        assert not compared["identical"] and not compared["length_match"]
        assert compared["compared_bytes"] == 4 and compared["different_bytes"] == 2, compared
        reference_file.write_bytes(candidate_file.read_bytes())
        assert call("exec", "compare_files", "--input", "-", data={
            "reference_path": str(reference_file), "candidate_path": str(candidate_file)})["result"]["identical"]
        project_dir = root / "GameAudio"
        project = project_dir / "GameAudio.hsp"
        call("init", str(project_dir))
        assert project.is_file()
        call("init", str(project_dir), exit_code=1)
        verify_shell(cli, environment, root, audio_output)

        def execute(name, arguments=None, save=False, exit_code=0):
            flags = ["exec", name, "--project", str(project), "--input", "-"]
            if save:
                flags.append("--save")
            return call(*flags, data=arguments or {}, exit_code=exit_code)

        def authored_contents(directory=project_dir):
            return {path.relative_to(directory).as_posix(): path.read_bytes()
                    for path in directory.rglob("*") if path.is_file()
                    and ".cache" not in path.relative_to(directory).parts}

        for invalid_request in ({"cmd": "list_items", "args": []}, {"cmd": "list_items", "arguments": {}}):
            call("run", "--project", str(project), "--input", "-", "--save", data=[
                {"cmd": "create_action", "args": {"name": "ShouldNotExist"}}, invalid_request], exit_code=2)
        execute("get_item_info", {"id": "Action:ShouldNotExist"}, exit_code=1)
        execute("create_action", {"name": "Unsaved"})
        execute("get_item_info", {"id": "Action:Unsaved"}, exit_code=1)
        stopped = call("run", "--project", str(project), "--input", "-", "--save", data=[
            {"cmd": "create_action", "args": {"name": "BeforeFailure"}},
            {"cmd": "get_item_info", "args": {"id": "Action:NotAnExistingObject"}},
            {"cmd": "create_action", "args": {"name": "AfterFailure"}}], exit_code=1)
        assert stopped["index"] == 1 and len(stopped["results"]) == 2, stopped
        execute("get_item_info", {"id": "Action:BeforeFailure"}, exit_code=1)
        execute("get_item_info", {"id": "Action:AfterFailure"}, exit_code=1)
        call("run", "--project", str(project), "--input", "-", "--save", data=[
            {"cmd": "close_project"},
            {"cmd": "create_action", "args": {"name": "AfterClose"}}], exit_code=1)
        execute("get_item_info", {"id": "Action:AfterClose"}, exit_code=1)
        call("run", "--project", str(project), "--input", "-", data=[
            {"cmd": "close_project"},
            {"cmd": "open_project", "args": {"path": str(project)}},
            {"cmd": "list_items"}])

        audio = root / "tone.wav"
        with wave.open(str(audio), "wb") as stream:
            stream.setparams((1, 2, 48000, 0, "NONE", "not compressed"))
            stream.writeframes(b"".join(struct.pack("<h", int(6000 * math.sin(2 * math.pi * 440 * i / 48000)))
                                       for i in range(24000)))
        tone_guid = "6f1d2c3b-4a59-4e87-9d10-2b3c4d5e6f70"
        imported = execute("import_audio", {"path": str(audio), "id": tone_guid}, save=True)["result"]
        assert imported["parent"]["id"] == tone_guid, imported
        execute("set_object_conversion", {"id": tone_guid, "inherit": False, "conversion_id": None}, save=True)
        assert "items" in execute("list_project_languages")["result"]
        states = call("run", "--project", str(project), "--input", "-", data=[
            {"cmd": "get_project_state"},
            {"cmd": "set_item_property", "args": {"id": tone_guid, "property": "volume", "value": -6}},
            {"cmd": "get_project_state"},
            {"cmd": "undo"},
            {"cmd": "get_project_state"},
            {"cmd": "redo"},
            {"cmd": "save_project"},
            {"cmd": "get_project_state"}])["results"]
        assert [states[i]["result"]["is_dirty"] for i in (0, 2, 4, 7)] == [False, True, False, False], states
        platforms = execute("list_project_platforms")["result"]["platforms"]
        platform = platforms[0]["id"]
        previous_default = execute("get_project_info")["result"]["default_conversions"].get(platform)
        execute("create_folder", {"path": "Conversions/CLI"}, save=True)
        created_conversion = execute("create_conversion", {"name": "CLIConversion", "folder": "Conversions/CLI"}, save=True)["result"]
        conversion = created_conversion["id"]
        execute("set_conversion_fields", {"id": conversion,
            "format": "PCM", "sample_rate_tiers": [{"max_bytes": None, "sample_rate": 24000}]}, save=True)
        execute("set_object_conversion", {"id": tone_guid, "inherit": False, "conversion_id": conversion,
                                          "platform_id": platform}, save=True)
        effective = execute("get_effective_conversion", {"id": tone_guid, "platform_id": platform})["result"]
        assert effective["conversion_id"] == effective["conversion"]["id"] == conversion, effective
        assert effective["sample_rate"] == 24000, effective
        readback = execute("get_item_info", {"id": tone_guid})["result"]
        assert readback["fieldGroups"]["platforms"][platform]["conversion"]["values"]["settingsRef"] == conversion, readback
        conversion_args = {"id": conversion, "platform_id": platform}
        before_convert = authored_contents()
        queried = execute("get_conversion_results", conversion_args)["result"]["sources"]
        assert len(queried) == 1 and queried[0]["converted"] is None, queried
        pcm = execute("convert", conversion_args)["result"]
        assert pcm["sources"][0]["converted"]["format"] == "PCM", pcm
        assert pcm["sources"][0]["converted"]["sample_rate"] == 24000, pcm
        assert authored_contents() == before_convert
        execute("set_conversion_fields", {"id": conversion}, exit_code=2)
        execute("set_conversion_fields", {"id": conversion, "rules": [
            {"max_bytes": 1, "sample_rate": 0, "format": "PCM"},
            {"max_bytes": None, "sample_rate": 24000, "format": "Vorbis", "quality": 6}]}, save=True)
        rules_args = {"id": conversion}
        saved_rules = execute("get_conversion_fields", rules_args)["result"]["rules"]
        preview = execute("set_preview_context", {"platform_id": platform, "media_mode": "Converted"})["result"]
        assert preview["platform_id"] == platform
        assert execute("get_preview_context")["result"] == preview
        boundary = call("run", "--project", str(project), "--input", "-", data=[
            {"cmd": "set_conversion_rule_range", "args": {
                **rules_args, "rule_index": 1, "min_bytes": audio.stat().st_size}},
            {"cmd": "get_effective_conversion", "args": {"id": tone_guid}},
            {"cmd": "undo"},
            {"cmd": "get_conversion_fields", "args": rules_args},
            {"cmd": "get_effective_conversion", "args": {"id": tone_guid}}])["results"]
        assert boundary[1]["result"]["format"] == "PCM", boundary
        assert boundary[3]["result"]["rules"] == saved_rules, boundary
        effective = boundary[4]["result"]
        assert (effective["format"], effective["quality"], effective["sample_rate"]) == ("Vorbis", 6, 24000), effective
        audition = call("run", "--project", str(project), "--input", "-", data=[
            {"cmd": "init_engine", "args": {"device_mode": "null_realtime"}},
            {"cmd": "audition_play", "args": {"id": tone_guid}},
            {"cmd": "get_conversion_results", "args": conversion_args}])["results"]
        assert audition[1]["result"]["audition_id"] > 0, audition
        assert audition[2]["result"]["sources"][0]["converted"]["format"] == "Vorbis", audition
        execute("set_preview_context", {"media_mode": "Original"})
        encoded = execute("convert", conversion_args)["result"]
        encoded_file = encoded["sources"][0]["converted"]
        assert encoded_file["format"] == "Vorbis" and encoded_file["bytes"] > 0, encoded
        repeated = execute("convert", conversion_args)["result"]
        assert repeated["conversion_result"]["cached"] == 1, repeated
        assert repeated["sources"] == encoded["sources"], (repeated, encoded)
        execute("set_default_conversion", {"platform_id": platform, "conversion_id": conversion}, save=True)
        defaults = call("run", "--project", str(project), "--input", "-", data=[
            {"cmd": "set_default_conversion", "args": {"platform_id": platform, "conversion_id": None}},
            {"cmd": "get_project_info"}, {"cmd": "undo"}, {"cmd": "get_project_info"},
            {"cmd": "redo"}, {"cmd": "get_project_info"}])["results"]
        assert [defaults[index]["result"]["default_conversions"].get(platform)
                for index in (1, 3, 5)] == [None, conversion, None], defaults
        execute("set_default_conversion", {"platform_id": platform, "conversion_id": previous_default}, save=True)
        execute("set_object_conversion", {"id": tone_guid, "inherit": False, "conversion_id": None}, save=True)
        saved = authored_contents()
        targets = call("list-targets", "--project", str(project))["result"]
        assert any(value["id"] == platform for value in targets["platforms"]), targets
        assert authored_contents() == saved
        build_flags = ["build", "--project", str(project), "--all", "--platform-id", platform,
                       "--clean-redundant", "off"]
        for flags in (["--save"], ["--args", "{}"], ["--input", "-"], ["--timeout", "1"]):
            call(*build_flags, *flags, exit_code=2)
        call("list-targets", "--project", str(project), "--save", exit_code=2)
        call("list-targets", "--project", str(project), "--all", exit_code=2)
        call(*build_flags, "--platform-id", platform, exit_code=2)
        assert authored_contents() == saved
        workflow = root / "workflow.json"
        workflow.write_text(json.dumps([
            {"cmd": "create_action", "args": {"name": "PlayTone"}},
            {"cmd": "set_item_property", "args": {"id": "Action:PlayTone", "property": "steps",
                "value": [{"type": "Play", "target_id": tone_guid}]}}
        ]), encoding="utf-8")
        call("run", "--project", str(project), "--input", str(workflow), "--save")
        execute("get_item_info", {"id": "Action:PlayTone"})
        execute("get_action_definition", {"id": "Action:PlayTone"})
        queried_actions = execute("query_objects", {
            "types": ["Action"],
            "where": [{"field": "name", "op": "starts_with", "value": "Play"}],
            "select": ["id", "name", "type", "path"]})["result"]
        assert any(row["name"] == "PlayTone" for row in queried_actions["items"]), queried_actions
        navigated = execute("query_objects", {
            "from": ["Action:PlayTone"],
            "navigate": [{"axis": "references_from", "roles": ["action_target"]}],
            "where": [{"field": "/components/mixnode/volume", "op": "lt", "value": 0}],
            "select": ["id", "name", "/components/mixnode/volume"]})["result"]
        assert len(navigated["items"]) == 1 and navigated["items"][0]["id"] == tone_guid and navigated["items"][0]["/components/mixnode/volume"] == -6, navigated
        refs = execute("get_references", {
            "id": tone_guid, "direction": "to", "roles": ["action_target"]})["result"]
        assert any(row["referrer"]["name"] == "PlayTone" and row["role"] == "action_target"
                   for row in refs["items"]), refs
        searched = execute("search_objects", {"text": "PlayTone", "types": ["Action"]})["result"]
        assert searched["items"] and searched["items"][0]["name"] == "PlayTone", searched
        typo = execute("search_objects", {"text": "PlayTon", "types": ["Action"]})["result"]
        assert any(row["name"] == "PlayTone" for row in typo["items"]), typo
        execute("set_object_conversion", {"id": tone_guid, "inherit": False, "conversion_id": conversion}, save=True)
        execute("set_preview_context", {"media_mode": "Converted"})
        for command in ("post_action", "post_action_3d"):
            direct = call("run", "--project", str(project), "--input", "-", data=[
                {"cmd": "init_engine", "args": {"device_mode": "null_realtime"}},
                {"cmd": command, "args": {"name": "PlayTone"}},
                {"cmd": command, "args": {"name": "Action:PlayTone"}}])["results"]
            assert all(row["result"]["action_handle"] != 0 for row in direct[1:]), direct
        execute("set_preview_context", {"media_mode": "Original"})
        execute("set_object_conversion", {"id": tone_guid, "inherit": False, "conversion_id": None}, save=True)
        for retired in ("query", "search_fulltext", "search_status", "run_search_benchmark", "get_referencing_actions"):
            assert call("exec", retired, "--project", str(project), exit_code=1)["code"] == "UNKNOWN_COMMAND"
        if audio_output:
            playback = call("run", "--project", str(project), "--input", "-", data=[
                {"cmd": "init_engine", "args": {"sample_rate": 48000, "buffer_size": 480}},
                {"cmd": "set_master_volume", "args": {"volume": 0}},
                {"cmd": "start_output"},
                {"cmd": "post_action", "args": {"name": "PlayTone"}},
                {"cmd": "audition_play", "args": {"id": "Action:PlayTone"}},
                {"cmd": "audition_get_state"},
                {"cmd": "set_listener", "args": {"pos": [1, 2, 3], "forward": [0, 0, 1], "up": [0, 1, 0]}},
                {"cmd": "get_listener_info"},
                {"cmd": "get_status"},
                {"cmd": "get_buffer_config"},
                {"cmd": "stop_all"}])["results"]
            assert playback[3]["result"]["action_handle"] != 0, playback
            assert playback[4]["result"]["audition_id"] != 0, playback
            assert playback[5]["result"]["active_count"] > 0, playback
            assert playback[7]["result"]["position"] == [1, 2, 3], playback
            buffer = playback[9]["result"]
            assert math.isclose(playback[8]["result"]["output_latency_ms"],
                                1000 * buffer["block_size"] / buffer["sample_rate"]), playback
        rejected = call("run", "--project", str(project), "--input", "-", exit_code=1, data=[
            {"cmd": "post_action", "args": {"name": "PlayTone"}}])
        assert rejected["code"] == "PLAY_FAILED", rejected
        destination = root / "cli-export"
        asset = execute("get_asset_info", {"source_id": imported["source_id"]})["result"]
        source = Path(asset["absolute_path"]).resolve()
        assert source.is_relative_to(root)
        original = source.read_bytes()
        try:
            source.write_bytes(b"invalid audio input")
            execute("export_pack", {"output_path": str(destination), "platform_id": platform}, exit_code=1)
            failed = call(*build_flags, "--output", str(root / "failed-saved-export"), exit_code=1)
            assert not failed["result"]["success"] and failed["result"]["platforms"], failed
            rejected_output = root / "legacy-batch-export"
            execute("batch", {"commands": [
                {"cmd": "create_action", "args": {"name": "HiddenBatch"}},
                {"cmd": "export_pack", "args": {"output_path": str(rejected_output), "platform_id": platform}}
            ]}, save=True, exit_code=1)
            assert not rejected_output.exists()
            execute("get_item_info", {"id": "Action:HiddenBatch"}, exit_code=1)
        finally:
            source.write_bytes(original)
        exported = execute("export_pack", {"output_path": str(destination), "platform_id": platform})
        assert exported["result"]["success"] and not exported["result"].get("async"), exported
        packs = sorted(destination.rglob("*.bytes"))
        assert packs and any(pack.stem == "PlayTone" for pack in packs), exported
        for pack in packs:
            assert pack.stat().st_size and json.loads(pack.with_suffix(".json").read_text(encoding="utf-8"))
        init_pack = next(pack for pack in packs if pack.stem == "Init")
        content_pack = next(pack for pack in packs if pack.stem == "PlayTone")
        lifecycle = call("run", "--input", "-", data=[
            {"cmd": "init_engine", "args": {"device_mode": "real" if audio_output else "null"}},
            {"cmd": "load_pack", "args": {"path": str(init_pack)}},
            {"cmd": "load_pack", "args": {"path": str(content_pack)}},
            {"cmd": "get_loaded_packs"},
            {"cmd": "unload_pack", "args": {"path": str(content_pack)}},
            {"cmd": "get_loaded_packs"},
            {"cmd": "unload_pack", "args": {"path": str(init_pack)}},
            {"cmd": "get_loaded_packs"}])["results"]
        for index, expected in ((3, {init_pack, content_pack}), (5, {init_pack}), (7, set())):
            loaded = lifecycle[index]["result"]
            assert loaded["count"] == len(expected), lifecycle
            assert {Path(pack["path"]) for pack in loaded["packs"]} == expected, lifecycle
        reference = root / "saved-export"
        saved = authored_contents()
        generated = call(*build_flags, "--output", str(reference))
        assert generated["result"]["success"], generated
        assert authored_contents() == saved
        for pack in packs:
            for artifact in (pack, pack.with_suffix(".json")):
                counterpart = reference / artifact.relative_to(destination)
                assert counterpart.read_bytes() == artifact.read_bytes(), artifact.name

        transient = root / "unsaved-export"
        call("run", "--project", str(project), "--input", "-", data=[
            {"cmd": "create_action", "args": {"name": "TransientTone"}},
            {"cmd": "set_item_property", "args": {"id": "Action:TransientTone", "property": "steps",
                "value": [{"type": "Play", "target_id": tone_guid}]}},
            {"cmd": "export_pack", "args": {"output_path": str(transient),
                "platform_ids": [platform], "all": True, "force": True, "clean_redundant": False}}
        ])
        assert any(path.stem == "TransientTone" for path in transient.rglob("*.bytes"))
        assert authored_contents() == saved
        assert not any(action["name"] == "TransientTone"
                       for action in call("list-targets", "--project", str(project))["result"]["actions"])
        call(*build_flags, "--output", str(reference), "--force")
        assert not any(path.stem == "TransientTone" for path in reference.rglob("*.bytes"))
        assert authored_contents() == saved

        rejected = root / "rejected-export"
        for invalid in ({"all": "true"}, {"force": 1}, {"clean_redundant": "off"},
                        {"platform_ids": []}, {"platform_ids": [platform, platform]},
                        {"platform_id": platform, "platform_ids": [platform]},
                        {"all": True, "action_name": "PlayTone"},
                        {"clean_redundant": True, "action_name": "PlayTone"}):
            execute("export_pack", {"output_path": str(rejected), **invalid}, exit_code=2)
        assert not rejected.exists()

        execute("create_project_platform", {"name": "Alternate", "base_platform": "Windows"}, save=True)
        platform_ids = [value["id"] for value in execute("list_project_platforms")["result"]["platforms"]]
        session_all = root / "session-all"
        saved_all = root / "saved-all"
        session_all.mkdir()
        saved_all.mkdir()
        (session_all / "obsolete.txt").write_text("obsolete", encoding="utf-8")
        (saved_all / "obsolete.txt").write_text("obsolete", encoding="utf-8")
        saved = authored_contents()
        multiple = execute("export_pack", {"output_path": str(session_all), "platform_ids": platform_ids,
                           "all": True, "force": True, "clean_redundant": True})
        assert multiple["result"]["success"], multiple
        multiple_flags = ["build", "--project", str(project), "--all", "--clean-redundant", "on",
                          "--force", "--output", str(saved_all)]
        for platform_id in platform_ids:
            multiple_flags.extend(["--platform-id", platform_id])
        assert call(*multiple_flags)["result"]["success"]
        assert (session_all / "obsolete.txt").read_text(encoding="utf-8") == "obsolete"
        assert (saved_all / "obsolete.txt").read_text(encoding="utf-8") == "obsolete"
        session_artifacts = {path.relative_to(session_all): path.read_bytes()
                             for path in session_all.rglob("*") if path.is_file()}
        saved_artifacts = {path.relative_to(saved_all): path.read_bytes()
                           for path in saved_all.rglob("*") if path.is_file()}
        assert session_artifacts == saved_artifacts
        assert authored_contents() == saved

        default_flags = ["build", "--project", str(project), "--all", "--platform-id", platform,
                         "--output", str(saved_all)]
        for flags in (["--self-clean", "on"], ["--clean-redundant", "yes"],
                      ["--clean-redundant", "on", "--clean-redundant", "off"]):
            assert call(*default_flags, *flags, exit_code=2)["code"] == "USAGE"

        def redundant_pack(directory):
            init = directory / init_pack.relative_to(destination)
            path = init.with_name("Retired.bytes")
            path.write_bytes(init.read_bytes())
            return path

        for enabled in (True, False):
            execute("set_build_auto_clean_redundant_exports", {"enabled": enabled}, save=True)
            content = json.loads(project.read_text(encoding="utf-8"))["content"]
            if enabled:
                assert "buildAutoCleanRedundantExports" not in content
            else:
                assert content["buildAutoCleanRedundantExports"] is False
            for override in (None, True, False):
                clean = enabled if override is None else override
                cli_options = [] if override is None else ["--clean-redundant", "on" if override else "off"]
                stale = redundant_pack(saved_all)
                assert call(*default_flags, *cli_options)["result"]["success"]
                assert stale.exists() != clean
                stale = redundant_pack(session_all)
                ipc_options = {} if override is None else {"clean_redundant": override}
                args = {"output_path": str(session_all), "platform_id": platform, **ipc_options}
                assert execute("export_pack", args)["result"]["success"]
                assert stale.exists() != clean

        execute("set_build_auto_clean_redundant_exports", {"enabled": True}, save=True)
        single_output = root / "single-export-cleanup"
        single_args = {"output_path": str(single_output), "platform_id": platform}
        assert execute("export_pack", single_args)["result"]["success"]
        stale = redundant_pack(single_output)
        assert execute("export_pack", {**single_args, "action_name": "PlayTone"})["result"]["success"]
        assert stale.exists()

        # Verify CLI build rejects read-only outputs with OUTPUT_NOT_WRITABLE and leaves files untouched
        readonly_output = root / "readonly-build"
        assert call(*default_flags[:-2], "--output", str(readonly_output), "--force")["result"]["success"]
        readonly_files = {p.relative_to(readonly_output): p.read_bytes()
                          for p in readonly_output.rglob("*") if p.is_file()}
        target_pack = next(p for p in readonly_output.rglob("PlayTone.bytes") if p.is_file())
        original_mode = target_pack.stat().st_mode
        try:
            target_pack.chmod(0o444)
            blocked = call(*default_flags[:-2], "--output", str(readonly_output), "--force", exit_code=1)
            assert blocked["code"] == "OUTPUT_NOT_WRITABLE", blocked
            blocked_paths = [Path(item["path"]).resolve() for item in blocked["result"]["blocked_paths"]]
            assert target_pack.resolve() in blocked_paths, blocked
            after_files = {p.relative_to(readonly_output): p.read_bytes()
                           for p in readonly_output.rglob("*") if p.is_file()}
            assert after_files == readonly_files
        finally:
            target_pack.chmod(original_mode)

        # Verify shell --no-wait returns async handle immediately and polling reaches end state
        assert call("exec", "get_project_info", "--project", str(project), "--no-wait", exit_code=2)["code"] == "USAGE"
        async_output = root / "shell-no-wait-export"
        proc = subprocess.Popen(
            [str(cli), "shell", "--project", str(project), "--no-wait", "--json"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=environment, text=True, encoding="utf-8")
        try:
            assert proc.stdin is not None and proc.stdout is not None
            proc.stdin.write("export_pack " + json.dumps({
                "output_path": str(async_output), "platform_id": platform, "force": True}) + "\n")
            proc.stdin.flush()
            started = json.loads(proc.stdout.readline())
            assert started["status"] == "ok" and started["result"]["async"] is True, started
            run_id = started["result"]["run_id"]
            final_status = None
            for _ in range(300):
                proc.stdin.write("get_pack_build_status " + json.dumps({"run_id": run_id}) + "\n")
                proc.stdin.flush()
                polled = json.loads(proc.stdout.readline())
                assert polled["status"] == "ok", polled
                if not polled["result"]["in_progress"]:
                    final_status = polled["result"]
                    break
                time.sleep(0.02)
            assert final_status is not None and final_status["state"] == "succeeded", final_status
            assert final_status["result"]["status"] == "ok", final_status
            proc.stdin.write("exit\n")
            proc.stdin.flush()
            proc.stdin.close()
            assert proc.wait(timeout=60) == 0, proc.stderr.read() if proc.stderr else ""
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=10)
        saved = authored_contents()

        journal = project_dir.with_name(project_dir.name + ".harken-project-transaction.json")
        journal.write_text("{}", encoding="utf-8")
        recovery_output = root / "recovery-rejected"
        for flags in (["list-targets", "--project", str(project)],
                      [*build_flags, "--output", str(recovery_output)]):
            refused = call(*flags, exit_code=1)
            assert refused["code"] == "OPEN_PROJECT_FAILED", refused
            assert journal.read_text(encoding="utf-8") == "{}"
            assert authored_contents() == saved
            assert not recovery_output.exists()
        journal.unlink()

        segment = execute("create_item", {"type": "Segment", "name": "Arrangement"}, save=True)["result"]
        lead_item = execute("create_item", {"type": "Track", "parent_id": segment["id"], "name": "Lead"}, save=True)["result"]
        alternate_lead = execute("create_item", {"type": "Track", "parent_id": segment["id"], "name": "AlternateLead"}, save=True)["result"]
        execute("move_item", {"id": tone_guid, "parent_id": lead_item["id"]}, save=True)
        execute("create_item", {"type": "Variable", "name": "Intensity"}, save=True)
        execute("set_item_property", {"id": "Variable:Intensity", "property": "defaultValue", "value": 40}, save=True)
        execute("create_action", {"name": "PlayArrangement"}, save=True)
        execute("set_item_property", {"id": "Action:PlayArrangement", "property": "steps",
            "value": [{"type": "Play", "target_id": segment["id"]}]}, save=True)
        lead = execute("get_item_info", {"id": lead_item["id"]})["result"]
        clip = lead["components"]["tracktimeline"]["clips"][0]
        clip_id = clip.get("id", clip.get("clipGuid"))
        execute("move_track_clips", {"moves": [{"source_track_id": lead_item["id"],
            "destination_track_id": alternate_lead["id"], "clip_id": clip_id, "start": 480}]}, save=True)
        moved = execute("get_item_info", {"id": alternate_lead["id"]})["result"]["components"]["tracktimeline"]["clips"]
        assert len(moved) == 1 and moved[0].get("id", moved[0].get("clipGuid")) == clip_id and moved[0]["targetGuid"] == tone_guid
        assert moved[0]["start"] == 480
        assert execute("get_item_info", {"id": "Variable:Intensity"})["result"]["components"]["variable"]["defaultValue"] == 40
        arrangement_output = root / "arrangement-build"
        call(*build_flags, "--output", str(arrangement_output))
        assert any(artifact.stem == "PlayArrangement" for artifact in arrangement_output.rglob("*.bytes"))

        alternate = root / "AlternateProject" / "AlternateProject.hsp"
        alternate.parent.mkdir()
        other = Path(created["path"])
        other_saved = authored_contents(other.parent)
        saved = authored_contents()
        for target in (other, other.with_name("Copy.hsp"), project.with_name("Sibling.hsp"),
                       alternate.with_suffix(""), alternate.with_suffix(".json")):
            execute("save_project_as", {"path": str(target)}, exit_code=1)
        assert authored_contents(other.parent) == other_saved
        assert authored_contents() == saved
        assert not list(alternate.parent.iterdir())
        call("run", "--project", str(project), "--input", "-", data=[
            {"cmd": "rename_audio_resource", "args": {"path": source.relative_to(project.parent / "AudioSources").as_posix(),
                                                      "name": "alternate-tone.wav"}},
            {"cmd": "rename_item", "args": {"id": "Action:PlayArrangement", "new_name": "PlayAlternate"}},
            {"cmd": "save_project_as", "args": {"path": str(alternate)}}])
        assert authored_contents() == saved
        assert source.read_bytes() == original and not source.with_name("alternate-tone.wav").exists()
        copied = call("exec", "get_asset_info", "--project", str(alternate), "--input", "-",
                      data={"source_id": imported["source_id"]})["result"]
        copied_source = Path(copied["absolute_path"]).resolve()
        assert copied_source.is_relative_to(alternate.parent) and copied_source.name == "alternate-tone.wav"
        assert copied_source.read_bytes() == original
        alternate_output = root / "alternate-build"
        call("build", "--project", str(alternate), "--all", "--platform-id", platform, "--clean-redundant", "off",
             "--output", str(alternate_output))
        assert any(artifact.stem == "PlayAlternate" for artifact in alternate_output.rglob("*.bytes"))
    print("CLI protocol, desktop isolation, persistence, conversion, read-only builds and pack equivalence passed.")


def main() -> None:
    parser = argparse.ArgumentParser(description="Verify the native Studio CLI against real project and pack services.")
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--work-dir", type=Path, default=Path(".temp"))
    parser.add_argument("--skip-audio-output", action="store_true",
                        help="Skip hardware audio output checks for runners without an audio device.")
    args = parser.parse_args()
    verify(args.cli.resolve(), args.work_dir.resolve(), not args.skip_audio_output)


if __name__ == "__main__":
    main()
