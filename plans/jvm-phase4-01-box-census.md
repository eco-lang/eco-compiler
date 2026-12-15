---
status: done
updated: 2026-12-13
as_built: >-
  Agent-based, no change to jvm/runtime or jvm/kernel (they were being rewritten by sub-plan 02 at
  the same time). The census is a Java agent, jvm/tools/boxcensus (target jvm-box-census,
  build/jvm/eco-box-census.jar; README there): it rewrites every class under eco/ as it loads and
  counts, exactly (atomic counters) and by call site, every Long.valueOf, Double.valueOf,
  ElmChar.of, Rt.boxInt/Float/Char and new Long/Double, with a cause decided by rule (generated
  code by operand-stack simulation: A1/E1/P1/K1/D1/W1...; S1 shape accessors; KJ kernels by class;
  KI Java-internal tables and formatting; RC closure runtime; RJ runtime). Options census=,
  stacks=, forbid, allow=, limit=, events. So item 1's "route all boxing through Box.of*" is not
  needed: the agent sees every box by construction (except boxes made inside JDK code, documented).
  Item 2 became a report, not a gate: test/scripts/check-jvm-kernel-boxing.sh lists every box site
  of the runtime jar with its cause (the agent's Scan main, ClassFile API rather than javap) as the
  to-do list of sub-plans 04-08. Item 3: run-jvm-e2e.js runs every -- BOXES: test under the agent
  and applies native's verdict (XFAIL-BOXES included) REPORT-ONLY by default; --enforce-boxes
  turns it on (sub-plan 09 flips the default); --box-census writes the tier census
  (build/test-jvm/box-census{,-stress}.tsv, .causes.tsv, .sites.tsv); --box-forbid[=ALLOW] runs
  forbid mode. Item 4: the allow-list is test/jvm/box-allowlist.md (fenced
  box-allowlist runtime/static blocks; runtime allows only W1). Item 5:
  test/scripts/jvm-box-census-static.py (static block: today's causes, each with the sub-plan that
  removes it). Item 6: design_docs/jvm-backend/README.md §5.4; programs outside the runner by
  test/scripts/jvm-box-census-programs.sh compiler|bench and summed by jvm-box-census-report.py.
---

# JVM phase 4 — 01: box census and gates

Parent: [jvm-phase4-00-master.md](jvm-phase4-00-master.md) (G14). Research: `design_docs/jvm-backend/values-and-shapes.md` §8.1, §8.4,
§5; census agent and scripts in `design_docs/jvm-backend/values-and-shapes.md §8.1`.

## Work

1. **Runtime census.** `-Deco.box.census=<file>`: every primitive box made by generated code,
   the runtime or a kernel is counted by site. Route all boxing through counted entry points:
   `Rt.box*` for generated code and a kernel-facing `Box.ofInt/ofFloat/ofChar`; shape accessors
   and factories that box count too. Off by default with no cost on the fast path.
2. **Kernel hygiene check** (`test/scripts/check-jvm-kernel-boxing.sh`): scans kernel and runtime
   class files for `Long.valueOf`, `Double.valueOf`, `ElmChar.of` and autoboxing outside the
   counted entry points and an allow-list of Java-internal uses, so no box escapes the census.
3. **Runner.** `run-jvm-e2e.js` enforces `-- BOXES: n` and `-- XFAIL-BOXES:` with native
   semantics (read `test/CheckPatterns.hpp` and the native harness); `--box-census` writes a
   per-test and per-cause summary for a whole tier.
4. **Forbid mode.** `-Deco.box.forbid=true` throws on a box whose cause is not on the allow-list
   (`test/jvm/box-allowlist.md`: each entry with its reason). The list starts with
   what is legitimately unavoidable and shrinks as the phase proceeds.
5. **Static census** (`test/scripts/jvm-box-census-static.py`, from RB's `census_static.py`):
   counts box and unbox calls in `--emit=jvm-mlir` output by cause, over the compiler and the
   corpus.
6. **Baseline.** Run all three (static, run-time, BOXES tests) on today's tree and record the
   numbers in `design_docs/jvm-backend/README.md §6.4`.

## Done when

The census reproduces RB's baseline within noise; the kernel check passes with its allow-list;
the runner reports which BOXES tests pass (2 of 33 expected today); all regression gates
unchanged.

## Owner

One agent: `jvm/runtime` boxing entry points, `test/scripts`, the runner.
