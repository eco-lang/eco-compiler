---
status: done
updated: 2026-12-28
---

# Spooky relations, part 2: the rest of the cures

**Follows** `spooky-relation-cures.md` (done). The R numbers are those of `design_docs/incremental-builds/14-relations-between-units.md`.
**State:** reviewed against the code on 2026-12-28 with a prototype of every compiler change in parts A and C to G. Built on the same day. All gates pass: `full`, `full-jvm`, `bootstrap`, the front-end tests, `relations` and `same-symbol`. What was built and what differs: `design_docs/incremental-builds/15-curing-spooky-relations.md`, section 12.

## What this achieves

A *spooky relation* is an edit in one module that changes the code of a module that has nothing to do with it.

- **How a type is stored follows from the type alone.** Today one `Regex.find`, one `Random.generate` or one lost type changes it in the whole program.
- **A fast call to a lambda does not depend on strangers.** Today a new use elsewhere can take it away.
- **Renaming or rearranging a function stays in its module.** Today it changes units of `List` and others.
- **Broken programs work:** `Random.generate`; `System.onEmptyEventLoop` with a record as message; destructured functions used at two types; local functions that call each other, used at two types.
- **Two silent faults become errors:** a kernel or effect manager that nobody described, and a value with two stored forms.

**What it does not do:** make today's builds clearly faster. The time these relations waste is small in most edits. The gain is correctness, and firm ground for `per-module-work-skipping.md`, whose two open whole-program inputs (R29 and R42) go away.

**What it costs** (measured on the compiler itself): 0.7 % fewer fast calls to lambdas, 3 % more functions, about 3 % more generated text. Speed is not measured.

## Words

- *Short form:* `Just x` stored as `x` (*nullable*), a one-constructor wrapper stored as its content (*erased*), or the constructor kept in the pointer (*tagged*). *Ordinary form:* an object on the heap.
- *Kernel:* a function of an Elm package written in C++ (or Java). *Effect manager:* the code that carries out a package's commands and subscriptions.
- *Version:* one copy of a function, made for one set of types and known function arguments. The compiler says *spec*.
- *Unit:* the group of functions whose code is made and cached together; a module, or a piece of one.
- *Meet:* a place where one value is seen with two types, such as `Maybe String` and "`Maybe` of unknown".

## Rules for all parts

- **Read first:** `design_docs/invariants.csv`, the rows each part names. Line numbers are of 2026-12-28 and will move; names are the guide. Compiler paths are under `compiler/src/Compiler/`.
- **The prototypes are guides, not patches to merge.** Each was made alone against today's code. They are in `/tmp/cures/fu/`, one folder each (`a` to `e`), with a `REPORT.md`. They are not kept in git. If they are gone, this plan still says what to do; tests and scripts must then be written anew. Below, `fu/a` means `/tmp/cures/fu/a`.
- **Order:** A, B, C, D, E, F, G, H. Hard needs: B needs A. D needs A and C. G needs F. Part E is free.
- **Tests:** after each step the unit tests and the `relations` gate. The full set (`full`, `full-jvm`, `bootstrap`, the edits gate, `relations`) at the end of each part, once, output to a file.
- **A test comes first** and must fail for the stated reason before the change.

## Part A. No kernel and no manager without an entry

**Why first:** today an unknown kernel means "touches everything", which is slow but right. After part D it would mean "touches nothing", which gives wrong data in silence.

**A1. Tests.** Add `SystemSubTest.elm` (`fu/b/mine2`) to `test/eco-system/src`. It ends in SIGSEGV today. Add the relation case `manager-random`.

**A2. The tables,** in `IR/Kernel/Visibility.elm` (guide: `tables-step0.patch`).
- `managerUses`: add `WebSocket` with `MySub`; `Random` and `Browser.AnimationManager` with an empty list; `MySub` to `System`; make `Browser.Events` empty, as no C++ reads it. An empty list is a statement: "only passes values on".
- New `fixedTypes : List TypeRef`: types that C++ builds or reads and that are not in `kernelOwned`.
- New `unlistedKernels : List ( ( String, String ), String )`: the 27 kernel functions left out on purpose, each with its reason.
- New `kernelMaybes : List ( ( String, String ), List String )`: for each kernel that names `Maybe`, which payloads.

