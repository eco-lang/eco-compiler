---
status: done
updated: 2026-12-12
---

# JVM backend 02 — JVM config profile, in-scope manifest, fresh corpus, op census

Parent: [jvm-backend-00-master.md](jvm-backend-00-master.md). Research: `design_docs/jvm-backend/lowering.md` §1, §7;
`design_docs/jvm-backend/README.md` §5.1; `design_docs/jvm-backend/kernels-and-platform.md` §1.4

## Goal

Decide, by measurement, exactly what the lowering has to accept: the compiler configuration the
JVM path uses (master D3), the list of in-scope tests, their MLIR compiled with the current
compiler, and the set of ops, attributes and kernel symbols that MLIR contains.

## Work

1. **Find how config is supplied.** Read `compiler/src/Compiler/Config.elm` and
   `compiler/src/Builder/Eco/Config.elm` (config file + environment). Write down the mechanism in
   `design_docs/jvm-backend/README.md §2`.
2. **Write the profile** as `test/jvm/eco-jvm-profile.<ext>` in whatever form the compiler
   already reads (config file preferred; env vars if that is the only mechanism). Start by
   switching off: `repr.taggedUnions`, `repr.nullableMaybe`, `repr.nullableUser`,
   `repr.eraseWrappers`, `hashedSpine`, `hashIntrinsic`, `sretResults`, `psplitParams`,
   `sretFresh`, `sretTailFuncs`, `list.chunks`, bytes/span fusion, `kernelGcLeaf`. Leave on what
   is harmless or helpful on a JVM (inlining, monomorphization options, `valueEq`,
   `stringLengthOp`, `stringOrderIntrinsic`, `appendSplit`, CAF memo, `aggPromote`,
   `callPurityAttrs`), unless the census shows it costs supported-op surface for no gain.
   **No compiler source change in this phase.** If a needed switch does not exist, report it to
   the master with the op it would remove.
3. **Shadow tree.** Compile from copies under `build/test-jvm/<suite>/` with a private
   `ECO_HOME` (R2 §3 gives the verified command line; R4 §1 notes `--text-mlir`). Never write
   into `build/test/` or the source tree. Mind the `elm.json` mtime trap (copy once, `cp -p`).
4. **Compile every candidate test** (R2's 1,095, from `test/jvm/e2e-classification.tsv`) under the
   profile to bytecode `.mlir`, in parallel (≤ 8 jobs), recording compile failures with their
   message.
5. **Classify from the fresh MLIR.** For each program list the kernel symbols it declares
   (`is_kernel`). In scope for G1 iff all are elm/core or `Elm_Kernel_VirtualDom_text` and main
   is not a worker; G2 candidates are workers with only elm/core kernels. Write
   `test/jvm/manifest.tsv`: suite, test, gate (`G1`/`G2`/`out`), reason when `out`
   (compile failure text, non-core kernel, unregistered suite, directive the JVM runner cannot
   honour such as `-- BOXES:` only tests or TEXT-MLIR-only checks). Every excluded test has a
   reason; nothing is dropped silently.
6. **Census** over the G1 (and separately G2) MLIR, using `ecoc --emit=mlir` or
   `--text-mlir` text: per op the number of occurrences and files; per op the attribute names
   seen; distinct result/operand type shapes; the non-eco ops (`arith.*`, `scf.*`, `func.*`);
   function attributes; the kernel symbols with their declared signatures and test counts; the
   largest function (op count) and the deepest region nesting; the number of functions per
   program (max, median). Output `design_docs/jvm-backend/README.md §5.6` plus TSVs. Call out any op
   that exposes the value word and still appears, with the switch that should have removed it.
7. **Compare profile vs default** on a 30-test sample: confirm the profile changes no program
   output on the native JIT is *not* required here (do not run the native suite); only record
   which ops disappear.

## Done when

- `test/jvm/eco-jvm-profile.*`, `test/jvm/manifest.tsv`, `design_docs/jvm-backend/README.md §2`
  and `design_docs/jvm-backend/README.md §5.6` exist.
- The census states the exact supported-op set sub-plan 05 must implement for G1, and the extra
  ops for G2.
- A script `test/scripts/jvm-compile-corpus.sh` reproduces steps 3–6.

## Owner and files

One agent. Owns `test/jvm/`, `test/scripts/jvm-compile-corpus.sh`,
`design_docs/jvm-backend/{profile,census}.md`, `build/test-jvm/`. Reads the compiler; does not
edit it.

## As built (2026-12-12)

- The profile is JSON, `test/jvm/eco-jvm-profile.json`, passed with `--config`; every `ECO_*`
  variable except `ECO_HOME` is removed from the compile's environment
  (`design_docs/jvm-backend/README.md §2` §1).
- **`list.chunks` stays on** (master ruling): the `eco.list.*` templates are the only way the compiler
  gives eco's first-to-last `List.map` callback order (SPAN_014/015, the ListMapTemplate* tests). The
  JVM lowers them over plain Cons lists (JVM_LIST_001). `aggPromote`, `kernelGcLeaf` and
  `arrayTemplates` are off as well.
- **"No compiler source change" did not hold.** One switch was added with the master's
  authorisation, `spanIntrinsics` (`compiler/src/Compiler/Config.elm`; `gateIntrinsic` and
  `spanIntrinsic` in `compiler/src/Compiler/GenerateMlir/Expr.elm`), default on, hash token only when
  off; 20 span-heavy programs gave byte-identical bytecode under the default config before and after
  (design_docs/jvm-backend/strings-bytes-lists.md §4; SPAN_020). `stringLengthOp` stays on (turning it off crashes the current compiler on
  two programs, a CGEN_038 bug), so the String `eco.span.length` remains and is lowered.
- Manifest: 961 G1, 78 G2, 1,131 out (each with a reason). G2 exists because workers no longer use
  Json for their flags.
- Script: `test/scripts/jvm-compile-corpus.sh` (steps `setup compile default variants analyse all`,
  plus `one <suite> <Test>`, which the E2E runner uses), with `test/jvm/jvm_corpus.py`.
