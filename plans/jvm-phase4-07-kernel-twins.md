---
status: done
updated: 2026-12-13
---

# JVM phase 4 — 07: kernel twins

Parent: [jvm-phase4-00-master.md](jvm-phase4-00-master.md) (G11). Needs 03, 06.

## Work

1. Naming and contract for a twin (`name$J`-style suffix by changed position and kind); a twin
   and its original share one implementation.
2. Table of twins generated from the kernel classes at build time; `eco-jvmc` reads it
   (`--kernel-twins`), with the table's hash in the jar-determinism story.
3. `jvm` peephole: a kernel call whose `Object` argument is a box used only there, or whose
   `Object` result is used only by an unbox, is retargeted to the twin.
4. Twins for the sites the static census lists: `JsArray.unsafeGet` results, fold accumulators,
   `FNV.hash` arguments, `String` folds, and whatever else remains.
5. Fixtures; a self-test comparing each twin with its original.

## Done when

Static census: no box or unbox adjacent to a kernel call outside the allow-list; all gates.

## Owner

The C++ track owner (peephole, table), with the 04 owner writing the Java twins.

## Java side, delivered by the 04 owner (2026-12-13)

Contract: design_docs/jvm-backend/closures-and-calls.md §14 (naming `m$<P>_<R>`, semantics, table format,
selection rule). Generator jvm/kernel/tools/KernelTwins.java (ClassFile API, deterministic, exit 1 on a
malformed twin). 21 twins: `String.foldl/foldr`, `JsArray.foldl/foldr` `$OJO_J/$ODO_D/$OCO_C`;
`FNV.hash$J_J/$D_J/$C_J`; `FNV.value$O_J/$O_D/$O_C`; `JsArray.unsafeGet_Int$JO_J/$JO_D/$JO_C`.
Self-test jvm/test/kernel/KernelTwinsTest.java compares each with its original. Front matter left to
the C++ owner (peephole, table wiring).

## Outcome (2026-12-13)

The contract is `design_docs/jvm-backend/closures-and-calls.md §14` (§6: how the table reaches the lowering).
C++: the twin rewrite in `runtime/src/codegen/jvm/dialect/JvmPeephole.{h,cpp}` (with chains),
`eco-jvmc --kernel-twins`, the bundled runtime's table by default (`EcoJvmDriver.cpp`); the table is
the resource `META-INF/eco/kernel-twins.tsv` of `eco-runtime.jar` (`jvm/CMakeLists.txt`); runners and
the static census pass it; `jvm-check-kernel-abi.sh` checks its rows. Java (sub-plan 04's owner): 21
twins and `KernelTwinsTest`. Census and timings: `design_docs/jvm-backend/strings-bytes-lists.md §4`.

