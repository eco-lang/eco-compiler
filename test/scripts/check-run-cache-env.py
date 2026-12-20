#!/usr/bin/env python3
"""check-run-cache-env.py: keeps the eco-run object cache's environment classes true
(plans/eco-run-jit-13-warm-start-cache.md, Design 4.7, JITC_002).

usage: check-run-cache-env.py <repo-root> <archives-list> [--def <path>] [--sources <root>]

<archives-list> (written by runtime/src/jit/EcoRun.cmake) has lines "<role> <archive>", role
`lowering` (code that makes objects) or `loader` (the engine and the driver around it). The
script reads every NUL-terminated ECO_[A-Z0-9_]+ string in each archive and checks:

  1. in a lowering archive no name is run-only unless listed as audited (ECO_RUN_* never is, M23);
  2. in a lowering archive every name with a diagnostic suffix is of the bypass class;
  3. in a loader archive every name is ECO_RUN_*, ECO_JIT_* or listed in EcoRunCacheEnv.def;
  5. in EcoRunCacheEnv.def no name of another class comes after a run-only prefix it starts
     with (the classifier takes the first match);
  4. in the sources under runtime/src/codegen and runtime/src/jit (but the host-only files), the
     number of uses of a file-reading API per file (READS: streams, open/openat/read/pread, the
     MemoryBuffer readers, fopen/popen, mmap, std::filesystem; #include lines not counted) equals
     READ_SITES, so a new file-valued input is classified.

Prints one line per error, "check-run-cache-env: <archive or file>: <NAME or count>: <rule>",
and exits 1 on any. Standard library only.
"""
import os
import re
import sys

DEF = re.compile(r'ECO_RUN_CACHE_ENV_(RUN_ONLY_PREFIX|RUN_ONLY_AUDITED|RUN_ONLY|BYPASS|FILE|KEYED)'
                 r'\("([A-Z0-9_]+)"')
NAME = re.compile(rb'(?<![A-Za-z0-9_])(ECO_[A-Z0-9_]+)\x00')
DIAG = ("_DUMP", "_STATS", "_CENSUS", "_CENSUS_OPS", "_REPORT", "_DEBUG", "_TRACE",
        "_VALIDATE", "_TIMES")
# File-reading APIs (13 review K12): C++ streams, POSIX open/openat/read/pread, LLVM's MemoryBuffer
# readers (getFile*, getOpenFile*, getFileSlice, getFileOrSTDIN, openFileForRead*), C stdio
# fopen/popen, mmap, and any std::filesystem call.
READS = re.compile(r'\b(?:ifstream|fstream|MemoryBuffer::getFile\w*|getOpenFile\w*|getFileSlice|'
                   r'getFileOrSTDIN|fopen|popen|openFileForRead\w*|mmap|(?:std::)?filesystem::\w+)\b'
                   r'|::open\s*\(|\bopenat\s*\(|::read\s*\(|\bpread\s*\(')
INCLUDE = re.compile(r'^\s*#\s*include\b.*$', re.M)
READ_SITES = {"runtime/src/codegen/EcoBackend.cpp": 1,                 # ECO_CAP_INLINE_LIST (bypass)
              "runtime/src/codegen/EcoNativeDriver.cpp": 2,            # linker output
              "runtime/src/codegen/Passes/EcoEarlyGcFreeCensus.cpp": 1,  # an output
              # Whether a bundled linker or tool exists (EcoNativeDriverStatic's link step), never
              # a lowering input.
              "runtime/src/codegen/EcoBootConfig.cpp": 1,
              # The JVM backend (eco-jvmc, EcoJvmDriverStatic): the runtime jar's path.
              "runtime/src/codegen/jvm/EcoJvmNativeAPI.cpp": 1,
              # The unit log's output files (05, ECO_RUN_UNIT_LOG): written, never read. The third
              # is hot.csv (tiering 05), an output as well.
              "runtime/src/jit/EcoLazyEngine.cpp": 3,
              # Tiering 05: /proc/self/status (is a tracer attached, D16): decides whether the
              # run samples, never what an object holds.
              "runtime/src/jit/EcoTiering.cpp": 1,
              # Tiering 06, test hosts only (ECO_RUN_TIER_TESTING): the list file of
              # ECO_RUN_TIER_TEST_SELECT=list:<file>, which says which units a forced run tiers,
              # never what a cached (tier-0) object holds. Phase 8.5: the append to the log
              # named by ECO_RUN_TIER_TEST_SWAP_LOG, an output (counted since step 10; the
              # check failed on it from phase 8.5 on).
              "runtime/src/jit/EcoTierTesting.h": 2,
              # The counting detector experiment (CGEN_108): the definition of
              # `CounterPage::read`, a relaxed load of a counter word. No file.
              "runtime/src/jit/EcoUnitCounters.cpp": 1,
              # The code slab: an anonymous mapping, no file.
              "runtime/src/jit/CodeSlab.cpp": 1,
              # 06's memory admission (/proc/meminfo and the cgroup's memory files): decides
              # when a speculative job starts, never what an object holds.
              "runtime/src/jit/EcoSpeculation.cpp": 3,
              # 15's tooling: the perf map and the jitdump directory (outputs) and
              # /proc/self/status (is a debugger attached), none a lowering input.
              "runtime/src/jit/JitTooling.cpp": 4,
              # 15's crash reporter: anonymous alternate signal stacks, no file.
              "runtime/src/jit/JitCrashReport.cpp": 2}
