#!/usr/bin/env python3
"""Kernel families of the eco-run gate (plans/eco-run-jit-10-parity-gate.md, Design 10).

usage: eco-run-kernel-families.py quick-write|quick-check <repo> <build>
       eco-run-kernel-families.py census <repo> <build> <results.tsv>

A family is a kernel archive lib*.a under <build>/{elm-kernel,eco-kernel,system-kernel,
experimental-kernel,elm-explorations-kernel,eco-test/kernel}. Its entry symbols are its defined global text symbols whose names start with
Elm_Kernel_ or Eco_Kernel_ (the names compiled Elm code calls). A test references a family when one
of the entry symbols occurs, as a whole name, in the test's JIT-suite .mlir (bytecode or text: the
names are plain strings in both). A family is emittable when an eligible corpus test references it,
internal otherwise; every internal family has a line in eco-run-kernel-families-allow.txt.

  quick-write  writes test/eco-run-quick.txt, the quick leg's list (rules 1-6 of Design 10)
  quick-check  fails when a listed test is not eligible or has no current .mlir, or when an
               emittable family is referenced by no listed test; skipped when TEST_FILTER is set
  census       every emittable family is referenced by a test the results file marks PASS (or
               XFAIL) under eco-run; every internal family is allowlisted; no allowlisted family
               is emittable
"""

import os
import re
import shutil
import subprocess
import sys

# test/aot_e2e_main.cpp, aot_test_packages(): same order.
PACKAGES = [
    "elm", "elm-bytes", "eco-kernel", "eco-system", "elm-core", "elm-html", "elm-http",
    "elm-json", "elm-parser", "elm-random", "elm-regex", "elm-time", "elm-url", "elm-conformance", "eco-divergence",
    "eco-mlir", "eco-elm", "eco-elm-bytes", "eco-elm-core", "eco-elm-json", "eco-elm-regex",
    "eco-elm-conformance", "elm-explorations", "eco-elm-explorations",
]
KERNEL_DIRS = ["elm-kernel", "eco-kernel", "system-kernel", "experimental-kernel",
               "elm-explorations-kernel", os.path.join("eco-test", "kernel")]
# The three slowest programs of the corpus (6-18 s each), left to Gate B2.
SLOW = {
    "eco-elm/RootStackAppendLargeTest",
    "eco-elm-json/RootStackJsonLargeKeyValueTest",
    "eco-elm-json/RootStackJsonLargeListTest",
}
# Rule 1: the GC-metadata, unwinding, argv and exit-status programs.
NAMED = [
    "eco-mlir/DecodeFailureInCombinatorTest", "eco-elm/InlineAllocConsTest",
    "eco-elm/HofCaseLoopGCTest", "eco-elm/HofForwardGCPressureTest",
    "eco-mlir/BytesFusedEncodeCursorSurvivesGCTest", "eco-system/LargeBytesChurnTest",
    "eco-system/LargeBytesHoldChurnTest", "eco-system/SystemEnvironmentWorkerTest",
    "eco-system/ArgsTest", "eco-system/ExitCode125Test",
    "eco-divergence/DeepRecursion64MiBStackTest",
]
# Rule 5: one eco-system program per IO area.
IO_WORDS = ["HttpServer", "WebSocket", "Socket", "Tls", "Process", "File", "Stream",
            "Terminal", "Http"]
QUICK_FILE = os.path.join("test", "eco-run-quick.txt")
ALLOW_FILE = os.path.join("test", "scripts", "eco-run-kernel-families-allow.txt")
SYMBOL = re.compile(rb"(?:Elm|Eco)_Kernel_[A-Za-z0-9_]+")


def nm_tool():
    llvm = "/opt/llvm-mlir/bin/llvm-nm"
    return llvm if os.path.exists(llvm) else (shutil.which("nm") or "nm")


def families(build):
    """{archive name: set of entry symbols (bytes)}."""
    nm = nm_tool()
    out = {}
    for d in KERNEL_DIRS:
        root = os.path.join(build, d)
        for dirpath, _, files in os.walk(root):
            for f in sorted(files):
                if not (f.startswith("lib") and f.endswith(".a")):
                    continue
                text = subprocess.run([nm, "-g", "--defined-only", os.path.join(dirpath, f)],
                                      capture_output=True, check=True).stdout
                syms = set()
                for line in text.splitlines():
                    parts = line.split()
                    if len(parts) == 3 and parts[1] == b"T" and SYMBOL.fullmatch(parts[2]):
                        syms.add(parts[2])
                out[f] = syms
    return out


def directive_lines(src, marker):
    """The rest of every line that starts with `marker`."""
    return [line[len(marker):].strip() for line in src.splitlines() if line.startswith(marker)]