**A3. The check,** `test/scripts/check-kernel-visibility.py` (prototype in `fu/b`). It fails when:
- an `effect module` has no entry; or C++ registers it and the entry lacks the command or subscription type of its header; or C++ does not register it and the entry is not empty;
- a kernel function is neither in `kernelUse` nor in `unlistedKernels`, or is in both;
- an entry names a type that is not in `kernelOwned` or `fixedTypes` (`Maybe` and `Result` excepted), or a `Maybe` without its payload;
- a table cannot be read or is suspiciously short.

The message says what to add. Eco's own four packages are read from the repository. The `elm` and `elm-explorations` packages are not in a clean checkout, so what they hold is checked in as `compiler/kernel-inventory.csv` (489 lines, made with `--update`).

**A4. Make an ordinary build run it.** In `CMakeLists.txt`, beside `kernel-license-check`: a stamp file, `add_custom_target(kernel-visibility-check ALL ..)`, and `add_dependencies(guida kernel-visibility-check)`. In `full`, run it again against the real package cache, so that a new package version is noticed. Give `scripts/check-kernel-opaque.py` the same two places; no target runs it today.

**A5. A test of the check:** `check-kernel-visibility-test.py` breaks a copy of the tables in ten ways and wants the right error each time.

**What it cannot see:** whether an entry is *true*. That stays a matter of reading the C++ and of a test program per kernel.

*Ends when* `SystemSubTest` and `manager-random` pass, and removing any entry fails the build.

## Part B. `Random.generate` works, and unknown managers are not silent

**Cause:** the runtime knows only managers that C++ registers. `Random`'s is written in Elm and nothing registers it. `PlatformRuntime::gatherEffects` (`runtime/src/platform/PlatformRuntime.cpp`, `if (it == effects.end()) continue;`) then drops the command. I reproduced this: no message, no error, exit code 0.

**B1. Tests,** in a new directory `test/elm-random`, registered where `test/elm-url` is. Programs with `Platform.worker`:
- `Int` and `Float` results, checked by range; a `Maybe String`, a record and a `Char` with `Random.constant`;
- `Cmd.map`, `Cmd.batch` with the order of messages, `Cmd.none`; one `generate` started from `update`.
- `initialSeed` with a fixed number and `step`, compared with stock Elm. This part works today and guards the arithmetic.

**B2. The manager in C++.** New `elm-kernel/src/random/RandomEffectManager.cpp`, built like `core/TaskEffectManager.cpp`. Declare `eco_register_random_effect_manager` in `KernelExports.h` and call it last in `EffectManagerRegistry.cpp`; the order there can change behaviour.
- `init`: a task that gives `initialSeed` of the clock in milliseconds. Copy the arithmetic of `next` and `initialSeed` from `Random.elm`, with 32-bit unsigned results.
- `onEffects`: for each command in order, call the generator with the seed, send the value to the app, go on with the new seed. The last seed is the new state.
- `cmdMap`: a new generator that calls the old one and applies the function to the first part of the pair, as Task's does with a continuation.
- `onSelfMsg` returns the state. There are no subscriptions.
- The value in the pair may be a raw Int, Float or Char: read its kind from the pair's header and pass it on in that kind. Root every word across each call that may allocate.

**B3. The entry.** The C++ now reads and builds `MyCmd`, `Generator` and `Seed`: name all three in `managerUses` and `fixedTypes`. The check of part A fails until this is done. The value itself is only moved, so types inside `Msg` keep their short forms.

**B4. The JVM.** The same manager in Java, beside `TimeManager.java`, registered with `Managers.registerBuiltin`, and last in `Effects.BUILTIN_ORDER`.

**B5. No more silence.** Both runtimes stop with `This program uses the effect manager X, which this version of eco does not support.` when an effect belongs to a manager they do not know.
- *First* print a line at each drop and run all test programs. `Browser.Events` and `Browser.AnimationManager` have no native manager; decide each case found before turning the error on.
- Test: a program with an unsupported manager ends with this error.

*Ends when* the programs of B1 give stock Elm's results native and on the JVM.

## Part C. No lost types (R29; also the bug with destructured functions)

**Goal:** no type stays ordinary because it met another view of itself, and no fallback is left. The prototype reaches this in the compiler, in the 2,144 test programs, and in 920 random programs that match stock Elm. That is shown, not proved.
**Read:** MONO_029, 031, 032, 033, 051, 052, TOPT_004. **Guide:** `fu/a/patches/1` to `4`, in that order.
**Trap:** the package cache in `ECO_HOME` holds results of the old typed optimizer. Test with a fresh one.

