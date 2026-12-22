#!/usr/bin/env python3
"""Writes the edit corpus test/incremental/edits/ from the current compiler source.

The corpus (plans/incremental-front-end-04-mlir-fragment-cache.md, step C3) is a
set of small source edits of the compiler, each a patch against compiler/src
(`patch -p1 -d compiler/src < edits/<id>.patch`), used by the fragment cache's
gates G1, G2 and G4 and by the C3 slice check. MANIFEST.tsv lists them: id,
origin, description.

  nl-e1 .. nl-e6   the names-locality fixtures
                   (design_docs/incremental-builds/experiments/names-locality/fixtures)
  x12-e1 .. e10    the X12 edits (experiments/x12/edits.json), ported to today's
                   tree: the code they touched has moved, so each is the same
                   kind of edit at the nearest equivalent place
  x13-e1 .. e11    the X13 edits (experiments/x13-factdb/run_x13.py EDITS); e4
                   adds `identity` where X13 added a `Debug.log`, since
                   optimized builds refuse `Debug`

Every edit is written as replacements of text that must occur exactly once (or
a stated number of times), so a patch is refreshed by running this script again
when it stops applying; a replacement whose text is gone fails loudly, and the
edit must then be ported by hand.

usage: make-edit-corpus.py <repo root>
"""

import difflib
import os
import re
import subprocess
import sys

APPEND = object()

ROOT = sys.argv[1] if len(sys.argv) > 1 else "."
SRC = os.path.join(ROOT, "compiler", "src")
OUT = os.path.join(ROOT, "test", "incremental", "edits")
FIXTURES = os.path.join(ROOT, "design_docs", "incremental-builds", "experiments", "names-locality", "fixtures")

NL = [
    ("nl-e1", "e1-new-function-with-lambda.patch", "new function with a lambda in Monomorphize.Prune"),
    ("nl-e2", "e2-sibling-lambda.patch", "a sibling lambda in Monomorphize.Prune"),
    ("nl-e3", "e3-body-edit.patch", "body edit in Monomorphize.Prune.pruneUnreachableSpecs"),
    ("nl-e4", "e4-new-generic-instance.patch", "a new instance of a generic List function"),
    ("nl-e5", "e5-new-constructor.patch", "a new constructor of a type in Compiler.Config"),
    ("nl-e6", "e6-lambda-before-sibling-same-scope.patch", "a lambda before a sibling in the same scope"),
]

