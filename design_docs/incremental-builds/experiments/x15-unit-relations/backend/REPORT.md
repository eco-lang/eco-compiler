# Back end: every way in which unit X depends on something in unit Y

Track `backend`, ids `BE-n`. All paths are under `/work/runtime/src/codegen/` unless they start with `jit/` (`/work/runtime/src/jit/`).
"Unit" is a lazy-JIT code unit (`eco run`) or an AOT partition. "Fragment" is one MLIR module of the front end's bundle.

Marks: **PROVED(case)** = base and edit were built and compared; run `cd /tmp/rel/backend && python3 prove.py <case>` (cases in `cases.py`).
**READ** = read in the source, not run. **SUSPECTED** = neither.
In all proof cases A imports B and C, B and C do not import each other, and only the module named as the trigger is edited.
The comparison is disassembly plus relocations of each function, at tier 0 (-O0), tier 1 (-O2) and level -O2; object-cache keys come from `ECO_RUN_CACHE_REPORT`.

## 1. Most important findings

1. **AOT (`eco make`) reuses nothing in the back end.** Every partition is lowered again into temporary files, whatever changed. All relations below matter for AOT only if objects are to be reused.
2. **`eco run` reuses objects by the digest of each unit's module**, so each relation below costs exactly the units whose module text it changes. The whole-program passes, the unit plan and the digest of every unit module are redone after any edit.
3. **One `==` on functions anywhere re-keys every code unit (24 of 24) (BE-1).** Artificial; the cure costs nothing.
4. **`(\k -> H.mk s k)` changed to `(H.mk s)` in C changes the code of `H.mk` and of B.x (BE-2).** Artificial: a call emitted with the wrong argument type. In a cut-off dump of the compiler, about 3,400 functions are called this way (see 7).
5. **The first `++` on lists in C changes B.x (BE-3)**, because both use one generated helper. B and C share no Elm function.
6. **A second caller changes the first caller**: unit membership at every level (BE-4), and the "solo" inline stamp at -O2 (BE-5).
7. **A function used as a value in C changes every direct caller of it (BE-6)**, through the list-builder licence.
8. **A budget attribute that lowering does not need re-keys units whose object stays the same (BE-8).** Artificial.
9. The semantic chains (gc-leaf, budget, imported bodies) are real and go callee to caller over any distance (BE-7, 9, 10).

## 2. Relations

M/S are never caused by the back end. "B" = a unit is lowered again; "solved" = only a decision is computed again.

