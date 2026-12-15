---
status: done
updated: 2026-12-12
---

# JVM backend 06 — Java kernel for elm/core

Parent: [jvm-backend-00-master.md](jvm-backend-00-master.md) (D4, D5, D7, D9). Needs: 03.
Research: `design_docs/jvm-backend/kernels-and-platform.md §1.4` (all), `design_docs/jvm-backend/kernels-and-platform.md` §1.4 (one row per function: emitted signature,
typed variants, C++ reference), `R2-kernel-symbols-in-scope.tsv`, sub-plan 02's census.

## Goal

Java implementations of the elm/core kernel functions the in-scope tests call, with exactly the
signatures the compiler emits and exactly the native semantics. Package `eco.kernel.elm`, one
class per kernel module, under `jvm/kernel/src`.

## Binding rule (D7)

`Elm_Kernel_<Module>_<name>` → `eco.kernel.elm.<Module>.<name>`, `public static`, descriptor
from the MLIR declaration: Int `long`, Float `double`, Char `int`, everything else (Bool
included) `Object`; Bool results are `Boolean.TRUE/FALSE`. Typed variants keep their suffix
(`_Int`, `_Float`, `_Char`) as part of the method name. The census lists every (symbol,
signature) pair seen; where one symbol is declared with several signatures, provide each as an
overload. A Java-reserved name gets the documented escape (decide once, in `KernelNames` shared
with the lowering via a comment-level contract: suffix `$`).

## Semantics

The C++ kernel is the reference (`elm-kernel-cpp/src/core/*`, file:line per function in the
TSV); port its behaviour, not elm/core's JavaScript where they differ. In particular (R3 §§6–9):
- Strings: UTF-16 `String`; `Empty.INSTANCE` in and out for the empty string (D4), via two
  helpers `Str.in(Object)`/`Str.out(String)`; length/slice/index by UTF-16 unit; folds,
  `toList`, `uncons`, `map`, `filter`, `any`, `all` by code point, combining only valid surrogate
  pairs; `trim`/`words`/`lines` with JavaScript's whitespace set; `toInt`/`toFloat` with the
  native grammar; `fromFloat` via `JsNumber`; case mapping by simple per-code-point mapping using
  eco's tables (`runtime/src/allocator/CaseMapTables.hpp` — generate a Java table from it with a
  script kept in `jvm/kernel/tools/`, do not use `String.toUpperCase`).
- Lists: `Cons`/`Empty`; iterative implementations only (no recursion on list length);
  `sortBy`/`sortWith` as a stable merge sort; `map2..map5`, `fromArray`/`toArray` as native.
- JsArray: an immutable wrapper over `Object[]` (copy on write), elements boxed (D4).
- Utils: `equal`, `notEqual`, `compare`, `lt/le/gt/ge`, `append`, `cmp3` over `Rt` (sub-plan 03).
- Char: `fromCode` clamping, `toCode`, case functions, per KERN_008.
- Basics/Bitwise: mostly intrinsic ops; implement whatever kernel symbols the census still
  shows, sharing `Rt` helpers so an op and its kernel twin cannot differ.
- Debug: `toString` (typed variants carry a type id — see R3 §5 for how the native kernel gets
  the type; mirror it), `log` if it appears as a kernel, `todo` → prints `Debug.todo: <msg>`
  form as native and exits 1 (R2 §7 has the two in-scope tests).
- Higher-order kernels call Elm only through `Closure.apply`.
- `VirtualDom.text(Object)Object`: returns an opaque placeholder object. This is the only
  non-core kernel in G1 and exists because every test's `main` is `Html.text`; say so in its
  Javadoc.

## Order (by tests unblocked, R3 §12)

1. `VirtualDom.text`, List shunts (`reverse`, `append`, `concat`, `take`, `drop`), `Utils`,
   `Debug.toString`.
2. `String`, `List`, `Char`, `JsArray`, remaining `Basics`/`Bitwise`.
3. **G2 only:** `Platform` (`worker`, `batch`, `map`, `leaf`), `Scheduler` (six kernels),
   `Process.sleep`, a Java Task effect manager and run loop (R3 §4): single-threaded queue on the
   eco thread, timers via a priority queue, exit when no work is outstanding. Not started until
   G1 is green.

## Tests

`jvm/test/kernel/`: per-module self-tests (plain `main`s) over edge cases named in R3: surrogate
pairs, `toInt "+"`/`"-"`/overflow, `toFloat` forms, whitespace set, NaN ordering, sort
stability, slice with negative indices, `modBy` signs. Where the right answer is not obvious
from the C++ code, find an existing E2E test whose `-- CHECK:` pins it and cite it.

## Done when

Every kernel symbol in the G1 census resolves (a script cross-checks census symbols and
descriptors against `javap` output of the kernel classes: `test/scripts/jvm-check-kernel-abi.sh`),
and the self-tests pass under `jvm-selftest`.

## Owner and files

One or two agents split by module (String+Char | List+JsArray+Utils+Debug+rest), each owning its
classes. Owns `jvm/kernel/**`, `jvm/test/kernel/**`, `test/scripts/jvm-check-kernel-abi.sh`.
May add helpers to `eco.runtime` only by asking the runtime owner (the master relays).

## As built (2026-12-12)

Steps 1–3 are done: every kernel symbol of the G1 and G2 censuses resolves, the self-tests pass, and
G1 (961) and G2 (78) pass end to end.

- **JsArray** is a plain `Object[]` (elements boxed; the empty array a shared zero-length array, never
  `Empty`), not a wrapper class: the printer and equality recognise arrays by type (JVM_REP_005). An
  out-of-range `unsafeGet` throws (exit 3), where native asserts.
- **Names.** No Java-keyword escape (`$`, "KernelNames") is used: no kernel symbol needs one, and the
  lowering binds the bare name. `test/scripts/jvm-check-kernel-abi.sh` was aligned with the lowering on
  2026-12-12 (`i1` is `I`, no keyword escape; a keyword-named kernel would be reported missing).
- **Sorting.** `List.sortBy`/`List.sortWith` (the kernels) are a stable bottom-up merge sort whose
  comparator call sequence differs from the C++ kernel's `std::stable_sort`; only the template
  `eco.list.sort_with` (`eco.runtime.ListOps.sortWith`) copies native's calls exactly.
- **Step 3 layout.** The Platform kernel classes (`Platform`, `Scheduler`, `Process`) are in
  `eco.kernel.elm`; the scheduler, event loop, effect managers, tasks and flags decoder are in a new
  package `eco.kernel.platform` (`EventLoop`, `Effects`, `Flags`, ...). Ports are deliberately absent
  (`registerIncomingPort`/`registerOutgoingPort` do not exist), so a program with ports fails to link.
  Flags come from `-Deco.flags=<json>` or `-Deco.flags.file=<path>` and are decoded by the registered
  flags type; Array flags are not supported.
- Case tables are generated by `jvm/kernel/tools/gen_case_tables.py` into `CaseTables.java`.
