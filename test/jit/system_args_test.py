"""Exercise the actual argument consumer without an Elm heap."""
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
    source = (ROOT / "system-kernel-cpp/src/eco-system/System/System.cpp").read_text()
    begin = source.index("std::vector<std::string> processArgs() {")
    end = source.index("\n// Returns the process's environment block", begin)
    body = source[begin:end]
    preamble = r'''
#include <cassert>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
static bool guest = false;
extern "C" int eco_runtime_get_guest_args(char ***argv) {
    static char a[] = "guest.mlir", b[] = "", c[] = "two words", d[] = "--jit-exec", e[] = "λ";
    static char *values[] = {a, b, c, d, e, nullptr};
    if (!guest) return -1;
    *argv = values;
    return 5;
}
'''
    checks = r'''
int main() {
    auto native = processArgs();
    assert(!native.empty());
    guest = true;
    assert((processArgs() == std::vector<std::string>{"guest.mlir", "", "two words", "--jit-exec", "λ"}));
    guest = false;
    assert(processArgs() == native);
}
'''
    with tempfile.TemporaryDirectory(prefix="eco-system-args-") as directory:
        path = Path(directory)
        cpp, binary = path / "args.cpp", path / "args"
        cpp.write_text(preamble + body + checks)
        assert spawn([os.environ.get("CXX", "/usr/bin/clang++"), "-std=c++20", str(cpp), "-o", str(binary)]) == 0
        assert spawn([str(binary)]) == 0
    print("PASS: guest argument consumer and native OS fallback")

if __name__ == "__main__":
    main()