def declares_port(src, port):
    decl = "port " + port + " "
    return any(line.startswith(decl) for line in src.splitlines())


def is_port_host(src):
    """test/aot_e2e_main.cpp needs_port_host: the same declarations."""
    echo = ((declares_port(src, "echoOut") and declares_port(src, "echoIn"))
            or (declares_port(src, "emitOut") and declares_port(src, "emitIn"))
            or (declares_port(src, "directOut") and declares_port(src, "directIn"))
            or declares_port(src, "sealNamed") or declares_port(src, "sealNamedStale")
            or declares_port(src, "lendOut"))
    return echo or "Program StressFlags " in src


def has_top_level_main(src):
    return any(line.startswith("main") and len(line) > 4 and line[4] in " \t:="
               for line in src.splitlines())


def mlir_path(build, pkg, stem):
    return os.path.join(build, "test", pkg, "eco-stuff", "mlir", stem + ".mlir")


def corpus(repo):
    """Every test the AOT runner discovers: {name: (pkg, elm path, source)}."""
    out = {}
    for pkg in PACKAGES:
        src_dir = os.path.join(repo, "test", pkg, "src")
        if not os.path.isdir(src_dir):
            continue
        for f in sorted(os.listdir(src_dir)):
            if not f.endswith("Test.elm"):
                continue
            path = os.path.join(src_dir, f)
            with open(path, encoding="utf-8", errors="replace") as h:
                src = h.read()
            if has_top_level_main(src):
                out[pkg + "/" + f[:-4]] = (pkg, path, src)
    return out


def ineligible_reason(build, name, pkg, path, src):
    """Why a discovered test cannot be in the quick list, or None."""
    for marker in ("-- SKIP-AOT:", "-- JS-ONLY:", "-- COMPILE-ERROR:", "-- LINUX-ONLY:"):
        if directive_lines(src, marker):
            return marker[3:-1]
    if is_port_host(src):
        return "port host"
    if name in SLOW:
        return "one of the three slowest programs"
    m = mlir_path(build, pkg, os.path.basename(path)[:-4])
    if not os.path.exists(m):
        return "no JIT-suite .mlir (run build/test/test first)"
    if os.path.getmtime(path) > os.path.getmtime(m):
        return "JIT-suite .mlir older than the source (run build/test/test first)"
    return None


def eligible(repo, build):
    """{name: (elm path, source, set of kernel names the .mlir references)}."""
    out = {}
    for name, (pkg, path, src) in corpus(repo).items():
        if ineligible_reason(build, name, pkg, path, src) is None:
            with open(mlir_path(build, pkg, os.path.basename(path)[:-4]), "rb") as h:
                refs = set(SYMBOL.findall(h.read()))
            out[name] = (path, src, refs)
    return out


def referenced_families(fams, refs):
    return {f for f, syms in fams.items() if syms & refs}


def emittable(fams, elig):
    out = set()
    for _, _, refs in elig.values():
        out |= referenced_families(fams, refs)
    return out


def read_allow(repo):
    allow = {}
    with open(os.path.join(repo, ALLOW_FILE)) as h:
        for line in h:
            line = line.split("#", 1)[0].strip()
            if line:
                archive, _, reason = line.partition(" ")
                allow[archive] = reason.strip()
    return allow


def choose(fams, elig):
    chosen = []

    def take(name):
        if name in elig and name not in chosen:
            chosen.append(name)

    size = {n: os.path.getsize(p) for n, (p, _, _) in elig.items()}
    for n in NAMED:                                           # rule 1
        take(n)
    for n in sorted(elig):                                    # rule 2
        if os.path.basename(n).startswith("RootStack"):
            take(n)
    for n in sorted(elig):                                    # rule 3
        src = elig[n][1]
        exits = [e for e in directive_lines(src, "-- EXIT:") if e not in ("", "0")]
        if exits or any(directive_lines(src, m) for m in (
                "-- STDIN:", "-- STDIN-DELAY-MS:", "-- UNSETENV:", "-- RLIMIT-FSIZE:", "-- ENV:")):
            take(n)
    covered = set()
    for n in chosen:
        covered |= referenced_families(fams, elig[n][2])
    for fam in sorted(emittable(fams, elig) - covered):      # rule 4
        users = sorted((size[n], n) for n in elig if fams[fam] & elig[n][2])
        take(users[0][1])
    for word in IO_WORDS:                                     # rule 5
        cands = sorted((size[n], n) for n in elig
                       if n.startswith("eco-system/") and word in n and n not in chosen)
        if cands:
            take(cands[0][1])
    for pkg in PACKAGES:                                      # rule 6
        cands = sorted(((-size[n], n) for n in elig
                        if n.split("/", 1)[0] == pkg and n not in chosen))
        for _, n in cands[:3]:
            take(n)
    return chosen


