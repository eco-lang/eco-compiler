# Track d: six relations made by the C++ back end (R47, R48, R49, R50, R55, R56)

Paths are under `/work/runtime/src/codegen/` unless they start with `/`. MEASURED = I ran it. READ = read in the source. ESTIMATE = neither.
"Unit" is the piece of a program that `eco run` turns into one object file. An object is reused when the text of its unit has not changed.

## 0. Summary

All recommended cures together make the compiler's code 1.78 % larger and its stack maps 0.06 % larger (MEASURED).
All cures are built, in one binary, each behind its own switch (`ECO_CURES=47,48,...`). With all of them on, all seven cases (`unwind`, `mismatch`, `solo`,
`solo2`, `shape2`, `veq4`, `append`) change machine code **only in the edited module C**, plus new objects for things C newly uses.

| row | cure in one line | tried? result | what it costs | remaining spookiness |
|---|---|---|---|---|
| R47 | Split the function: a worker with the fast body, and a small function of the old name that calls it. Callers are never changed | yes, effect gone. **Needs the bug fix in section 1 first** | compiler code +0.003 %; 86 list functions fast instead of 30 | none |
| R48 | Load a captured value with its true type | yes, effect gone | compiler +0.80 % code; 1,298 more functions covered, 1,369 more known not to collect | none seen: 0 wrong-type calls left |
| R49a | One function per unit | yes, effect gone | `eco run`: about 9.5 % more units, up to 10 % more object bytes; `eco make`: nothing. **Speed and start-up not measured** | none |
| R49b | Drop the "only one caller" inlining permit | yes, effect gone | compiler code -0.11 %; speed not measured | none in `eco run`; in `eco make` see R49 |
| R50 | Always make the entries for 1 to 8 arguments | yes, effect gone | compiler code +0.48 %, stack maps +1.05 % (switch `50l`) | none for the entries. That f's closure code exists at all still depends on someone using f as a value (new objects only) |
| R55 | The flag is a constant | yes, effect gone (24 of 24 objects rebuilt becomes 1 of 24) | compiler +0.56 % code, -0.99 % stack maps, 656 more functions known not to collect | none |
| R56 | Never put the shared `++` helper in a caller's unit | yes, effect gone | nothing measurable | none |

**Final tests** (MEASURED), with the recommended set `ECO_CURES=47,47b,48,49u,49s,50l,55,56`, built on the sources of `/work` as they are today:
- 943 test programs, normal run, and again at -O2 with a very small nursery and the stack-walk check: no new CHECK failure. Two programs differ from the reference
  (`PolymorphicLocalBoxedIntTest`, `...ChoiceTest`). They crash in the reference as well and print stack addresses; they differ in the same way with all cures off. 1 of the 943 did not run, with or without cures.
- All seven cases: only C changes, at -O0 and at -O2 (`prove4.txt`).
- `test/codegen`, 428 files: 4 fail with the unchanged back end too (my FileCheck is version 14). The cures add 3, which pin today's grouping (R49a). A fourth, `gcfree_plan_basic.mlir`, pinned the old flag of R55; I loosened that line in my copy.

The sizes below were measured before four files changed in `/work` at 17:31 today. Before and after come from the same sources, so the differences hold.

## 1. A wrong-code bug in today's compiler, found on the way

**Today's compiler gives wrong answers for some ordinary list functions.** MEASURED with the unchanged `/work/build/.../eco-run`, checked against stock Elm 0.19.1.

```elm
f xs = case xs of                          p acc xs = case xs of
    [] -> []                                   [] -> acc
    h :: t ->                                  h :: t ->
        let rest = f t in                          let r = h :: acc in
        h :: (if modBy 5 h /= 0 then rest else []) p (if modBy 3 h == 0 then r else acc) t
```

| call | right (stock Elm) | Eco today |
|---|---|---|
| `f (List.range 1 12)` | `[1,2,3,4,5]` | `[12,11,10,9,8,7,6,5,4,3,2,1]` |
| `p [] (List.range 1 9)` | `[9,6,3]` | `[9,8,7,6,5,4,3,2,1]` |

