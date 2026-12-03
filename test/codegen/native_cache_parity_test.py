#!/usr/bin/env python3
"""Compare real cache-off, enabled-cold and enabled-warm native executables."""

import argparse
import filecmp
import hashlib
import json
import os
from pathlib import Path
import shutil
import tempfile
import time


# These diagnostics deliberately bypass the cache. Remove them only from child
# environments so an inherited profiling session cannot invalidate this gate.
CACHE_BYPASS_VARIABLES = (
    "ECO_CALL_CENSUS", "ECO_PAP_HISTO", "ECO_GCFREE_PLAN_STATS",
    "ECO_OPT_PASS_TIMES", "ECO_CAP_INLINE_DEBUG", "ECO_MLIR_SPLIT_OWNERS",
    "ECO_REACH_VALIDATE", "ECO_CAPHOIST_VALIDATE", "ECO_SYMREF_VALIDATE",
    "ECO_GCFREE_LEAF_DUMP", "ECO_GCFREE_ALL_DUMP", "ECO_ALLOC_HOIST_DUMP",
    "ECO_DUMP_LOWERED_MLIR",
)


def spawn_capture(command, log, environment):
    """Use POSIX spawn directly, never a fork-based subprocess helper."""
    started = time.monotonic()
    with log.open("wb") as capture, open(os.devnull, "rb") as source:
        actions = [(os.POSIX_SPAWN_DUP2, capture.fileno(), 1),
                   (os.POSIX_SPAWN_DUP2, capture.fileno(), 2),
                   (os.POSIX_SPAWN_DUP2, source.fileno(), 0)]
        pid = os.posix_spawn(command[0], command, environment, file_actions=actions)
        _, status = os.waitpid(pid, 0)
    return os.waitstatus_to_exitcode(status), time.monotonic() - started


def fingerprint(path):
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return {"sha256": digest.hexdigest(), "bytes": path.stat().st_size}


def run_case(boot, source, directory, opt_level):
    directory.mkdir(parents=True, exist_ok=False)
    output = directory / "native-output"
    summary = {"input": str(source), "runs": [], "passed": False}
    summary_path = directory / "results.json"
    environment = os.environ.copy()
    summary["removed_child_diagnostics"] = [name for name in CACHE_BYPASS_VARIABLES
                                             if name in environment]
    for name in CACHE_BYPASS_VARIABLES:
        environment.pop(name, None)
    # The compatibility environment switch can disable typed cache settings.
    # Override it for these children only; the CLI still disables the first run.
    environment["ECO_OBJ_CACHE"] = "1"
    try:
        with tempfile.TemporaryDirectory(prefix="isolated-store-", dir=directory) as temporary:
            cache = Path(temporary) / "objects"
            baseline = None
            for phase, enabled in (("off", False), ("cold", True), ("warm", True)):
                output.unlink(missing_ok=True)
                report = directory / (phase + "-cache.tsv")
                child_environment = environment.copy()
                child_environment["ECO_REPORT_OBJ_CACHE"] = str(report)
                command = [str(boot), str(source), "-o", str(output), "-O", str(opt_level),
                           "--object-cache=" + str(enabled).lower(),
                           "--object-cache-directory=" + str(cache)]
                status, elapsed = spawn_capture(command, directory / (phase + ".log"),
                                                 child_environment)
                row = {"phase": phase, "command": command, "status": status,
                       "wall_s": elapsed}
                summary["runs"].append(row)
                if status != 0 or not output.is_file():
                    raise RuntimeError(phase + " failed to produce a native executable")
                row.update(fingerprint(output))
                snapshot = directory / (phase + ".executable")
                shutil.copyfile(output, snapshot)
                diagnostics = report.read_text() if report.exists() else ""
                row["manifest_hit"] = any(line.startswith("manifest\thit\t")
                                          for line in diagnostics.splitlines())
                row["cache_report_available"] = bool(diagnostics)
                if phase == "off":
                    baseline = snapshot
                    if cache.exists():
                        raise RuntimeError("Cache-off created the isolated backend store")
                else:
                    if not cache.exists() or not any(path.is_file() for path in cache.rglob("*")):
                        raise RuntimeError(phase + " did not populate the isolated backend store")
                    row["byte_equal_to_off"] = filecmp.cmp(baseline, snapshot, shallow=False)
                    if not row["byte_equal_to_off"]:
                        raise RuntimeError(phase + " executable differs byte-for-byte from cache-off")
                if phase == "cold" and row["manifest_hit"]:
                    raise RuntimeError("Empty isolated store unexpectedly reported a cold manifest hit")
                if phase == "warm" and not row["manifest_hit"]:
                    raise RuntimeError("Warm run lacks a manifest-hit diagnostic; parity was not a cache-hit test")
                summary_path.write_text(json.dumps(summary, indent=2) + "\n")
                print("PASS " + source.name + " " + phase + ": " + row["sha256"], flush=True)
            summary["passed"] = True
    except Exception as error:
        summary["error"] = str(error)
        raise
    finally:
        summary_path.write_text(json.dumps(summary, indent=2) + "\n")


def main(args):
    if os.name != "posix" or not hasattr(os, "posix_spawn"):
        raise SystemExit("This native cache parity gate requires POSIX posix_spawn")
    build = args.build_dir.resolve()
    root = Path(__file__).resolve().parents[2]
    boot = (args.boot or build / "runtime/src/codegen/eco-boot-native").resolve(strict=True)
    inputs = args.input or [build / "compiler/build-kernel/bin/eco-compiler-boot.mlir",
                            root / "test/codegen/order_from_sign.mlir"]
    inputs = [source.resolve(strict=True) for source in inputs]
    evidence = (args.evidence or build / "test/native-cache-parity").resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    # A fresh evidence run keeps previous acceptance logs and binaries intact.
    run_directory = Path(tempfile.mkdtemp(prefix="run-", dir=evidence))
    failures = []
    for index, source in enumerate(inputs):
        directory = run_directory / (str(index) + "-" + source.stem)
        try:
            run_case(boot, source, directory, args.opt_level)
        except Exception as error:
            failures.append(str(source) + ": " + str(error) + "; evidence: " + str(directory))
            print("FAIL " + failures[-1], flush=True)
    print("Evidence: " + str(run_directory), flush=True)
    if failures:
        raise SystemExit("\n".join(failures))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    parser.add_argument("--boot", type=Path)
    parser.add_argument("--input", type=Path, action="append",
                        help="Repeat to override the default bootstrap and small MLIR inputs")
    parser.add_argument("--evidence", type=Path)
    parser.add_argument("--opt-level", type=int, choices=range(4), default=2)
    main(parser.parse_args())
