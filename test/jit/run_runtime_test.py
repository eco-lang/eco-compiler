"""Spawn-only runtime smoke test. Invoke through locked-build.sh with the unified eco path."""
import argparse
import os
from pathlib import Path
import tempfile


def spawn(argv, env):
    # posix_spawn cannot copy an initialized Elm heap, unlike fork-based helpers.
    if os.name == "nt":
        import subprocess
        return subprocess.run(argv, env=env, check=False).returncode
    pid = os.posix_spawn(str(argv[0]), list(map(str, argv)), env)
    return os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("eco", type=Path)
    args = parser.parse_args()
    fixture = Path(__file__).with_name("guest_contract.mlir").resolve()
    with tempfile.TemporaryDirectory(prefix="eco-jit-contract-") as directory:
        status = Path(directory) / "status"
        status.write_bytes(b"")
        argv = [str(args.eco.resolve()), "--jit-exec", str(fixture), "0",
                "--jit-status", str(status), "--", "", "two words", "--jit-exec", "λ"]
        result = spawn(argv, dict(os.environ, ECO_REPORT_LOWERING="1"))
        assert result == 37, f"Runtime exit was {result}, expected 37 rather than Elm return 999"
        assert status.read_bytes() == b"ready\n", "Guest entry was not acknowledged"
        print("PASS: JIT runtime exit and ready channel")

        # Preserve guest status 255 as a guest result, not a reserved compiler-failure code.
        exit255 = Path(directory) / "exit255.mlir"
        exit255.write_text(fixture.read_text().replace("37 : i32", "255 : i32"))
        status.write_bytes(b"")
        argv[2] = str(exit255)
        result = spawn(argv, os.environ.copy())
        assert result == 255, f"Guest status 255 was changed to {result}"
        assert status.read_bytes() == b"ready\n", "Guest status 255 lost ready marker"
        print("PASS: guest status 255 is distinct from compiler failure")

        status.write_bytes(b"")
        argv[2] = str(Path(directory) / "missing.mlir")
        result = spawn(argv, os.environ.copy())
        assert result != 0, "Missing MLIR did not fail"
        assert status.read_bytes() == b"", "Compiler failure was reported as guest entry"
        print("PASS: compilation failure does not create a ready marker")

        # GC runs during the initializer while a heap pointer is live in its stack frame.
        globals_fixture = Path(__file__).with_name("globals_stackmap_gc.mlir").resolve()
        for opt in (0, 2):
            status.write_bytes(b"")
            argv[2] = str(globals_fixture)
            argv[3] = str(opt)
            result = spawn(argv, os.environ.copy())
            assert result == 0, f"Globals/stackmap GC regression at O{opt}: exit {result}"
            assert status.read_bytes() == b"ready\n", f"Globals startup did not complete at O{opt}"
            print(f"PASS: O{opt} live initializer pointer survives GC before main; global root survives GC in main")


if __name__ == "__main__":
    main()
