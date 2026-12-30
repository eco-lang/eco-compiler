# Track hunt (HU-): relations found by experiment, 2026-12-27

Compiler: `/tmp/ic/bin/eco-cur` (source of 2026-12-27). All runs `--optimize --debug` unless said otherwise. Everything is in `/tmp/rel/hunt/`.

## 1. Numbers

Zoo: 42 modules in 19 clusters that do not import each other. Generator: 49 edit operators (41 keep the behaviour).

| run | what | edits | built | failed to compile |
|---|---|---|---|---|
| c1 | `Main` holds a list of functions, one per cluster | 980 | 889 | 91 |
| d2 | `Main` calls each cluster directly | 735 | 662 | 73 |
| v1 | as d2, development mode | 245 | 223 | 22 |
| s1, s0 | base = 1 to 4 random clusters; edit = an operator, or one more cluster | 624 | 576 | 48 |
| t1, d0, d1 | trial runs | 140 | 130 | 10 |
| **sum** | | **2,724** | **2,480** | **244** |

- **warm != clean: 0** of 2,480. Also 0 in two chains of 80 edits on carried caches, 72 A->B->A returns, and the channels of section 5.
- **Program output**: compared with stock Elm where it changed or could change. 2 bugs found, both local, not relations (section 4).
- **Edits that generate a unit outside the edited modules and their direct importers:** 867 of 2,480 (35 %) without the pool units (`typedesc#`, `hoisted#`); 1,013 (41 %) with them. Mostly package units. c1 inflates this (its `Main` makes one lambda set of all clusters) and so does s1 (one edit in three adds a whole cluster).
- **Edits that reach another cluster** (no shared module, packages not counted): d2 9 of 662, s1 20 of 555.
- **Generated units that came out byte-identical:** 703 of 8,971 (7.8 %).
- **Modules compiled again:** only the edited ones and their importers, in all 2,329 edits of c1, d2, v1, s1.
- Not counted: run t0 (its 45 "bugs" were an error in my harness) and `d2-old`.

