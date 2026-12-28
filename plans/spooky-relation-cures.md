---
status: done
updated: 2026-12-28
---

# Fix the eight bugs and cure the spooky relations

What this plan leaves out is in `spooky-relation-cures-followup.md`.

**Goal:** an edit in one module no longer changes the code of an unrelated one, and the eight compiler bugs found on the way are fixed.
**Scope:** of the 27 relations, 23 get a full cure, R29 and R42 a partial one, R36 and R44 only a test.
**Evidence:** `design_docs/incremental-builds/15-curing-spooky-relations.md`; patches, reports, cases and bug programs in `experiments/x16-spooky-cures/`. Patch names below are from there.

## How each step is done
- **No stops between stages.** All 26 steps are worked through in order. Results are reported at the end of each stage without waiting for an answer.
- **Rewrite, don't apply.** The prototypes hold test switches and statistics. None of that goes in: no `ECO_CURES`, no `EcoCures.h`, no `test.permutePicks`.
- **Test first.** Each step starts with a test that fails today: a program for a bug, a two-build case for a relation (edit one module, check which others change).
- **Invariants.** Read `design_docs/invariants.csv` before the change, and update the entries named in the step with it.
- **After each step:** elm-tests (front end) or the codegen and C++ tests (back end), the step's cases (a warm build must equal a clean one), and the compiler compiled and compared with the step before.
- **Every third step or so, and at the end of a stage:** `full`, `bootstrap`, the edits in `test/incremental/edits`, and `full-jvm`, because front-end changes reach the JVM back end.
- **Safety.** Git does not work in this container and other work is going on in `/work`. I copy the files I am about to change before each step, and check that nobody else changed them. I commit nothing.

## Stage 1: the bugs
1. **B1, list functions return wrong lists.** `Passes/EcoListTemplate.cpp`: a `::`, self-call or branch made outside the chosen branch is not part of the chain (`walkUnwind` and `walkChain`; switch `47b`). `walkChainQ`, for loops with a "done" flag, lacks the same check and the prototype missed it; it gets it too. Tests: `B1-list.elm`, the 12 functions of `ScratchMany`, one codegen test.
2. **B2, a port program crashes (R51).** Reserve id −1 for "any boxed value" (`c-r51`: `TypeIds`, `Mono`, `SpecCodec`, `SpecState`, `Expr`, `UnitRecord`). Test: a port program with an unused `aa : number -> number`. Raise the cache format version if stored ids change.
3. **B3, `Nothing` becomes `Just ""`.** Add the missing meets, tail-call arguments and values in `{ r | x = .. }`, to `RepresentationMeets.elm`. This is taken out of `a-r28b`; R28 itself waits for stage 4.
4. **B4 and B7, types lost in recursive functions.** `AssignMVarIds.elm`: look up the function's own name, not its group's (`a-r29b`).
5. **B6 and B8, types lost in `let` values.** `Solver/Translate.elm`: if the value's type is still open, translate it once per type of use (`a-r29c`). A value used at two types is then computed once per type, and a `Debug.log` in it prints once per type; this is accepted. A value used at one type is still computed once. Test both. Keep today's form when a use does not fit (records with fewer fields). Check that nested `let`s do not double the work each time.
6. **B5, the wrong record field is read.** Cause unknown. Shrink `B5-field.elm`, follow the record's layout through each phase, then fix. If the fix is large, describe it in this plan before building it.

## Stage 2: the compiler's own output does not change
Pass for every step: its MLIR is byte for byte the same.
7. **R38** (`GlobalOptimize`) and **R46** (`Backend`; CGEN_098): drop a note nobody reads; allow `$hashed` beside other workers.
8. **R54** (`EraseWrappers`) and **R77** (`KnownCtorCase`): keep descriptions only of changed types; always keep the pass's result.
9. **R57** (`TypedDebugValues`) and **R31** (`NullableMaybe`): count `Debug` values per definition; break a cycle at its own first type.

