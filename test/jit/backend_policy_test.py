"""Execute the shared partition policy with independent per-job thresholds."""
import os
from pathlib import Path
import tempfile

ROOT = Path(__file__).resolve().parents[2]

def spawn(argv):
    if os.name == "nt":
        import subprocess
        return subprocess.run(argv, check=False).returncode
    pid = os.posix_spawn(argv[0], argv, os.environ.copy())
    return os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1])

def main():
    source = (ROOT / "runtime/src/codegen/EcoBackend.cpp").read_text()
    begin = source.index("unsigned choosePartitionCountForCount(")
    end = source.index("\nnamespace {", begin)
    chooser = source[begin:end]
    checks = r"""
int main() {
    assert(choosePartitionCountForCount(30, 3, true, 256) == 1);
    assert(choosePartitionCountForCount(30, 3, true, 1) == 3);
    assert(choosePartitionCountForCount(30, 3, true, 256) == 1);
    assert(choosePartitionCountForCount(30, 1000000, true, 1) == 30);
    assert(choosePartitionCountForCount(30, 3, false, 1) == 1);
    assert(choosePartitionCountForCount(30, 1, true, 1) == 1);
    auto first = choosePartitionCountForCount(4096, 0, true, 256);
    assert(first == choosePartitionCountForCount(4097, 0, true, 256));
    assert(first >= 1);
}
"""
    compiler = os.environ.get("CXX", "/usr/bin/clang++")
    with tempfile.TemporaryDirectory(prefix="eco-backend-policy-") as directory:
        path = Path(directory)
        cpp = path / "policy.cpp"
        binary = path / "policy"
        cpp.write_text("#include <algorithm>\n#include <thread>\n#include <cassert>\n" + chooser + checks)
        assert spawn([compiler, "-std=c++20", str(cpp), "-o", str(binary)]) == 0
        assert spawn([str(binary)]) == 0
    print("PASS: per-job split thresholds, explicit counts and stable auto buckets")

if __name__ == "__main__":
    main()
