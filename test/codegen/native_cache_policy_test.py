#!/usr/bin/env python3
"""Real eco regression for native-only policy, untrusted MLIR sidecars and no-cache."""

import argparse
import hashlib
import json
import tempfile
from pathlib import Path

from native_options_guest_test import spawn_capture


SOURCE = '''module NativePolicyGuest exposing (main)

import Stream
import System

main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\\env -> Stream.logLine "NATIVE_POLICY_OK" env.stdout)
'''


def snapshot(project):
    return {str(path.relative_to(project)): {
        "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
        "mtime_ns": path.stat().st_mtime_ns,
    } for path in project.rglob("*.ecot")}


def run(args):
    eco = args.eco.resolve(strict=True)
    root = args.source_root.resolve(strict=True)
    evidence = args.evidence.resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="eco-native-cache-policy-") as temporary:
        project = Path(temporary)
        (project / "src").mkdir()
        (project / "src/NativePolicyGuest.elm").write_text(SOURCE)
        manifest = json.loads((root / "test/eco-system/elm.json").read_text())
        (project / "elm.json").write_text(json.dumps(manifest, indent=4) + "\n")
        cache = project / "backend-must-not-exist"
        output = project / "guest"
        native = {"optLevel": 0, "splitCodegen": 1, "parallelOpt": "none",
                  "cacheEnabled": False, "cacheDirectory": str(cache)}

        def configure():
            (project / "eco-config.json").write_text(json.dumps({"native": native}, indent=4) + "\n")

        def build(label, no_cache=False):
            command = [str(eco), "make", "src/NativePolicyGuest.elm", "--output=" + str(output),
                       "--local-package", "eco/kernel=" + str(root / "eco-kernel-cpp"),
                       "--local-package", "eco/system=" + str(root / "system-kernel-cpp")]
            if no_cache:
                command.append("--no-cache")
            status, transcript = spawn_capture(command, project)
            (evidence / (label + ".log")).write_text(transcript)
            (evidence / (label + ".json")).write_text(json.dumps({"command": command, "status": status}, indent=2))
            if status != 0:
                raise RuntimeError(label + " failed: " + str(evidence / (label + ".log")))
            status, transcript = spawn_capture([str(output)], project)
            (evidence / (label + "-guest.log")).write_text(transcript)
            if status != 0 or "NATIVE_POLICY_OK" not in transcript:
                raise RuntimeError(label + " did not produce the expected runnable guest")

        configure()
        build("initial")
        before = snapshot(project)
        if not before:
            raise RuntimeError("No .ecot artifacts found; frontend isolation was not exercised")
        native.update(optLevel=1, splitCodegen=0, parallelOpt="dev", cacheMaxBytes=8192,
                      splitMinFunctions=128, splitLpt=True, splitKeepLeafCapCopies=False,
                      splitImportLeafMaxOps=64, splitSoloInlineThreshold=100)
        configure()
        build("native-policy-only")
        after = snapshot(project)
        (evidence / "ecot-snapshots.json").write_text(json.dumps({"before": before, "after": after}, indent=2))
        if before != after:
            raise RuntimeError("Native-only policy rewrote frontend .ecot artifacts")
        print("PASS native-only policy preserves .ecot content and mtimes", flush=True)

        mlirs = sorted(project.rglob("eco-*.mlir"))
        if not mlirs:
            raise RuntimeError("No generated MLIR found for sidecar regression")
        poisoned = []
        for path in mlirs:
            path.write_text("THIS IS POISONED MLIR, NOT A MODULE\n")
            path.with_suffix(path.suffix + ".sig").write_text("forged-stale-sidecar\n")
            path.with_suffix(".sig").write_text("0\n")
            poisoned.append(str(path.relative_to(project)))
        build("poisoned-mlir")
        if any(b"THIS IS POISONED" in path.read_bytes() for path in mlirs):
            raise RuntimeError("Poisoned MLIR was retained instead of regenerated")
        (evidence / "poisoned-paths.json").write_text(json.dumps(poisoned, indent=2))
        print("PASS poisoned MLIR and forged sidecars regenerate runnable output", flush=True)
        if cache.exists():
            raise RuntimeError("cacheEnabled=false created the backend cache directory")
        native.update(cacheEnabled=True)
        configure()
        build("no-cache", no_cache=True)
        if cache.exists():
            raise RuntimeError("--no-cache created the configured backend cache directory")
        print("PASS --no-cache overrides enabled backend store", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--eco", type=Path, required=True)
    parser.add_argument("--source-root", type=Path, required=True)
    parser.add_argument("--evidence", type=Path, required=True)
    run(parser.parse_args())