| id | relation (X <= Y) | path | trigger -> redone | kind | stabiliser and cost | mark, file:line | old |
|---|---|---|---|---|---|---|---|
| BE-1 | Flags `eco-cap-plan`/`eco-gcfree-plan` in **every** unit, and leafness of every value-equality site <= whether `Elm_Kernel_Utils_equal` is *declared* anywhere | only being in one program | first/last `==` on functions -> B for all units | ARTIFICIAL | Make the bit constant (the kernel table already says it cannot collect). No cost; value equality then always gets no statepoint | PROVED(veq4). `Passes/EcoCapHoistPlan.cpp:231-236,389-401`; `Passes/EcoGcFreePropagation.cpp:221-225`; copied by `EcoSplit.cpp:648-658` | B-17 |
| BE-2 | f's cap coverage and gc-leaf bit, then all callers of f <= a call of f through a constant pointer of another type | shared callee | lambda -> partial application with a boxed capture -> B for f and its callers | ARTIFICIAL | Load a boxed capture as a pointer, so that the types match. Small change; not tried | PROVED(mismatch). `Passes/EcoToLLVMClosures.cpp:1258-1291`; `Passes/EcoSymbolGraph.cpp:108-138`; `EcoCapHoistPlan.cpp:301` | B-2, B-3, B-4 |
| BE-3 | X's unit members <= use of a generated helper `__eco_list_append_k<k>` by Y | only being in one program | first `++` on lists in Y -> B for X | ARTIFICIAL | Never group a generated helper with a caller. One more call through a slot | PROVED(append). `Passes/EcoSpanTemplate.cpp:2165-2217`; `EcoUnitPlan.cpp:129-145` | new |
| BE-4 | Members of X's unit <= the number of functions that call g, whether g is named otherwise, and sizes (cap 1024 ops) | shared callee | second caller of g -> B for the first caller, at -O0 too | OPTIMISATION | Group by facts of g's own module only, or one function per unit. Cost: more objects and slot calls; not measured | PROVED(solo, append, unwind). `EcoUnitPlan.cpp:129-145,163-200` | new |
| BE-5 | g inlined into its only caller X <= no second call of g in the program | shared callee | second call of a gc-leaf g -> B for X (-O2 only) | OPTIMISATION | Decide from g's size only. Loses the inlining of large single-use functions | PROVED(solo2, see 3.3). `EcoSplit.cpp:107-114,444-472,574-590` | new |
| BE-6 | Body of cons builder f **and all its callers** <= every use of f is a plain direct call | shared callee, both directions | f used once as a value -> fragments of f and of its callers, and their units, B | OPTIMISATION | Keep f and add a rewritten copy for direct callers. Cost: code size, and two bodies to keep | PROVED(unwind). `Passes/EcoListTemplate.cpp:1099-1165,1172-1195`; `EcoProgramParts.cpp:553-592` | B-30 |
| BE-7 | X's reserve size, checked or unchecked allocation <= callee's budget and coverage | callee to caller, any distance | leaf function allocates 24 bytes more -> B for callers up to the first that is not covered | OPTIMISATION (essential once made) | Round budgets up to classes (fewer changes, some wasted nursery). Cannot be made fully stable | PROVED(budget, budget2). `Passes/EcoCapHoistCore.cpp:199-262`; `EcoBackend.cpp:4427` | B-5 to B-9 |
| BE-8 | X's **key** <= X's own budget number, though X's code does not use it | as BE-7 | as BE-7 -> B for X, object identical | ARTIFICIAL | Leave out of the digest what lowering ignores: the number on a covered definition. Declarations must keep it. Cheap; the owner's check must read it elsewhere | PROVED(budget2; see 3.4). `EcoCapHoistPlan.cpp:374-384`; `jit/EcoUnitDigest.h:42-47` | new |
| BE-9 | Statepoint at X's call <= callee cannot collect; also <= X's and callee's coverage | callee to caller, any distance | a leaf starts to allocate -> B for all callers up the chain until one is already not leaf | OPTIMISATION (essential once made) | None. Early cut-off already holds: the chain stops where the bit does not change | PROVED(leaf). `EcoGcFreePropagation.cpp:250-311` | B-10 to B-13 |
| BE-10 | X's module <= **bodies** of small callees: `$cap` up to 64 instructions, gc-leaf up to 128 ops, transitively | callee to caller, through small functions | a constant changed two calls away -> B at -O2, nothing at -O0 | OPTIMISATION | Import depth 1, or none (tier 0 does this). Cost: speed of hot code | PROVED(import). `EcoSplit.cpp:385-398,1320-1335`; `EcoBackend.cpp:5233` | B-19, B-20, B-22 |
| BE-11 | `$sat` entries and the descriptor of a closure of X <= argument shape of some indirect call anywhere, and the program-wide least capture count | only being in one program | C calls an unknown function with 2 arguments -> new unit `__closure_sat_B_k_n2`, and a data slice, B | OPTIMISATION | Always make all entries (code size), or fill `sat[]` at load. The runtime path without an entry is correct, only slower | PROVED(shape2). `EcoToLLVMClosures.cpp:1696-1735`; `Passes/EcoToLLVM.cpp:884-930` | B-27 |
| BE-12 | Wrapper and descriptor of f exist <= some closure of f is made anywhere | shared callee | first closure of f -> new units; f and direct callers unchanged | REPRESENTATION | Already per symbol. None needed | PROVED(cover). `EcoToLLVMClosures.cpp:335-460` | B-26 |
| BE-13 | X's call of a constant <= callee's `eco.caf_memo` and type | direct | constant gains/loses memoisation -> fragment and unit of X | OPTIMISATION | In the interface already; none | READ. `EcoToLLVM.cpp:412-418,803-828` | B-25 |
| BE-14 | X may drop an unused call of a constant <= callee's body is pure | direct | body of the constant stops being pure -> fragment of X | OPTIMISATION | Drop the rule; the front end already removes most | READ. `Passes/EcoFoldProject.cpp:491-497`; `EcoProgramParts.cpp:576` | new |
| BE-15 | X's whole **fragment** <= type, `cafMemo`, `cafPure`, `unwindKind` of any outside symbol it names | direct | one of these changes -> all of X's fragment is lowered again; its units only if their text changes | REPRESENTATION | Key per function. More entries | READ (seen in unwind: 7 lowered keys new, 5 fragments new). `EcoProgramParts.cpp:394-408,602` | new |
| BE-16 | All fragments are lowered as one module <= one fragment is refused (type table, op without a name) | only being in one program | not reachable from ordinary Elm that I know of | ARTIFICIAL | Refuse only that fragment | READ. `EcoProgramParts.cpp:110-123`; `jit/EcoProgramLoader.cpp:321-331` | new |
| BE-17 | Data slice <= all globals whose name hashes to it; slice count <= number of globals (power of two, 2000 each) | hash bucket | new literal -> its slice (C's unit and data only); crossing a power of two -> all slices | REPRESENTATION | Fixed slice count, or hysteresis (the second breaks warm == clean) | slice PROVED(literal); threshold READ. `EcoSplit.cpp:1450-1463`; `jit/EcoJITLink.h:89` | B-31, B-32 in part |
| BE-18 | `__eco_type_roots`, `__eco_type_root_count`, `__eco_program_info` <= all types | only being in one program | new type -> the slices that hold them | ESSENTIAL (a table of all types) | Load the count in `__eco_program_info` too; `__eco_init_globals` already does | READ. `Passes/EcoToLLVMGlobals.cpp:661-667,692-710`; `EcoToLLVM.cpp:884-902` | B-31 |
| BE-19 | `__eco_init_globals` <= the set of plain root globals, by name | only being in one program | a new such global -> unit 0. String and constant slots do not count | REPRESENTATION | A root table filled by the linker | READ. `EcoToLLVMGlobals.cpp:603-675` | B-31 |
| BE-20 | Existence of f <= some path from the roots | caller to callee | last use removed -> f's unit and its declarations go; others change only by BE-3 to BE-5 | ESSENTIAL (dead code) | None needed. Linkage is always internal, so it no longer varies | READ. `Passes/EcoReachability.cpp:139-186` | B-1 |
| BE-21 | AOT: partition of X <= op counts and names of all functions (largest first), and number of functions | only being in one program | `++` in C -> 12 of 32 unchanged functions move to another partition | ARTIFICIAL | Partition by module or by name hash. Cost: worse balance, longer slowest partition | PROVED(append, 8 partitions). `EcoSplit.cpp:707-750`; `EcoBackend.cpp:1062` | B-23 |
| BE-22 | AOT: partition of a global <= first referrer in module order; linkage and late exports <= references from other partitions | global order | any move by BE-21 | ARTIFICIAL | A data unit, as the JIT has | READ. `EcoSplit.cpp:751-765,813-860` | B-21, B-24 |
| BE-23 | Tier-1 object of X <= targets that X's closure calls reached in this run: descriptors, entries, entry callees of modules X never names | run history | other input or timing -> another hot object | OPTIMISATION | None; the feedback digest is in the key, so it is safe. The bytes are not a function of the source | READ. `EcoUnitLowering.cpp:259-308`; `EcoSplit.cpp:1311-1320` | new |
| BE-24 | Manifest, frozen module, plan and facts <= the digest of the whole input | only being in one program | any changed byte of the bundle -> plan and facts solved again, every unit module built and digested to find its object | REPRESENTATION | Key a unit by its members' digests and the facts it reads | miss PROVED (all edits); READ `jit/EcoProgramCache.h:16-24`, `jit/EcoProgramManifest.h:1-22` | new |
| BE-25 | X's compare-and-branch <= its operand is the kernel `Utils.compare` | direct, kernel | none by an Elm edit | OPTIMISATION | none needed | READ. `Passes/EcoCompareCaseRewrite.cpp:107-128` | B-29 |
| BE-26 | A saturated partial application becomes a direct call <= the target is known in the module | direct | the target's convention changes | OPTIMISATION | none needed | READ. `Passes/EcoPAPSimplify.cpp:95-160` | B-28 |
| BE-27 | JVM: class `P<n>` of X's method, so every call of it <= sizes of all functions before it in module order | global order | Y grows past a class's budget -> later functions move, callers change | ARTIFICIAL | Class per Elm module or per name hash; more classes | READ. `jvm/JvmSymbols.cpp:324-350` | new |
| BE-28 | JVM: whether X's call site has a typed entry <= its signature is among the 32 most used in the program | only being in one program | call sites in Y push a signature off the list | OPTIMISATION | Always make the entry, or a fixed set. More interface methods | READ. `jvm/EcoToJvmClosures.cpp:789-861`; `.h:120` | new |
| BE-29 | JVM: object layout class of a record with many fields exists <= some construction in the program | shared type | first such layout anywhere | REPRESENTATION | Make it from the type | READ, in part. `jvm/EcoToJvmShapes.cpp:226`; `jvm/EcoToJvmEquality.cpp:182` | new |

The JVM back end always converts the whole program; I found no cache in it.

## 3. The surprising ones

### 3.1 BE-1: one function equality re-keys the program
Base: `pick n 1 == pick (n + 1) 1` (Int). Edit in C: `pick n == pick (n + 1)`. The second is the only form that still declares `Elm_Kernel_Utils_equal`; other equalities use a marker.
The passes ask "is the function declared and marked leaf?", so the bit goes from 0 to 1. Result: 24 of 24 code keys new; only one fragment changed.
B.x also gets other code, since its `==` on a record loses its statepoint. The bit is also worse for ordinary programs: with 0, each such `==` is treated as a call that may collect.
Large programs probably always declare the function (its name is in the compiler's own MLIR), so small and medium programs are the ones that flip.
Note that `(==)` as a value, and `==` on records, lists and custom types, do **not** trigger it (cases veq, veq2, veq3: no effect).

### 3.2 BE-2: a lambda becomes a partial application
`each (\k -> H.mk s k) xs` -> `each (H.mk s) xs` in C. The known-target call loads the captured String as `i64` and calls `H.mk` with type `(i64, i64)`, not `(ptr, i64)`.
The plan counts a call of another type as taking the address, so `H.mk` goes from "budget 40, covered, gc-leaf" to "budget 40" only.
`H.mk` then checks the nursery itself and B.x gets statepoints. Six code keys are new; one fragment changed.
Real address-taking does not hit Elm functions: in the four samples I examined, only wrappers and `$sat` entries have their address taken. In a cut-off dump of the compiler (see 7) the 4,933 other cases were all calls through a constant pointer: 1,523 with equal parameter types and 3,414 with others (a function can be in both groups). So fixing the type should remove B-2, B-3 and B-4 as relations, and give those functions coverage.

### 3.3 BE-3, BE-4, BE-5: "called once"
- BE-3: base `B.x = go n [] ++ ...`, C without `++`. The helper sits in B.x's unit. C starts to use `++`: the helper leaves, and B.x's call goes through a slot. B.x's object changes at -O0 and -O2.
- BE-4: same with an Elm function `H.g` and a second caller in C.
- BE-5 alone: with one function per unit (`--unit-max-ops=1`) and the import limit raised to 1000 so that the body is present in both builds, `B.go` shrinks from 284 to 67 disassembly lines when C also calls `H.g`. With default settings the change to B.x mixes BE-4 and BE-5.

All three are functions of the program, so warm == clean holds today. Keeping an old decision to avoid the change would break it.

### 3.4 BE-8: changed key, identical object
Chain B.x -> `H.mk` -> `K.t`; `K.t` allocates one more cons cell. Budgets: `K.t` 56 -> 80, `H.mk` 144 -> 192. B.x reserves more, which is right. `H.mk` reserves nothing, and its object is byte-identical.
Four code keys are new but only three objects changed. The report does not name units, so that the fourth is `H.mk` is inferred from its changed attribute.

### 3.5 BE-6: the list-builder licence
`b k n = if n <= 0 then [] else (n*k) :: b k (n-1)`, called directly by B and C, is rewritten to push on a scratch stack, together with its callers. C uses `H.b` as a value: the rewrite is off for `H.b`, B and C. This is the only relation in which an edit in Y makes another module's *fragment* be lowered again.

## 4. Gone or off by default
- **List chunks (B-18):** the attribute on `@main` comes only from a setting (`/work/compiler/src/Compiler/GenerateMlir/Functions.elm`, about line 198). READ.
- **Ordinal string names (B-32):** literals are named by content (`EcoToLLVMRuntime.cpp:1139-1145`). PROVED(literal): a new literal changes only C and the data.
- **Linkage from referrers (B-1, second half):** always internal in a closed program.
- **Kernel leaf bit (B-16):** a function of the kernel's name. Changes only with the compiler.
- **Type count in `__eco_init_globals`:** now loaded.
- **Source positions:** the digest includes locations, but added comments and blank lines gave no new key at all. PROVED(blank).
- **At tier 0 (default start of `eco run`)** BE-5 and BE-10 are off.

## 5. Old rows
| old | now | old | now |
|---|---|---|---|
| B-1 | BE-20 | B-17 | BE-1, still live |
| B-2, B-3, B-4 | BE-2, still live, through B-4 | B-18 | gone (setting) |
| B-5, B-6, B-7, B-8 | BE-7 | B-19, B-20, B-22 | BE-10 |
| B-9 | BE-7/BE-8 (the owner's check reads the budget) | B-21, B-24 | BE-22 (AOT); JIT has slices |
| B-10 to B-13 | BE-9 | B-23 | BE-21 (AOT) |
| B-14 | a check, no output; AOT and JIT | B-25 | BE-13 |
| B-15 | mechanism that carries BE-7/8/9 into X's text | B-26 | BE-12 |
| B-16 | kernel fact only | B-27 | BE-11 |
| B-28 | BE-26 | B-29 | BE-25 |
| B-30 | BE-6 | B-31 | BE-18, BE-19 |
| B-32 | gone; what is left is BE-17 | | |

## 6. Coverage
- **Read in full or nearly:** `EcoProgramParts`, `EcoUnitPlan`, `EcoSplit`, `EcoUnitLowering`, `EcoPipeline`; `Passes/`: `EcoSymbolGraph`, `EcoReachability`, `EcoCapHoistPlan`, `EcoCapHoistCore`, `EcoGcFreePropagation`, `EcoMarkerFacts.h`, `EcoToLLVM.cpp`.
- **In part:** `EcoBackend.cpp` (`runEcoBackend`, prepass, split, value equality, plan reading, lazy call forms; not the marker expansions or most of the hoisting code), `EcoNativeDriver.cpp` and `eco-boot.cpp` (split and temporary files only), `EcoListTemplate`, `EcoSpanTemplate`, `EcoFoldProject`, `EcoPAPSimplify`, `EcoMarkGCLeafCalls`, `SpanToLLVM`, `EcoCompareCaseRewrite`, `EcoToLLVMClosures`, `EcoToLLVMGlobals`; `jit/`: digest, cache, manifest, loader, lazy engine; `jvm/`: symbols, closures; shapes and equality only by search.
- **Not read:** `EcoLoopSwap.cpp`, `EcoProfile.cpp`, `EcoListCursor`, `EcoUnconsFusion`, `EcoControlFlowToSCF` (searched only), `EcoToLLVMHeap/Types/Arith/ValueAgg`, plan 06, doc 10, most of X11 and the X14 reports.

## 7. What I am unsure of
- BE-2's cure is not tried. A comment at `EcoBackend.cpp` (before `runCapInlinePrepass`) warns that making types match can leave a raw word live across a collection; loading the capture as a pointer from the start should avoid that.
- How often BE-1, BE-3 and BE-4 occur in real edits is not measured. The proofs are small programs.
- X11 reports that module-aligned AOT objects were reusable for 5 of 10 edits; I did not repeat it, and AOT partitions are not module-aligned now.
- `SpanGCSafety` (`Passes/SpanToLLVM.cpp:530-577`) asks whether a callee is marked leaf. It runs before Elm functions are stamped, so it should see only kernel and runtime marks, and then adds no cross-module relation. READ, order of the passes not re-checked.
- `EcoLoopSwap` also makes import copies in JIT units; I did not check whether they add a relation.
- **Rule broken by mistake:** the brief allows small programs only. I ran `ecoc` three times on `/tmp/ic/scale/cc.mlir` before seeing that it is the whole compiler (time limits 60, 60 and 100 s). It built nothing, but it loaded the shared machine, so timings that other agents took around 15:51 to 15:56 may be off.
- The figures for the compiler (3,414, 1,523, 4,933) come from the last of these runs, which the limit stopped in the middle of printing. 93,011 is the number of functions and declarations printed until then, not the program's total. A script compared parameter types only, so the figures are approximate.
