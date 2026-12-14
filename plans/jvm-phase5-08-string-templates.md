---
status: done
updated: 2026-12-13
---

# JVM phase 5 — 08: string templates

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md) (H12). Needs 02, 05 (the switch) and
03-A's `EStrs` walking API. Research: RD §1, §4.

1. C++ (`EcoToJvmString.cpp`): `eco.string.foldl/foldr/any/all/map/filter` and
   `eco.parser.is_sub_char`. With a direct callee: flatten once (`EStrs.flat`), loop over code
   points at the call site (byte form and char form as two loops, or one loop over a
   `EStrs.codePointAt`-style accessor if it stays inlinable — measure), `invokestatic` on the
   callee, `EStrBuilder` for map/filter. Without a callee: the kernel or its typed twin.
   `foldr` walks backwards joining pairs as native; `Empty.INSTANCE` runs zero iterations.
2. Fixtures per op (direct, fallback, empty, astral, lone surrogate, rope input).
3. Ask plan 05 for the `stringTemplates` flip; full tier.

## Done when

Gates pass with the flag on.

## As built (2026-12-13)

Built: `runtime/src/codegen/jvm/EcoToJvmString.cpp` and `eco.runtime.StringLoops`. A direct callee gives
one loop over the flat String's code points through `EStr.codePointAt` (forward) or `codePointBefore`
(foldr), not two loops by form; `map`/`filter` build through `EStrBuilder`. Fixtures `strings.mlir`,
`strings-direct.mlir` (same output) and dialect `string-direct.mlir`. The `stringTemplates` flip is in and
the full tier passes with it. Invariant JVM_STR_008. No other difference from the plan.