def quick_write(repo, build):
    fams = build_families(build)
    elig = eligible(repo, build)
    missing = [n for n in NAMED if n not in elig]
    if missing:
        print("quick-write: named tests not eligible (no current JIT-suite .mlir?): " + " ".join(missing))
        return 1
    chosen = choose(fams, elig)
    with open(os.path.join(repo, QUICK_FILE), "w") as h:
        h.write("# The quick leg of the eco-run gate (run-jit-run-e2e-quick, in `full`).\n"
                "# Generated by test/scripts/eco-run-kernel-families.py quick-write; do not edit by hand.\n"
                "# plans/eco-run-jit-10-parity-gate.md, Design 10.\n")
        for n in sorted(chosen):
            h.write(n + "\n")
    internal = sorted(set(fams) - emittable(fams, elig))
    print("quick-write: %d eligible, %d chosen, %d families (%d internal)"
          % (len(elig), len(chosen), len(fams), len(internal)))
    for f in internal:
        print("  internal: %s (%d entry symbols)" % (f, len(fams[f])))
    return 0


def read_quick(repo):
    with open(os.path.join(repo, QUICK_FILE)) as h:
        return [l.split("#", 1)[0].strip() for l in h if l.split("#", 1)[0].strip()]


def quick_check(repo, build):
    if os.environ.get("TEST_FILTER"):
        print("quick-check: skipped (TEST_FILTER is set: the JIT suite compiled only a subset)")
        return 0
    fams = build_families(build)
    allc = corpus(repo)
    elig = eligible(repo, build)
    problems = []
    listed = read_quick(repo)
    for n in listed:
        if n not in allc:
            problems.append("%s: listed but not a corpus test" % n)
        elif n not in elig:
            pkg, path, src = allc[n]
            problems.append("%s: not eligible (%s)" % (n, ineligible_reason(build, n, pkg, path, src)))
    covered = set()
    for n in listed:
        if n in elig:
            covered |= referenced_families(fams, elig[n][2])
    for fam in sorted(emittable(fams, elig) - covered):
        problems.append("%s: an emittable family no listed test references "
                        "(run quick-write)" % fam)
    for p in problems:
        print("quick-check: " + p)
    print("quick-check: %d listed, %d families, %s"
          % (len(listed), len(fams), "ok" if not problems else "%d problems" % len(problems)))
    return 1 if problems else 0


def census(repo, build, results):
    fams = build_families(build)
    elig = eligible(repo, build)
    emit = emittable(fams, elig)
    allow = read_allow(repo)
    passed = set()
    with open(results) as h:
        for line in h:
            cols = line.rstrip("\n").split("\t")
            # <name> <verdict> <native> <eco-run> <reason>: eco-run ran it (its status is not "-").
            if len(cols) >= 4 and cols[1] in ("PASS", "XFAIL") and cols[3] != "-":
                passed.add(cols[0])
    failures = 0
    print("census of %d kernel families against %s" % (len(fams), results))
    for fam in sorted(fams):
        users = [n for n in elig if fams[fam] & elig[n][2]]
        ok_users = [n for n in users if n in passed]
        if fam in emit:
            status = "ok" if ok_users else "FAIL: no test that references it passed under eco-run"
            if fam in allow:
                status = "FAIL: allowlisted but emittable (stale line in %s)" % ALLOW_FILE
        else:
            status = ("internal: " + allow[fam]) if fam in allow else \
                "FAIL: internal and not in %s" % ALLOW_FILE
        if status.startswith("FAIL"):
            failures += 1
        print("  %-40s %4d tests, %4d passed under eco-run  %s" % (fam, len(users), len(ok_users), status))
    for fam in sorted(set(allow) - set(fams)):
        failures += 1
        print("  %-40s FAIL: allowlisted but not built" % fam)
    print("census: %s" % ("ok" if failures == 0 else "%d failures" % failures))
    return 1 if failures else 0


_FAMILIES = {}


def build_families(build):
    if build not in _FAMILIES:
        _FAMILIES[build] = families(build)
    return _FAMILIES[build]


def main(argv):
    if len(argv) == 4 and argv[1] == "quick-write":
        return quick_write(argv[2], argv[3])
    if len(argv) == 4 and argv[1] == "quick-check":
        return quick_check(argv[2], argv[3])
    if len(argv) == 5 and argv[1] == "census":
        return census(argv[2], argv[3], argv[4])
    sys.stderr.write(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
