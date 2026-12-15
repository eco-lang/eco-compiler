---
status: done
updated: 2026-12-13
---

# JVM phase 5 — 05: compiler switches and profile flips

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md) (H12, H13, H14 stage 2, H15, H16).
Owner of `compiler/src/**`, `compiler/tests/**` touching Config, and the profile files.

1. `stringTemplates` switch in `Compiler.Config` (default: follows `spanIntrinsics`, so the
   default configuration is unchanged): emits the string callback ops and
   `eco.parser.is_sub_char` without span sequences. JSON key, settings-hash term only when it
   differs from the default, `ConfigJvmProfileTest`.
2. String `++` emits `eco.string.append` when spans are off (`GenerateMlir/Intrinsics.elm:605`).
3. Ready but off: a `valueEqTypes` switch recording the operand type on `eco.value.eq` (used only
   if plan 09 stage 2 runs).
4. Proof of H15: the default-config MLIR of the compiler and of the E2E corpus sample is
   byte-identical before and after (same settings hash).
5. Profile flips on request (H16), each one step: `hashIntrinsic` + `hashedSpine` (plan 06),
   `arrayTemplates` (plan 07), `stringTemplates` (plan 08), `valueEqTypes` (plan 09).
6. Rebuild Stage 1 after each change so the corpus scripts use it; `elm-tests` once at the end of
   the lane (native `full` is plan 10's).

## Done when

Switches exist, default output proven unchanged, and each requested flip is in with its tests.

## As built (2026-12-13)

Built in `compiler/src/Compiler/Config.elm` and `GenerateMlir/Intrinsics.elm`: `stringTemplates`
(`Maybe Bool`, following `spanIntrinsics` unless set, token `stmpl=1`/`stmpl=0` only when it differs),
String `++` as `eco.string.append` with spans off, and `valueEqTypes` (token `veqty=1` only when on, the
operands' type-table id as `type_id`). The three profile flips are in (`design_docs/jvm-backend/strings-bytes-lists.md §4` §4e-§4g):
`hashIntrinsic` + `hashedSpine` + `arrayTemplates`, then `stringTemplates`, then `valueEqTypes`. Default
output and settings hash unchanged (H15); native `elm-tests` and `full` passed at the end of the phase.
Invariant JVM_PROFILE_002.

Differs from the plan: `valueEqTypes` was used (plan 09 stage 2 ran).

Not done: the optional `type_id` attribute is not declared on `eco.value.eq` in `runtime/src/codegen/Ops.td`;
it is a discardable attribute the native lowering ignores (`eco.hash` declares its own `type_id`).
