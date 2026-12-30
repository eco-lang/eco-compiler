#!/usr/bin/env python3
"""Fails if C++ of a kernel or an effect manager builds or tests a `Maybe` in the ordinary form without saying why.

Kernels take and return most `Maybe`s in the nullable form, with the helpers of runtime/src/allocator/KernelMaybe.hpp. The
helpers of the ordinary form, `just`, `justKind`, `nothing` and `isNothing`, look just as right and give wrong data. So a line
that calls one needs a comment, on it or on the line before:

  // ordinary Maybe: <type>, <reason>

The type may not be one that kernels hold in the nullable form. What this script cannot see is whether the type is the true
one, or a kernel that reads a `Maybe` through a cast to `Custom`.

  check-kernel-maybe.py ROOT        exit 0 iff there is no error
  check-kernel-maybe.py --self-test
"""
import glob
import os
import re
import sys

DIRS = ["elm-kernel/src", "elm-explorations-kernel/src", "system-kernel/src", "eco-kernel/src", "experimental-kernel/src",
        "eco-test/package/cpp", "runtime/src/platform"]
CALL = re.compile(r"(?<![\w.>])(?:(?:Elm::)?alloc::)?(?:just|justKind|nothing|isNothing)\s*\(")
REASON = re.compile(r"// ordinary Maybe: \S.*, \S")
NULLABLE = ["Maybe String", "Maybe (String, String)", "Maybe (Int, Int, Int)", "Maybe { breaks, tables }"]


def code_of(line):
    """The line without its strings and its comment."""
    return re.sub(r'"(\\.|[^"\\])*"|//.*|^\s*(/\*|\*).*', "", line)


def faults(text):
    """The numbers of the lines that are wrong, each with what is wrong."""
    found, previous = [], ""
    for number, line in enumerate(text.split("\n"), 1):
        reason = REASON.search(line) or REASON.search(previous)
        nullable = [t for t in NULLABLE if f"// ordinary Maybe: {t}," in line]
        previous = line
        if nullable:
            found.append((number, f"kernels hold `{nullable[0]}` in the nullable form only: use KernelMaybe.hpp"))
        elif CALL.search(code_of(line)) and not reason:
            found.append((number, "a `Maybe` in the ordinary form: use KernelMaybe.hpp, or write `// ordinary Maybe: <type>, <reason>`"))
    return found


def self_test():
    cases = [
        ("return alloc::nothing();", 1),
        ("HPointer m = just(boxed(s), true);", 1),
        ("if (alloc::isNothing(m)) return;", 1),
        ("return alloc::nothing();  // ordinary Maybe: Maybe Int, an unboxed payload", 0),
        ("// ordinary Maybe: Maybe Regex, a kernel-owned payload\nreturn just(boxed(r), true);", 0),
        ("// ordinary Maybe: Maybe Regex, a kernel-owned payload\n\nreturn just(boxed(r), true);", 1),
        ("return alloc::nothing();  // ordinary Maybe: Maybe Int", 1),
        ("return alloc::nothing();  // ordinary Maybe: Maybe String, it always was", 1),
        ("return alloc::nothing();  // ordinary Maybe: Maybe (String, String), it always was", 1),
        ("return alloc::shortNothing();", 0),
        ("alloc::isShortNothing(m); x.just(1); p->nothing(); adjust(3);", 0),
        ('log("just(");  // just()', 0),
    ]
    wrong = [text for text, count in cases if len(faults(text)) != count]
    for text in wrong:
        print(f"check-kernel-maybe: the self-test gives another answer for\n{text}")
    print(f"check-kernel-maybe: self-test, {len(cases) - len(wrong)} of {len(cases)} right")
    return bool(wrong)


def check(root):
    count = files = 0
    for folder in DIRS:
        for path in sorted(p for e in ("cpp", "hpp", "h") for p in glob.glob(f"{root}/{folder}/**/*.{e}", recursive=True)):
            files += 1
            for number, what in faults(open(path, encoding="utf-8", errors="replace").read()):
                count += 1
                print(f"{os.path.relpath(path, root)}:{number}: {what}")
    if not files:
        print(f"check-kernel-maybe: no C++ found under {root}")
        return True
    print(f"check-kernel-maybe: {count} errors in {files} files" if count else f"check-kernel-maybe: ok, {files} files")
    return bool(count)


if len(sys.argv) != 2:
    sys.exit(__doc__)
sys.exit(self_test() if sys.argv[1] == "--self-test" else check(sys.argv[1]))
