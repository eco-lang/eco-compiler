#!/usr/bin/env python3
"""Check the declared arities of kernels (MONO_037, plans/kernel-call-declared-arity.md).

A kernel's declared arity is the number of arrows on the outer spine of the type its alias
declares (`log : String -> a -> a; log = Elm.Kernel.Debug.log` gives 2). The compiler reads it
from the alias definitions (`LssInfer.kernelAliasArities`) and, for the three `Debug` kernels,
from `Compiler.IR.Kernel.Abi.debugArity`. This script fails when

  - two aliases of one kernel declare different arities, in the repository's eco packages
    (eco-kernel, system-kernel, experimental-kernel, eco-test/package) or in any package of the eco
    package cache (~/.eco/*/packages), or
  - `debugArity` disagrees with elm/core's `Debug.elm`, when elm/core is in the cache.

Aliased types are not expanded, so an alias whose type names a function type alias is counted
by its written arrows; no shipped kernel alias does that.

Usage: check-kernel-alias-arity.py [repo-root] [-v]   (-v lists every kernel's arity)
Exits 1 on a disagreement, 0 otherwise.
"""
import glob, os, re, sys

root = sys.argv[1] if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else os.path.join(os.path.dirname(__file__), "..", "..")
verbose = "-v" in sys.argv

ALIAS = re.compile(
    r"^([a-z][A-Za-z0-9_]*)[ \t]*:[ \t]*((?:.|\n[ \t]+)+?)\n\1[ \t]*=[ \t]*\n?[ \t]*((?:Elm|Eco)\.Kernel\.[A-Za-z0-9]+\.[A-Za-z0-9_]+)[ \t]*$",
    re.M,
)


def spine(tipe):
    depth, arrows = 0, 0
    for i, c in enumerate(tipe):
        if c in "({":
            depth += 1
        elif c in ")}":
            depth -= 1
        elif tipe.startswith("->", i) and depth == 0:
            arrows += 1
    return arrows


def sources():
    for d in ["eco-kernel/src", "system-kernel/src", "experimental-kernel/src", "eco-test/package/src"]:
        yield from glob.glob(os.path.join(root, d, "**", "*.elm"), recursive=True)
    yield from glob.glob(os.path.expanduser("~/.eco/*/packages/*/*/*/src/**/*.elm"), recursive=True)


arities = {}
for path in sources():
    with open(path, encoding="utf-8") as f:
        text = f.read()
    for m in ALIAS.finditer(text):
        arities.setdefault(m.group(3), {}).setdefault(spine(m.group(2)), []).append(f"{path}: {m.group(1)}")

failures = []
for kernel, by_arity in sorted(arities.items()):
    if verbose:
        print(kernel, sorted(by_arity))
    if len(by_arity) > 1:
        failures.append(f"{kernel}: aliases declare different arities: {by_arity}")

abi = os.path.join(root, "compiler/src/Compiler/IR/Kernel/Abi.elm")
with open(abi, encoding="utf-8") as f:
    abi_text = f.read()
fn = abi_text[abi_text.index("debugArity name ="):]
fn = fn[: fn.index("\n\n\n")]
debug_table = {name: int(n) for name, n in re.findall(r'"(\w+)" ->\s*Just (\d+)', fn)}
if sorted(debug_table) != ["log", "toString", "todo"]:
    failures.append(f"Abi.debugArity: expected log, toString and todo, found {sorted(debug_table)}")
core_debug = [k for k in arities if k.startswith("Elm.Kernel.Debug.")]
for kernel in core_debug:
    name = kernel.rsplit(".", 1)[1]
    declared = sorted(arities[kernel])
    if name in debug_table and declared != [debug_table[name]]:
        failures.append(f"Abi.debugArity {name} = {debug_table[name]}, but elm/core declares {declared}")
if not core_debug:
    print("check-kernel-alias-arity: elm/core is not in the package cache; Debug arities not compared")

for line in failures:
    print("check-kernel-alias-arity: " + line)
print(f"check-kernel-alias-arity: {len(arities)} aliased kernels, {len(failures)} disagreement(s)")
sys.exit(1 if failures else 0)
