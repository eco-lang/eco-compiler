#!/usr/bin/env python3
"""List the single-constructor types declared in Elm modules that import a kernel module.

Such a type is either a kernel-opaque type (a dummy constructor whose runtime values the kernel
produces, e.g. `type Bytes = Bytes`, `type JsArray a = JsArray a`) or a wrapper the kernel may
build (e.g. `Time.Posix`). Compiler.IR.Kernel.Visibility must list every one of them in
`opaque` or `byName`, or in `checkedSafe` with a reason; this script fails when one is missing.

A dummy declaration (one constructor without arguments, `type Decoder a = Decoder`) describes nothing of
its values, so a reader going by the type table must not take one apart (plans/dynamic.md): it must also
be in `Visibility.opaqueTypes`, or be one of the types the type table recognises as builtins
(`TypeTable.builtinTag`: Json.Encode.Value, Bytes and Dynamic's own types).

Usage: check-kernel-opaque.py [--list] [PACKAGE_ROOT...]

It always reads eco's own packages, from the repository, and each PACKAGE_ROOT: a package cache, `<eco home>/<version>/packages`,
which has those of elm and elm-explorations. Every build runs it without one (CMake target kernel-visibility-check), and the
target `full` with the cache its tests used.
"""
import os, re, sys, glob

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VIS = os.path.join(ROOT, "compiler/src/Compiler/IR/Kernel/Visibility.elm")

# Eco's own packages that may have kernels, by their folder in the repository.
OWN = {"eco-kernel": "eco/kernel", "system-kernel": "eco/system", "experimental-kernel": "eco/experimental", "eco-test/package": "eco/test"}

def package_of(path):
    for folder, package in OWN.items():
        if path.startswith(os.path.join(ROOT, folder, "src", "")):
            return package
    m = re.search(r"/packages/([^/]+)/([^/]+)/[^/]+/src/", path)
    return f"{m.group(1)}/{m.group(2)}" if m else None

def scan(roots):
    found = set()
    for root in roots:
        for path in glob.glob(os.path.join(root, "**/*.elm"), recursive=True):
            pkg = package_of(path)
            if pkg is None:
                continue
            try:
                src = open(path, encoding="utf-8").read()
            except OSError:
                continue
            # A comment can have a line that starts with `type`.
            src = re.sub(r"\{-.*?-\}", "", src, flags=re.S)
            if not re.search(r"^import\s+(Elm|Eco)\.Kernel\.", src, re.M):
                continue
            mod = re.search(r"^(?:port\s+|effect\s+)?module\s+([\w.]+)", src, re.M)
            if not mod:
                continue
            # `type Name vars = Ctor args` with exactly one constructor (no `|` before the next
            # top-level declaration).
            for m in re.finditer(r"^type\s+(?!alias)(\w+)([^=]*)=(.*?)(?=^\S)", src, re.M | re.S):
                body = re.sub(r"--.*", "", m.group(3))
                body = re.sub(r"\{-.*?-\}", "", body, flags=re.S)
                if "|" in body:
                    continue
                found.add((f"{pkg}:{mod.group(1)}", m.group(1)))
                if re.fullmatch(r"\s*\w+\s*", body):
                    DUMMIES.add((f"{pkg}:{mod.group(1)}", m.group(1)))
    return found

# Single-constructor types whose one constructor has no arguments, filled by `scan`.
DUMMIES = set()

# Dummy types the type table recognises by name instead (TypeTable.builtinTag).
BUILTIN_DUMMIES = {
    ("elm/json:Json.Encode", "Value"),
    ("elm/bytes:Bytes", "Bytes"),
    ("eco/experimental:Dynamic.Internal", "Dynamic"),
    # Primitives: never a custom type in the type table.
    ("elm/core:Basics", "Int"),
    ("elm/core:Basics", "Float"),
    ("elm/core:Char", "Char"),
    ("elm/core:String", "String"),
    # Phantom access tags of FileSystem.Handle: no value of them exists.
    ("eco/system:FileSystem.Handle", "ReadAccess"),
    ("eco/system:FileSystem.Handle", "WriteAccess"),
}

def opaque_listed():
    src = open(VIS, encoding="utf-8").read()
    out = set()
    for name in ("opaqueTypes", "functionBearingTypes"):
        m = re.search(r"^" + name + r" =\n(.*?)(?=^\S)", src, re.M | re.S)
        if m:
            out |= set(re.findall(r'\(\s*"([^"]+)"\s*,\s*"([^"]+)"\s*\)', m.group(1)))
    return out

def listed():
    src = open(VIS, encoding="utf-8").read()
    return set(re.findall(r'\(\s*"([^"]+)"\s*,\s*"([^"]+)"\s*\)', src))

def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    for root in args:
        if not os.path.isdir(os.path.join(root, "elm", "core")):
            sys.exit(f"check-kernel-opaque: {root} has no elm/core, so it is not a package cache in use")
    found = scan([os.path.join(ROOT, folder, "src") for folder in OWN] + args)
    if len(found) < 10:
        sys.exit("check-kernel-opaque: too few types were found; the script no longer fits the packages")
    if "--list" in sys.argv:
        for home, name in sorted(found):
            print(f'( "{home}", "{name}" )')
        return 0
    missing = sorted(found - listed())
    for home, name in missing:
        print(f"missing from Visibility.elm: ( \"{home}\", \"{name}\" )")
    not_opaque = sorted(DUMMIES - opaque_listed() - BUILTIN_DUMMIES)
    for home, name in not_opaque:
        print(f"dummy declaration missing from Visibility.opaqueTypes: ( \"{home}\", \"{name}\" )")
    return 1 if (missing or not_opaque) else 0

if __name__ == "__main__":
    sys.exit(main())