# Base names of files compiled into no scanned archive, or whose reads are not lowering inputs.
# Each entry names its target.
HOST_ONLY = {"ecoc.cpp", "eco-boot.cpp", "EcoRunner.cpp", "eco_entry.cpp",   # hosts
             "eco_run_main.cpp", "EcoRunDriver.cpp",                       # 07 (input MLIR)
             "EcoRunCache.cpp", "EcoRunBuildId.cpp",                       # 13 (the cache)
             "EcoRunLaunch.cpp",                                           # 09, in eco
             "LibcallProbe.cpp",                                           # 03's probe
             "EcoNativeLowerCheck.cpp",                                    # 05's dump tool
             "eco_jit_link_bench.cpp",                                     # 11's bench tool
             "JarWriter.cpp", "EcoJvmDriver.cpp"}                          # the JVM backend (eco-jvmc)
# Names a lowering archive holds only because a host file is compiled into it, never read by
# lowering code: name -> the reader.
HOST_NAMES = {"ECO_RUN": "EcoRunLaunch.cpp (09: eco finds eco-run), in EcoNativeDriverStatic"}


def fail(errors, where, what, rule):
    errors.append(f"check-run-cache-env: {where}: {what}: {rule}")


def main(argv):
    args = list(argv[1:])
    opts = {"--def": None, "--sources": None}
    pos = []
    while args:
        a = args.pop(0)
        if a in opts:
            if not args:
                print(f"check-run-cache-env: {a} needs a value", file=sys.stderr)
                return 2
            opts[a] = args.pop(0)
        else:
            pos.append(a)
    if len(pos) != 2:
        print(__doc__.split("\n\n")[1], file=sys.stderr)
        return 2
    root, listfile = pos
    defpath = opts["--def"] or os.path.join(root, "runtime/src/jit/EcoRunCacheEnv.def")
    sources = opts["--sources"] or root
    errors = []

    classes = {}
    prefixes = []
    try:
        with open(defpath) as f:
            for kind, name in DEF.findall(f.read()):
                if kind == "RUN_ONLY_PREFIX":
                    prefixes.append(name)
                else:
                    # Rule 5: the classifier takes the first match, so a name listed after a
                    # run-only prefix it starts with is shadowed by it.
                    shadow = [p for p in prefixes if name.startswith(p)]
                    if shadow and kind != "RUN_ONLY":
                        fail(errors, defpath, name, f"rule 5: listed after the run-only prefix {shadow[0]}")
                    classes[name] = kind
    except OSError as e:
        print(f"check-run-cache-env: {defpath}: {e.strerror}", file=sys.stderr)
        return 1

    def run_only(n):
        if n in classes:
            return classes[n] == "RUN_ONLY"
        return any(n.startswith(p) for p in prefixes)

    try:
        with open(listfile) as f:
            rows = [l.split(None, 1) for l in f if l.strip()]
    except OSError:
        print(f"check-run-cache-env: {listfile}: missing (build eco-run first)", file=sys.stderr)
        return 1
    for row in rows:
        if len(row) != 2 or row[0] not in ("lowering", "loader"):
            fail(errors, listfile, " ".join(row), "malformed line")
            continue
        role, archive = row[0], row[1].strip()
        try:
            with open(archive, "rb") as f:
                data = f.read()
        except OSError:
            fail(errors, archive, "missing", "build eco-run first")
            continue
        names = sorted({m.decode() for m in NAME.findall(data)})
        for n in names:
            if role == "lowering":
                if n in HOST_NAMES:
                    continue
                if n.startswith("ECO_RUN_") or (run_only(n) and classes.get(n) != "RUN_ONLY_AUDITED"):
                    fail(errors, archive, n, "rule 1: a lowering archive names a run-only variable")
                if n.endswith(DIAG) and classes.get(n) != "BYPASS" and classes.get(n) != "RUN_ONLY_AUDITED":
                    fail(errors, archive, n, "rule 2: a diagnostic variable is not of the bypass class")
            else:
                if not (n.startswith("ECO_RUN_") or n.startswith("ECO_JIT_") or n in classes
                        or run_only(n)):
                    fail(errors, archive, n, "rule 3: a loader archive names an unclassified variable")

    for sub in ("runtime/src/codegen", "runtime/src/jit"):
        top = os.path.join(sources, sub)
        for dirpath, _, files in os.walk(top):
            for fn in files:
                if not fn.endswith((".cpp", ".h", ".hpp")) or fn in HOST_ONLY:
                    continue
                path = os.path.join(dirpath, fn)
                rel = os.path.relpath(path, sources).replace(os.sep, "/")
                try:
                    with open(path, errors="replace") as f:
                        count = len(READS.findall(INCLUDE.sub("", f.read())))
                except OSError:
                    continue
                want = READ_SITES.get(rel, 0)
                if count != want:
                    fail(errors, rel, f"{count} file reads, {want} classified",
                         "rule 4: classify the new file read (a keyed input or an output)")
    for e in errors:
        print(e)
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
