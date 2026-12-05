"""Compile and execute eco_entry's actual pre-heap dispatch, through locked-build.sh.

The AOT continuation is replaced by a sentinel so this test needs no heap or LLVM.
The JIT endpoint observes the real argument-view hook and returns a guest status.
"""
import os
from pathlib import Path
import argparse

parser = argparse.ArgumentParser()
parser.add_argument("--source", type=Path)
options = parser.parse_args()
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def spawn(argv):
    if os.name == "nt":
        import subprocess
        return subprocess.run(argv, check=False).returncode
    pid = os.posix_spawn(argv[0], argv, os.environ.copy())
    return os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1])


def main():
    source = (options.source or ROOT / "runtime/src/codegen/eco_entry.cpp").read_text()
    start = source.index("struct MainArgs {")
    end = source.index("    Elm::Allocator::instance().initialize();", start)
    dispatch = source[start:end] + "args->result = 73; return nullptr; }\n"
    preamble = r'''
#include <charconv>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <cassert>
extern "C" int eco_native_has_jit_runner();
extern "C" int eco_native_run_jit_file(const char *, int, const char *);
'''
    checks = r'''
static bool capable = true;
static int calls = 0;
static int expectedOpt = 0;
static std::string expectedStatus;
static std::vector<std::string> expectedArgs;
extern "C" int eco_native_has_jit_runner() { return capable; }
extern "C" int eco_native_run_jit_file(const char *path, int opt, const char *status) {
    ++calls;
    assert(std::string(path) == "guest.mlir");
    assert(opt == expectedOpt);
    assert(std::string(status ? status : "") == expectedStatus);
    char **argv = nullptr;
    int argc = eco_runtime_get_guest_args(&argv);
    assert(argc == static_cast<int>(expectedArgs.size()));
    for (int i = 0; i < argc; ++i) assert(argv[i] == expectedArgs[i]);
    assert(argv[argc] == nullptr);
    return 37;
}
static void check(std::vector<std::string> args, int expected, int expectedCalls) {
    std::vector<char *> argv;
    for (auto &arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);
    MainArgs input{static_cast<int>(args.size()), argv.data(), 0};
    eco_main_thread(&input);
    assert(input.result == expected);
    assert(calls == expectedCalls);
    char **view = nullptr;
    assert(eco_runtime_get_guest_args(&view) == -1);
}
int main() {
    capable = false;
    check({"aot", "--jit-exec"}, 73, 0);
    check({"aot", "--jit-exec", "guest.mlir", "garbage"}, 73, 0);
    capable = true;
    check({"eco", "--jit-exec"}, -1, 0);
    check({"eco", "--jit-exec", "guest.mlir", "garbage"}, -1, 0);
    check({"eco", "--jit-exec", "guest.mlir", "4"}, -1, 0);
    check({"eco", "--jit-exec", "guest.mlir", "-1"}, -1, 0);
    check({"eco", "--jit-exec", "guest.mlir", "0", "--jit-status"}, -1, 0);
    check({"eco", "--jit-exec", "guest.mlir", "0", "not-separator"}, -1, 0);
    expectedArgs = {"guest.mlir"};
    check({"eco", "--jit-exec", "guest.mlir", "0", "--"}, 37, 1);
    expectedOpt = 3;
    expectedStatus = "private-status";
    expectedArgs = {"guest.mlir", "", "two words", "--jit-exec", "λ", "--"};
    check({"eco", "--jit-exec", "guest.mlir", "3", "--jit-status", "private-status",
           "--", "", "two words", "--jit-exec", "λ", "--"}, 37, 2);
    std::puts("PASS: actual C++ dispatch, AOT isolation, argument fidelity, nonzero exit, status path");
}
'''
    with tempfile.TemporaryDirectory(prefix="eco-jit-dispatch-") as directory:
        cpp = Path(directory) / "dispatch.cpp"
        binary = Path(directory) / "dispatch"
        cpp.write_text(preamble + dispatch + checks)
        compiler = os.environ.get("CXX", "/usr/sbin/clang++")
        for defines in ([], ["-D_WIN32"]):
            assert spawn([compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", *defines,
                          str(cpp), "-o", str(binary)]) == 0
            assert spawn([str(binary)]) == 0


if __name__ == "__main__":
    main()
