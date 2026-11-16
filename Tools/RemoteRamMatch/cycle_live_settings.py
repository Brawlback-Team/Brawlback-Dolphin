#!/usr/bin/env python3
"""Change one peer's live Dolphin settings during a Remote RAM Match game.

Run this on one player's machine while a managed netplay game is running with Remote RAM Match on
(the client's Debug > Remote RAM Match, on both players). It writes the same control file the
client writes, so Dolphin applies each change exactly as it would from the Settings dialog. The
other player keeps their settings, so any setting that reaches emulated RAM shows up as a confirmed
mismatch, and Dolphin writes first-bad/last-good dumps for compare_rollback_ram.py.

Dolphin deletes its launch ticket once it has read it, so the running game is found through the
status file Dolphin keeps next to it (<launch>.status.json), which names Dolphin's process. The
control file is the same launch name with .control.json.

While this runs, setting changes made in the client are ignored: Dolphin only applies a control file
with a newer sequence number than the last one it applied.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import time
from pathlib import Path

# The values the client's Settings dialog offers (src/app-model.ts in brawlback-client).
SETTING_STEPS: dict[str, list[object]] = {
    "aspectRatio": [0, 1, 2, 3, 4, 5],
    "internalResolution": [1, 2, 3, 4, 6, 0],
    "shaderCompilationMode": [0, 1, 2, 3],
    "antiAliasing": [
        {"samples": 1, "supersampling": False},
        {"samples": 2, "supersampling": False},
        {"samples": 4, "supersampling": False},
        {"samples": 8, "supersampling": False},
        {"samples": 2, "supersampling": True},
        {"samples": 4, "supersampling": True},
    ],
    "textureFiltering": [
        {"mode": 0, "anisotropy": -1},
        {"mode": 0, "anisotropy": 4},
        {"mode": 1, "anisotropy": 0},
        {"mode": 2, "anisotropy": 0},
        {"mode": 2, "anisotropy": 4},
    ],
    "postProcessingShader": ["", "FXAA", "16bit"],
    "showFps": [False, True],
    "showFrameTimes": [True, False],
    "showNetplayPing": [False, True],
    "showNetplayChat": [False, True],
    "volume": [0, 50, 100, 10],
}

LOGS_PREFIX = "remote-ram-match-session-"
STATUS_SUFFIX = ".status.json"
CONTROL_SUFFIX = ".control.json"


def default_ticket_dir() -> Path:
    return Path(os.environ.get("LOCALAPPDATA", "")) / "gg.brawlback.client" / "tickets"


def read_json(path: Path) -> dict | None:
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    return value if isinstance(value, dict) else None


def running_executable(process_id: object) -> Path | None:
    """The executable of a running process, or None when it has exited (Windows only)."""
    if not isinstance(process_id, int) or process_id <= 0 or os.name != "nt":
        return None
    import ctypes
    from ctypes import wintypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.OpenProcess.restype = wintypes.HANDLE
    handle = kernel32.OpenProcess(0x1000, False, process_id)  # PROCESS_QUERY_LIMITED_INFORMATION
    if not handle:
        return None
    try:
        exit_code = wintypes.DWORD()
        if not kernel32.GetExitCodeProcess(handle, ctypes.byref(exit_code)) or exit_code.value != 259:
            return None  # 259 is STILL_ACTIVE
        size = wintypes.DWORD(32768)
        buffer = ctypes.create_unicode_buffer(size.value)
        if not kernel32.QueryFullProcessImageNameW(handle, 0, buffer, ctypes.byref(size)):
            return None
        return Path(buffer.value)
    finally:
        kernel32.CloseHandle(handle)


def is_inside(path: Path, folder: Path) -> bool:
    try:
        path.resolve().relative_to(folder.resolve())
        return True
    except ValueError:
        return False


def find_status(ticket_dir: Path, dolphin_logs: Path | None) -> Path:
    """The status file of the running Dolphin, narrowed to the Dolphin that owns dolphin_logs."""
    running = []
    for path in ticket_dir.glob("*" + STATUS_SUFFIX):
        status = read_json(path)
        executable = running_executable(status.get("processId")) if status else None
        if executable:
            running.append((path, executable))
    if not running:
        sys.exit(f"No running Dolphin game found in {ticket_dir}. Start a match first.")
    if dolphin_logs:
        # User/Logs sits inside the Dolphin folder, so its grandparent holds that Dolphin.exe.
        dolphin_folder = dolphin_logs.parent.parent
        matching = [entry for entry in running if is_inside(entry[1], dolphin_folder)]
        if matching:
            running = matching
    if len(running) > 1:
        lines = "\n".join(f"  {path}\n    Dolphin: {executable}" for path, executable in running)
        sys.exit(
            "Several Dolphin games are running. Pass --dolphin-logs for the player to change, "
            f"or pick one with --status:\n{lines}"
        )
    path, executable = running[0]
    print(f"Changing settings of {executable}")
    return path


def write_control(path: Path, match_id: str, sequence: int, settings: dict) -> None:
    encoded = json.dumps(
        {"schemaVersion": 1, "matchId": match_id, "sequence": sequence, "settings": settings}
    )
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_text(encoded, encoding="utf-8")
    # Windows refuses the replace while Dolphin has the file open for its brief read.
    for _ in range(40):
        try:
            os.replace(temporary, path)
            return
        except PermissionError:
            time.sleep(0.025)
    raise RuntimeError(f"Could not replace {path}")


def reported_settings(status_path: Path, match_id: str) -> dict:
    status = read_json(status_path)
    if not status or status.get("matchId") != match_id:
        return {}
    settings = status.get("settings")
    return settings if isinstance(settings, dict) else {}


def mismatch_dumps(logs_dir: Path | None, since: float) -> list[Path]:
    if not logs_dir or not logs_dir.is_dir():
        return []
    return sorted(
        path
        for path in logs_dir.glob(LOGS_PREFIX + "*")
        if path.is_dir() and path.stat().st_mtime >= since
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--status",
        type=Path,
        help="the game's <launch>.status.json (default: the running Dolphin's, see --dolphin-logs)",
    )
    parser.add_argument("--ticket-dir", type=Path, default=default_ticket_dir())
    parser.add_argument(
        "--settings",
        nargs="+",
        choices=sorted(SETTING_STEPS),
        default=list(SETTING_STEPS),
        help="which settings to change (default: all live settings)",
    )
    parser.add_argument("--interval", type=float, default=5.0, help="seconds between changes")
    parser.add_argument("--rounds", type=int, default=1, help="times to go through every value")
    parser.add_argument(
        "--dolphin-logs",
        type=Path,
        help="the changed player's Dolphin User/Logs folder: picks that Dolphin when several run, "
        "and reports RAM mismatch dumps written during the run",
    )
    args = parser.parse_args()

    status_path = args.status or find_status(args.ticket_dir, args.dolphin_logs)
    if not status_path.name.endswith(STATUS_SUFFIX):
        sys.exit(f"{status_path} is not a {STATUS_SUFFIX} file")
    status = read_json(status_path)
    if not status or not status.get("matchId"):
        sys.exit(f"{status_path} has no match ID")
    match_id = status["matchId"]
    control_path = status_path.with_name(status_path.name[: -len(STATUS_SUFFIX)] + CONTROL_SUFFIX)

    existing = read_json(control_path) or {}
    sequence = int(existing.get("sequence", 0)) if existing.get("matchId") == match_id else 0
    sequence = max(sequence, int(status.get("appliedControlSequence", 0) or 0))
    original = reported_settings(status_path, match_id)
    started = time.time()
    print(f"Match {match_id}, control file {control_path}")
    if not args.dolphin_logs:
        print("Without --dolphin-logs, RAM mismatches are not reported while this runs.")

    def apply(settings: dict) -> None:
        nonlocal sequence
        sequence += 1
        write_control(control_path, match_id, sequence, settings)

    try:
        for round_number in range(1, args.rounds + 1):
            for name in args.settings:
                for value in SETTING_STEPS[name]:
                    apply({name: value})
                    time.sleep(args.interval)
                    reported = reported_settings(status_path, match_id).get(name, "?")
                    note = "" if reported == value else f" (Dolphin reports {reported})"
                    print(f"round {round_number}: {name} = {json.dumps(value)}{note}")
                    found = mismatch_dumps(args.dolphin_logs, started)
                    if found:
                        print(f"RAM mismatch after {name} = {json.dumps(value)}: {found[0]}")
                        return 1
    finally:
        restore = {name: original[name] for name in args.settings if name in original}
        if restore:
            apply(restore)
            print("Restored the original settings.")

    if args.dolphin_logs:
        print("No RAM mismatch dumps were written.")
    else:
        print("Done. Check Dolphin's User/Logs for remote-ram-match-session-* folders.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
