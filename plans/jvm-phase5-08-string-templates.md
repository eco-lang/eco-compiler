---
status: partial
updated: 2026-12-13
remaining: "the stringTemplates profile flip (plan 05), then the full tier with the flag on"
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
