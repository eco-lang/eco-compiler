#!/usr/bin/env python3
"""Fails if a kernel function or an effect manager has no entry in Compiler.IR.Kernel.Visibility, or one that cannot be right.

The compiler stores a custom type in a short form unless C++ reads or builds it, and it knows that only from these tables.
A forgotten entry can give wrong data in a program. What this script cannot see is whether an entry is true: it does not read
what the C++ does with a value.

Only packages by elm, elm-explorations and eco can have kernels and managers (Compiler.Elm.Package.isKernel). Eco's own are
read from the repository. The others are not in it, so compiler/kernel-inventory.csv lists what they contain.

  check-kernel-visibility.py ROOT                    the tables against the repository and the inventory
  check-kernel-visibility.py ROOT --packages DIR     also the inventory against a package cache, <eco home>/<version>/packages
  check-kernel-visibility.py ROOT --update DIR       first writes what a package cache has into the inventory
--visibility FILE and --inventory FILE take the place of the files in ROOT (check-kernel-visibility-test.py uses them).

Every build runs the first form (CMake target kernel-visibility-check), `full` the second. Exit 0 iff there is no error.
"""
import csv
import glob
import os
import re
import sys

args = sys.argv[1:]


def option(name):
    if name in args:
        i = args.index(name)
        value = args[i + 1]
        del args[i:i + 2]
        return value


packages, update = option("--packages"), option("--update")
visibility, inventory = option("--visibility"), option("--inventory")
ROOT = args[0]
VIS = visibility or f"{ROOT}/compiler/src/Compiler/IR/Kernel/Visibility.elm"
INV = inventory or f"{ROOT}/compiler/kernel-inventory.csv"
OWN = {"eco/kernel": "eco-kernel", "eco/system": "system-kernel", "eco/experimental": "experimental-kernel", "eco/test": "eco-test/package"}
CPP = ["elm-kernel/src", "elm-explorations-kernel/src", "system-kernel/src", "eco-kernel/src", "experimental-kernel/src"]
errors = []


def fail(what, do):
    errors.append(f"{what}\n    -> {do}")


def scan(package, folder):
    """The managers and the kernel functions that the Elm source of a package names, as rows of the inventory."""
    rows = set()
    for path in glob.glob(f"{folder}/src/**/*.elm", recursive=True):
        text = re.sub(r"(?s)\{-.*?-\}", "", open(path, encoding="utf-8").read())
        text = re.sub(r"--.*", "", text)
        m = re.search(r"(?m)^effect module\s+([\w.]+)\s+where\s*\{([^}]*)\}", text)
        if m:
            kinds = dict(re.findall(r"(\w+)\s*=\s*(\w+)", m[2]))
            rows.add(("manager", package, m[1], kinds.get("command", ""), kinds.get("subscription", "")))
        elif re.search(r"(?m)^effect module", text):
            fail(f"{path}: an effect module whose header this script cannot read", "extend `scan` in this script")
        for home, name in re.findall(r"\b(?:Elm|Eco)\.Kernel\.(\w+)\.(\w+)", text):
            rows.add(("kernel", package, home, name, ""))
    return rows


def scan_cache(folder):
    """The same for each elm and elm-explorations package in a package cache, with its version."""
    found = {}
    for path in sorted(glob.glob(f"{folder}/elm/*/*") + glob.glob(f"{folder}/elm-explorations/*/*")):
        author, name, version = path.split("/")[-3:]
        if os.path.isdir(path + "/src"):
            found[f"{author}/{name}", version] = scan(f"{author}/{name}", path)
    return found


listed = {}  # (package, version) -> its rows, as `scan` gives them
if os.path.exists(INV):
    for r in csv.DictReader(open(INV, encoding="utf-8")):
        rows = listed.setdefault((r["package"], r["version"]), set())
        if r["kind"] != "package":
            rows.add((r["kind"], r["package"], r["home"], r["name"], r["subscription"]))