**C1. Kernels passed as values.** Test: relation case `decode-fail`.
- `Monomorphize/RepresentationMeets.elm`: `movesOnly` accepts any meet that comes from a listed kernel (`ViaKernelAlias`), not only one with a bare variable. New `valueMeets site expr t acc` marks the meets of a `MonoVarKernel` that way; use it in `exprMeets` wherever a value goes into a slot (argument, `let` and destructuring body, `if`, list, tuple, record, tail call, update).
- `Monomorphize/ValidateForms.elm`: the same rule through a new `movedType`. The exception for `Debug` goes.
- `PreMono/TypedDebugValues.elm`, `rewriteNode`: a definition that is only a second name for a `Debug` kernel becomes `\x -> ..`, so that it gets one version per type. `Debug.toString` does read its argument, so the step above is wrong without this.
- `RepresentationMeetsTest` expects the old exception; change it.

**Land C2 to C5 together.** C2 alone leaves programs broken.

**C2. A use of a local has the type of the use, not of the definition.** Test: relation case `case-open-let`; `U1.elm` (`let v = Nothing in { r | m = v }`).
- `LocalOpt/Typed/Expression.elm`: `Can.VarLocal` takes `tipe`, not `localType`. Both `LetDestruct` cases type the `Def` with `patternType`.
- Both `Case` cases read a local by name only if its use has the bound type (new `scrutineeRoot`); else through the temporary.
- Raise `typedGraphFormatVersion` (`IR/Typed/Optimized.elm`, now 9), and check that an old package file is made again without an error shown.
- `TypePreservation.elm` (42 front-end tests): for a `let` name the use must be an *instance* of the bound type, not equal to it. TOPT_004 changes the same way.
- `LssHonestSourcesPipelineTest`, test 3, counts 0 where it had 1. Look at why before changing the number.

**C3. Copies and calls keep the enclosing function's types.** Test: `O6`, `M3`, `G1`, `G6`, `G8`, `H1`, `H2`, `H3` of `fu/a`; and the two `PolymorphicLocalBoxedInt` tests lose `XFAIL-NATIVE`.
- `Solver/Translate.elm`, `retranslateWithTag` and `retranslateTailAtInstance` translate a copy with an empty type store. Record the enclosing variables in a new `ItemAux.enclosing` and carry over each whose type is known (`knownVariables`, `seedVariables`).
- At a use of a local function, only the variables that the definition may choose are fresh. One that is in the type of the use and in that of the definition belongs to the enclosing function and stays shared (new `instantiateUse`).

**C4. Destructured names: one copy per combination of types.** Test: `p7`, `p7b`, `p7c` of `fu/a`; take at least `A01Plan`, `A07ListLetFun`, `A09Nested`, `A10Record`, `A16Numbers`, `C15OpenRead` and `C19ReadOrder` into `test/elm/src`.
- `translateLet` asks `opensNames` and calls `translateOpenDestructuring`: translate the body and note each use's type; put uses into copies, with a new copy only when none can take the type; then build the copies.
- `mergeInstances` drops a copy that is laid out like another. A right side used at one type runs once; at two types twice, as already ruled for B6.

**C5. Local functions that call each other, at two types.** Test: `MutPlain`, `MutTail`, `MutOneWay`, `LocalMutualOther`. Of 50 random programs with such a group 43 fail today.
- `Can.LetRec` marks the group. `translateGroup` makes copies for uses in the body *and* inside the members until none is new. Inside a group lambda sets become "any function". The copies are sorted by use, or `LetGroup` breaks the program.
- Types that grow without end become a compile error, as for top-level functions.

**C6. Count before enforcing.** Report every meet of *any* type with a variable, not only of types with a short form. It is the far more sensitive test. It must be 0 for the compiler, all test programs and at least 1,000 random programs.

**C7. No fallback.** Test: a hand-made graph in `RepresentationMeetsTest` where two views differ must give the error.
- `MonoOpt/RepresentationChoice.elm`, `choose`: decide without meets, then delete that parameter and its code in `EraseWrappers`, `NullableMaybe`, `TaggedUnions` and `Pipeline/Steps.elm`.
- New `conflicts : Choices -> List Meet -> List Meet`. If there is one, every build stops: `representation: one value in two forms in <function> (<place>): <type> and <type>`.
- Keep `ValidateForms` in the test builds. It does not use the meets, so it finds a place that they forget.
- Change MONO_029, 031, 033, 051 and 052.

