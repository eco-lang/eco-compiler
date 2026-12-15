---
status: done
updated: 2026-12-13
---

# JVM phase 5 — 02: dual acceptance and the flip

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md) (H6–H8). Needs 01. Research: RB census
(`design_docs/jvm-backend/strings-bytes-lists.md §1.1`, `bc-methods.tsv`).

## Step A — every consumer accepts both (Java)

- `Rt.str` accepts `java.lang.String`, `EStr`, `ERope`; `Rt.stringEq`, `stringCmp3`,
  `stringCmpOrder`, `stringLength`, `stringAppend`, `stringFromInt/Float` go through `EStrs`.
- The 24 `instanceof String`, 16 casts and 4 pattern switches on Elm values go through
  `EStrs.isString(Object)` and helpers. Switches on Java-side text stay.
- `Structural` equality/compare, `ValueHash`/`FNV`, `Printer`, `Rt.dbg*`, `Shapes`, JSON values,
  `PortJson`, `Flags`: equal results for equal text in any representation.
- Gate: full E2E tier, stress, self-tests — still all `java.lang.String` at run time.

## Step B — the flip (Java + C++)

- `Rt.fromJavaString` returns `EStrs.fromJava`; every producer the census lists goes through it
  or through `EStrs`.
- `eco-jvmc`: `eco.string_literal` per H6; case-on-String compares against the literal fields;
  literals over 64 KB are built from parts through `EStrs`; the kernel-twin table, type table and
  Printer type ids are checked for String assumptions (RB §A2 lists about 10 sites).
- Check mode `-Deco.strings.check=true`: `Rt.str`, equality, hashing, printing and the heap-store
  helpers throw on a `java.lang.String` used as an Elm value. The E2E runner gets
  `--strings-check`.
- Test files: inputs built through one helper (`jvm/test/**/support`), expectations unchanged.
- Gate: full E2E tier with the check on, stress, fixtures, self-tests, kernel ABI, box census.

## Done when

T-STR holds on the full tier. Performance is not a goal of this step (kernels still convert).

## As built (2026-12-13)

Step A and step B are done. `Rt.fromJavaString` is `EStrs.fromJava`, every producer builds an `EStr`,
`eco-jvmc` writes literal fields (H6, JVM_STR_005), and `StrCheck` implements `-Deco.strings.check`
(`true`/`throw`, `log`, `-Deco.strings.check.file`). `run-jvm-e2e.js --strings-check` runs it on every
program; the final run had 0 records on the e2e and stress tiers. Test inputs are built through the test
helper `runtime.support.V.s` (`EStrs.fromJava`).

Differs from the plan: the check also runs in the `Shapes` heap-store helpers, `Structural`, `ValueHash`
and the Json kernel, and outside the check mode a stray `java.lang.String` still fails (`Rt.isStr`,
`StrCheck.stray`).

Not done: nothing in scope. A stale comment remains in `jvm/kernel/src/eco/kernel/io/stream/Utf8Text.java`,
which says a `java.lang.String` argument "is converted once at entry"; `Rt.estr` only checks now.