if update:
    # A package that the cache does not have keeps its rows.
    listed.update(scan_cache(update))
    with open(INV, "w", newline="", encoding="utf-8") as f:
        out = csv.writer(f, lineterminator="\n")
        out.writerow(["package", "version", "kind", "home", "name", "subscription"])
        for (package, version), rows in sorted(listed.items()):
            out.writerow([package, version, "package", "", "", ""])
            for kind, _, a, b, c in sorted(rows):
                out.writerow([package, version, kind, a, b, c])

if packages:
    cached = scan_cache(packages)
    again = f"run {os.path.basename(__file__)} ROOT --update {packages}, then give each new row an entry in Visibility.elm"
    if ("elm/core", "1.0.5") not in cached:
        sys.exit(f"check-kernel-visibility: {packages} has no elm/core 1.0.5, so it is not a package cache in use")
    # A listed package that no program has downloaded yet is no fault: the cache fills as programs need it.
    for key in sorted(cached):
        if key not in listed:
            fail(f"{key[0]} {key[1]} is in the package cache but not in the inventory", again)
        elif cached[key] != listed[key]:
            fail(f"{key[0]} {key[1]}: the inventory differs from the source: {sorted(cached[key] ^ listed[key])[:3]}", again)

# ---- the tables

source = open(VIS, encoding="utf-8").read()
REF = r'\(\s*"([^":]+:[^"]+)"\s*,\s*"([^"]+)"\s*\)'


def body(name):
    m = re.search(rf"(?ms)^{name} =\n(.*?)(?=^\S|\Z)", source)
    if not m:
        sys.exit(f"check-kernel-visibility: Visibility.elm has no `{name}`; this script must be changed with it")
    return re.sub(r"--.*", "", m[1])


def strings(text):
    return re.findall(r'"([^"]*)"', text)


uses = {}  # (home, name) -> the types of the entry
for home, names in re.findall(r'\( "(\w+)", \[ ([^\]]*) \] \)', body("transparentKernels")):
    uses.update({(home, n): set() for n in strings(names)})
for home, refs, names in re.findall(r'\( \( "(\w+)", n \), Inspects \[ (.*?) \] \)\) \[ ([^\]]*) \]', body("inspectingKernels")):
    uses.update({(home, n): set(re.findall(REF, refs)) for n in strings(names)})
platform = set(re.findall(REF, body("platformTypes")))
for home, name in re.findall(r'\( \( "(\w+)", "(\w+)" \)\s*, Inspects', body("browserProgramKernels")):
    uses[home, name] = platform
unlisted = set(re.findall(r'\( "(\w+)", "(\w+)" \)', body("unlistedKernels")))
maybes = {(h, n): strings(w) for h, n, w in re.findall(r'\( \( "(\w+)", "(\w+)" \), \[ (.*?) \] \)', body("kernelMaybes"))}
managers = {home: set(re.findall(REF, refs)) for home, refs in re.findall(r'\( "([^":]+:[^"]+)", \[(.*?)\] \)(?=\s*(?:,|\]))', body("managerUses"))}
fixed = set(re.findall(REF, body("fixedTypes")))
owned = set().union(*(re.findall(REF, body(t)) for t in ("kernelOwned", "opaqueTypes", "functionBearingTypes")))
# The payloads whose `Maybe` the kernels hold in the short form, those of KernelMaybe.hpp and of `Bytes.decode`. Any other needs a
# remark in the table.
SHORT = {"String", "(String, String)", "(Int, Int, Int)", "{ breaks, tables }", "any type"}
MAYBE, RESULT = ("elm/core:Maybe", "Maybe"), ("elm/core:Result", "Result")
if len(uses) < 100 or len(managers) < 5 or len(owned) < 20 or not (fixed and unlisted and maybes and platform):
    sys.exit("check-kernel-visibility: too little was read from Visibility.elm; the layout of a table has changed")

# ---- the packages against the tables