- **Cause.** The list-builder rewrite replaces each `::` by "push on a side stack". It assumes that a `::` or a self-call whose result is used in one branch is also *made* in that branch.
  Here the `let` makes it before the branch, so it is pushed whichever branch is taken, or in the wrong order. The source comments say so (`Passes/EcoListTemplate.cpp`, `walkChain`, `walkUnwind`), but nothing rejects it.
- **It is spooky too.** By R47 the first form is rewritten only if nobody uses the function as a value. So using it as a value *elsewhere* changes its *answer*:
  in `bug/src/ScratchOnce.elm` a function `k` prints `[1000,1,2000,2,3000,3,4,...]`; add `List.map (\q -> q [1,2,3,4]) [ k, f ]` to `main` and it prints the right `[1,2,3,3000,4,...]`.
- **Fix, built (switch `47b`), about 10 lines.** A `::`, self-call or branch made outside the branch that uses it is not part of the chain. All 13 lines of a new test that stock Elm can print
  (`bug/src/ScratchMany.elm`, 12 list functions) then equal stock Elm; without it 2 are wrong, and with R47's cure alone 3. The test programs still pass with the fix. None of them catches the bug.
  (Stock Elm overflows its stack on the 14th line, `big`; there Eco's sum and count are right by hand calculation.)
  In the compiler's own code the number of rewritten functions and loops is the same with and without the fix (86 and 56), so it probably does not hit the bug (weak evidence).
- **I recommend this fix whatever is decided about R47.**

## R47. Using a list function once as a value switches off its fast form for everyone

**Example.** `b k n = if n <= 0 then [] else (n * k) :: b k (n - 1)` in module H. B calls `H.b 3 n`. Then C is edited to say `[ H.b, other ]`. `H.b` and `B.x` get other machine code.

**Why it happens.** The fast form pushes each element on a side stack; the outermost caller turns the stack into one list at the end. It saves building the list cell by cell.
But the fast `H.b` no longer returns a list. So every caller must be changed to "mark the stack, call, collect". A caller through a function value cannot be changed, so one such use forbids it
(`Passes/EcoListTemplate.cpp:1099-1195`, `decideUnwind`; for a program in fragments, `UnwindExchange` in the same file).

**The spooky question.** "Is every use of `H.b`, in the whole program, a plain direct call?"

**Cure (switch `47`).** Ask only about the body. Rename the fast body to `H.b$push`; its self-calls go there. Make a new small `H.b` with the old meaning: mark, call `H.b$push`, collect.
Every use of `H.b`, direct or as a value, stays right. About 25 new lines (`splitUnwind`). `decideUnwind`, `noteUnwindUses` and `UnwindExchange` can then be deleted; I left them in, unused.

Alternatives: *make both forms* (double code, and callers still have to choose); *front end announces the form in the interface* (works, but moves a back-end detail into the front end for no gain).

**Tried?** Yes. `H.b` and `B.x` no longer change (MEASURED). With this cure alone `A.main`'s lambda still changes, through `List.concat`: that is R49a, and goes with it.

**Cost.** One more call per use from outside, not per element (READ). MEASURED, whole compiler: code +0.003 % (1,200 bytes); 86 functions rewritten instead of 30; the binary has 31 more functions; 502 differ in size.
Test programs: rewritten functions go from 2 (in 1 program) to 20 (in 14 programs), because today's question often says no (MEASURED).

**Risk.** It makes more functions fast, so it makes the bug of section 1 easier to hit. **Do not take `47` without `47b`.**
Touches HEAP_040 (mark and collect must pair up): the wrapper marks and collects in one straight line, and the tests with a tiny nursery and stack-walk check pass.
I did not test an exception or a very deep recursion in the worker; both behave as in today's fast form as far as I can read.

## R48. `H.mk s` instead of `\k -> H.mk s k` changes every caller of H.mk

**Example.** C is edited from `each (\k -> H.mk s k) xs` to `each (H.mk s) xs`. `H.mk` and `B.x`, which only calls H.mk, get other machine code.

**Why it happens.** When the compiler knows which function a closure holds, it calls it directly and loads the captured `s` from the closure itself. It loads `s` as a plain 64-bit number, though `H.mk` takes a heap pointer
(`Passes/EcoToLLVMClosures.cpp:1258-1291`, `emitFastClosureCall`). So the call has the wrong type. The analysis then says "called in a way I do not understand" (`Passes/EcoSymbolGraph.cpp:108-138`, `CallMismatch`)
and takes `H.mk` out of the plan (`Passes/EcoCapHoistPlan.cpp:301`). That plan is FOR checking the free memory once in the caller, instead of at each allocation in `H.mk`.

**The spooky question.** "Does anyone in the program call `H.mk` with another type?" The answer is yes only because of our own sloppy load.

**Cure (switch `48`).** Load each capture with the type the function declares: heap value as heap pointer, Char as 32 bits, Float and Int as now. 8 lines, one function.

Alternatives: *teach the analysis to accept the mismatch*: the wrong call stays, and the raw number is invisible to the collector. *Take every function used as a value out of the plan*: still a whole-program question.

**Tried?** Yes. Only `C.y` and new objects change (MEASURED). In the compiler, functions called with a wrong type fall from 4,188 to 0; in the test programs from 46 to 0.

**Cost.** MEASURED, whole compiler: code +0.80 %; stack maps the same; functions under the memory plan 7,183 -> 8,481; functions known not to collect 13,486 -> 14,855.
2,459 functions vanish and the rest grow: LLVM can now inline calls whose types agree. Speed: not measured, likely better (ESTIMATE).

**Risk.** Low: it follows CGEN_CLOSURE_005, whose verifier already demands that these types agree. The new load is the safer one, because the collector sees it.
More functions fall under the plan (CGEN_074), so a bug there is met more often. One such bug was fixed in `/work` at 17:31 today (`EcoBackend.cpp`, `callMayReachCollection`): **take R48 and R55 only together with that fix.**

## R49. A second caller separates a function from its first caller

**Example.** Only `B.go` calls `H.g`. Then `C.go` calls it too. `B.go` is compiled again and `H.g` gets an object of its own.

**Why it happens.** Two separate rules.
- **R49a, grouping** (`EcoUnitPlan.cpp:129-200`): in `eco run`, a function with one caller is put in that caller's unit. FOR: fewer objects, and LLVM sees both.
- **R49b, inlining permit** (`EcoSplit.cpp:444-480`): a small function that cannot collect and is called from one place gets a high inlining limit. FOR: its body then exists once anyway.

**The spooky question.** "Is there exactly one caller (R49a), one call (R49b), in the whole program?"

**Cure.** R49a, switch `49u`: every function is its own unit. R49b, switch `49s`: no permit; LLVM's normal limit decides. Both are needed: at -O2 `49u` alone leaves 2 or 3 objects changing. Both are deletions of code.

Alternatives, all built:
| switch | what | why not |
|---|---|---|
| `49m` | group only within one Elm module | half the extra objects. But a new specialisation of a function, asked for by another module, can be a second caller inside the module. That is less spooky, not cured (READ) |
| `49f` | join a lambda only to the function it was lifted from | not spooky; almost as many units as `49u` |
| `49t` | permit for every small function, by size alone | not spooky; compiler code +2.45 % at limit 500 (MEASURED) |

**Tried?** Yes, with both switches: only `C.go` changes, 1 object instead of 3 (MEASURED).

**Cost.** MEASURED:
| | today | `49m` | `49f` | `49u` |
|---|---|---|---|---|
| units, whole compiler | 88,764 | 93,824 | 96,603 | about 97,200 (one per function, READ) |
| units, 64 test programs | 498 | 601 | 641 | 659 |
| object bytes at -O0 / -O2, same programs | 2.06 / 1.46 MB | +4.7 / +6.2 % | +6.7 / +8.9 % | +7.7 / +10.3 % |

Machine code itself stays within 0.3 %. `49s` makes the compiler 0.11 % *smaller* (146 functions differ). `49u` does nothing to `eco make`.
**Not measured, and it matters:** start-up time of `eco run`, and speed: calls between units go through a slot (places that load one, 64 programs at -O2: 459 -> 612).

**Risk.** None for correctness: both forms exist today (`ECO_JIT_UNIT_MAX_OPS=1` gives `49u`). CGEN_106 describes the grouping and must be rewritten; three FileCheck files pin it (`unit_plan_cap`, `unit_plan_certain`, `unit_plan_sole_caller`).
`eco make` cuts the program into partitions by other whole-program rules (BE-21, BE-22). I did not touch those.

## R50. The first unknown call with n arguments adds an entry to closures of other modules

**Example.** B uses `k : Int -> Int -> Int -> Int` as a value. C, until now calling unknown functions with 1 argument, now calls one with 2: `f n 1`. B's closure of `k` gets a new entry function and another table.

**Why it happens.** A closure of `k` can carry, for each n, an entry "call me with n more arguments". An unknown call jumps there at once instead of taking the slow general path.
To save code, an entry is made only if some call of that shape exists (`Passes/EcoToLLVMClosures.cpp:1696-1735`, `satSigPresent`), and only for argument counts that some closure of `k` can still lack (`minCaptured`, `Passes/EcoToLLVM.cpp:884-930`).

**The spooky question.** "Does any unknown call in the program pass n arguments of these kinds?" And: "What is the fewest arguments anyone has already given to `k`?"

**Cure (switch `50l`, recommended).** Make all entries for n = 1 up to the smaller of `k`'s argument count and 8 (no call site asks for more than 8). For a lambda, leave out the counts it has already captured: its own module fixes those.
Two lines change; the scan for call shapes can go. Switch `50` is the same without the exception for lambdas.

Alternatives: *no entries* (every unknown call slow); *fill the table when the program starts* (no code changes, but the entries still have to exist, and start-up pays).

**Tried?** Yes. B's and other old objects stay; only C and new objects for `C.q` change (MEASURED, both switches).

**Cost.** MEASURED:
| | today | `50l` | `50` |
|---|---|---|---|
| units, whole compiler | 88,764 | 93,653 (+5.5 %) | 116,958 (+32 %) |
| object bytes, 64 test programs, -O0 / -O2 | | +6.8 / +7.6 % | +10.0 / +12.2 % |
| code of the compiler (`eco make`) | | +0.48 % | +5.71 % |
| stack maps of the compiler | | +1.05 % | +9.42 % |

So `50` without the exception for lambdas is too dear.

**Risk.** Low. An entry that nobody calls is only dead code, and a missing one falls back to the slow path today.
What remains: a function gets closure code at all only when somebody uses it as a value (BE-12). That adds objects; it does not change old ones.

## R55. The first `==` on functions flips a flag in every unit

**Example.** C compares two functions with `==` for the first time. All 24 of 24 objects are compiled again, though no other module changed.

**Why it happens.** The back end keeps one bit: "comparing two values never starts a collection" (`veq`). It is FOR knowing that a function with `==` cannot collect, which makes its callers cheaper.
The bit is set if the program *declares* the comparison helper `Elm_Kernel_Utils_equal` (`Passes/EcoCapHoistPlan.cpp:231-236, 389-401`, `Passes/EcoGcFreePropagation.cpp:221-225`), which happens only for odd comparisons.
It is then stamped on every unit (`EcoSplit.cpp:648-658`).

**The spooky question.** "Does this program contain a declaration of the helper?" That has nothing to do with whether the helper collects.

**Cure (switch `55`).** The bit is always yes: the front end's table already says the helper never collects (`/work/compiler/src/Compiler/IR/Kernel/Facts.elm:501`). The escape switch that turns kernel facts off still turns it off. Two lines, plus one so that the second pass reads the first one's answer.

Alternative: *always no*. Also stable, but loses speed. *Stamp only units that compare*: the bit would still flip for them.

**Tried?** Yes: 1 object of 24 changes, `C.y` (MEASURED). None of 764 test programs had the bit set before, so this path was hardly tested until now. They pass with it, also with a tiny nursery.

**Cost.** MEASURED, whole compiler: code +0.56 %, stack maps -0.99 %; functions known not to collect 13,486 -> 14,142; 1,581 functions differ in size.

**Risk.** The helper must really never collect. The table says so and cites the code; it uses C++ vectors, not the Elm heap (READ). Invariant CGEN_072 mentions the bit.
See R48 for the fix in `/work` that must come first. One FileCheck file (`gcfree_plan_basic.mlir`) needs `veq=0` changed to `veq=1`.

## R56. The first `++` on lists moves a shared helper out of another module's unit

**Example.** Only B uses `++` on lists. C starts to use it. `B.x` is compiled again.

**Why it happens.** `a ++ b` calls a helper that the back end makes once per element kind, `__eco_list_append_k0` (`Passes/EcoSpanTemplate.cpp:2165-2217`). With one caller, the grouping of R49a puts it in that caller's unit.

**The spooky question.** "Is B the only one who uses `++`?"

**Cure (switch `56`).** The helper always is its own unit. One condition in `EcoUnitPlan.cpp`. `49u` includes it; `56` is needed only if you keep some grouping.
Alternative: *one copy per module*: more code, no gain.

**Tried?** Yes: only `C.y` changes (MEASURED).

**Cost.** One more object in a program where one function uses `++`. No change of size in the 64 test programs (MEASURED). `eco make` is not affected.

**Risk.** None found. CGEN_106 needs a sentence.
What remains: the helper exists only if someone uses `++`. That adds an object; it changes no old one.

## 2. What I recommend, and in what order

1. **`47b`**, the wrong-code fix, now.
2. `48`, `55`, `56`: small and local. On top of today's `EcoBackend.cpp` fix.
3. `47`, together with `47b`.
4. `50l`, and `49s`.
5. `49u`: after you have timed the start-up of `eco run`. If it is too slow, `49f` is also free of spookiness but saves little.

## 3. Not checked

- No speed and no compile time, by your rule. `49u`, `49s` and `50l` need it most.
- Not run: the full test target, the C++ unit tests, the compiler compiling itself with a cured back end, macOS and Windows, the JVM back end (which does not use this code).
- The validators (`ECO_GCFREE_VALIDATE`, `ECO_CAPHOIST_VALIDATE`) were on in one run of the 764 programs. I did not verify that they act inside `eco run`'s units.
- The seven small cases prove the effect gone for those edits. They do not prove that no other edit can cause it.
- Other relations that my extra cases still show with all cures on, and which are not my rows: `leaf`, `import`, `budget`, `budget2` (facts that follow the calls: whether a callee collects, how much memory it needs).

## 4. Files

- `/tmp/fix/d/changes.patch`: 7 files, against `/tmp/ic/tree`; it applies without conflicts to `/work` as of today. A prototype: with `ECO_CURES` unset nothing changes.
- `/tmp/fix/d/bug/`: the wrong-code programs. `bug/many.sh RUN CURES` compares with stock Elm.
- `/tmp/fix/d/tree/build-native/runtime/src/codegen/eco-run`: the final build, on today's sources. `eco-run-1`: old sources, without `47b`.
- `prove.py` (cases), `run_e2e.py`, `lit.py`, `size.sh`, `jitsize.py`; outputs `prove1.txt` (each cure alone), `prove4.txt` (final), `after.out` (final tests), `size/all.txt`, `jit.out`, `plan/`.