*Ends when* the full set passes with the error on and C6 still counts 0.

## Part D. C++ kernels take the short forms (R29)

**Goal:** what a kernel may see follows from the type alone. **Guide:** `fu/b`, without its start-up flag: part C makes that unnecessary.
**Read:** MONO_029, 031, 032, 033, 035, KERNEL_FACTS_001, KERN_006. **D2 to D5 land together;** between them programs print garbage.

**D1. Tests.** The other five relation cases of `fu/b` (`kernel-regex`, `-url`, `-decode`, `-uncons`, `-json`); all fail today. `ShortMaybeTest`, `ShortDecodeTest`, `OrdinaryMaybeTest`; they pass today and guard this part. `Just ""` matters most: its short form is the empty string's word, easily taken for `Nothing`.

**D2. `Bytes.decode` is told the form at the call,** because it works for every type.
- `elm-kernel/src/bytes/BytesExports.cpp`: `HPtr Elm_Kernel_Bytes_decodeNullable(HPtr decoder, HPtr bytes, HPtr nullWord)`, sharing its body with `decode`. It returns `nullWord` for `Nothing` and the value itself for `Just`.
- `GenerateMlir/Expr.elm`: `nullWordOf` and `decodeCall` choose the kernel by the result type. `BytesFusion/Emit.elm`: `emitFusedDecoder` takes the word too, and its seven `Nothing`s and `emitJustResultWithVar` use it.
- Enter the kernel in `kernel-license-audit.csv`, `Kernel/Facts.elm`, `KernelSetFacts.elm` and the tables of part A.
- `Bytes.decode` as a *value* has no call that could say the form. elm/bytes always calls it; let code generation crash if that changes.

**D3. One helper for the four fixed types:** `Maybe String`, `Maybe (String, String)`, `Maybe (Int, Int, Int)`, and Markdown's `Maybe { breaks, tables }`.
- New `runtime/src/allocator/KernelMaybe.hpp`: `shortNothing()`, `shortJust(payload)`, `shortPayload(m) -> std::optional<HPointer>`. Always the short form. Compare with the null word exactly; never with `alloc::isNothing`, which also accepts the empty string.
- Use it in these 14 files. `Maybe String`: `RegexExports`, `UrlExports`, `VirtualDomExports`, `Tls`, `FileSystemManager`, `StreamExports` (build it), `HtmlWriter`, `HtmlAsJsonExports`, `HttpEffectManager`, `HttpExports` (read it). String pair: `HttpServer`. Three Ints: `Terminal`, `ChildProcessManager`. Markdown: `MarkdownExports`. Also in the C++ tests `VirtualDomKernelTest` and `MarkdownTreeTest`, which build such values.
- `check-kernel-maybe.py` joins the build check of part A: a line that builds an ordinary `Maybe` needs a comment with the type and the reason.

**D4. The compiler keeps its side.**
- If one of the four types occurs in a native program and is not nullable, stop with an internal error.
- The setting `repr.nullableMaybe = false` would now make C++ and program disagree. Mark such a program in its MLIR (a module attribute), and let the native back end refuse it with a clear error. The JVM accepts it: it runs with short forms off and has its own kernels. Say so in `docs/options.md`.
- *This rule is new in this review and not prototyped.* Test: such a program is refused by `eco-run` and `eco make`, and runs on the JVM.

**D5. Visible by type.** `MonoOpt/KernelVisible.elm`: new `isFixed : Mono.MonoType -> Bool`: in `kernelOwned` or `fixedTypes`; or `Maybe (Char, String)`; or a `Result` with error `Json.Decode.Error`; or `Result String (List Expectation)`. Close over the fields as today, but never add a `Maybe` that is not fixed.
- `Maybe (Char, String)` stays ordinary, because `EcoUnconsFusion.cpp` recognises it.
- In the same commit an unlisted manager or kernel in a program becomes a compile error.