# (id, description, [(path under compiler/src, old, new[, count])])
EDITS = [
    ("x12-e1", "string literal in leaf CAF Terminal.Main.outro",
     [("Terminal/Main.elm", "Folks are friendly and happy", "Folks are friendly and glad")]),
    ("x12-e2", "add a case branch in Intrinsics.stringIntrinsic",
     [("Compiler/IR/Kernel/Intrinsics.elm",
       "        ( \"length\", [ ( a, Mono.MString ) ] ) ->\n            Just (StringLength a)\n",
       "        ( \"length\", [ ( a, Mono.MString ) ] ) ->\n            Just (StringLength a)\n\n"
       "        ( \"length\", [ ( _, Mono.MChar ) ] ) ->\n            Nothing\n")]),
    ("x12-e3", "new top-level Dict String String and a Dict.get call in charIntrinsic",
     [("Compiler/IR/Kernel/Intrinsics.elm", "import Compiler.IR.Mono.Abi as MonoAbi\n",
       "import Compiler.IR.Mono.Abi as MonoAbi\nimport Dict\n"),
      ("Compiler/IR/Kernel/Intrinsics.elm",
       "        _ ->\n            Nothing\n\n\n{-| Returns the intrinsic for a call of the `String` kernel function",
       "        _ ->\n            Dict.get name charIntrinsicAliases\n"
       "                |> Maybe.andThen (\\other -> charIntrinsic other args)\n\n\n"
       "charIntrinsicAliases : Dict.Dict String String\ncharIntrinsicAliases =\n"
       "    Dict.fromList [ ( \"toCodeUnchecked\", \"toCode\" ), ( \"fromCodeUnchecked\", \"fromCode\" ) ]\n\n\n"
       "{-| Returns the intrinsic for a call of the `String` kernel function")]),
    ("x12-e4", "add field sigVersion : Int to record alias Ctx.FuncSignature (all construction sites)",
     [("Compiler/GenerateMlir/Context.elm", "    , evaluatorBoxesAll : Bool\n",
       "    , evaluatorBoxesAll : Bool\n    , sigVersion : Int\n"),
      ("Compiler/GenerateMlir/Context.elm", re.compile(r"\n( *), evaluatorBoxesAll = (True|False)\n"),
       r"\n\1, evaluatorBoxesAll = \2\n\1, sigVersion = 0\n", 8)]),
    ("x12-e5", "rename parameter argTypes -> argTys in Intrinsics.kernelIntrinsic",
     [("Compiler/IR/Kernel/Intrinsics.elm",
       "kernelIntrinsic home name argTypes resultType =\n    kernelIntrinsicOn home name (List.map (\\ty -> ( ty, ty )) argTypes) resultType",
       "kernelIntrinsic home name argTys resultType =\n    kernelIntrinsicOn home name (List.map (\\ty -> ( ty, ty )) argTys) resultType")]),
    ("x12-e6", "add an unused top-level function with a lambda to Compiler.Core.Name",
     [("Compiler/Core/Name.elm", "\n-- ====== NAME ======\n",
       "\n{-| Unused helper (x12 edit e6). -}\nsuffixAll : List String -> List String\nsuffixAll names =\n"
       "    List.map (\\n -> n ++ \"_\") names\n\n\n\n-- ====== NAME ======\n")]),
    ("x12-e7", "change the crash message in the polymorphic utility Prelude.head",
     [("Prelude.elm", "crash \"*** Exception: Prelude.head: empty list\"",
       "crash \"*** Exception: Prelude.head: empty list!\"")]),
    ("x12-e8", "new top-level function isTruthy in Builder.Eco.Config, called from one site",
     [("Builder/Eco/Config.elm", "    if List.member t [ \"1\", \"true\", \"yes\", \"on\" ] then",
       "    if isTruthy t then"),
      ("Builder/Eco/Config.elm", APPEND,
       "\n\n{-| Whether an environment flag value reads as \"on\". -}\nisTruthy : String -> Bool\n"
       "isTruthy t =\n    List.member t [ \"1\", \"true\", \"yes\", \"on\" ]\n")]),
    ("x12-e9", "comment-only edit (2 lines) near the top of GenerateMlir.Expr",
     [("Compiler/GenerateMlir/Expr.elm", "\nimport Array exposing (Array)\n",
       "\n-- x12 e9: a comment-only edit.\n-- It shifts every region below by two lines.\n\nimport Array exposing (Array)\n")]),
    ("x12-e10", "extra String.replace in the small, widely used StableNames.canonicalToMLIRName",
     [("Compiler/IR/Mono/StableNames.elm",
       "canonicalToMLIRName (ModuleName.Canonical _ moduleName) =\n    moduleName\n        |> String.replace \".\" \"_\"\n",
       "canonicalToMLIRName (ModuleName.Canonical _ moduleName) =\n    moduleName\n        |> String.replace \".\" \"_\"\n"
       "        |> String.replace \"-\" \"_\"\n")]),
    ("x13-e1", "comment-only edit in Compiler.Core.Name (146 importers)",
     [("Compiler/Core/Name.elm", "{-| Returns the characters of a name, first to last.",
       "{-| Returns the characters of a name, in order.")]),
    ("x13-e2", "string literal in Terminal.Main.outro (a single-caller CAF)",
     [("Terminal/Main.elm", "Folks are friendly", "People are friendly")]),
    ("x13-e3", "new exposed fn Name.isQualified, called from Parse.Kernel.toPrefix",
     [("Compiler/Core/Name.elm", ", hasDot, splitDots, sepBy", ", hasDot, isQualified, splitDots, sepBy"),
      ("Compiler/Core/Name.elm", APPEND, "\n\nisQualified : Name -> Bool\nisQualified name =\n    hasDot name\n"),
      ("Compiler/Parse/Kernel.elm", "if Name.hasDot home then", "if Name.isQualified home then")]),
    ("x13-e4", "identity around GenerateMlir.Types.ecoValue's body (a gc-leaf with many callers; X13 used Debug.log)",
     [("Compiler/GenerateMlir/Types.elm", "ecoValue =\n    MonoAbi.ecoValue", "ecoValue =\n    identity MonoAbi.ecoValue")]),
    ("x13-e5", "Doc.fromChars calls a new 2-deep non-allocating helper",
     [("Compiler/Reporting/Doc.elm", "fromChars =\n    P.text", "fromChars =\n    P.text << normalize"),
      ("Compiler/Reporting/Doc.elm", APPEND,
       "\n\nnormalize : String -> String\nnormalize s =\n    keep s\n\n\nkeep : String -> String\nkeep s =\n    s\n")]),
    ("x13-e6", "second caller for Name.splitDots (it stops being inline-once)",
     [("Compiler/Parse/Kernel.elm", "if Name.hasDot home then", "if List.length (Name.splitDots home) > 1 then")]),
    ("x13-e7", "annotation only: Name.toChars : String -> List Char (Name = String)",
     [("Compiler/Core/Name.elm", "toChars : Name -> List Char", "toChars : String -> List Char")]),
    ("x13-e8", "rename a parameter in Mono.typeOf",
     [("Compiler/IR/Mono.elm", "typeOf expr =\n    case expr of", "typeOf e =\n    case e of")]),
    ("x13-e9", "a lambda in Name.hasDot (one more lambda in the run)",
     [("Compiler/Core/Name.elm", "hasDot =\n    String.contains \".\"", "hasDot =\n    \\n -> String.contains \".\" n")]),
    ("x13-e10", "Type.ErrorType calls Prelude.last (a new requester of a generic function)",
     [("Compiler/Type/ErrorType.elm", "isList h n && isSuper Comparable (Prelude.head args)",
       "isList h n && isSuper Comparable (Prelude.last args)")]),
    ("x13-e11", "new type Verbosity in Terminal.Main, compared with == in main",
     [("Terminal/Main.elm", "main : IO.Program\nmain =\n    IO.runOrHandOver Test.forward",
       "main : IO.Program\nmain =\n    IO.runOrHandOver (if verbosity == Loud then Test.forward else Test.forward)"),
      ("Terminal/Main.elm", APPEND,
       "\n\ntype Verbosity\n    = Quiet\n    | Loud\n\n\nverbosity : Verbosity\nverbosity =\n    Quiet\n")]),
]