rows = set().union(*listed.values(), *(scan(package, f"{ROOT}/{folder}") for package, folder in OWN.items()))
in_cpp = set()
for folder in CPP:
    for path in glob.glob(f"{ROOT}/{folder}/**/*.cpp", recursive=True):
        in_cpp |= set(re.findall(r'registerManager\("([\w.]+)"', open(path, errors="replace").read()))
if len(in_cpp) < 5:
    sys.exit("check-kernel-visibility: too few registerManager calls were found in the C++")

# What the packages have: a manager's name, or the (home, name) of a kernel function -> the package.
seen = {}
for kind, package, a, b, c in sorted(rows):
    if kind == "kernel":
        seen[a, b] = package
        if (a, b) not in uses and (a, b) not in unlisted:
            fail(f"{package}: the kernel function {a}.{b} has no entry",
                 "read its C++. Add it to `transparentKernels` if it only moves values, to `inspectingKernels` with each type whose\n"
                 "       constructors it reads or builds, or to `unlistedKernels` with the reason why it needs none")
    else:
        home = f"{package}:{a}"
        seen[home] = package
        types = {(home, t) for t in (b, c) if t}
        if home not in managers:
            fail(f"{home} is an effect module without an entry",
                 f'add ( "{home}", [ .. ] ) to `managerUses`: ' + (f"its C++ manager reads and builds at least {', '.join(sorted(t for _, t in types))}" if a in in_cpp
                 else "it has no C++ manager, so the list is empty"))
        elif a in in_cpp and not types <= managers[home]:
            fail(f"{home}: the entry leaves out {', '.join(sorted(t for _, t in types - managers[home]))}", "its manager is C++, which reads these and builds them when a Cmd or Sub is mapped. Add them")
        elif a not in in_cpp and managers[home]:
            fail(f"{home}: the entry names types, but no C++ registers this manager", "make the list empty, or register the manager")
for key in sorted(set(uses) & set(unlisted)):
    fail(f"{'.'.join(key)} is in both `kernelUse` and `unlistedKernels`", "remove one")
for home in sorted(set(managers) - {k for k in seen if isinstance(k, str)}):
    fail(f"`managerUses` has {home}, which no package declares", "remove the entry, or correct the name")

# ---- each type of an entry against the lists that decide its form

for key, types in sorted([(".".join(k), v) for k, v in uses.items()] + list(managers.items())):
    for ref in sorted(types - owned - fixed - {MAYBE, RESULT}):
        if ref == ("elm/http:Http", "Request"):
            continue  # The alias of a record, not a custom type. The Maybes in its fields are in `kernelMaybes`.
        fail(f"{key} names the type {ref[0]}.{ref[1]}, which may still get a short form", "add it to `fixedTypes` (or `kernelOwned` if only kernels make its values)")
for key, types in sorted(uses.items()):
    if MAYBE in types and key[0] != "Browser" and key not in maybes:
        fail(f"{'.'.join(key)} names Maybe, but not which", "add it to `kernelMaybes` with the payload of each Maybe it reads or builds")
for key, payloads in sorted(maybes.items()):
    for payload in payloads:
        if payload not in SHORT and ": ordinary" not in payload:
            fail(f"{'.'.join(key)}: nobody has said which form Maybe {payload} has",
                 "write `: ordinary, ` and why after the payload in `kernelMaybes`, and make `KernelVisible.isFixed` true for\n"
                 "       it unless it is a number or kernel-owned. Or give it the short form: use KernelMaybe.hpp, and add it there, to\n"
                 "       `exchangedMaybes` in GenerateMlir/Functions.elm and to SHORT in this script")

for e in errors:
    print(e)
print(f"kernel-visibility: {'FAIL, ' + str(len(errors)) + ' errors' if errors else 'ok'}: {sum(k[0] == 'manager' for k in rows)} managers, "
      f"{sum(k[0] == 'kernel' for k in rows)} uses of kernel functions, {len(listed)} packages in the inventory")
sys.exit(bool(errors))