Added-module test (does an unrelated module change another module's code?), on the repository's own test modules, in groups:
| run | additions | interference |
|---|---|---|
| g1, g2, g11: units of the other project modules (all warm == clean) | 796 | 4: **HU-02** 2, MO-01 1, `Maybe String` stops being nullable 1 (OP-6 or HU-03, not separated) |
| fsp2: function by function, packages included, 60 groups | 840 | 7: forwarder election (OP-13) 4, `Maybe String` not nullable (OP-6 or HU-03) 2, **HU-02** 1 |

The OP-13 rows are assigned from the text (the callee of `eco.list.foldl` / `eco.array.foldl` changes to a smaller symbol), not traced.

## 2. Frequency per mechanism

Runs d2, v1, s1, d0, d1 (1,482 built edits; c1 lacks the detail). An edit can be in several rows. Classes come from the slice dump, so one row can hold several relations of the other lists.

| edits | share | effect | relations |
|---|---|---|---|
| 475 | 32.1 % | a `typedesc#` pool unit | CG-20 |
| 303 | 20.4 % | a new instance in a package or imported unit | MO-08, CG-16, CG-17 |
| 162 | 10.9 % | a `hoisted#` pool unit | CG-18 |
| 125 | 8.4 % | importer, bytes differ | direct (CG-1, CG-23, inlining) |
| 96 | 6.5 % | far unit generated, bytes identical | OP-2, OP-5 / FE-25, CG-13 |
| 79 | 5.3 % | instance renamed, same type, other lambda-set members | MO-02 to MO-06, CG-1; HU-01 in c1 |
| 55 | 3.7 % | instance at a changed type | CG-1 |
| 49 | 3.3 % | instance gone | MO-09, OP-18 |
| 41 | 2.8 % | code of an existing far function changed | OP-5, MO-01, HU-02, HU-03 |
| 35 | 2.4 % | importer generated, bytes identical | CG-13, CG-27 |
| 14 | 0.9 % | only facts or names of a callee changed | CG-3, CG-14 |

All 20 cross-cluster cases of s1 are the first erasable wrapper or similar "first of a kind" switch (OP-5 / FE-25): 19 gave identical bytes in every unit of the other clusters, 1 also changed `BytDec` (adds `Unfixed`; not reduced, it fits HU-02 or HU-03).

## 3. New relations

| id | relation (X <= Y) | path | trigger edit -> what is redone | kind | stabiliser and its cost | mark, file:line | old id |
|---|---|---|---|---|---|---|---|
| HU-01 | key, so symbol, of a function `C.f` used as a value <= the names of the other functions named **before** it in the same list (or branches) | a third module A lists both; C and B need not know each other | A renames `B.f` or reorders `[ B.f, C.f, D.f, E.f ]` -> S and U of C, D, E, though none was edited; the same function can get two specs | ARTIFICIAL | Write the function's own member on its own arrow and drop what the list added. Looks small. NOT tried; I did not prove that no body needs the wider set (a function that passes itself on is the case to check). Output changes once; warm == clean holds | PROVED `list1r`, `listswap`; cause READ: `Monomorphize/Solver/Translate.elm:4494` keeps a set that is already there | extends MO-25 ("self") |
| HU-02 | code of a Bytes decoder `B.d` <= is there **any** `case` on a known constructor anywhere that gets folded | nothing but the same program | D gets `case Just n of ..` (or `Maybe.withDefault 0 (Just 42)`) as the first or last such place -> U of B, bytes differ: `eco.construct.custom` <-> `eco.make.custom` | ARTIFICIAL | Keep the rewritten nodes whenever a node changed, not only if something was folded. Free; output changes once; warm == clean holds | PROVED `hollow`, `knownbytes`, zoo d2 #437, #599, v1 #159, and in the repository's own test modules: `IntegrationBinaryProtocolTest` + `MaybeWithDefaultTest`; `EncodeMappedLambdaNestedTest` + `LetNumberUnionBranchTest` or + `EmbeddedNothingInCustomTypeTest` (control: + `BoolShortCircuitTest`, no effect); `MonoOpt/KnownCtorCase.elm`, end of `run` (`if opts.fold && stats.folded > 0`) | new; opt section 4 says this pass reads one spec |
| HU-03 | nullable form of `Maybe String` everywhere <= does a value of it meet an **open type variable** anywhere | shared type instance only | `C.find` calls itself inside a closure taken out of a list; the solver then makes a spec at `Maybe t0` -> U of B, of `elm/core:Maybe` and of type descriptors; each `Just` allocates again | REPRESENTATION | Convert where the two views meet, or give the closure's call its real type. Cost: a converter per meeting; not measured | PROVED `meet3`, controls `meet1`, `meet2` without effect; zoo d2 #291; `MonoOpt/NullableMaybe.elm:525-550`, `:573` | OP-6 has ports, flags and kernels; OP-4 has type variables, for erasure only |

**HU-01, detail.** List elements are unified left to right and each reference is filed at once, so element k is keyed by the first k names. In an `if` the direction is reversed. In the zoo, `FunUse.results = impl` (c1 #406) renamed `results` in 13 other modules and `BytUse.results = impl` (#504) in 10. I could not repeat this alias form in small programs (`list1`, `list3`, `listtup`: C, D, E unchanged), so only renaming and reordering are proved in small. In the compiler's own state file, 54 of 58,383 specs have another named function on their own arrow, so it is rare there (lambdas not counted).

**HU-02, detail.** The pass also floats a `let` out of a constructor argument. It returns the old graph when nothing was folded, so this floating is lost for the whole program. Only Bytes decoders showed it; my own decoder type (`v5.py`) and a record-like type (`known`) did not.

## 4. Two compiler bugs found on the way (local, not relations)

Valid Elm, right with stock Elm, wrong in Eco. Single-module programs in `bugs3.py`; no other unit is needed.
1. `power : number -> Int -> number` with `let v = if n <= 0 then 1 else b * power b (n - 1) in v`, used at Float: the compiler crashes, `coerceResultToType: cannot coerce i64 to f64`. Without the `let` it is right.
2. `succeed a = let v = State (\s -> ( a, s )) in v`, run with an Int state: the program aborts, `FATAL: a boxed Int was created (REP_BOX_002)`. Without the `let` it is right.

Known causes seen again: a type annotation such as `BankT.label` narrowed to `Float` crashes the compiler (c1 #626, s1 #466; not checked against stock Elm; the sibling case c1 #38 also crashes stock Elm). c1 #758 compares functions with `==`: stock Elm throws, Eco returns a value.
MO-01 can also change how `Result x String` is stored, not only `number` code.

## 5. Channels tested one by one (warm == clean in all)

| channel | result |
|---|---|
| file times: touched, older, newer, equal time and size with other text | right; a touch generates 0 units |
| project moved; source directories swapped; file moved to another source directory | 0 units; the last compiles all 42 modules |
| `elm.json`: other json version, unused packages added, reformatted, reordered | output equals base, 0 units, 42 modules compiled (FE-21) |
| `--optimize`, `--debug`, development mode switched to and fro | right; 0 units on return |
| settings: inline limits, eta, cafMemo, tagged, nullable, eraseWrappers, `mono.lss` | all 97 to 99 units and 42 modules; 0 units on return to the default |
| other entry, two entries, entry path form, other output name | right; path form and output name: 0 units (MO-32 for the entry) |
| module renamed; another module later under the old name with the old file time | right; the old `.ecot` file stays |
| 256th spec of a module | the bucket splits (CG-15) |
| build killed at a random moment, 10 times, then built again | right |
| random cache files deleted, 40 times | 8 times (20 or 142 files deleted) the build stops with "eco-stuff corrupted"; never a wrong output. With some files gone it recovers |
| four clean builds of one program | identical |

`mono.cse` off and unknown keys changed nothing. `borrow` was rejected in the form I wrote.

**Looked for, not found:** an effect of module order in `Main` other than MO-01; an effect of edit history; an effect of path, time or output name on the bytes; compilation of a module beyond the direct importers.

## 6. Not covered

- Back-end work (B): I compared fragments, not objects.
- `borrow`, `hoist` off, JVM, ports with JavaScript, effect managers written by the user, packages edited in place, cycles between packages.
- MO-16, OP-8, OP-11, OP-12, OP-14 to OP-17, CG-4 to CG-8: none was identified in the runs. I did not classify every changed far function by hand, so this is not evidence that they are rare.
- The zoo already has nearly every feature, so it hides "first of a kind" effects. s1 and the group runs are the only cover for that.
- Programs are small. Rates for the compiler's own source will differ.
- The groups exclude 35 test modules that fail to compile alone in my setup.
- HU-01: other contexts (record fields, `case`) not tried. In `twoargs`, swapping two arguments of one type variable also changed which specs exist, not analysed.