def apply_edit(eid, changes):
    files = {}
    for change in changes:
        rel, old, new = change[0], change[1], change[2]
        count = change[3] if len(change) > 3 else 1
        if rel not in files:
            with open(os.path.join(SRC, rel), encoding="utf-8") as f:
                files[rel] = (f.read(), None)
        orig, text = files[rel]
        text = orig if text is None else text
        if old is APPEND:
            text = text.rstrip("\n") + "\n" + new
        elif isinstance(old, re.Pattern):
            text, n = old.subn(new, text)
            if n != count:
                sys.exit(f"{eid}: {old.pattern!r} matched {n} times in {rel}, expected {count}")
        else:
            n = text.count(old)
            if n != count:
                sys.exit(f"{eid}: {old!r} occurs {n} times in {rel}, expected {count}")
            text = text.replace(old, new)
        files[rel] = (orig, text)
    out = []
    for rel in sorted(files):
        orig, text = files[rel]
        out.extend(difflib.unified_diff(orig.splitlines(True), text.splitlines(True), "a/" + rel, "b/" + rel))
    return "".join(out)


def main():
    os.makedirs(OUT, exist_ok=True)
    manifest = ["id\torigin\tdescription\n"]
    for eid, fixture, desc in NL:
        with open(os.path.join(FIXTURES, fixture), encoding="utf-8") as f:
            patch = f.read()
        check = subprocess.run(["patch", "--dry-run", "-s", "-p1", "-d", SRC], input=patch, text=True, capture_output=True)
        if check.returncode != 0:
            sys.exit(f"{eid}: {fixture} no longer applies:\n{check.stdout}{check.stderr}")
        with open(os.path.join(OUT, eid + ".patch"), "w", encoding="utf-8") as f:
            f.write(patch)
        manifest.append(f"{eid}\tnames-locality/fixtures/{fixture}\t{desc}\n")
    for eid, desc, changes in EDITS:
        with open(os.path.join(OUT, eid + ".patch"), "w", encoding="utf-8") as f:
            f.write(apply_edit(eid, changes))
        origin = "x12/edits.json (ported)" if eid.startswith("x12") else "x13-factdb/run_x13.py EDITS"
        manifest.append(f"{eid}\t{origin}\t{desc}\n")
    with open(os.path.join(OUT, "MANIFEST.tsv"), "w", encoding="utf-8") as f:
        f.writelines(manifest)
    print(f"wrote {len(manifest) - 1} edits to {OUT}")


if __name__ == "__main__":
    main()
