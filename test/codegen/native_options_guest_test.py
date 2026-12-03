#!/usr/bin/env python3
"""Exercise eco run's configured native bridge with real compiler/JIT guests."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


GUEST_SOURCE = r'''module NativeOptionsGuest exposing (main)

import Stream
import System
import Task


type Msg
    = Written


main : Platform.Program System.Environment Int Msg
main =
    System.program
        { init =
            \env ->
                let
                    args =
                        List.drop 1 env.args

                    code =
                        List.head args
                            |> Maybe.andThen String.toInt
                            |> Maybe.withDefault 99
                in
                ( code
                , Stream.logLine ("NATIVE_OPTIONS_GUEST:" ++ String.join "|" args) env.stdout
                    |> Task.perform (\_ -> Written)
                )
        , update = \Written code -> ( code, System.exitWithCode code )
        , subscriptions = \_ -> Sub.none
        }
'''


def spawn_capture(command, project):
    """Spawn without fork on POSIX, retaining one combined output transcript."""
    if os.name != "posix":
        result = subprocess.run(command, cwd=project, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, check=False)
        return result.returncode, result.stdout
    previous_directory = Path.cwd()
    try:
        os.chdir(project)
        with tempfile.TemporaryFile() as capture:
            actions = [(os.POSIX_SPAWN_DUP2, capture.fileno(), 1),
                       (os.POSIX_SPAWN_DUP2, capture.fileno(), 2)]
            pid = os.posix_spawn(command[0], command, os.environ.copy(), file_actions=actions)
            _, status = os.waitpid(pid, 0)
            capture.seek(0)
            return os.waitstatus_to_exitcode(status), capture.read().decode("utf-8", errors="replace")
    finally:
        os.chdir(previous_directory)


def run(args):
    """Run each case once and retain its full output as evidence."""
    runner = args.eco.resolve(strict=True)
    root = args.source_root.resolve(strict=True)
    evidence = args.evidence.resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    failures = []
    with tempfile.TemporaryDirectory(prefix="eco-native-options-guest-") as temporary:
        project = Path(temporary)
        (project / "src").mkdir()
        manifest = json.loads((root / "test/eco-system/elm.json").read_text())
        (project / "elm.json").write_text(json.dumps(manifest, indent=4) + "\n")
        (project / "src/NativeOptionsGuest.elm").write_text(GUEST_SOURCE)
        for status in (0, 1, 255):
            guest_args = [str(status), "a b", "", "--jit-status", "guest-owned-path", "--opt-level=3", "--help"]
            command = [str(runner), "run", "src/NativeOptionsGuest.elm", "--opt-level=0",
                       "--local-package", "eco/kernel=" + str(root / "eco-kernel-cpp"),
                       "--local-package", "eco/system=" + str(root / "system-kernel-cpp"),
                       "--", *guest_args]
            actual_status, transcript = spawn_capture(command, project)
            (evidence / f"guest-{status}.log").write_text(transcript)
            (evidence / f"guest-{status}.json").write_text(json.dumps({
                "command": command, "expected_status": status, "status": actual_status
            }, indent=2) + "\n")
            marker = "NATIVE_OPTIONS_GUEST:" + "|".join(guest_args)
            passed = (actual_status == status and marker in transcript
                      and "Error generating native output" not in transcript
                      and "JIT child failed before guest execution" not in transcript)
            print(f"{'PASS' if passed else 'FAIL'} guest exit {status}, argv preservation")
            if not passed:
                failures.append(f"guest exit {status}: {evidence / f'guest-{status}.log'}")

        # Invoke the actual child mode, not a substitute runner. An MLIR parse
        # failure must leave the private status file empty, never publish ready.
        broken = project / "broken.mlir"
        broken.write_text("not valid MLIR\n")
        private_status = project / "private-status.txt"
        private_status.write_text("")
        command = [str(runner), "--jit-exec", str(broken), "0", "--jit-status",
                   str(private_status), "--", "--jit-status", "guest-owned-path"]
        actual_status, transcript = spawn_capture(command, project)
        (evidence / "pre-guest-parse-failure.log").write_text(transcript)
        readiness = private_status.read_bytes()
        passed = actual_status != 0 and readiness == b""
        print(f"{'PASS' if passed else 'FAIL'} pre-guest parse failure never publishes ready")
        (evidence / "pre-guest-parse-failure.json").write_text(json.dumps({
            "command": command, "status": actual_status,
            "readiness": readiness.decode(errors="replace")
        }, indent=2) + "\n")
        if not passed:
            failures.append("pre-guest parse failure published ready or returned success")

    if failures:
        raise SystemExit("\n".join(failures))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--eco", type=Path, required=True)
    parser.add_argument("--source-root", type=Path, required=True)
    parser.add_argument("--evidence", type=Path, required=True)
    run(parser.parse_args())
