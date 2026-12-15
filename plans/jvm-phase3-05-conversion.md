---
status: done
updated: 2026-12-13
---

# JVM phase 3 — 05: eco → `jvm` conversion and stackify

Parent: [jvm-phase3-00-master.md](jvm-phase3-00-master.md) (F1, F4). Needs 04. Research:
`design_docs/jvm-backend/lowering.md` §2 (what the current lowering does and where each piece belongs), §2.

## Work

1. **Conversion to SSA form**, in place inside `func.func` (eco's symbol verifiers would fail
   inside a `jvm.class`): one pattern per eco/arith/scf op, runtime calls as `jvm.invokestatic`,
   the symbol map built first and consulted for every reference. Boxing at the seams exactly as
   today.
2. **Control flow**: `eco.case` (the native dispatch rule, moved into a header shared with
   `EcoControlFlowToSCF`), `scf.while/if/for`, `eco.joinpoint/jump` → blocks with block
   arguments and `jvm` branch and switch terminators.
3. **`jvm-stackify`**: SSA form → stack form. It owns what the emitter-side code did: operand
   scheduling, constants rematerialised at uses, single-use values kept on the stack,
   projections emitted at their use, block-argument elimination into locals, local-slot sharing
   by linear scan with loop extension, block layout, switch-kind selection.
4. Fixtures per stage: `--emit=jvm-mlir` FileCheck tests per op group; stackify tests from
   hand-written SSA-form input; the phase-2 lowering fixtures re-run through the new path.
5. The new path is selectable (`--pipeline=conversion`) beside the bridge until it passes
   everything.

## Done when

On the conversion path: `jvm-lowering-test`, the 235 fixtures, both E2E tiers, jar-output tests
pass; symbol map and member lists equal the bridge's; total code ≤ 102% of the bridge's and no
method over 60 KB (report the distribution); lowering time on the compiler measured.

## Result (2026-12-12)

As built (approved deviation): the conversion is the module pass `convert-eco-to-jvm`
(`runtime/src/codegen/jvm/JvmConversion.h`), which runs the existing per-op lowerings into an
SSA-building sink (Braun-style construction; `JvmBuildSink.cpp` `SsaMethod`) rather than
DialectConversion patterns; `jvm-stackify` (`dialect/JvmStackify.h`) owns operand-stack scheduling
(no reordering; dup chains; early pushes), rematerialisation (`jvm.remat`), sinking (`jvm.sink`),
phi elimination (parallel copies) and local allocation (CFG liveness, linear scan). The native
two-way case rule moved to `Passes/EcoCaseDispatch.h`, shared with `EcoControlFlowToSCF.cpp`
(textual extraction; compiled, not run natively here).

Gates on `--pipeline=conversion`: jvm-lowering-test 15/15 (target jvm-lowering-test-conversion), 243/243
fixtures, E2E 1,913 pass / 6 skip, stress 115/115, jar-output 9/9; `jvm-compare-pipelines.sh` over
2,390 inputs: 2,096 built by both with identical symbol maps and member lists, 294 rejected by both;
code 89.77% of the bridge's (compiler 7,105,242 / 7,863,570 bytes = 90.4%), largest method 52,455 bytes
(none over 60,000), 25 methods grow by more than 10%. Compiler lowering: conversion 2.9 s + stackify 1.0 s;
6.7 s and 1.16 GB peak in all vs the bridge's 5.2 s and 381 MB (the whole SSA module is kept; 06 streams).

## Owner

The C++ track owner; a second agent may take stackify once the SSA form is fixed.
