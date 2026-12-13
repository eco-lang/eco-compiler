---
status: not-started
updated: 2026-12-13
---

# JVM phase 5 — 02: dual acceptance and the flip

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md) (H6–H8). Needs 01. Research: RB census
(`RB-method/src-sites.tsv`, `bc-methods.tsv`).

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