## Stage 3: small, and better or equal
10. **R40 with R41** (`Solver/Monomorphize`, `c-r40b`): constructors get a type without lambda sets, and both filling passes go. MONO_017.
11. **R19** (`Config`: `lss.maxSetSize` 0 to 1; `FreeLocals`), then **R76** (`Translate`, `c-r76`).
12. **R37 (b)** (`Translate`, `b-spine`): no extra versions for list neighbours. LSS_010. Then repeat the **R36** reversal, now with more differing bodies, and keep it as a test. Add a test for **R44**.
13. **R53** (`CafHoist`, `Units`, `e-r53`): name = module + content, kept in that module. CGEN_069, `CafHoistTest`, `UnitsTest`.
14. **R52** (`AbiCloning`, `e-r52`): call the kernel, or a wrapper named after it.
15. **R48** (`EcoToLLVMClosures`): load captures with their true type. **R55** (`EcoGcFreePropagation`, `EcoCapHoistPlan`): make the answer a constant. CGEN_072. Both need the collector fix that arrived on 2026-12-27.
16. **R56** (`EcoUnitPlan`) and **R47** (`EcoListTemplate`): a unit for the `++` helper; fast worker plus small wrapper. CGEN_106, HEAP_040. Test exceptions and deep recursion. Never without step 1.

## Stage 4: how types are stored
Highest risk: a mistake here gives wrong data, not an error.
17. **A safety check first.** A verifier that fails when two views of one value use different forms, run in the tests. It must catch the first, wrong version of R28 (`a-r28`), which passed all 764 programs.
18. **R28** (`EraseWrappers`, `RepresentationChoice`, `a-r28b`): decide per type, not per name. MONO_031.
19. **R27** (`NullableMaybe`, `TaggedUnions`, `a-r30`): fixed words for `Nothing`. MONO_033, MONO_035, REP_CONSTANT_003, HEAP_085. Test `==`, `Dict` and `Maybe (Maybe ..)`.
20. **R29, ports** (`KernelVisible`, `Visibility`, `a-r29`), with `DynamicBuilder.cpp` accepting an erased wrapper by constructor name. MONO_032, PORT tests with a real host.

## Stage 5: cures with a price, all included
Your decision: they go in even if they are slower. I still time each on a quiet machine and report it.
21. **R37 (a)** (`AbiCloning`, `MemberArity`, `b-r37`): a direct call only if the declared type allows one version. LSS_025. Expected: 1,826 of 30,067 direct calls lost.
22. **R45** (`Backend`, `ParamSplit`, `StructReturn`, `e-r45b`): workers decided from the function's own body, both kinds allowed. CGEN_119, `WorkerFactsTest`. Expected: output text +3 %.
23. **R49** (`EcoUnitPlan`, `EcoSplit`): one unit per function in `eco run`, no special inlining limit. CGEN_106, three `unit_plan` tests. Then the special case of step 16 for `++` can go.
24. **R50** (`EcoToLLVMClosures`): entries for 1 to 8 arguments always, except those a lambda already holds. Expected: code +0.5 %.
25. **R42, partial** (`Prune`, `AbiCloning`, `b-r42`): call the copy at the lambda's home. A new invariant next to LSS_008 and a check that all copies capture the same values in the same order.

## Finish
26. All gates once more, all 25 cases on one compiler, and the timings of document 15 repeated. Update documents 14 and 15, the plan's status and the memory notes.

**Done when** every bug program matches stock Elm, all 25 cases but `rename` (R35) leave unrelated modules alone, and all gates pass.
**Not tested here:** macOS and Windows.

## Decided (2026-12-27)
- **B6:** a `let` value used at two types may be computed, and its `Debug.log` printed, more than once.
- **Stops:** none; work through the whole plan.
- **Stage 5:** every cure goes in, even if it is slower.

## Result (2026-12-28)
All steps are built; what they cost and where they differ from this plan is in section 11 of document 15. In short:
- **Bugs:** B1 to B8 are fixed. A ninth was found by the check of step 17 and fixed (`let ( get, set ) = ( .a, .. )`). One form of it, `get` used at two record types, is still open and is in the follow-up plan.
- **Relations:** all 31 programs of the new `relations` gate pass.
- **Speed:** the compiler is 3.5 % faster and its code 0.7 % larger. The stage 5 cures together cost about 0.5 %.
- **Step 23:** every function is its own unit in `eco run` by default. The code that groups functions stays, for measurements.
- **`test.permutePicks`:** existed already. It got one more bit for the R36 test, in spite of "none of that goes in" above.
- **Tests whose expectation changed:** four in `test/eco-mlir`. Two name kernel wrappers. Two were about the argument-count hint for a call that reaches two functions, which step 11 gives up; they are now about a case that still gets it.
- **Old races fixed on the way:** how `eco-run` writes its output; `eco-run`'s cache not storing an entry when another process deletes an empty folder; the test `JitCount/RedirectWithCounters`.
- **Seen, not fixed:** `ECO_VALIDATE_MONO=1` fails on `elm/bytes`, also before this work.