**D6. Delete** the roots: `Root`, `rootsOf`, `exprRoots`, `kernelValueRoots`, `denyAll`, `declared` and what only they use, in `KernelVisible`, `RepresentationChoice` and `Steps`. Keep `kernelUse` and `managerUses`, and say in a comment that the check of part A reads them. Rewrite `KernelVisibleTest` as a list of types and answers. Raise the version of the state file.

**D7. Invariants:** MONO_032 (visible is a property of the type), MONO_033 (drop "never String", which is out of date), and a new row for `KernelMaybe.hpp`.

*Ends when* no `roots` is left in those files, the six cases pass, and the bootstrap passes: the compiler reads its own caches with `decode`. If it fails, look there first. Try `Terminal.size` once by hand in a real terminal.

## Part E. Fast calls to lambdas (R42)

**The first plan's cure has a hole.** I ran six cases on today's compiler and five fail. LSS_047 says a home without functions in its type can never get a sibling. It can: `intE n = put [ n ]` gets a second version when another module uses it as a value.
**Words:** a lambda's *home* is the version whose source holds it. A *stamp* on a call names the one lambda it reaches, which makes it fast. **Guide:** `fu/c`; its counters must not be merged. **Read:** LSS_005, 008, 010, 042, 047, MONO_011.

**E1. Tests.** Relation cases `rep6n`, `rep6e`, `rep6t`, `rep6s`, `rep6f`. And `cross.py` as `test/scripts/check-same-symbol.py`: over a fixed set of programs, one symbol must not have two texts with different calls. It finds 30 today.

**E2. Result arrows leave the version key.** `Solver/Translate.elm`, `stampSelfSpine`: if a function takes and returns no function, write "unknown" (`Mono.topWiden`) on the arrows after its declared parameters. Not when a later stage takes a function. Two tests change: `LssRegIdentityTest` 2b and `LssHonestSourcesPipelineTest` 4. *Ends when* `rep6s` passes, together with E4 and E5.

**E3. Carry the facts out.** New `lambdaFacts` in `Mono.MonoGraph`: for each lambda the captured names its key describes, and for each version which declared parts have arrows or variables. Fill it in `assembleRawGraph`. No output may change. Then give a set variable its own sign in the key (`Engine.annoToken`), which was not tried: if many functions change, treat every `?` as "not exact" instead.

**E4. The proof.** `MonoOpt/LambdaHome.elm`: `memberHomes : Dict Int Home`, `type Home = Home SpecId | NoHome`. A home is proven when each part of its type has no arrow, or is a parameter that the lambda's key describes, or follows from such a parameter by the declared type. Take "is captured" from the key, not from the closure. Under `mono.validate`, two homes of a proven lambda are an internal error. This proves 90 % of the stamps where today's rule proves 40 %.

**E5. Standard copies** for lambdas that are not proven but whose text is the same in all homes: one version `<definition>_std`, named from the lambda's key, made in `Steps.inline` before `inlineBodies`, and dropped if no call names it. Under `mono.validate`, compare the texts. `PostPruneGraphClosed` must count `AbiCloning.calledHomes`.

**E6. No choice is left.** A lambda with `NoHome` gets no stamp. Delete the rule "the least symbol decides". Correct LSS_047, 042, 010 and MONO_011.

*Ends when* all cases pass, `check-same-symbol.py` finds only the two calls of `WebSocket.Internal.toWebSocket`, and the compiler keeps at least 98 % of its stamps. Those two calls are another relation (a rest of R37). **If the copies prove slow,** put the home's parameter types into the lambda's key instead; that keeps all fast calls but turns R42 into R34.

## Part F. Names that do not carry the caller's layout (R35, R43)

**Guide:** `fu/d/proto-p1.patch`. With it the compiler has the same 69,523 functions, equal up to names; the output is 1.7 % larger. **Read:** NAME_001, CGEN_118, CGEN_122, MONO_042.

**F0. Tests.** The nine cases of `gate-cases/`, as `pending`. Each step removes marks. `rename` and `renamefn` wait for part G.

**F1. A `let` of a value is no step in a lambda's path.** `IR/Typed/FreeLocals.elm`, `holderExpr`: only a `let` of a function adds its name. A lambda in a record field gets the field as its place. *Ends when* `letwrap` passes.

**F2. A lambda's symbol says its place, not its number.** `IR/Mono/StableNames.elm`: `<holder>_lambda_<hash of the holder name and place>`, with a counter only for copies of the same lambda. Lambdas the compiler makes get `_lambda_w<k>`. The registry gets `lambdaPlaces : Dict Int String`. *Ends when* `laminsert2` passes.

**F3. Captured functions by position,** in the order in which they come into scope. `Monomorphize/Solver/MemberNames.elm`, `walkSig`. Not in the order of their names, which a rename changes, nor of their use, which an edit of the body changes. Only the name changes, not the key inside the compiler. *Ends when* `caprename` and `capswap` pass.

**F4. The instance, not the type.** A new `instanceToken` writes what each *type variable* stands for, and the lambda sets of function arguments. A function that is not generic then has no type in its name. If the declared type does not fit, write the whole type with another first letter. Equal names still mean equal types; if not, `nameSpecs` crashes and does not give wrong code. *Ends when* `retype` and `retypegen` pass.

*Ends when* `isoself.py` finds a partner for every function of the compiler, before and after, and the order-shuffle and state-file gates pass.

**Left on purpose:** a returned lambda that gets a local name changes its importer. The importer does call that lambda.

## Part G. A version lives with the lambda it is named after (R34)

**The rule:** a version named after a lambda or function of module `M` goes into `M`'s unit, if `M` imports the module of the version's function, directly or not. Else it stays. If several modules are named, take the one that imports most of the others, then the last by name.
- `M` comes from the *name*, never from who asks: there can be several askers, and picking one would be spooky again.
- **Where:** `GenerateMlir/Units.elm`, `ownUnit` and `homeOf`; `MemberNames.typeInputs` and `keyInputs` list the lambdas and must list the functions too. **Guide:** `fu/d/proto-r34-on-p1.patch`, which has a simpler rule without the import condition.
- **The better rule is only computed.** Of 12,649 versions, those called only from foreign units would fall from 7,013 to 1,876; with the simpler rule to 2,722. Build it; if `rename` and `renamefn` do not pass, take the simpler one.
- Raise `Slices.cacheFormatVersion`. Constants split off follow their owner as today.

*Ends when* `rename` and `renamefn` pass, and a clean build is not measurably slower.

**Left on purpose:** a version made only for a new *type*, such as `List.map` at `Shape`, stays with `List`. Its neighbours are made again, at most 0.15 s in 17 of 18 edits measured. Smaller units would cost every build about 0.3 s (estimate).

## Part H. Close the rest

**The two speed measurements below were dropped by the user on 2026-12-28.** The benchmarks were not run. Two of the five compile rounds had finished; section 12 of document 15 has them.

- **R60, grouping by `eco make` and the JVM: dropped.** Neither reuses machine code, so nothing is lost. `eco-make-reuses-machine-code.md` takes it up, by output unit and not by module.
- **R45:** its 0.6 s was noise. Build `examples/benchmarks` with the compiler from before the first plan and with the final one, two runs each in turn, on a quiet machine. Look closer only at a program more than 3 % slower and beyond twice its own noise.
- **Speed of this plan:** five clean compiles of the compiler before and after, in turn, on a quiet machine. Watch monomorphization (C), naming (F) and programs with many decoders (E).
- **Documents:** the rows of R29, R34, R35, R42, R43 and R60 in document 14. In `per-module-work-skipping.md`, the risk about two whole-program inputs and open question 3.

## Risks

- **An error stops a build where today a program is only slower** (C7). The last cause was found late, after 536 programs had missed it. Hence C6, and `fuzz.py` stays as a local tool.
- **C++ and compiler must agree on a form** (D). Wrong data gives no error. Hence the helper, two checks, and a test per type.
- **A table entry can be untrue** (A).
- **Parts C to G all change names or versions,** so each empties the caches once.
- **Not tested by any prototype:** `full`, the bootstrap, macOS, Windows, speed.

## Decisions taken; say so if you disagree

1. The error of C7 stops users' builds too, since there is to be no fallback.
2. About 1 % fewer fast calls and 3 % more functions are accepted, so that E has no exception.
3. Growing types in local functions are a compile error, though stock Elm accepts them.
4. A native build refuses `repr.nullableMaybe = false`.

## Found on the way, not in this plan

- `type Nest a = Nil | Nest a (Nest ( a, a ))` makes the compiler run out of memory. Stock Elm compiles it. It wants a limit and an error.
- `LocalMutualRecursionWrongFunctionTest` and `LocalMutualRecursionUnboundTest` still fail as known bugs.
